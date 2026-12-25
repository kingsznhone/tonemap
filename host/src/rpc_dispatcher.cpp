#include "rpc_dispatcher.hpp"
#include "win32_utf8.hpp"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace tonemap::host {

namespace {

using json = nlohmann::json;

TransformMode parse_transform_mode(const std::string& s) {
    if (s == "multires") return TransformMode::MultiRes;
    if (s == "wavelet") return TransformMode::Wavelet;
    if (s == "reassigned") return TransformMode::Reassigned;
    return TransformMode::Stft;
}

AdaptiveBias parse_adaptive_bias(const std::string& s) {
    if (s == "transient") return AdaptiveBias::Transient;
    if (s == "frequency") return AdaptiveBias::Frequency;
    return AdaptiveBias::Balanced;
}

WindowFunction parse_window_fn(const std::string& s) {
    if (s == "hamming") return WindowFunction::Hamming;
    if (s == "blackman_harris") return WindowFunction::BlackmanHarris;
    if (s == "kaiser") return WindowFunction::Kaiser;
    if (s == "flat_top") return WindowFunction::FlatTop;
    return WindowFunction::Hann;
}

ChannelMode parse_channel_mode(const std::string& s) {
    if (s == "left") return ChannelMode::Left;
    if (s == "right") return ChannelMode::Right;
    if (s == "mid") return ChannelMode::Mid;
    if (s == "side") return ChannelMode::Side;
    if (s == "channel_index") return ChannelMode::ChannelIndex;
    if (s == "stereo_pan") return ChannelMode::StereoPan;
    return ChannelMode::MonoMix;
}

json serialize_lods(const std::vector<LodInfo>& lods) {
    json arr = json::array();
    for (const auto& l : lods) {
        arr.push_back({
            {"lod", l.lod},
            {"tileWidth", l.tile_width},
            {"tileHeight", l.tile_height},
            {"numTiles", l.num_tiles},
            {"totalColumns", l.total_columns},
            {"stepSec", l.step_sec},
            {"windowSize", l.window_size},
            {"freqAxis",
             l.freq_axis == FreqAxisMapping::Log
                 ? "log"
                 : (l.freq_axis == FreqAxisMapping::Mel ? "mel" : "linear")},
            {"freqMinHz", l.freq_min_hz},
            {"freqMaxHz", l.freq_max_hz},
        });
    }
    return arr;
}

json serialize_meta(const AudioDocumentMeta& m) {
    json streams = json::array();
    for (const auto& st : m.streams) {
        streams.push_back({
            {"index", st.index},
            {"codec", st.codec},
            {"sampleRate", st.sample_rate},
            {"channels", st.channels},
            {"bitDepth", st.bit_depth},
            {"isFloatPcm", st.is_float_pcm},
            {"bitrate", st.bitrate},
            {"language", st.language},
            {"title", st.title},
        });
    }

    return {
        {"docId", m.doc_id},
        {"filePath", m.file_path},
        {"title", m.title},
        {"artist", m.artist},
        {"album", m.album},
        {"durationSec", m.duration_sec},
        {"sampleRate", m.sample_rate},
        {"channels", m.channels},
        {"bitDepth", m.bit_depth},
        {"isFloatPcm", m.is_float_pcm},
        {"bitrate", m.bitrate},
        {"codec", m.codec},
        {"streams", std::move(streams)},
        {"initialGenerationId", m.initial_generation_id},
        {"lodLevels", serialize_lods(m.lod_levels)},
    };
}

json serialize_anchor(const PlaybackClockAnchor& a) {
    return {
        {"docId", a.doc_id},
        {"playing", a.playing},
        {"audioTimeSec", a.audio_time_sec},
        {"hostMonoMs", a.host_mono_ms},
        {"playbackRate", a.playback_rate},
    };
}

json make_ok(const json& id, json result) {
    return {
        {"id", id},
        {"ok", true},
        {"result", std::move(result)},
    };
}

json make_err(const json& id, const std::string& code, const std::string& message) {
    return {
        {"id", id},
        {"ok", false},
        {"error", {{"code", code}, {"message", message}}},
    };
}

std::vector<uint8_t> decode_base64(const std::string& input) {
    // Strip data URL prefix if present (e.g. "data:image/png;base64,...")
    size_t pos = input.find("base64,");
    const size_t start = (pos != std::string::npos) ? (pos + 7) : 0;

    static constexpr int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };

