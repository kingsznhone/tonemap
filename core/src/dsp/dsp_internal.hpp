#pragma once

#include "tonemap/dsp.hpp"

#include <fftw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace tonemap::dsp::detail {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kMinLinearAmp = 1e-8f;  // -160 dBFS

/// Ideal high-frequency harmonic bandwidth ceiling for full-band VQT.
/// Monotonically tightens both ends toward STFT as gamma_hz increases:
///   gamma = 6  (Mild):       low floor 6 Hz,  high cap ~352 Hz @ Q=24
///   gamma = 12 (Balanced):   low floor 12 Hz, high cap ~220 Hz @ Q=24
///   gamma = 20 (Aggressive): low floor 20 Hz, high cap ~147 Hz @ Q=24
inline double compute_vqt_bw_ideal_hz(double q, double gamma_hz) noexcept {
    const double g = std::clamp(gamma_hz, 4.0, 32.0);
    const double aggr_scale = 16.0 / (g + 4.0);
    return 220.0 * (24.0 / std::clamp(q, 12.0, 48.0)) * aggr_scale;
}

/// Choose octave FFT size so +/- 4.2*tau fits cleanly inside the 75% flat Tukey plateau
/// (+/- 0.375 * n_oct) across all octaves, including full-band VQT high-frequency capping.
inline uint32_t choose_vqt_octave_fft(double q, double gamma_hz, uint32_t sample_rate) noexcept {
    uint32_t n_oct = (q > 28.0) ? 2048u : ((q > 14.0) ? 1024u : 512u);
    if (gamma_hz > 0.0) {
        const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
        const double needed = 4.0 * static_cast<double>(std::min(sample_rate, 96000u)) / std::max(bw_ideal, 40.0);
        while (n_oct < 2048u && static_cast<double>(n_oct) < needed) {
            n_oct <<= 1u;
        }
    }
    return n_oct;
}

/// Ideal (unclamped) full-band VQT FWHM used before octave selection.
inline double compute_vqt_fwhm_ideal_hz(double f_hz, double q, double gamma_hz) noexcept {
    const double raw = f_hz / q + gamma_hz;
    if (gamma_hz <= 0.0) return raw;
    const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
    return (raw * bw_ideal) / (raw + bw_ideal);
}

/// Full-band Variable-Q Transform (VQT) bandwidth curve with per-octave Tukey safety floor:
/// - gamma_hz == 0: classic Constant-Q (FWHM = f / Q)
/// - gamma_hz > 0: smooth dual-bounded VQT across the entire spectrum:
///     * low frequencies  -> floor near gamma_hz (sharpens sub-bass/kick transients)
///     * mid frequencies  -> f / Q (musical constant-Q pitch resolution)
///     * high frequencies -> harmonically capped at bw_max (smooth STFT-like high harmonics,
///                           eliminating multi-harmonic beating "cheese" holes with zero seams)
///   Uses a continuous envelope sr_safe = min(sample_rate, max(sr_oct, f_hz / 0.165)) so every
///   octave respects its own decimated sample rate sr_oct without introducing any step jump at
///   octave boundaries.
inline double compute_vqt_fwhm_hz(double f_hz, double q, double gamma_hz,
                                  uint32_t sample_rate, double sr_oct, uint32_t n_oct) noexcept {
    const double raw = f_hz / q + gamma_hz;
    if (gamma_hz <= 0.0) return raw;
    const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
    const double sr_safe = std::min(static_cast<double>(sample_rate), std::max(sr_oct, f_hz / 0.165));
    const double bw_safe_floor = 3.8 * sr_safe / static_cast<double>(std::max(n_oct, 512u));
    const double bw_max = std::max(bw_ideal, bw_safe_floor);
    return (raw * bw_max) / (raw + bw_max);
}

/// Single process-wide FFTW3 single-precision R2C plan cache keyed by fft_size.
/// fftwf_plan_* must be serialized; fftwf_execute_dft_r2c with per-thread buffers is thread-safe.
class FftPlanCache {
public:
    static FftPlanCache& instance() {
        static FftPlanCache cache;
        return cache;
    }

