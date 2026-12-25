#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace tonemap::dsp {

struct WindowData {
    std::vector<float> weights;
    double coherent_gain = 1.0;
};

/// Generates a window sequence of length `window_size` and its coherent gain sum(w[n]).
[[nodiscard]] WindowData make_window(WindowFunction fn, uint32_t window_size, float kaiser_beta = 8.6f);

/// Computes a single-sided calibrated dBFS spectrum (length = fft_size/2 + 1)
/// from `samples` (length >= window_size) using the native CPU R2C FFT backend.
[[nodiscard]] std::vector<float> compute_spectrum_db(
    const float* samples,
    size_t sample_count,
    const SpectrogramConfig& config);

struct StereoRtaSpectra {
    std::vector<float> mid_db;
    std::vector<float> side_db;
    std::vector<float> left_db;
    std::vector<float> right_db;
    /// Per-bin smoothed real cross-spectral correlation in [-1.0, +1.0] (length = fft_size/2 + 1).
    std::vector<float> corr;
};

/// Computes calibrated Mid/Side/Left/Right dBFS spectra plus per-bin stereo phase correlation
/// using only 2 R2C FFTs via complex linearity (2x faster than 4 separate FFTs).
[[nodiscard]] StereoRtaSpectra compute_stereo_rta_spectra(
    const float* left_samples,
    const float* right_samples,
    size_t sample_count,
    const SpectrogramConfig& config);

/// Plans the 1D time-axis LOD pyramid from LOD 0 (overview, 1..4 tiles of width 512)
/// up to LOD_max (finest hop_min).
[[nodiscard]] std::vector<LodInfo> build_lod_pyramid(
    int64_t total_samples,
    uint32_t sample_rate,
    const SpectrogramConfig& config);

struct RenderedTile {
    TileHeader header{};
    std::vector<uint16_t> quantized_db;  // row-major [y * width + x]
    std::vector<uint8_t> stereo_pan;     // optional: 0=Left, 128=Center, 255=Right (non-empty for StereoPan)
};

/// Renders a single tile `(lod, tile_x)` from `decoder`.
/// Dispatches across STFT, Multi-Resolution STFT, and Morlet Wavelet (CWT) per `config.transform_mode`.
/// Uses the auto-detected Vulkan Compute backend (Discrete -> Integrated GPU) when available,
/// falling back seamlessly to CPU (AVX2+FMA / vDSP / PFFFT).
/// Checks `is_cancelled()` periodically and returns std::nullopt if cancelled.
[[nodiscard]] std::optional<RenderedTile> compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& config,
    const std::vector<LodInfo>& lod_levels,
    uint32_t generation_id,
    uint32_t lod,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled = {});

/// Returns information about the active compute backend (auto-probed once:
/// native Vulkan Discrete GPU -> native Vulkan Integrated GPU -> CPU FFT, rejecting software drivers).
[[nodiscard]] ComputeBackendInfo compute_backend_info();

/// Returns all detected hardware Vulkan GPUs eligible for compute (Discrete first, then Integrated).
[[nodiscard]] std::vector<ComputeBackendInfo> available_compute_backends();

/// Selects the active compute backend preference at runtime (Auto / VulkanDiscrete / VulkanIntegrated / Cpu).
void set_compute_preference(ComputePreference pref);
[[nodiscard]] ComputePreference compute_preference() noexcept;

/// Enables or disables Vulkan Compute acceleration (true = auto-probe GPU, false = force CPU FFT).
void set_gpu_compute_enabled(bool enabled) noexcept;
[[nodiscard]] bool is_gpu_compute_enabled() noexcept;

/// Pre-builds common CPU R2C FFT plans (4096 & 8192) used by 2D Slice RTA, correlation strip, and metrics.
void prewarm_cpu_plans();

}  // namespace tonemap::dsp
