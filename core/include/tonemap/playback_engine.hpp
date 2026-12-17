#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace tonemap {

/// Lock-free real-time audio playback engine backed by miniaudio.
/// Supports click-to-play, seek, A-B loop, real-time 24 dB/oct bandpass solo,
/// and low-frequency monotonic clock anchor calibration.
class PlaybackEngine {
public:
    using SyncCallback = std::function<void(const PlaybackClockAnchor&)>;

    PlaybackEngine();
    ~PlaybackEngine();

    PlaybackEngine(const PlaybackEngine&) = delete;
    PlaybackEngine& operator=(const PlaybackEngine&) = delete;

    void set_sync_callback(SyncCallback cb);

    [[nodiscard]] PlaybackClockAnchor play(
        const std::string& doc_id,
        std::shared_ptr<AudioDecoder> decoder,
        std::optional<double> start_sec = std::nullopt,
        std::optional<std::pair<double, double>> loop_range = std::nullopt);

    [[nodiscard]] PlaybackClockAnchor pause(const std::string& doc_id);
    [[nodiscard]] PlaybackClockAnchor seek(const std::string& doc_id, double time_sec);
    void stop_if_document(const std::string& doc_id);
    void stop();

    bool set_bandpass(const std::string& doc_id, bool enabled, double low_hz, double high_hz);
    void set_volume(float gain);

    [[nodiscard]] PlaybackClockAnchor current_anchor() const;
    [[nodiscard]] static double monotonic_ms() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace tonemap
