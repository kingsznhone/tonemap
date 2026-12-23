#include "dsp/fft_backend.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#if defined(_WIN32)
#include <malloc.h>
#endif

#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
#if defined(_MSC_VER)
#include <immintrin.h>
#include <intrin.h>
#elif defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#endif
#endif

#if defined(TONEMAP_FFT_USE_VDSP) && TONEMAP_FFT_USE_VDSP
#include <Accelerate/Accelerate.h>
#elif defined(TONEMAP_FFT_USE_PFFFT) && TONEMAP_FFT_USE_PFFFT
#include <pffft/pffft.h>
#endif

namespace tonemap::dsp::detail {

namespace {

constexpr size_t kFftAlignBytes = 64u;
constexpr float kMinLinearAmpLocal = 1e-8f;  // -160 dBFS (matches dsp_internal.hpp)

[[nodiscard]] inline bool is_pow2(uint32_t n) noexcept {
    return n >= 2u && (n & (n - 1u)) == 0u;
}

[[nodiscard]] bool detect_avx2_fma_impl() noexcept {
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
#if defined(_MSC_VER)
    int info[4] = {0, 0, 0, 0};
    __cpuid(info, 0);
    const int max_leaf = info[0];
    if (max_leaf < 7) return false;

    __cpuid(info, 1);
    const bool has_osxsave = (info[2] & (1 << 27)) != 0;
    const bool has_avx = (info[2] & (1 << 28)) != 0;
    const bool has_fma = (info[2] & (1 << 12)) != 0;
    if (!has_osxsave || !has_avx || !has_fma) return false;

    // Verify OS saves/restores YMM state via XGETBV(0) bits 1 (XMM) and 2 (YMM)
    const unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6ULL) != 0x6ULL) return false;

    __cpuidex(info, 7, 0);
    const bool has_avx2 = (info[1] & (1 << 5)) != 0;
    return has_avx2;
#elif defined(__GNUC__) || defined(__clang__)
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid_max(0, nullptr) < 7u) return false;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    const bool has_osxsave = (ecx & (1u << 27)) != 0u;
    const bool has_avx = (ecx & (1u << 28)) != 0u;
    const bool has_fma = (ecx & (1u << 12)) != 0u;
    if (!has_osxsave || !has_avx || !has_fma) return false;

    unsigned int xcr0_lo = 0, xcr0_hi = 0;
    __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
    if ((xcr0_lo & 0x6u) != 0x6u) return false;

    if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) return false;
    return (ebx & (1u << 5)) != 0u;
#else
    return false;
#endif
#else
    return false;
#endif
}

// ============================================================================
// Apple Accelerate / vDSP R2C FFT Backend (macOS / iOS / ARM64)
// ============================================================================
#if defined(TONEMAP_FFT_USE_VDSP) && TONEMAP_FFT_USE_VDSP
class VdspR2cPlan final : public FftR2cPlan {
public:
    explicit VdspR2cPlan(uint32_t fft_size) : n_(fft_size) {
        uint32_t l2 = 0;
        for (uint32_t v = fft_size; v > 1u; v >>= 1u) ++l2;
        log2n_ = static_cast<vDSP_Length>(l2);
        setup_ = vDSP_create_fftsetup(log2n_, kFFTRadix2);
    }

    ~VdspR2cPlan() override {
        if (setup_ != nullptr) {
            vDSP_destroy_fftsetup(setup_);
            setup_ = nullptr;
        }
    }

    VdspR2cPlan(const VdspR2cPlan&) = delete;
    VdspR2cPlan& operator=(const VdspR2cPlan&) = delete;

    [[nodiscard]] uint32_t size() const noexcept override { return n_; }
    [[nodiscard]] const char* backend_name() const noexcept override { return "vDSP"; }

    void execute(ThreadFftBuffers& bufs) const noexcept override {
        const uint32_t half = n_ >> 1u;
        // Split-complex scratch inside bufs.work (aligned, >= 2 * n_ floats)
        DSPSplitComplex split{bufs.work, bufs.work + half};
        vDSP_ctoz(reinterpret_cast<const DSPComplex*>(bufs.in), 2, &split, 1, static_cast<vDSP_Length>(half));
        vDSP_fft_zrip(setup_, &split, 1, log2n_, kFFTDirection_Forward);

        // vDSP_fft_zrip scales forward real FFT by 2.0 and packs Re(N/2) into imagp[0].
        bufs.out[0][0] = 0.5f * split.realp[0];
        bufs.out[0][1] = 0.0f;
        bufs.out[half][0] = 0.5f * split.imagp[0];
        bufs.out[half][1] = 0.0f;
        for (uint32_t k = 1u; k < half; ++k) {
            bufs.out[k][0] = 0.5f * split.realp[k];
            bufs.out[k][1] = 0.5f * split.imagp[k];
        }
    }

private:
    uint32_t n_ = 0;
    vDSP_Length log2n_ = 0;
    FFTSetup setup_ = nullptr;
};
#endif

