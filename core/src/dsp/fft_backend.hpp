#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace tonemap::dsp::detail {

/// 64-byte cache-line aligned allocation helpers for AVX2 / NEON / PFFFT / vDSP buffers.
void* fft_aligned_alloc(size_t bytes) noexcept;
void fft_aligned_free(void* ptr) noexcept;

/// Per-thread 64-byte cache-line aligned working buffers shared across STFT, Multi-Res, Wavelet, and AudioMetrics.
/// Layout of `out` matches `std::array<float, 2>` (interleaved {re, im}) for all k in [0, fft_size/2].
struct ThreadFftBuffers {
    uint32_t fft_size = 0;
    float* in = nullptr;
    std::array<float, 2>* out = nullptr;
    float* work = nullptr;
    size_t work_floats = 0;

    ThreadFftBuffers() = default;
    ThreadFftBuffers(const ThreadFftBuffers&) = delete;
    ThreadFftBuffers& operator=(const ThreadFftBuffers&) = delete;
    ~ThreadFftBuffers() { release(); }

    void ensure(uint32_t n);
    void release() noexcept;
};

ThreadFftBuffers& thread_fft_buffers();

/// Immutable, thread-safe 1D single-precision Real-to-Complex FFT plan.
/// Matches standard DFT sign convention:
///   X[k] = sum_{n=0}^{N-1} x[n] * exp(-i * 2*pi * k * n / N),  k = 0 .. N/2
/// with Im(X[0]) = 0 and Im(X[N/2]) = 0.
struct FftR2cPlan {
    virtual ~FftR2cPlan() = default;
    [[nodiscard]] virtual uint32_t size() const noexcept = 0;
    [[nodiscard]] virtual const char* backend_name() const noexcept = 0;
    virtual void execute(ThreadFftBuffers& bufs) const noexcept = 0;
};

/// Runtime CPU feature detection (cached once via CPUID + OS XGETBV on x86-64).
[[nodiscard]] bool cpu_supports_avx2_fma() noexcept;
[[nodiscard]] const char* cpu_fft_backend_name() noexcept;

/// Process-wide immutable plan cache keyed by fft_size.
class FftPlanCache {
public:
    static FftPlanCache& instance();

    [[nodiscard]] const FftR2cPlan* get_r2c(uint32_t fft_size);
    /// Explicit fallback plan (PFFFT on non-Apple, vDSP on Apple) for differential verification.
    [[nodiscard]] std::unique_ptr<FftR2cPlan> create_fallback_r2c(uint32_t fft_size) const;

private:
    FftPlanCache();
    ~FftPlanCache();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// Converts R2C complex spectrum [0..bins-1] into single-sided calibrated dBFS.
/// Automatically dispatches to 8-wide AVX2+FMA vectorized kernel on supported x86-64 CPUs.
void fft_complex_to_db(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept;

/// Scalar reference implementation of fft_complex_to_db (used as fallback and in unit tests).
void fft_complex_to_db_scalar(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept;

/// Converts unscaled squared magnitudes |X[k]|^2 in-place to single-sided calibrated dBFS.
/// Dispatches to 8-wide AVX2+FMA fast_log2 on supported x86-64 CPUs.
void fft_power_to_db_inplace(
    float* power_inout,
    uint32_t bins,
    double coherent_gain) noexcept;

/// Evaluates all 7 fractional phases of a 24-tap polyphase True Peak FIR filter over `src24[0..23]`
/// and returns the maximum absolute interpolated amplitude. Dispatches to AVX2+FMA when supported.
[[nodiscard]] float true_peak_eval_7x24(
    const float* src24,
    const float* phases_7x24) noexcept;

/// Fused stereo envelope accumulation in the linear power domain (Welch PSD / RMS energy average):
/// derives Mid=0.5*(L+R), Side=0.5*(L-R), L, R scaled linear powers from R2C spectra `spec_l` & `spec_r`,
/// updates running linear-power peak maxima (`float*`) and double linear-power sums (`double*`).
/// Callers convert peak & averaged powers to dBFS once after the full scan (zero log10 in hot loop!).
/// Pass `peak_m == nullptr` / `avg_m == nullptr` to update only Side/Left/Right (multichannel mode).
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
    double* avg_r) noexcept;

#if defined(TONEMAP_HAS_AVX2_FFT) && TONEMAP_HAS_AVX2_FFT
/// Internal AVX2+FMA hooks implemented in fft_avx2.cpp (compiled with /arch:AVX2 or -mavx2 -mfma).
[[nodiscard]] std::unique_ptr<FftR2cPlan> create_avx2_r2c_plan(uint32_t fft_size);
void fft_complex_to_db_avx2(
    const std::array<float, 2>* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept;
void fft_power_to_db_inplace_avx2(
    float* power_inout,
    uint32_t bins,
    double coherent_gain) noexcept;
[[nodiscard]] float true_peak_eval_7x24_avx2(
    const float* src24,
    const float* phases_7x24) noexcept;
void accumulate_stereo_env_avx2(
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
    double* avg_r) noexcept;
#endif

}  // namespace tonemap::dsp::detail