    fftwf_plan get_r2c(uint32_t fft_size) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = plans_.find(fft_size);
        if (it != plans_.end()) {
            return it->second;
        }
        float* tmp_in = fftwf_alloc_real(fft_size);
        fftwf_complex* tmp_out = fftwf_alloc_complex(fft_size / 2 + 1);
        fftwf_plan plan = fftwf_plan_dft_r2c_1d(
            static_cast<int>(fft_size), tmp_in, tmp_out, FFTW_ESTIMATE);
        fftwf_free(tmp_in);
        fftwf_free(tmp_out);
        plans_[fft_size] = plan;
        return plan;
    }

    ~FftPlanCache() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [_, plan] : plans_) {
            if (plan != nullptr) {
                fftwf_destroy_plan(plan);
            }
        }
    }

private:
    std::mutex mutex_;
    std::unordered_map<uint32_t, fftwf_plan> plans_;
};

/// Per-thread FFTW working buffers shared across STFT, Multi-Res, and Morlet/SSWT.
struct ThreadFftBuffers {
    uint32_t fft_size = 0;
    float* in = nullptr;
    fftwf_complex* out = nullptr;

    ~ThreadFftBuffers() { release(); }

    void ensure(uint32_t n) {
        if (fft_size == n && in != nullptr && out != nullptr) return;
        release();
        fft_size = n;
        in = fftwf_alloc_real(n);
        out = fftwf_alloc_complex(n / 2 + 1);
    }

    void release() {
        if (in != nullptr) {
            fftwf_free(in);
            in = nullptr;
        }
        if (out != nullptr) {
            fftwf_free(out);
            out = nullptr;
        }
        fft_size = 0;
    }
};

inline ThreadFftBuffers& thread_fft_buffers() {
    thread_local ThreadFftBuffers bufs;
    return bufs;
}

/// Reusable per-worker scratch buffers for 2D reassignment to avoid 30-67 MB VirtualAlloc/VirtualFree
/// kernel page-fault storms on every tile during rapid zooming.
struct ThreadReassignScratch {
    std::vector<float> raw_power;
    std::vector<float> sq_power;
    std::vector<std::array<float, 2>> vg;
    std::vector<std::array<float, 2>> vdg;
    std::array<std::vector<float>, 3> band_pow_raw;
};

inline ThreadReassignScratch& thread_reassign_scratch() {
    thread_local ThreadReassignScratch scratch;
    return scratch;
}

/// Converts FFTW R2C complex output into single-sided calibrated dBFS.
inline void fft_complex_to_db(
    const fftwf_complex* spectrum,
    uint32_t bins,
    double coherent_gain,
    float* out_db) noexcept {
    const float inv_gc = static_cast<float>(1.0 / std::max(coherent_gain, 1e-12));
    const float inv_gc_two = 2.0f * inv_gc;

    // DC (k = 0)
    {
        const float re = spectrum[0][0];
        const float im = spectrum[0][1];
        out_db[0] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmp));
    }

    // Interior bins k in [1, bins - 2]
    for (uint32_t k = 1; k + 1 < bins; ++k) {
        const float re = spectrum[k][0];
        const float im = spectrum[k][1];
        out_db[k] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc_two, kMinLinearAmp));
    }

    // Nyquist (k = bins - 1)
    if (bins > 1) {
        const uint32_t last = bins - 1;
        const float re = spectrum[last][0];
        const float im = spectrum[last][1];
        out_db[last] = 20.0f * std::log10(std::max(std::sqrt(re * re + im * im) * inv_gc, kMinLinearAmp));
    }
}