// ============================================================================
// PFFFT R2C FFT Backend (Cross-platform SSE/NEON/Scalar Fallback)
// ============================================================================
#if defined(TONEMAP_FFT_USE_PFFFT) && TONEMAP_FFT_USE_PFFFT
class PffftR2cPlan final : public FftR2cPlan {
public:
    explicit PffftR2cPlan(uint32_t fft_size) : n_(fft_size) {
        setup_ = pffft_new_setup(static_cast<int>(fft_size), PFFFT_REAL);
    }

    ~PffftR2cPlan() override {
        if (setup_ != nullptr) {
            pffft_destroy_setup(setup_);
            setup_ = nullptr;
        }
    }

    PffftR2cPlan(const PffftR2cPlan&) = delete;
    PffftR2cPlan& operator=(const PffftR2cPlan&) = delete;

    [[nodiscard]] uint32_t size() const noexcept override { return n_; }
    [[nodiscard]] const char* backend_name() const noexcept override { return "PFFFT"; }

    void execute(ThreadFftBuffers& bufs) const noexcept override {
        const uint32_t half = n_ >> 1u;
        float* raw_out = reinterpret_cast<float*>(bufs.out);
        pffft_transform_ordered(setup_, bufs.in, raw_out, bufs.work, PFFFT_FORWARD);
        // PFFFT packs DC at raw_out[0] and Nyquist Re(N/2) at raw_out[1] (where Im(0) = 0 sits).
        const float nyq_re = raw_out[1];
        raw_out[1] = 0.0f;
        bufs.out[half][0] = nyq_re;
        bufs.out[half][1] = 0.0f;
    }

private:
    uint32_t n_ = 0;
    PFFFT_Setup* setup_ = nullptr;
};
#endif

// ============================================================================
// Generic Scalar Reference DFT (for tiny sizes < 32 if ever requested)
// ============================================================================
class ScalarDftR2cPlan final : public FftR2cPlan {
public:
    explicit ScalarDftR2cPlan(uint32_t fft_size) : n_(fft_size) {}
    [[nodiscard]] uint32_t size() const noexcept override { return n_; }
    [[nodiscard]] const char* backend_name() const noexcept override { return "ScalarDFT"; }

    void execute(ThreadFftBuffers& bufs) const noexcept override {
        constexpr double kTwoPi = 6.283185307179586476925286766559;
        const uint32_t bins = n_ / 2u + 1u;
        const double inv_n = 1.0 / static_cast<double>(n_);
        for (uint32_t k = 0; k < bins; ++k) {
            double re = 0.0;
            double im = 0.0;
            const double step = -kTwoPi * static_cast<double>(k) * inv_n;
            for (uint32_t t = 0; t < n_; ++t) {
                const double x = static_cast<double>(bufs.in[t]);
                const double ang = step * static_cast<double>(t);
                re += x * std::cos(ang);
                im += x * std::sin(ang);
            }
            bufs.out[k][0] = static_cast<float>(re);
            bufs.out[k][1] = (k == 0u || k + 1u == bins) ? 0.0f : static_cast<float>(im);
        }
    }

private:
    uint32_t n_ = 0;
};

}  // namespace

