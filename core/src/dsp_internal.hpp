#pragma once

#include "tonemap/dsp.hpp"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace tonemap::dsp::detail {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kMinLinearAmp = 1e-8f;  // -160 dBFS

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

/// 3-band relative multi-resolution STFT plan anchored to nominal window size W (750 Hz - 3 kHz):
///   Band 0 (< 750 Hz):      2 * W  (capped at kMaxLinearFftSize)
///   Band 1 (750 Hz - 3 kHz): W
///   Band 2 (> 3 kHz):       W / 2  (floored at 64)
struct MultiResBandPlan {
    std::array<uint32_t, 3> win_sizes{};
    std::array<uint32_t, 3> fft_sizes{};
    uint32_t max_win = 0;
    uint32_t max_fft = 0;
    uint32_t short_win = 0;
    uint32_t tile_height = 0;
};

[[nodiscard]] inline MultiResBandPlan plan_multires_bands(const SpectrogramConfig& cfg) noexcept {
    const uint32_t w_mid = cfg.window_size;
    const uint32_t w_lo = std::min<uint32_t>(w_mid * 2u, kMaxLinearFftSize);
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
    p.tile_height = p.max_fft / 2u + 1u;
    return p;
}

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
