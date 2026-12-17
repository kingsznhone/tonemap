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

}  // namespace tonemap