void* fft_aligned_alloc(size_t bytes) noexcept {
    if (bytes == 0u) return nullptr;
    const size_t padded = (bytes + kFftAlignBytes - 1u) & ~(kFftAlignBytes - 1u);
#if defined(_WIN32)
    return _aligned_malloc(padded, kFftAlignBytes);
#else
    void* ptr = nullptr;
    if (posix_memalign(&ptr, kFftAlignBytes, padded) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void fft_aligned_free(void* ptr) noexcept {
    if (ptr == nullptr) return;
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

void ThreadFftBuffers::ensure(uint32_t n) {
    if (fft_size == n && in != nullptr && out != nullptr && work != nullptr) return;
    release();
    fft_size = n;
    const size_t in_floats = static_cast<size_t>(n) + 8u;
    const size_t out_bins = static_cast<size_t>(n / 2u + 1u) + 8u;
    // Sized for Bailey 4-Step cache-blocked AVX2 FFT (skewed mid + Z + L1 scratch),
    // as well as flat Stockham ping-pong, PFFFT work (n floats), and vDSP split-complex.
    work_floats = std::max<size_t>(static_cast<size_t>(n) * 3u + 16384u, 256u);

    in = static_cast<float*>(fft_aligned_alloc(in_floats * sizeof(float)));
    out = static_cast<std::array<float, 2>*>(fft_aligned_alloc(out_bins * sizeof(std::array<float, 2>)));
    work = static_cast<float*>(fft_aligned_alloc(work_floats * sizeof(float)));
}

void ThreadFftBuffers::release() noexcept {
    fft_aligned_free(in);
    fft_aligned_free(out);
    fft_aligned_free(work);
    in = nullptr;
    out = nullptr;
    work = nullptr;
    work_floats = 0;
    fft_size = 0;
}

ThreadFftBuffers& thread_fft_buffers() {
    thread_local ThreadFftBuffers bufs;
    return bufs;
}

bool cpu_supports_avx2_fma() noexcept {
    static const bool supported = detect_avx2_fma_impl();
    return supported;
}

const char* cpu_fft_backend_name() noexcept {
#if defined(TONEMAP_FFT_USE_VDSP) && TONEMAP_FFT_USE_VDSP
    return "vDSP";
#else
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma()) {
        return "AVX2+FMA";
    }
#endif
#if defined(TONEMAP_FFT_USE_PFFFT) && TONEMAP_FFT_USE_PFFFT
    return "PFFFT";
#else
    return "ScalarDFT";
#endif
#endif
}

struct FftPlanCache::Impl {
    std::mutex mutex;
    std::unordered_map<uint32_t, std::unique_ptr<FftR2cPlan>> plans;
};

FftPlanCache::FftPlanCache() : impl_(std::make_unique<Impl>()) {}
FftPlanCache::~FftPlanCache() = default;

FftPlanCache& FftPlanCache::instance() {
    static FftPlanCache cache;
    return cache;
}

std::unique_ptr<FftR2cPlan> FftPlanCache::create_fallback_r2c(uint32_t fft_size) const {
#if defined(TONEMAP_FFT_USE_VDSP) && TONEMAP_FFT_USE_VDSP
    if (is_pow2(fft_size) && fft_size >= 16u) {
        return std::make_unique<VdspR2cPlan>(fft_size);
    }
#elif defined(TONEMAP_FFT_USE_PFFFT) && TONEMAP_FFT_USE_PFFFT
    if (fft_size >= 32u && (fft_size % 32u) == 0u) {
        return std::make_unique<PffftR2cPlan>(fft_size);
    }
#endif
    return std::make_unique<ScalarDftR2cPlan>(fft_size);
}

const FftR2cPlan* FftPlanCache::get_r2c(uint32_t fft_size) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->plans.find(fft_size);
    if (it != impl_->plans.end()) {
        return it->second.get();
    }

    std::unique_ptr<FftR2cPlan> plan;
#if defined(TONEMAP_FFT_USE_VDSP) && TONEMAP_FFT_USE_VDSP
    // On Apple platforms (macOS / iOS / Apple Silicon), Accelerate vDSP is system-native and AMX/NEON tuned.
    plan = create_fallback_r2c(fft_size);
#else
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma() && is_pow2(fft_size) && fft_size >= 64u) {
        plan = create_avx2_r2c_plan(fft_size);
    }
#endif
    if (!plan) {
        plan = create_fallback_r2c(fft_size);
    }
#endif

    const FftR2cPlan* raw = plan.get();
    impl_->plans.emplace(fft_size, std::move(plan));
    return raw;
}

void fft_complex_to_db_scalar(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept {
    if (bins == 0u) return;
    const float inv_gc = static_cast<float>(1.0 / std::max(coherent_gain, 1e-12));
    const float inv_gc_two = 2.0f * inv_gc;

    // DC (k = 0)
    {
        const float re = spectrum[0][0];
        const float im = spectrum[0][1];
        out_db[0] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmpLocal));
    }

    // Interior bins k in [1, bins - 2]
    for (uint32_t k = 1u; k + 1u < bins; ++k) {
        const float re = spectrum[k][0];
        const float im = spectrum[k][1];
        out_db[k] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc_two, kMinLinearAmpLocal));
    }

    // Nyquist (k = bins - 1)
    if (bins > 1u) {
        const uint32_t last = bins - 1u;
        const float re = spectrum[last][0];
        const float im = spectrum[last][1];
        out_db[last] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmpLocal));
    }
}