    std::vector<uint8_t> out;
    out.reserve((input.size() - start) * 3 / 4);
    uint32_t val = 0;
    int valb = -8;
    for (size_t i = start; i < input.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        const int8_t d = kTable[c];
        if (d == -1) {
            if (c == '=') break;
            continue;
        }
        val = (val << 6) + static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFu));
            valb -= 8;
        }
    }
    return out;
}

}  // namespace

RpcDispatcher::RpcDispatcher(Engine& engine, PlatformDialogs dialogs)
    : engine_(engine), dialogs_(std::move(dialogs)) {}

RoutedRequest RpcDispatcher::parse_and_route(std::string_view json_str) {
    RoutedRequest routed{};
    try {
        routed.request.payload = json::parse(json_str);
    } catch (const std::exception& e) {
        routed.target = RouteTarget::UiThread;
        routed.request.parse_error = e.what();
        return routed;
    }

    const auto& req = routed.request.payload;
    if (!req.is_object() || !req.contains("method") || !req["method"].is_string()) {
        routed.target = RouteTarget::UiThread;
        return routed;
    }

    const std::string& method = req["method"].get_ref<const std::string&>();
    // Native Win32 modal file dialogs require the STA HWND UI thread.
    // O(1) lock-free atomic hints/controls execute in <1 us without blocking UI.
    if (method == "dialog.openAudio" ||
        method == "export.png" ||
        method == "tile.setViewport" ||
        method == "playback.setVolume" ||
        method == "playback.setChannelMode") {
        routed.target = RouteTarget::UiThread;
    } else if (method == "selection.analyze") {
        routed.target = RouteTarget::SelectionWorker;
    } else {
        // Blocking/stateful engine RPCs (open, close, configure, play/pause/seek/bandpass/loop,
        // system.computeInfo) run on the host's FIFO SerialWorker off the WebView2 UI thread.
        routed.target = RouteTarget::RpcWorker;
    }
    return routed;
}

bool RpcDispatcher::requires_ui_thread(const std::string& json_str) {
    return parse_and_route(json_str).target == RouteTarget::UiThread;
}

bool RpcDispatcher::is_selection_analyze(const std::string& json_str) {
    return parse_and_route(json_str).target == RouteTarget::SelectionWorker;
}

std::optional<std::string> RpcDispatcher::handle_message(
    const std::string& json_str,
    const std::atomic<bool>* cancel_flag) {
    const auto routed = parse_and_route(json_str);
    return handle_request(routed.request, cancel_flag);
}

