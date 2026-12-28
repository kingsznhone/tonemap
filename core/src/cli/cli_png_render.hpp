#pragma once

#include "tonemap/engine.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace tonemap::cli {

enum class FreqScale : uint8_t {
    Mel = 0,
    Linear = 1,
    Log = 2,
};

struct SlicePeak {
    double hz = 0.0;
    double db = -160.0;
};

struct RenderOptions {
    std::string input_path;
    std::string output_png_path;
    bool has_stream = false;
    uint32_t stream_index = 0;
    bool waveform_mode = false;           // --mode waveform|wave (high-precision time-domain waveform PNG)
    bool slice_mode = false;              // --mode slice|2d|rta (2D spectrum cross-section PNG)
    bool has_time = false;                // --time / --at <sec> explicit single snapshot timestamp
    double time_sec = 0.0;
    bool has_start = false;
    bool has_end = false;
    bool has_explicit_scale = false;
    double slice_tilt_db_per_oct = 0.0;   // 0..7.5 dB/oct slope compensation pivoted at 1 kHz (--tilt)
    double wave_amp_max = 0.0;            // <= 0 -> auto (1.05 for integer PCM, max(1.05, peak*1.08) for float)
    bool wave_clip_markers = true;        // Highlight clipped / >0 dBFS peaks & flat-top sample dots
    TransformMode transform_mode = TransformMode::Reassigned;
    ChannelMode channel_mode = ChannelMode::MonoMix;
    FreqScale freq_scale = FreqScale::Mel;
    std::string palette = "inferno";
    uint32_t window_size = 0;      // 0 -> sample-rate-normalized default
    uint32_t zero_pad_factor = 1;  // 1 | 2 | 4 | 8
    WindowFunction window_fn = WindowFunction::Hann;
    bool adaptive_window = false;
    AdaptiveBias adaptive_bias = AdaptiveBias::Balanced;
    bool reassigned_2d = true;            // Aligned with GUI v1.1.0 default (disable via --no-reassigned-2d)
    float wavelet_q = 24.0f;              // Wavelet Q factor 4..48 (GUI presets: 12 | 16 | 24 | 32 | 48)
    uint32_t wavelet_bins_per_octave = 72; // Wavelet pitch grid density (48 | 72 | 96)
    float wavelet_vqt_gamma = 12.0f;      // Full-band dual-bounded VQT aggressiveness (0=Constant-Q, 6=Mild, 12=Balanced, 20=Aggressive)
    ComputePreference backend_pref = ComputePreference::Auto;  // --backend auto|dgpu|igpu|cpu (--cpu aliases cpu)
    bool force_cpu = false;               // Legacy alias for backend_pref = ComputePreference::Cpu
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
    uint32_t stream_index_used = 0;
    bool waveform_mode = false;
    bool slice_mode = false;
    bool slice_is_snapshot = true;
    double slice_time_sec = 0.0;
    double slice_tilt_db_per_oct = 0.0;
    FreqScale slice_scale = FreqScale::Log;
    bool slice_is_stereo = false;
    bool slice_has_meters = false;
    double slice_peak_l_dbfs = -160.0;
    double slice_peak_r_dbfs = -160.0;
    double slice_rms_l_dbfs = -160.0;
    double slice_rms_r_dbfs = -160.0;
    double slice_peak_m_dbfs = -160.0;
    double slice_rms_m_dbfs = -160.0;
    double slice_peak_s_dbfs = -160.0;
    double slice_rms_s_dbfs = -160.0;
    double slice_correlation = 1.0;
    double slice_balance = 0.0;
    std::vector<SlicePeak> slice_peaks;
    bool wave_raw_mode = false;
    uint32_t wave_lanes = 0;
    uint32_t wave_count = 0;
    double wave_peak_linear = 0.0;
    bool wave_has_clip = false;
    double wave_amp_max = 0.0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t lod_used = 0;
    uint32_t window_size_used = 0;
    uint32_t tiles_rendered = 0;
    bool reassigned_2d_used = false;
    ComputeBackendInfo backend{};
    double start_sec = 0.0;
    double end_sec = 0.0;
    double fmin_hz = 0.0;
    double fmax_hz = 0.0;
    uint64_t output_bytes = 0;
    double elapsed_ms = 0.0;
};

RenderSummary render_spectrogram_png(Engine& engine, const RenderOptions& opts);

}  // namespace tonemap::cli