void fft_complex_to_db(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept {
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma() && bins >= 10u) {
        fft_complex_to_db_avx2(spectrum, bins, coherent_gain, out_db);
        return;
    }
#endif
    fft_complex_to_db_scalar(spectrum, bins, coherent_gain, out_db);
}

void fft_power_to_db_inplace(
    float* power_inout,
    uint32_t bins,
    double coherent_gain) noexcept {
    if (bins == 0u) return;
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma() && bins >= 10u) {
        fft_power_to_db_inplace_avx2(power_inout, bins, coherent_gain);
        return;
    }
#endif
    const float inv_gc = static_cast<float>(1.0 / std::max(coherent_gain, 1e-12));
    const float inv_gc_sq = inv_gc * inv_gc;
    const float inv_gc_two_sq = 4.0f * inv_gc_sq;
    constexpr float kMinPowLocal = kMinLinearAmpLocal * kMinLinearAmpLocal;

    power_inout[0] = 10.0f * std::log10(std::max(power_inout[0] * inv_gc_sq, kMinPowLocal));
    for (uint32_t k = 1u; k + 1u < bins; ++k) {
        power_inout[k] = 10.0f * std::log10(std::max(power_inout[k] * inv_gc_two_sq, kMinPowLocal));
    }
    if (bins > 1u) {
        const uint32_t last = bins - 1u;
        power_inout[last] = 10.0f * std::log10(std::max(power_inout[last] * inv_gc_sq, kMinPowLocal));
    }
}

float true_peak_eval_7x24(const float* src24, const float* phases_7x24) noexcept {
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma()) {
        return true_peak_eval_7x24_avx2(src24, phases_7x24);
    }
#endif
    float best = 0.0f;
    for (int p = 0; p < 7; ++p) {
        const float* coeffs = phases_7x24 + p * 24;
        float acc = 0.0f;
        for (int i = 0; i < 24; ++i) {
            acc += src24[i] * coeffs[i];
        }
        const float a = std::abs(acc);
        if (a > best) best = a;
    }
    return best;
}

void accumulate_stereo_env(
    const std::array<float, 2>* spec_l,
    const std::array<float, 2>* spec_r,
    uint32_t bins,
    float inv_gc_sq,
    float inv_gc_two_sq,
    float* peak_m,
    double* avg_m,
    float* peak_s,
    double* avg_s,
    float* peak_l,
    double* avg_l,
    float* peak_r,
    double* avg_r) noexcept {
    if (bins == 0u) return;
#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
    if (cpu_supports_avx2_fma() && bins >= 10u) {
        accumulate_stereo_env_avx2(
            spec_l, spec_r, bins, inv_gc_sq, inv_gc_two_sq,
            peak_m, avg_m, peak_s, avg_s, peak_l, avg_l, peak_r, avg_r);
        return;
    }
#endif
    constexpr float kMinPowLocal = kMinLinearAmpLocal * kMinLinearAmpLocal;
    const bool do_m = (peak_m != nullptr && avg_m != nullptr);
    for (uint32_t k = 0; k < bins; ++k) {
        const float sc_sq = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
        const float l_re = spec_l[k][0];
        const float l_im = spec_l[k][1];
        const float r_re = spec_r[k][0];
        const float r_im = spec_r[k][1];

        if (do_m) {
            const float m_re = 0.5f * (l_re + r_re);
            const float m_im = 0.5f * (l_im + r_im);
            const float m_db = 10.0f * std::log10(std::max((m_re * m_re + m_im * m_im) * sc_sq, kMinPowLocal));
            if (m_db > peak_m[k]) peak_m[k] = m_db;
            avg_m[k] += static_cast<double>(m_db);
        }

        const float s_re = 0.5f * (l_re - r_re);
        const float s_im = 0.5f * (l_im - r_im);
        const float s_db = 10.0f * std::log10(std::max((s_re * s_re + s_im * s_im) * sc_sq, kMinPowLocal));
        const float l_db = 10.0f * std::log10(std::max((l_re * l_re + l_im * l_im) * sc_sq, kMinPowLocal));
        const float r_db = 10.0f * std::log10(std::max((r_re * r_re + r_im * r_im) * sc_sq, kMinPowLocal));

        if (s_db > peak_s[k]) peak_s[k] = s_db;
        avg_s[k] += static_cast<double>(s_db);
        if (l_db > peak_l[k]) peak_l[k] = l_db;
        avg_l[k] += static_cast<double>(l_db);
        if (r_db > peak_r[k]) peak_r[k] = r_db;
        avg_r[k] += static_cast<double>(r_db);
    }
}

}  // namespace tonemap::dsp::detail
