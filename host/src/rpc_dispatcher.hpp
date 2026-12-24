#pragma once

#include "tonemap/engine.hpp"
#include "tonemap/types.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tonemap::host {

struct PlatformDialogs {
    std::function<std::vector<std::string>(bool multiple)> open_audio_dialog;
    std::function<std::optional<std::string>(const std::string& default_name)> save_png_dialog;
};

/// Execution lane chosen for an incoming JSON-RPC message.
enum class RouteTarget : uint8_t {
    UiThread = 0,
    RpcWorker = 1,
    SelectionWorker = 2,
};

/// Pre-parsed JSON-RPC message so the host parses each incoming payload exactly once.
struct ParsedRequest {
    nlohmann::json payload;
    std::string parse_error;
};

struct RoutedRequest {
    RouteTarget target = RouteTarget::UiThread;
    ParsedRequest request;
};

/// Platform-independent JSON-RPC 2.0-style dispatcher adhering to docs/protocol.md.
class RpcDispatcher {
public:
    RpcDispatcher(Engine& engine, PlatformDialogs dialogs);

    /// Parses `json_str` once and determines its execution lane.
    [[nodiscard]] static RoutedRequest parse_and_route(std::string_view json_str);

    /// Handles a pre-parsed JSON-RPC request and returns a JSON response string.
    /// Returns std::nullopt if the message is not an RPC request (e.g. control hint).
    /// Optional `cancel_flag` allows host workers to abort long-running `selection.analyze` calls.
    [[nodiscard]] std::optional<std::string> handle_request(
        const ParsedRequest& parsed,
        const std::atomic<bool>* cancel_flag = nullptr);

    /// Convenience wrapper: parses and handles a single JSON-RPC request string.
    [[nodiscard]] std::optional<std::string> handle_message(
        const std::string& json_str,
        const std::atomic<bool>* cancel_flag = nullptr);

    /// Returns true if the RPC message MUST execute on the native UI/STA thread
    /// (native modal dialogs) or is a lock-free O(1) atomic hint (`tile.setViewport`,
    /// `playback.setVolume`, `playback.setChannelMode`). All blocking/heavy engine RPCs
    /// (`document.open`, `document.close`, `spectrogram.configure`, `playback.play/seek/...`,
    /// `system.computeInfo`) return false so the host can offload them to a background worker.
    [[nodiscard]] static bool requires_ui_thread(const std::string& json_str);

    /// Returns true if the RPC message is `selection.analyze` so the host can isolate it on
    /// a dedicated preemptible worker and never block `playback.*` controls on long media.
    [[nodiscard]] static bool is_selection_analyze(const std::string& json_str);

    // Host -> Web event serializers
    [[nodiscard]] static std::string make_file_dropped_event(const std::vector<std::string>& paths);
    [[nodiscard]] static std::string make_progress_event(const std::string& doc_id, double decoded_ratio);
    [[nodiscard]] static std::string make_metrics_event(const AudioMetrics& metrics);
    [[nodiscard]] static std::string make_playback_sync_event(const PlaybackClockAnchor& anchor);

private:
    Engine& engine_;
    PlatformDialogs dialogs_;
};

}  // namespace tonemap::host
