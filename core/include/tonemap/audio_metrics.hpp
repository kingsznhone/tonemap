#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>

namespace tonemap {

/// Computes Integrated LUFS (ITU-R BS.1770-4), 4x True Peak (dBFS/dBTP),
/// Dynamic Range (DR), clipped sample count, and full-song peak/average spectrum envelopes.
[[nodiscard]] std::optional<AudioMetrics> compute_audio_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    const std::atomic<bool>& cancel_flag,
    const std::function<void(double decoded_ratio)>& progress_cb = {});

/// Computes fast local loudness (ITU-R BS.1770-4 LUFS), 8x True Peak, RMS/Crest,
/// 5-band spectral energy shares, optional bandpass-box energy/loudness, and RMS
/// power-averaged spectrum curves over [start_sec, end_sec].
[[nodiscard]] std::optional<SelectionMetrics> compute_selection_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    double start_sec,
    double end_sec,
    double bp_low_hz = 0.0,
    double bp_high_hz = 0.0,
    uint32_t bp_slope_db = 24);

}  // namespace tonemap
