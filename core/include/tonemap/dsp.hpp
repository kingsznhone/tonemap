#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <atomic>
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
/// from `samples` (length >= window_size) using FFTW3 R2C.
[[nodiscard]] std::vector<float> compute_spectrum_db(
    const float* samples,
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
/// Checks `is_cancelled()` every 16 columns and returns std::nullopt if cancelled.
[[nodiscard]] std::optional<RenderedTile> compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& config,
    const std::vector<LodInfo>& lod_levels,
    uint32_t generation_id,
    uint32_t lod,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled = {});

/// Internal helpers for specialized transform modes (shared with dsp.cpp).
namespace detail {

[[nodiscard]] std::optional<RenderedTile> compute_tile_multires(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_wavelet(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_reassigned(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

}  // namespace detail

}  // namespace tonemap::dsp