std::optional<std::string> RpcDispatcher::handle_request(
    const ParsedRequest& parsed,
    const std::atomic<bool>* cancel_flag) {
    if (!parsed.parse_error.empty()) {
        return make_err(0, "PARSE_ERROR", parsed.parse_error).dump();
    }

    const json& req = parsed.payload;
    if (!req.is_object() || !req.contains("method") || !req["method"].is_string()) {
        return std::nullopt;
    }

    const std::string& method = req["method"].get_ref<const std::string&>();
    const json empty_params = json::object();
    const json& params = (req.contains("params") && req["params"].is_object()) ? req["params"] : empty_params;

    // Fire-and-forget viewport notification (no "id" / no reply needed) so C++ workers
    // abort tiles from skipped zoom LODs immediately with zero IPC roundtrip overhead.
    if (method == "tile.setViewport") {
        try {
            const std::string doc_id = params.value("docId", "");
            const uint32_t gen_id = params.value("generationId", 0u);
            const int32_t lod = params.value("lod", -1);
            const uint32_t min_tx = params.value("minTx", 0u);
            const uint32_t max_tx = params.value("maxTx", 0xFFFFFFFFu);
            if (!doc_id.empty() && gen_id > 0u) {
                engine_.set_active_viewport(doc_id, gen_id, lod, min_tx, max_tx);
            }
        } catch (const std::exception&) {
            return std::nullopt;
        }
        return std::nullopt;
    }

    if (!req.contains("id")) {
        return std::nullopt;
    }

    const json& id = req["id"];

    try {
        if (method == "system.computeInfo" || method == "system.setComputePreference") {
            if (method == "system.setComputePreference") {
                const std::string pref_str = params.value("preference", "auto");
                ComputePreference pref = ComputePreference::Auto;
                if (pref_str == "vulkan_discrete") pref = ComputePreference::VulkanDiscrete;
                else if (pref_str == "vulkan_integrated") pref = ComputePreference::VulkanIntegrated;
                else if (pref_str == "cpu") pref = ComputePreference::Cpu;
                (void)engine_.set_compute_preference(pref);
            }
            const auto info = engine_.compute_backend_info();
            const auto kind_to_str = [](ComputeBackendKind k) -> const char* {
                if (k == ComputeBackendKind::VulkanDiscrete) return "vulkan_discrete";
                if (k == ComputeBackendKind::VulkanIntegrated) return "vulkan_integrated";
                return "cpu";
            };
            const auto pref = engine_.compute_preference();
            const char* pref_str = "auto";
            if (pref == ComputePreference::VulkanDiscrete) pref_str = "vulkan_discrete";
            else if (pref == ComputePreference::VulkanIntegrated) pref_str = "vulkan_integrated";
            else if (pref == ComputePreference::Cpu) pref_str = "cpu";

            json avail = json::array();
            for (const auto& d : engine_.available_compute_backends()) {
                avail.push_back({
                    {"kind", kind_to_str(d.kind)},
                    {"deviceName", d.device_name},
                    {"apiVersion", d.api_version},
                });
            }
            return make_ok(id, {
                {"kind", kind_to_str(info.kind)},
                {"deviceName", info.device_name},
                {"apiVersion", info.api_version},
                {"preference", pref_str},
                {"availableDevices", std::move(avail)},
            }).dump();
        }

        if (method == "dialog.openAudio") {
            const bool multiple = params.value("multiple", false);
            std::vector<std::string> paths;
            if (dialogs_.open_audio_dialog) {
                paths = dialogs_.open_audio_dialog(multiple);
            }
            return make_ok(id, {{"paths", std::move(paths)}}).dump();
        }

        if (method == "document.open") {
            const std::string path = params.value("path", "");
            std::string err;
            auto meta = engine_.open_document(path, &err, true);
            if (!meta.has_value()) {
                return make_err(id, "DECODE_FAILED", err.empty() ? "Failed to open document" : err).dump();
            }
            return make_ok(id, serialize_meta(*meta)).dump();
        }

        if (method == "document.close") {
            const std::string doc_id = params.value("docId", "");
            const bool closed = engine_.close_document(doc_id);
            return make_ok(id, {{"closed", closed}}).dump();
        }

        if (method == "spectrogram.configure") {
            const std::string doc_id = params.value("docId", "");
            const json cfg_json = params.value("config", json::object());
            SpectrogramConfig cfg{};
            cfg.stream_index = cfg_json.value("streamIndex", 0u);
            cfg.channel_mode = parse_channel_mode(cfg_json.value("channelMode", "mono_mix"));
            cfg.channel_index = cfg_json.value("channelIndex", 0u);
            cfg.transform_mode = parse_transform_mode(cfg_json.value("transformMode", "stft"));
            cfg.window_size = cfg_json.value("windowSize", 4096u);
            cfg.zero_pad_factor = cfg_json.value("zeroPadFactor", 1u);
            cfg.adaptive_window = cfg_json.value("adaptiveWindow", false);
            cfg.adaptive_bias = parse_adaptive_bias(cfg_json.value("adaptiveBias", "balanced"));
            cfg.reassigned_2d = cfg_json.value("reassigned2d", false);
            cfg.window_fn = parse_window_fn(cfg_json.value("windowFn", "hann"));
            cfg.kaiser_beta = cfg_json.value("kaiserBeta", 8.6f);
            cfg.overlap_ratio = cfg_json.value("overlapRatio", 0.75f);
            cfg.wavelet_q = cfg_json.value("waveletQ", 24.0f);
            cfg.wavelet_bins_per_octave = cfg_json.value("waveletBinsPerOctave", 72u);
            cfg.wavelet_vqt_gamma = cfg_json.value("waveletVqtGamma", 12.0f);
            if (!std::isfinite(cfg.kaiser_beta) || !std::isfinite(cfg.overlap_ratio) ||
                !std::isfinite(cfg.wavelet_q) || !std::isfinite(cfg.wavelet_vqt_gamma)) {
                return make_err(id, "INVALID_PARAMS", "Spectrogram floating-point parameters must be finite").dump();
            }

            std::string err;
            auto res = engine_.configure(doc_id, cfg, &err);
            if (!res.has_value()) {
                return make_err(id, "CONFIGURE_FAILED", err.empty() ? "Configure failed" : err).dump();
            }
            return make_ok(id, {
                {"generationId", res->generation_id},
                {"lodLevels", serialize_lods(res->lod_levels)},
            }).dump();
        }

        if (method == "playback.play") {
            const std::string doc_id = params.value("docId", "");
            std::optional<double> start_sec;
            if (params.contains("startSec") && params["startSec"].is_number()) {
                const double s = params["startSec"].get<double>();
                if (!std::isfinite(s)) {
                    return make_err(id, "INVALID_PARAMS", "startSec must be finite").dump();
                }
                start_sec = s;
            }
            std::optional<std::pair<double, double>> loop_range;
            if (params.contains("loopRange")) {
                if (params["loopRange"].is_array() && params["loopRange"].size() == 2) {
                    const double lo = params["loopRange"][0].get<double>();
                    const double hi = params["loopRange"][1].get<double>();
                    if (!std::isfinite(lo) || !std::isfinite(hi)) {
                        return make_err(id, "INVALID_PARAMS", "loopRange values must be finite").dump();
                    }
                    loop_range = std::make_pair(lo, hi);
                } else if (params["loopRange"].is_null()) {
                    loop_range = std::make_pair(0.0, 0.0);  // explicitly clear selection
                }
            }
            std::optional<bool> loop_enabled;
            if (params.contains("loopEnabled") && params["loopEnabled"].is_boolean()) {
                loop_enabled = params["loopEnabled"].get<bool>();
            }
            auto anchor = engine_.playback_play(doc_id, start_sec, loop_range, loop_enabled);
            return make_ok(id, serialize_anchor(anchor)).dump();
        }

        if (method == "playback.setLoopEnabled") {
            const std::string doc_id = params.value("docId", "");
            const bool enabled = params.value("enabled", false);
            return make_ok(id, {{"ok", engine_.playback_set_loop_enabled(doc_id, enabled)}}).dump();
        }

        if (method == "playback.setSelectionRange") {
            const std::string doc_id = params.value("docId", "");
            const double start_sec = params.value("startSec", 0.0);
            const double end_sec = params.value("endSec", 0.0);
            if (!std::isfinite(start_sec) || !std::isfinite(end_sec)) {
                return make_err(id, "INVALID_PARAMS", "startSec and endSec must be finite").dump();
            }
            auto anchor = engine_.playback_set_selection_range(doc_id, start_sec, end_sec);
            return make_ok(id, serialize_anchor(anchor)).dump();
        }

        if (method == "playback.pause") {
            const std::string doc_id = params.value("docId", "");
            auto anchor = engine_.playback_pause(doc_id);
            return make_ok(id, serialize_anchor(anchor)).dump();
        }

        if (method == "playback.seek") {
            const std::string doc_id = params.value("docId", "");
            const double time_sec = params.value("timeSec", 0.0);
            if (!std::isfinite(time_sec)) {
                return make_err(id, "INVALID_PARAMS", "timeSec must be finite").dump();
            }
            auto anchor = engine_.playback_seek(doc_id, time_sec);
            return make_ok(id, serialize_anchor(anchor)).dump();
        }

        if (method == "playback.setBandpass") {
            const std::string doc_id = params.value("docId", "");
            const bool enabled = params.value("enabled", false);
            const double low_hz = params.value("lowHz", 20.0);
            const double high_hz = params.value("highHz", 20000.0);
            const uint32_t slope_db = params.value("slopeDb", 24u);
            if (!std::isfinite(low_hz) || !std::isfinite(high_hz)) {
                return make_err(id, "INVALID_PARAMS", "lowHz and highHz must be finite").dump();
            }
            const bool ok = engine_.playback_set_bandpass(doc_id, enabled, low_hz, high_hz, slope_db);
            return make_ok(id, {{"ok", ok}}).dump();
        }

        if (method == "playback.setChannelMode") {
            const ChannelMode mode = parse_channel_mode(params.value("channelMode", "mono_mix"));
            engine_.playback_set_channel_mode(mode);
            return make_ok(id, {{"ok", true}}).dump();
        }

        if (method == "playback.setVolume") {
            const float gain = params.value("gain", 1.0f);
            if (!std::isfinite(gain)) {
                return make_err(id, "INVALID_PARAMS", "gain must be finite").dump();
            }
            engine_.playback_set_volume(gain);
            return make_ok(id, {{"ok", true}}).dump();
        }

        if (method == "selection.analyze") {
            const std::string doc_id = params.value("docId", "");
            const double start_sec = params.value("startSec", 0.0);
            const double end_sec = params.value("endSec", 0.0);
            const double bp_low_hz = params.value("bpLowHz", 0.0);
            const double bp_high_hz = params.value("bpHighHz", 0.0);
            const uint32_t bp_slope_db = params.value("bpSlopeDb", 24u);
            if (!std::isfinite(start_sec) || !std::isfinite(end_sec) ||
                !std::isfinite(bp_low_hz) || !std::isfinite(bp_high_hz)) {
                return make_err(id, "INVALID_PARAMS", "Selection analysis parameters must be finite").dump();
            }

            auto res = engine_.analyze_selection(
                doc_id, start_sec, end_sec, bp_low_hz, bp_high_hz, bp_slope_db, cancel_flag);
            if (!res.has_value()) {
                return make_err(id, "ANALYZE_FAILED", "Selection analysis unavailable").dump();
            }
            const auto& m = *res;
            auto round_spec = [](const std::vector<float>& v) {
                json arr = json::array();
                if (v.empty()) return arr;
                for (float db : v) {
                    arr.push_back(std::round(static_cast<double>(db) * 10.0) * 0.1);
                }
                return arr;
            };
            json band_pct = json::array();
            json band_db = json::array();
            for (size_t b = 0; b < 5u; ++b) {
                band_pct.push_back(m.band_energy_pct[b]);
                band_db.push_back(m.band_energy_db[b]);
            }
            json ch_arr = json::array();
            for (const auto& cm : m.channel_metrics) {
                ch_arr.push_back({
                    {"truePeakDbfs", cm.true_peak_dbfs},
                    {"samplePeakDbfs", cm.sample_peak_dbfs},
                    {"rmsDbfs", cm.rms_dbfs},
                    {"clippedSamples", cm.clipped_samples},
                });
            }
            return make_ok(id, {
                {"docId", m.doc_id},
                {"startSec", m.start_sec},
                {"endSec", m.end_sec},
                {"durationSec", m.duration_sec},
                {"sampleRate", m.sample_rate},
                {"channels", m.channels},
                {"nyquistHz", m.nyquist_hz},
                {"integratedLufs", m.integrated_lufs},
                {"loudnessRangeLu", m.loudness_range_lu},
                {"truePeakDbfs", m.true_peak_dbfs},
                {"samplePeakDbfs", m.sample_peak_dbfs},
                {"rmsDbfs", m.rms_dbfs},
                {"crestDb", m.crest_db},
                {"drScore", m.dr_score},
                {"isFloatPcm", m.is_float_pcm},
                {"clippedSamples", m.clipped_samples},
                {"channelMetrics", std::move(ch_arr)},
                {"bandEnergyPct", std::move(band_pct)},
                {"bandEnergyDb", std::move(band_db)},
                {"hasFreqBand", m.has_freq_band},
                {"bpLowHz", m.bp_low_hz},
                {"bpHighHz", m.bp_high_hz},
                {"bandEnergyPctBox", m.band_energy_pct_box},
                {"bandLufs", m.band_lufs},
                {"bandTruePeakDbfs", m.band_true_peak_dbfs},
                {"bandRmsDbfs", m.band_rms_dbfs},
                {"avgSpectrumDb", round_spec(m.avg_spectrum_db)},
                {"sideSpectrumDb", round_spec(m.side_spectrum_db)},
                {"leftSpectrumDb", round_spec(m.left_spectrum_db)},
                {"rightSpectrumDb", round_spec(m.right_spectrum_db)},
            }).dump();
        }

        if (method == "export.png") {
            const std::string default_name = params.value("defaultName", "tonemap-spectrogram.png");
            const std::string base64_data = params.value("base64OrBlobPath", "");
            if (!dialogs_.save_png_dialog) {
                return make_err(id, "UNSUPPORTED", "Save dialog not available").dump();
            }
            const auto bytes = decode_base64(base64_data);
            if (bytes.empty()) {
                return make_err(id, "INVALID_PARAMS", "Empty or invalid PNG image payload").dump();
            }
            auto target = dialogs_.save_png_dialog(default_name);
            if (!target.has_value() || target->empty()) {
                return make_ok(id, {{"savedPath", ""}}).dump();
            }
            std::ofstream ofs(path_from_utf8(*target), std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return make_err(id, "IO_ERROR", "Failed to open target file for writing").dump();
            }
            ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            ofs.flush();
            if (!ofs.good()) {
                return make_err(id, "IO_ERROR", "Failed while writing PNG file").dump();
            }
            return make_ok(id, {{"savedPath", *target}}).dump();
        }

        return make_err(id, "METHOD_NOT_FOUND", "Unknown method: " + method).dump();
    } catch (const std::exception& e) {
        return make_err(id, "INTERNAL_ERROR", e.what()).dump();
    }
}

