#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/types.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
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
        std::optional<std::pair<double, double>> selection_range = std::nullopt,
        std::optional<bool> loop_enabled = std::nullopt);

    [[nodiscard]] PlaybackClockAnchor pause(const std::string& doc_id);
    [[nodiscard]] PlaybackClockAnchor seek(const std::string& doc_id, double time_sec);
    void stop_if_document(const std::string& doc_id);
    void stop();

    bool set_loop_enabled(const std::string& doc_id, bool enabled);
    [[nodiscard]] PlaybackClockAnchor set_selection_range(const std::string& doc_id, double start_sec, double end_sec);
    bool set_bandpass(const std::string& doc_id, bool enabled, double low_hz, double high_hz, uint32_t slope_db = 24);
    void set_channel_mode(ChannelMode mode);
    void set_volume(float gain);

    [[nodiscard]] bool is_bandpass_enabled() const noexcept;
    [[nodiscard]] bool is_loop_enabled() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace tonemap
