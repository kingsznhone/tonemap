#pragma once

#include "tonemap/engine.hpp"

#include <cstdint>
#include <string>

namespace tonemap::cli {

enum class FreqScale : uint8_t {
    Mel = 0,
    Linear = 1,
    Log = 2,
};

struct RenderOptions {
    std::string input_path;
    std::string output_png_path;
    TransformMode transform_mode = TransformMode::Reassigned;
    ChannelMode channel_mode = ChannelMode::MonoMix;
    FreqScale freq_scale = FreqScale::Mel;
    std::string palette = "inferno";
    uint32_t window_size = 0;      // 0 -> sample-rate-normalized default
    uint32_t zero_pad_factor = 1;  // 1 | 2 | 4 | 8
    bool adaptive_window = false;
    AdaptiveBias adaptive_bias = AdaptiveBias::Balanced;
    bool reassigned_2d = false;
    float wavelet_vqt_gamma = 12.0f;  // VQT ERB floor Hz (0 = pure Constant-Q)
    uint32_t width = 1280;
    uint32_t height = 600;
    double floor_db = -110.0;
    double ceiling_db = 0.0;
    double gamma = 1.0;
    double start_sec = 0.0;
    double end_sec = -1.0;   // < 0 -> full track duration
    double fmin_hz = 0.0;
    double fmax_hz = -1.0;   // < 0 -> Nyquist
};

struct RenderSummary {
    bool ok = false;
    std::string error;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t lod_used = 0;
    uint32_t window_size_used = 0;
    uint32_t tiles_rendered = 0;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double fmin_hz = 0.0;
    double fmax_hz = 0.0;
    uint64_t output_bytes = 0;
    double elapsed_ms = 0.0;
};

RenderSummary render_spectrogram_png(Engine& engine, const RenderOptions& opts);

}  // namespace tonemap::cli