/// Executes a windowed R2C FFT over `frame_samples[0..available_samples)` and writes calibrated dBFS.
inline void execute_frame_db(
    const float* frame_samples,
    size_t available_samples,
    const WindowData& win,
    uint32_t fft_size,
    fftwf_plan plan,
    ThreadFftBuffers& bufs,
    float* out_db) noexcept {
    const uint32_t win_len = static_cast<uint32_t>(win.weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    const size_t copy_len = std::min<size_t>(available_samples, win_len);

    for (size_t i = 0; i < copy_len; ++i) {
        bufs.in[i] = frame_samples[i] * win.weights[i];
    }
    if (copy_len < fft_size) {
        std::memset(bufs.in + copy_len, 0, (fft_size - copy_len) * sizeof(float));
    }

    fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
    fft_complex_to_db(bufs.out, bins, win.coherent_gain, out_db);
}

/// Executes a centered windowed R2C FFT and copies the raw complex spectrum into `out_complex`.
inline void run_centered_r2c_complex(
    const float* pcm,
    size_t pcm_len,
    int64_t pcm_origin,
    int64_t center_sample,
    const std::vector<float>& weights,
    uint32_t fft_size,
    fftwf_plan plan,
    ThreadFftBuffers& bufs,
    std::vector<std::array<float, 2>>& out_complex) {
    const uint32_t win_len = static_cast<uint32_t>(weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    out_complex.resize(bins);

    const int64_t start_sample = center_sample - static_cast<int64_t>(win_len / 2);
    const int64_t rel = start_sample - pcm_origin;

    for (uint32_t i = 0; i < win_len; ++i) {
        const int64_t idx = rel + static_cast<int64_t>(i);
        const float sample = (idx >= 0 && static_cast<size_t>(idx) < pcm_len) ? pcm[idx] : 0.0f;
        bufs.in[i] = sample * weights[i];
    }
    if (win_len < fft_size) {
        std::memset(bufs.in + win_len, 0, (fft_size - win_len) * sizeof(float));
    }

    fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
    for (uint32_t k = 0; k < bins; ++k) {
        out_complex[k][0] = bufs.out[k][0];
        out_complex[k][1] = bufs.out[k][1];
    }
}

/// Column-major sliding ring-buffer 2D bilinear scatter for STFT / Multi-Res reassignment.
/// Keeps only `ring_slots = 2 * halo + 2` contiguous columns (<= 4.7 MB even at 65536 FFT)
/// instead of a full `width * bins` matrix (134 MB), staying inside L3 CPU cache.
inline void scatter_bilinear_2d_ring(
    std::vector<float>& ring,
    size_t ring_slots,
    uint32_t bins,
    uint32_t tile_width,
    int64_t min_valid_col,
    double tx,
    double ty,
    float energy) noexcept {
    const int64_t x0 = static_cast<int64_t>(std::floor(tx));
    const int64_t x1 = x0 + 1;
    const float fx = static_cast<float>(tx - static_cast<double>(x0));
    const float wx0 = 1.0f - fx;
    const float wx1 = fx;

    const double cy = std::clamp(ty, 0.0, static_cast<double>(bins - 1u));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(cy));
    const uint32_t y1 = std::min(y0 + 1u, bins - 1u);
    const float fy = static_cast<float>(cy - static_cast<double>(y0));
    const float wy0 = 1.0f - fy;
    const float wy1 = fy;

    const int64_t lo = std::max<int64_t>(0, min_valid_col);
    const int64_t hi = static_cast<int64_t>(tile_width);
    if (x0 >= lo && x0 < hi) {
        const size_t base = (static_cast<size_t>(x0) % ring_slots) * static_cast<size_t>(bins);
        ring[base + y0] += energy * (wx0 * wy0);
        ring[base + y1] += energy * (wx0 * wy1);
    }
    if (x1 >= lo && x1 < hi) {
        const size_t base = (static_cast<size_t>(x1) % ring_slots) * static_cast<size_t>(bins);
        ring[base + y0] += energy * (wx1 * wy0);
        ring[base + y1] += energy * (wx1 * wy1);
    }
}

/// 3-band relative multi-resolution STFT plan anchored to nominal window size W (750 Hz - 3 kHz):
///   Band 0 (< 750 Hz):      2 * W  (capped at kMaxWindowSize; FFT up to kMaxLinearFftSize = 65536)
///   Band 1 (750 Hz - 3 kHz): W
///   Band 2 (> 3 kHz):       W / 2  (floored at 64)
struct MultiResBandPlan {
    std::array<uint32_t, 3> win_sizes{};
    std::array<uint32_t, 3> fft_sizes{};
    uint32_t max_win = 0;
    uint32_t max_fft = 0;
    uint32_t short_win = 0;
    uint32_t raw_bins = 0;
    uint32_t tile_height = 0;
    bool use_mel_tile = false;
};

[[nodiscard]] inline MultiResBandPlan plan_multires_bands(const SpectrogramConfig& cfg) noexcept {
    const uint32_t w_mid = cfg.window_size;
    const uint32_t w_lo = std::min<uint32_t>(w_mid * 2u, kMaxWindowSize);
    const uint32_t w_hi = std::max<uint32_t>(w_mid / 2u, 64u);

    auto padded_fft = [&](uint32_t w) noexcept -> uint32_t {
        const uint64_t f = static_cast<uint64_t>(w) * static_cast<uint64_t>(cfg.zero_pad_factor);
        return static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(w, f), kMaxLinearFftSize));
    };

    MultiResBandPlan p{};
    p.win_sizes = {w_lo, w_mid, w_hi};
    p.fft_sizes = {padded_fft(w_lo), padded_fft(w_mid), padded_fft(w_hi)};
    p.max_win = w_lo;
    p.max_fft = p.fft_sizes[0];
    p.short_win = w_hi;
    p.raw_bins = p.max_fft / 2u + 1u;
    p.use_mel_tile = (p.raw_bins > kMaxNativeLinearBins);
    p.tile_height = p.use_mel_tile ? kCompactMelTileRows : p.raw_bins;
    return p;
}