std::string RpcDispatcher::make_file_dropped_event(const std::vector<std::string>& paths) {
    return json{
        {"event", "file.dropped"},
        {"payload", {{"paths", paths}}},
    }.dump();
}

std::string RpcDispatcher::make_progress_event(const std::string& doc_id, double decoded_ratio) {
    return json{
        {"event", "document.progress"},
        {"payload", {{"docId", doc_id}, {"decodedRatio", decoded_ratio}}},
    }.dump();
}

std::string RpcDispatcher::make_metrics_event(const AudioMetrics& m) {
    const auto& a = m.authenticity;
    json ch_arr = json::array();
    for (const auto& cm : m.channel_metrics) {
        ch_arr.push_back({
            {"truePeakDbfs", cm.true_peak_dbfs},
            {"samplePeakDbfs", cm.sample_peak_dbfs},
            {"rmsDbfs", cm.rms_dbfs},
            {"clippedSamples", cm.clipped_samples},
        });
    }
    return json{
        {"event", "document.metrics"},
        {"payload", {
            {"docId", m.doc_id},
            {"integratedLufs", m.integrated_lufs},
            {"loudnessRangeLu", m.loudness_range_lu},
            {"truePeakDbfs", m.true_peak_dbfs},
            {"samplePeakDbfs", m.sample_peak_dbfs},
            {"rmsDbfs", m.rms_dbfs},
            {"crestDb", m.crest_db},
            {"drScore", m.dr_score},
            {"isFloatPcm", m.is_float_pcm},
            {"clippedSamples", m.clipped_samples},
            {"nonfiniteSamples", m.nonfinite_samples},
            {"channelMetrics", std::move(ch_arr)},
            {"peakSpectrumDb", m.peak_spectrum_db},
            {"peakSideSpectrumDb", m.peak_side_spectrum_db},
            {"peakLeftSpectrumDb", m.peak_left_spectrum_db},
            {"peakRightSpectrumDb", m.peak_right_spectrum_db},
            {"avgSpectrumDb", m.avg_spectrum_db},
            {"sideSpectrumDb", m.side_spectrum_db},
            {"leftSpectrumDb", m.left_spectrum_db},
            {"rightSpectrumDb", m.right_spectrum_db},
            {"waveformPeak", m.waveform_peak},
            {"waveformRms", m.waveform_rms},
            {"shortTermLufs", m.short_term_lufs},
            {"shortTermStepSec", m.short_term_step_sec},
            {"clippedTimesSec", m.clipped_times_sec},
            {"clippedChannelMasks", m.clipped_channel_masks},
            {"authenticity", {
                {"verdict", to_string(a.verdict)},
                {"isLosslessCodec", a.is_lossless_codec},
                {"reportedBitDepth", a.reported_bit_depth},
                {"effectiveBitDepth", a.effective_bit_depth},
                {"unusedLsbBits", a.unused_lsb_bits},
                {"bandwidthHz", a.bandwidth_hz},
                {"brickwallCutoffHz", a.brickwall_cutoff_hz},
                {"brickwallDropDb", a.brickwall_drop_db},
                {"ultrasonicPeakDb", a.ultrasonic_peak_db},
            }},
        }},
    }.dump();
}

std::string RpcDispatcher::make_playback_sync_event(const PlaybackClockAnchor& a) {
    return json{
        {"event", "playback.sync"},
        {"payload", serialize_anchor(a)},
    }.dump();
}

}  // namespace tonemap::host
