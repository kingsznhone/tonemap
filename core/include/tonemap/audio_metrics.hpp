#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace tonemap {

/// Per-document 1-entry cache of full-band selection metrics and Parseval spectrum bins
/// keyed by sample span [s0, s1). Lets Alt+Drag frequency-band sweeps skip full-band
/// LUFS/LRA/DR/TruePeak and 256-frame FFT recomputation.
struct SelectionFullBandCache {
    std::mutex mutex;
    bool valid = false;
    uint32_t stream_index = 0;
    int64_t s0 = 0;
    int64_t s1 = 0;
    uint32_t fft_size = 0;
    SelectionMetrics base_metrics{};
    std::vector<double> parseval_bins;
    double total_spec_pow = 0.0;
};

/// Computes Integrated LUFS (ITU-R BS.1770-4), 4x True Peak (dBFS/dBTP),
/// Dynamic Range (DR), clipped sample count, and full-song peak/average spectrum envelopes.
[[nodiscard]] std::optional<AudioMetrics> compute_audio_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    const std::atomic<bool>& cancel_flag,
    const std::function<void(double decoded_ratio)>& progress_cb = {});

/// Computes fast local loudness (ITU-R BS.1770-4 LUFS), 8x True Peak, RMS/Crest,
/// 5-band spectral energy shares, optional bandpass-box energy/loudness, and RMS
/// power-averaged spectrum curves over [start_sec, end_sec] in a single streaming pass.
[[nodiscard]] std::optional<SelectionMetrics> compute_selection_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    double start_sec,
    double end_sec,
    double bp_low_hz = 0.0,
    double bp_high_hz = 0.0,
    uint32_t bp_slope_db = 24,
    SelectionFullBandCache* fullband_cache = nullptr,
    const std::atomic<bool>* cancel_flag = nullptr);

}  // namespace tonemap