[[nodiscard]] inline double hz_to_mel(double hz) noexcept {
    return 2595.0 * std::log10(1.0 + std::max(0.0, hz) / 700.0);
}

[[nodiscard]] inline double mel_to_hz(double mel) noexcept {
    return 700.0 * (std::pow(10.0, std::max(0.0, mel) / 2595.0) - 1.0);
}

struct MelRowSpan {
    uint32_t k0 = 0;
    uint32_t k1 = 0;
    float frac = 0.0f;
    bool pool = false;  // true: peak max-pool over [k0..k1]; false: linear interp between k0 & k1
};

/// Precomputed peak-preserving linear-bin -> compact Mel-row projection LUT (0 Hz .. Nyquist).
/// Low frequencies (< 1 linear bin per Mel row) linearly interpolate; high frequencies (>= 1 bin)
/// peak max-pool so narrow sine waves & 1-bin reassigned ridges retain exact calibrated dBFS.
struct MelProjectionLut {
    uint32_t rows = 0;
    uint32_t src_bins = 0;
    std::vector<MelRowSpan> spans;

    [[nodiscard]] static MelProjectionLut build(uint32_t out_rows, uint32_t linear_bins, double nyquist_hz) {
        MelProjectionLut lut;
        lut.rows = std::max(2u, out_rows);
        lut.src_bins = std::max(2u, linear_bins);
        lut.spans.resize(lut.rows);

        const double nyq = std::max(1.0, nyquist_hz);
        const double m_max = hz_to_mel(nyq);
        const double hz_per_bin = nyq / static_cast<double>(lut.src_bins - 1u);
        const double inv_rows_m1 = 1.0 / static_cast<double>(lut.rows - 1u);
        const uint32_t max_k = lut.src_bins - 1u;

        for (uint32_t y = 0; y < lut.rows; ++y) {
            const double f_c = mel_to_hz(m_max * static_cast<double>(y) * inv_rows_m1);
            const double f_lo = (y == 0u) ? 0.0 : mel_to_hz(m_max * (static_cast<double>(y) - 0.5) * inv_rows_m1);
            const double f_hi = (y + 1u == lut.rows)
                ? nyq
                : mel_to_hz(m_max * (static_cast<double>(y) + 0.5) * inv_rows_m1);

            const double k_lo_f = f_lo / hz_per_bin;
            const double k_hi_f = f_hi / hz_per_bin;
            const double k_c_f = std::clamp(f_c / hz_per_bin, 0.0, static_cast<double>(max_k));

            MelRowSpan sp{};
            if ((k_hi_f - k_lo_f) <= 1.0) {
                sp.pool = false;
                sp.k0 = static_cast<uint32_t>(std::floor(k_c_f));
                sp.k1 = std::min(sp.k0 + 1u, max_k);
                sp.frac = static_cast<float>(k_c_f - static_cast<double>(sp.k0));
            } else {
                sp.pool = true;
                const int64_t lo_i = std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround(k_lo_f)), 0, static_cast<int64_t>(max_k));
                const int64_t hi_i = std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround(k_hi_f)), lo_i, static_cast<int64_t>(max_k));
                sp.k0 = static_cast<uint32_t>(lo_i);
                sp.k1 = static_cast<uint32_t>(hi_i);
                sp.frac = 0.0f;
            }
            lut.spans[y] = sp;
        }
        return lut;
    }

    [[nodiscard]] inline float sample_db(const float* linear_db, uint32_t y) const noexcept {
        const auto& s = spans[y];
        if (!s.pool) {
            return linear_db[s.k0] + (linear_db[s.k1] - linear_db[s.k0]) * s.frac;
        }
        float best = linear_db[s.k0];
        for (uint32_t k = s.k0 + 1u; k <= s.k1; ++k) {
            if (linear_db[k] > best) best = linear_db[k];
        }
        return best;
    }

    [[nodiscard]] inline float sample_blended_power(
        const float* sq,
        const float* raw,
        float w_sq,
        float w_raw,
        uint32_t y) const noexcept {
        const auto& s = spans[y];
        if (!s.pool) {
            const float p0 = w_sq * sq[s.k0] + w_raw * raw[s.k0];
            const float p1 = w_sq * sq[s.k1] + w_raw * raw[s.k1];
            return p0 + (p1 - p0) * s.frac;
        }
        float best = w_sq * sq[s.k0] + w_raw * raw[s.k0];
        for (uint32_t k = s.k0 + 1u; k <= s.k1; ++k) {
            const float p = w_sq * sq[k] + w_raw * raw[k];
            if (p > best) best = p;
        }
        return best;
    }
};

