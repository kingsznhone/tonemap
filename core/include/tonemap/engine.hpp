#pragma once

#include "tonemap/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tonemap {

struct ConfigureResult {
    uint32_t generation_id = 0;
    std::vector<LodInfo> lod_levels;
};

enum class TileStatus : uint8_t {
    Ok = 0,
    StaleGeneration = 1,
    NotFound = 2,
    Cancelled = 3,
};

struct TileResult {
    TileStatus status = TileStatus::NotFound;
    std::vector<uint8_t> payload;
};

struct EngineCallbacks {
    std::function<void(const std::string& doc_id, double decoded_ratio)> on_progress;
    std::function<void(const AudioMetrics& metrics)> on_metrics;
    std::function<void(const PlaybackClockAnchor& anchor)> on_playback_sync;
};

class Engine {
public:
    explicit Engine(
        size_t pcm_cache_bytes = 512ULL * 1024 * 1024,
        size_t tile_cache_bytes = 1024ULL * 1024 * 1024);
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void set_callbacks(EngineCallbacks callbacks);

    /// Deterministically stops playback, closes all documents, drains/joins tile workers,
    /// prewarm thread, and metrics threads. Safe to call explicitly before destroying host UI state.
    void shutdown();

    /// Opens an audio file via FFmpeg, initializes metadata + default LOD pyramid,
    /// and starts background AudioMetrics analysis.
    [[nodiscard]] std::optional<AudioDocumentMeta> open_document(
        const std::string& utf8_path,
        std::string* error_out = nullptr,
        bool compute_metrics_bg = true);

    /// Updates FFT parameters, increments generation_id, and cancels obsolete tile jobs.
    [[nodiscard]] std::optional<ConfigureResult> configure(
        const std::string& doc_id,
        const SpectrogramConfig& config,
        std::string* error_out = nullptr);

    /// Switches the active audio stream (by FFmpeg stream index from `meta.streams[i].index`),
    /// invalidating per-stream caches and returning the updated document metadata.
    [[nodiscard]] std::optional<AudioDocumentMeta> select_stream(
        const std::string& doc_id,
        uint32_t stream_index,
        std::string* error_out = nullptr);

    /// Updates the active visible tile window so in-flight tiles from skipped zoom LODs
    /// or scrolled-off regions abort immediately without saturating CPU/IPC/GPU.
    void set_active_viewport(
        const std::string& doc_id,
        uint32_t generation_id,
        int32_t lod,
        uint32_t min_tx,
        uint32_t max_tx);

    /// Synchronously computes or fetches a cached serialized TMT1 binary tile.
    [[nodiscard]] TileResult render_tile(
        const std::string& doc_id,
        uint32_t generation_id,
        uint32_t lod,
        uint32_t tile_x);

    /// Asynchronously computes/fetches a serialized TMT1 tile on the internal worker pool.
    void render_tile_async(
        const std::string& doc_id,
        uint32_t generation_id,
        uint32_t lod,
        uint32_t tile_x,
        std::function<void(TileResult)> on_complete);

    /// Closes a document, stops playback if active, cancels metrics, and evicts caches.
    bool close_document(const std::string& doc_id);

    /// Computes audio metrics synchronously (useful for CLI and tests).
    [[nodiscard]] std::optional<AudioMetrics> compute_metrics_sync(const std::string& doc_id);

    /// Computes local loudness, True Peak, 5-band energy shares, and selection-averaged
    /// spectrum curves for an A-B time selection (with optional bandpass box).
    [[nodiscard]] std::optional<SelectionMetrics> analyze_selection(
        const std::string& doc_id,
        double start_sec,
        double end_sec,
        double bp_low_hz = 0.0,
        double bp_high_hz = 0.0,
        uint32_t bp_slope_db = 24,
        const std::atomic<bool>* cancel_flag = nullptr);

    /// Samples a ~25ms stereo PCM window centered at `time_sec` for the real-time Lissajous
    /// vectorscope and L/R correlation meter. Returns consecutive PCM pairs in a TMS1 payload.
    /// A smaller point budget returns the centered contiguous part, never a strided polyline.
    [[nodiscard]] std::vector<uint8_t> sample_stereo_scope(
        const std::string& doc_id,
        double time_sec,
        uint32_t max_points = 16384,
        double bp_low_hz = 0.0,
        double bp_high_hz = 0.0,
        uint32_t bp_slope_db = 24);

    /// Samples a lightweight real-time stereo RTA + level-meter snapshot centered at `time_sec`
    /// in a TMR1 binary payload: 56-byte header (L/R/Mid/Side Peak+RMS with `kRtaFlagHasSideMeter`,
    /// correlation, balance) plus optional 16-bit quantized Hann FFT spectra (Mid, Side, Left,
    /// Right, and per-bin L/R correlation for stereo; Mono for 1ch).
    /// When `meter_only` is true, skips FFTs and returns only the 56-byte meter header.
    [[nodiscard]] std::vector<uint8_t> sample_stereo_rta(
        const std::string& doc_id,
        double time_sec,
        bool meter_only = false);

    /// Samples a high-precision time-domain waveform slice over `[start_sec, end_sec]`
    /// in a `TMW1` binary payload (36-byte header + either min/max/rms envelope triplets
    /// or consecutive raw float32 PCM samples at deep zoom).
    [[nodiscard]] std::vector<uint8_t> sample_waveform_range(
        const std::string& doc_id,
        double start_sec,
        double end_sec,
        uint32_t max_columns = 1600,
        ChannelMode channel_mode = ChannelMode::MonoMix);

    /// Returns the active compute backend (Vulkan Discrete / Vulkan Integrated / CPU FFT).
    [[nodiscard]] ComputeBackendInfo compute_backend_info() const;

    /// Returns all detected hardware Vulkan compute backends (Discrete first, then Integrated).
    [[nodiscard]] std::vector<ComputeBackendInfo> available_compute_backends() const;

    /// Switches the runtime compute preference (Auto / VulkanDiscrete / VulkanIntegrated / Cpu),
    /// re-tuning & clearing the tile cache so newly rendered tiles run on the selected backend.
    [[nodiscard]] ComputeBackendInfo set_compute_preference(ComputePreference pref);
    [[nodiscard]] ComputePreference compute_preference() const noexcept;

    /// Asynchronously initializes the Vulkan Compute backend (if available) and pre-warms
    /// common FFT plans on a background thread so the first song opens with zero GPU init stall.
    void prewarm_compute_backend();

    // Playback control (delegated to miniaudio PlaybackEngine)
    [[nodiscard]] PlaybackClockAnchor playback_play(
        const std::string& doc_id,
        std::optional<double> start_sec = std::nullopt,
        std::optional<std::pair<double, double>> selection_range = std::nullopt,
        std::optional<bool> loop_enabled = std::nullopt);
    [[nodiscard]] PlaybackClockAnchor playback_pause(const std::string& doc_id);
    [[nodiscard]] PlaybackClockAnchor playback_seek(const std::string& doc_id, double time_sec);
    bool playback_set_loop_enabled(const std::string& doc_id, bool enabled);
    [[nodiscard]] PlaybackClockAnchor playback_set_selection_range(const std::string& doc_id, double start_sec, double end_sec);
    bool playback_set_bandpass(const std::string& doc_id, bool enabled, double low_hz, double high_hz, uint32_t slope_db = 24);
    void playback_set_channel_mode(ChannelMode mode);
    void playback_set_volume(float gain);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace tonemap