struct ReassignWindowSet {
    WindowData base;
    std::vector<float> deriv;
    std::vector<float> ramp;
    double inv_enbw = 1.0;  // Parseval normalization: (sum g)^2 / (fft_size * sum g^2)
};

[[nodiscard]] ReassignWindowSet make_reassign_windows(
    WindowFunction fn,
    uint32_t win_len,
    uint32_t fft_size,
    float kaiser_beta);

[[nodiscard]] inline float smoothstep_log(double f, double f0, double f1) noexcept {
    if (f <= f0) return 0.0f;
    if (f >= f1) return 1.0f;
    const double u = std::log(f / f0) / std::log(f1 / f0);
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * u));
}

[[nodiscard]] inline std::vector<float> make_tukey_window_shared(uint32_t n, double alpha = 0.25) {
    std::vector<float> w(n, 1.0f);
    if (n < 4u) return w;
    const double edge = 0.5 * alpha * static_cast<double>(n - 1u);
    for (uint32_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(i);
        const double last = static_cast<double>(n - 1u);
        if (d < edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * d / edge)));
        } else if (d > last - edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * (last - d) / edge)));
        }
    }
    return w;
}

[[nodiscard]] inline std::array<float, 31> make_decimate_fir_taps() noexcept {
    std::array<float, 31> h{};
    constexpr int M = 15;
    constexpr double fc = 0.225;
    double sum = 0.0;
    for (int i = 0; i < 31; ++i) {
        const int n = i - M;
        const double sinc = (n == 0) ? (2.0 * fc) : (std::sin(kTwoPi * fc * n) / (kPi * n));
        const double ph = kTwoPi * static_cast<double>(i) / 30.0;
        const double bh = 0.35875 - 0.48829 * std::cos(ph)
            + 0.14128 * std::cos(2.0 * ph) - 0.01168 * std::cos(3.0 * ph);
        h[static_cast<size_t>(i)] = static_cast<float>(sinc * bh);
        sum += sinc * bh;
    }
    for (float& v : h) v = static_cast<float>(v / sum);
    return h;
}

[[nodiscard]] std::optional<RenderedTile> compute_tile_stft(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_stft_reassigned(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_multires(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_morlet(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    bool reassign_time,
    const std::function<bool()>& is_cancelled);

}  // namespace tonemap::dsp::detail
