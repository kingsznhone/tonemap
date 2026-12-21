#include "cli_embedded_skill.hpp"
#include "cli_png_render.hpp"
#include "tonemap/engine.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

using json = nlohmann::json;

#ifdef _WIN32
std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::vector<std::string> get_utf8_args() {
    std::vector<std::string> out;
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w) return out;
    for (int i = 0; i < argc; ++i) {
        out.push_back(wide_to_utf8(argv_w[i]));
    }
    LocalFree(argv_w);
    return out;
}
#endif

std::filesystem::path utf8_to_path(const std::string& utf8) {
    return std::filesystem::path(
        reinterpret_cast<const char8_t*>(utf8.data()),
        reinterpret_cast<const char8_t*>(utf8.data() + utf8.size()));
}

std::string path_to_utf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

double round2(double v) noexcept {
    return std::round(v * 100.0) / 100.0;
}

double round3(double v) noexcept {
    return std::round(v * 1000.0) / 1000.0;
}

void print_usage() {
    std::cout
        << "Tonemap " << TONEMAP_VERSION_STRING << " — Audio Spectrogram & Mastering CLI\n\n"
        << "Usage:\n"
        << "  tonemap <command> [options] <arguments>\n\n"
        << "Commands:\n"
        << "  analyze <file|dir> [...]   Full loudness, clipping, Hi-Res check & 8-band spectral analysis\n"
        << "  info    <file|dir> [...]   Fast container & stream metadata probe (< 5 ms)\n"
        << "  render  <file> -o <png>    Headless spectrogram PNG renderer (SSWT / Wavelet / Multi-Res / STFT)\n"
        << "  open    [file ...]         Launch the Tonemap desktop GUI (tonemap-gui)\n"
        << "  skill   [-o <path>]        Print or export the bundled Agent Skill (SKILL.md)\n"
        << "  version                    Print Tonemap version\n"
        << "  help                       Show this help message\n\n"
        << "Common Options (analyze / info):\n"
        << "  --json                     Output machine-readable JSON\n"
        << "  --pretty                   Pretty-print JSON output (implies --json)\n"
        << "  -o, --output <path>        Write output directly to a UTF-8 file (avoids stdout truncation)\n"
        << "  -r, --recursive            Recursively scan subdirectories\n\n"
        << "Render Options (tonemap render <file> -o <out.png>):\n"
        << "  -o, --output <png>         Output PNG file path (required)\n"
        << "  --mode <name>              reassigned (default) | wavelet | multires | stft\n"
        << "  --window-size <N>          STFT/Multi-Res nominal window size 128..32768 (default: auto by sample rate)\n"
        << "  --zero-pad <1|2|4>         STFT/Multi-Res zero-padding factor (default: 1)\n"
        << "  --adaptive                 Enable Per-LOD zoom-adaptive STFT window size\n"
        << "  --adaptive-bias <mode>     balanced (default) | transient (/2) | frequency (*2) (implies --adaptive)\n"
        << "  --reassigned-2d            Enable 2D time-frequency reassignment (STFT / Multi-Res / Wavelet)\n"
        << "  --vqt-gamma <Hz>           Wavelet/SSWT VQT low-end bandwidth floor Hz 0..40 (default: 12, 0=Constant-Q)\n"
        << "  --scale <name>             mel (default) | linear | log\n"
        << "  --palette <name>           inferno (default) | magma | rx_classic | viridis | sox | grayscale\n"
        << "  --channel <name>           mono (default) | stereo_pan | mid | side | left | right\n"
        << "  --width <px>               Output width in pixels (default: 1280)\n"
        << "  --height <px>              Output height in pixels (default: 600)\n"
        << "  --floor <dB>               Dynamic floor dBFS (default: -110)\n"
        << "  --ceiling <dB>             Dynamic ceiling dBFS (default: 0)\n"
        << "  --gamma <val>              Contrast gamma (default: 1.0)\n"
        << "  --start <sec>              Start time in seconds (default: 0)\n"
        << "  --end <sec>                End time in seconds (default: full duration)\n"
        << "  --fmin <Hz>                Minimum frequency Hz (default: 0, or 20 for log)\n"
        << "  --fmax <Hz>                Maximum frequency Hz (default: Nyquist)\n"
        << "  --json                     Emit render summary as JSON to stdout\n";
}

bool has_audio_extension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    static const std::vector<std::string> kExts = {
        ".flac", ".wav", ".mp3", ".m4a", ".aac", ".opus", ".ogg",
        ".wv", ".ape", ".tak", ".dsf", ".dff", ".aiff", ".aif", ".wma", ".mka",
    };
    return std::find(kExts.begin(), kExts.end(), ext) != kExts.end();
}

std::vector<std::string> expand_inputs(const std::vector<std::string>& raw_targets, bool recursive) {
    std::vector<std::string> files;
    for (const auto& t : raw_targets) {
        const auto p = utf8_to_path(t);
        std::error_code ec;
        if (std::filesystem::is_directory(p, ec)) {
            if (recursive) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(p, ec)) {
                    if (entry.is_regular_file(ec) && has_audio_extension(entry.path())) {
                        files.push_back(path_to_utf8(entry.path()));
                    }
                }
            } else {
                for (const auto& entry : std::filesystem::directory_iterator(p, ec)) {
                    if (entry.is_regular_file(ec) && has_audio_extension(entry.path())) {
                        files.push_back(path_to_utf8(entry.path()));
                    }
                }
            }
        } else {
            files.push_back(t);
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

struct BandSummary {
    const char* id;
    double lo_hz;
    double hi_hz;
};

constexpr BandSummary kSpectralBands[] = {
    {"sub_20_60", 20.0, 60.0},
    {"bass_60_250", 60.0, 250.0},
    {"low_mid_250_500", 250.0, 500.0},
    {"mid_500_2k", 500.0, 2000.0},
    {"upper_mid_2k_4k", 2000.0, 4000.0},
    {"presence_4k_6k", 4000.0, 6000.0},
    {"brilliance_6k_20k", 6000.0, 20000.0},
    {"ultrasonic_20k_plus", 20000.0, 96000.0},
};

double band_mean_db(const std::vector<float>& spec, double nyq, double lo_hz, double hi_hz) {
    if (spec.size() < 2 || nyq <= 0.0 || lo_hz >= nyq) return -160.0;
    const size_t bins = spec.size();
    const double hz_per_bin = nyq / static_cast<double>(bins - 1);
    const size_t b0 = std::min(bins - 1, static_cast<size_t>(std::floor(lo_hz / hz_per_bin)));
    const size_t b1 = std::min(bins - 1, static_cast<size_t>(std::ceil(std::min(hi_hz, nyq) / hz_per_bin)));
    if (b1 < b0) return -160.0;
    double sum = 0.0;
    for (size_t k = b0; k <= b1; ++k) sum += static_cast<double>(spec[k]);
    return sum / static_cast<double>(b1 - b0 + 1);
}

double band_max_db(const std::vector<float>& spec, double nyq, double lo_hz, double hi_hz) {
    if (spec.size() < 2 || nyq <= 0.0 || lo_hz >= nyq) return -160.0;
    const size_t bins = spec.size();
    const double hz_per_bin = nyq / static_cast<double>(bins - 1);
    const size_t b0 = std::min(bins - 1, static_cast<size_t>(std::floor(lo_hz / hz_per_bin)));
    const size_t b1 = std::min(bins - 1, static_cast<size_t>(std::ceil(std::min(hi_hz, nyq) / hz_per_bin)));
    if (b1 < b0) return -160.0;
    float mx = tonemap::kDbMin;
    for (size_t k = b0; k <= b1; ++k) {
        if (spec[k] > mx) mx = spec[k];
    }
    return static_cast<double>(mx);
}

json build_meta_json(const tonemap::AudioDocumentMeta& meta) {
    json streams = json::array();
    for (const auto& s : meta.streams) {
        streams.push_back({
            {"index", s.index},
            {"codec", s.codec},
            {"sampleRate", s.sample_rate},
            {"channels", s.channels},
            {"bitDepth", s.bit_depth},
            {"bitrate", s.bitrate},
            {"language", s.language},
            {"title", s.title},
        });
    }
    return {
        {"path", meta.file_path},
        {"title", meta.title},
        {"artist", meta.artist},
        {"album", meta.album},
        {"codec", meta.codec},
        {"sampleRate", meta.sample_rate},
        {"channels", meta.channels},
        {"bitDepth", meta.bit_depth},
        {"bitrate", meta.bitrate},
        {"durationSec", round3(meta.duration_sec)},
        {"streams", streams},
    };
}

bool emit_text_output(const std::string& content, const std::string& output_path) {
    if (output_path.empty()) {
        std::cout << content;
        if (!content.empty() && content.back() != '\n') std::cout << "\n";
        return true;
    }
    const auto p = utf8_to_path(output_path);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::cerr << "Error: cannot open output file for writing: " << output_path << "\n";
        return false;
    }
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!content.empty() && content.back() != '\n') ofs.put('\n');
    return ofs.good();
}

int cmd_info_or_analyze(
    bool do_analyze,
    const std::vector<std::string>& args) {
    bool json_mode = false;
    bool pretty_json = false;
    bool recursive = false;
    std::string output_path;
    std::vector<std::string> raw_targets;

    for (size_t i = 2; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "--json") {
            json_mode = true;
        } else if (a == "--pretty") {
            json_mode = true;
            pretty_json = true;
        } else if (a == "-r" || a == "--recursive") {
            recursive = true;
        } else if ((a == "-o" || a == "--output") && i + 1 < args.size()) {
            output_path = args[++i];
        } else if (a == "-h" || a == "--help") {
            print_usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "Error: unknown option '" << a << "'\n";
            return 2;
        } else {
            raw_targets.push_back(a);
        }
    }

    if (raw_targets.empty()) {
        std::cerr << "Error: missing input file or directory.\n"
                  << "Try: tonemap " << (do_analyze ? "analyze" : "info") << " <file|dir> [--json] [-o out.json]\n";
        return 2;
    }

    const auto files = expand_inputs(raw_targets, recursive);
    if (files.empty()) {
        std::cerr << "Error: no audio files found.\n";
        return 1;
    }

    tonemap::Engine engine;
    json results = json::array();
    std::ostringstream text_out;
    int failures = 0;

    for (const auto& fpath : files) {
        using clock = std::chrono::steady_clock;
        const auto t0 = clock::now();

        std::string err;
        auto meta = engine.open_document(fpath, &err, false);
        if (!meta.has_value()) {
            ++failures;
            if (json_mode) {
                results.push_back({{"ok", false}, {"path", fpath}, {"error", err}});
            } else {
                text_out << "[FAIL] " << fpath << ": " << err << "\n";
            }
            continue;
        }

        json entry = {
            {"ok", true},
            {"meta", build_meta_json(*meta)},
        };

        if (do_analyze) {
            auto m = engine.compute_metrics_sync(meta->doc_id);
            const auto t1 = clock::now();
            const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            if (!m.has_value()) {
                engine.close_document(meta->doc_id);
                ++failures;
                if (json_mode) {
                    results.push_back({{"ok", false}, {"path", fpath}, {"error", "Metrics computation failed"}});
                } else {
                    text_out << "[FAIL] " << fpath << ": metrics computation failed\n";
                }
                continue;
            }

            const double nyq = static_cast<double>(meta->sample_rate) * 0.5;
            double max_st_lufs = -70.0;
            for (float v : m->short_term_lufs) {
                if (v > max_st_lufs) max_st_lufs = v;
            }

            // Cap emitted clip timestamps at 32 in JSON to keep per-file payloads compact
            json clip_times = json::array();
            const size_t clip_emit = std::min<size_t>(32, m->clipped_times_sec.size());
            for (size_t k = 0; k < clip_emit; ++k) {
                clip_times.push_back(round3(m->clipped_times_sec[k]));
            }

            json bands = json::object();
            const bool has_side = m->side_spectrum_db.size() == m->avg_spectrum_db.size() && !m->side_spectrum_db.empty();
            for (const auto& b : kSpectralBands) {
                if (b.lo_hz >= nyq) continue;
                json bj = {
                    {"avgDb", round2(band_mean_db(m->avg_spectrum_db, nyq, b.lo_hz, b.hi_hz))},
                    {"peakDb", round2(band_max_db(m->peak_spectrum_db, nyq, b.lo_hz, b.hi_hz))},
                };
                if (has_side) {
                    bj["sideAvgDb"] = round2(band_mean_db(m->side_spectrum_db, nyq, b.lo_hz, b.hi_hz));
                }
                bands[b.id] = bj;
            }

            json stereo_summary = json::object();
            if (has_side) {
                const double low_mid_db = band_mean_db(m->avg_spectrum_db, nyq, 20.0, 120.0);
                const double low_side_db = band_mean_db(m->side_spectrum_db, nyq, 20.0, 120.0);
                stereo_summary = {
                    {"lowEndAvgDb", round2(low_mid_db)},
                    {"lowEndSideAvgDb", round2(low_side_db)},
                    {"lowEndSideMinusMidDb", round2(low_side_db - low_mid_db)},
                };
            }

            const auto& a = m->authenticity;
            entry["elapsedMs"] = round2(elapsed_ms);
            entry["loudness"] = {
                {"integratedLufs", round2(m->integrated_lufs)},
                {"maxShortTermLufs", round2(max_st_lufs)},
                {"truePeakDbtp", round2(m->true_peak_dbfs)},
                {"drScore", round2(m->dr_score)},
                {"clippedSamples", m->clipped_samples},
                {"clippedEvents", m->clipped_times_sec.size()},
                {"clippedTimesSec", clip_times},
            };
            entry["authenticity"] = {
                {"verdict", tonemap::to_string(a.verdict)},
                {"isLosslessCodec", a.is_lossless_codec},
                {"reportedBitDepth", a.reported_bit_depth},
                {"effectiveBitDepth", a.effective_bit_depth},
                {"unusedLsbBits", a.unused_lsb_bits},
                {"bandwidthHz", round2(a.bandwidth_hz)},
                {"brickwallCutoffHz", round2(a.brickwall_cutoff_hz)},
                {"brickwallDropDb", round2(a.brickwall_drop_db)},
                {"ultrasonicPeakDb", round2(a.ultrasonic_peak_db)},
            };
            entry["spectralBands"] = bands;
            if (has_side) entry["stereo"] = stereo_summary;

            if (!json_mode) {
                text_out << std::fixed << std::setprecision(2)
                         << "[OK] " << fpath << "\n"
                         << "     Codec: " << meta->codec
                         << " | " << meta->sample_rate << " Hz"
                         << " | " << meta->channels << " ch"
                         << " | " << meta->bit_depth << "-bit"
                         << " | " << (meta->bitrate / 1000) << " kbps"
                         << " | " << meta->duration_sec << " s\n"
                         << "     Loudness (" << elapsed_ms << " ms): LUFS=" << m->integrated_lufs
                         << " | MaxST=" << max_st_lufs
                         << " | TruePeak=" << m->true_peak_dbfs << " dBTP"
                         << " | DR=" << m->dr_score
                         << " | Clipped=" << m->clipped_samples
                         << " (" << m->clipped_times_sec.size() << " events)\n"
                         << "     Auth: verdict=" << tonemap::to_string(a.verdict)
                         << " | effBit=" << a.effective_bit_depth << "/" << a.reported_bit_depth
                         << " | bw=" << (a.bandwidth_hz / 1000.0) << " kHz"
                         << " | cutoff=" << (a.brickwall_cutoff_hz / 1000.0) << " kHz (drop=" << a.brickwall_drop_db << " dB)"
                         << " | ultra=" << a.ultrasonic_peak_db << " dBFS\n";
            }
        } else {
            const auto t1 = clock::now();
            entry["elapsedMs"] = round2(std::chrono::duration<double, std::milli>(t1 - t0).count());
            if (!json_mode) {
                text_out << std::fixed << std::setprecision(2)
                         << "[OK] " << fpath << "\n"
                         << "     Codec: " << meta->codec
                         << " | " << meta->sample_rate << " Hz"
                         << " | " << meta->channels << " ch"
                         << " | " << meta->bit_depth << "-bit"
                         << " | " << (meta->bitrate / 1000) << " kbps"
                         << " | " << meta->duration_sec << " s\n";
            }
        }

        engine.close_document(meta->doc_id);
        results.push_back(std::move(entry));
    }

    std::string final_out;
    if (json_mode) {
        json envelope = {
            {"version", TONEMAP_VERSION_STRING},
            {"command", do_analyze ? "analyze" : "info"},
            {"count", results.size()},
            {"results", results},
        };
        final_out = pretty_json ? envelope.dump(2) : envelope.dump();
    } else {
        final_out = text_out.str();
    }

    if (!emit_text_output(final_out, output_path)) {
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

int cmd_render(const std::vector<std::string>& args) {
    tonemap::cli::RenderOptions opts{};
    bool json_mode = false;
    bool pretty_json = false;

    for (size_t i = 2; i < args.size(); ++i) {
        const auto& a = args[i];
        auto need_val = [&](const char* flag) -> const std::string* {
            if (i + 1 >= args.size()) {
                std::cerr << "Error: option " << flag << " requires a value.\n";
                return nullptr;
            }
            return &args[++i];
        };

        if (a == "-o" || a == "--output") {
            const auto* v = need_val("-o/--output");
            if (!v) return 2;
            opts.output_png_path = *v;
        } else if (a == "--mode") {
            const auto* v = need_val("--mode");
            if (!v) return 2;
            if (*v == "reassigned" || *v == "sswt") opts.transform_mode = tonemap::TransformMode::Reassigned;
            else if (*v == "wavelet") opts.transform_mode = tonemap::TransformMode::Wavelet;
            else if (*v == "multires") opts.transform_mode = tonemap::TransformMode::MultiRes;
            else if (*v == "stft") opts.transform_mode = tonemap::TransformMode::Stft;
            else { std::cerr << "Error: unknown --mode '" << *v << "'\n"; return 2; }
        } else if (a == "--window-size" || a == "--fft-size") {
            const auto* v = need_val("--window-size");
            if (!v) return 2;
            opts.window_size = static_cast<uint32_t>(std::stoul(*v));
        } else if (a == "--zero-pad") {
            const auto* v = need_val("--zero-pad");
            if (!v) return 2;
            opts.zero_pad_factor = static_cast<uint32_t>(std::stoul(*v));
        } else if (a == "--adaptive") {
            opts.adaptive_window = true;
        } else if (a == "--adaptive-bias") {
            const auto* v = need_val("--adaptive-bias");
            if (!v) return 2;
            opts.adaptive_window = true;
            if (*v == "balanced" || *v == "default") opts.adaptive_bias = tonemap::AdaptiveBias::Balanced;
            else if (*v == "transient") opts.adaptive_bias = tonemap::AdaptiveBias::Transient;
            else if (*v == "frequency" || *v == "freq") opts.adaptive_bias = tonemap::AdaptiveBias::Frequency;
            else { std::cerr << "Error: unknown --adaptive-bias '" << *v << "'\n"; return 2; }
        } else if (a == "--reassigned-2d" || a == "--2d") {
            opts.reassigned_2d = true;
        } else if (a == "--vqt-gamma") {
            const auto* v = need_val("--vqt-gamma");
            if (!v) return 2;
            opts.wavelet_vqt_gamma = std::stof(*v);
        } else if (a == "--scale") {
            const auto* v = need_val("--scale");
            if (!v) return 2;
            if (*v == "mel") opts.freq_scale = tonemap::cli::FreqScale::Mel;
            else if (*v == "linear" || *v == "lin") opts.freq_scale = tonemap::cli::FreqScale::Linear;
            else if (*v == "log") opts.freq_scale = tonemap::cli::FreqScale::Log;
            else { std::cerr << "Error: unknown --scale '" << *v << "'\n"; return 2; }
        } else if (a == "--palette") {
            const auto* v = need_val("--palette");
            if (!v) return 2;
            opts.palette = *v;
        } else if (a == "--channel") {
            const auto* v = need_val("--channel");
            if (!v) return 2;
            if (*v == "mono" || *v == "mono_mix") opts.channel_mode = tonemap::ChannelMode::MonoMix;
            else if (*v == "stereo_pan" || *v == "pan") opts.channel_mode = tonemap::ChannelMode::StereoPan;
            else if (*v == "mid") opts.channel_mode = tonemap::ChannelMode::Mid;
            else if (*v == "side") opts.channel_mode = tonemap::ChannelMode::Side;
            else if (*v == "left" || *v == "l") opts.channel_mode = tonemap::ChannelMode::Left;
            else if (*v == "right" || *v == "r") opts.channel_mode = tonemap::ChannelMode::Right;
            else { std::cerr << "Error: unknown --channel '" << *v << "'\n"; return 2; }
        } else if (a == "--width") {
            const auto* v = need_val("--width");
            if (!v) return 2;
            opts.width = static_cast<uint32_t>(std::stoul(*v));
        } else if (a == "--height") {
            const auto* v = need_val("--height");
            if (!v) return 2;
            opts.height = static_cast<uint32_t>(std::stoul(*v));
        } else if (a == "--floor") {
            const auto* v = need_val("--floor");
            if (!v) return 2;
            opts.floor_db = std::stod(*v);
        } else if (a == "--ceiling") {
            const auto* v = need_val("--ceiling");
            if (!v) return 2;
            opts.ceiling_db = std::stod(*v);
        } else if (a == "--gamma") {
            const auto* v = need_val("--gamma");
            if (!v) return 2;
            opts.gamma = std::stod(*v);
        } else if (a == "--start") {
            const auto* v = need_val("--start");
            if (!v) return 2;
            opts.start_sec = std::stod(*v);
        } else if (a == "--end") {
            const auto* v = need_val("--end");
            if (!v) return 2;
            opts.end_sec = std::stod(*v);
        } else if (a == "--fmin") {
            const auto* v = need_val("--fmin");
            if (!v) return 2;
            opts.fmin_hz = std::stod(*v);
        } else if (a == "--fmax") {
            const auto* v = need_val("--fmax");
            if (!v) return 2;
            opts.fmax_hz = std::stod(*v);
        } else if (a == "--json") {
            json_mode = true;
        } else if (a == "--pretty") {
            json_mode = true;
            pretty_json = true;
        } else if (a == "-h" || a == "--help") {
            print_usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "Error: unknown option '" << a << "'\n";
            return 2;
        } else if (opts.input_path.empty()) {
            opts.input_path = a;
        } else {
            std::cerr << "Error: unexpected positional argument '" << a << "'\n";
            return 2;
        }
    }

    if (opts.input_path.empty() || opts.output_png_path.empty()) {
        std::cerr << "Error: render requires an input audio file and -o <out.png>.\n"
                  << "Example: tonemap render song.flac -o spectrogram.png\n";
        return 2;
    }

    tonemap::Engine engine;
    const auto res = tonemap::cli::render_spectrogram_png(engine, opts);
    if (!res.ok) {
        if (json_mode) {
            json j = {{"ok", false}, {"error", res.error}};
            std::cout << (pretty_json ? j.dump(2) : j.dump()) << "\n";
        } else {
            std::cerr << "[FAIL] " << res.error << "\n";
        }
        return 1;
    }

    if (json_mode) {
        json j = {
            {"ok", true},
            {"version", TONEMAP_VERSION_STRING},
            {"command", "render"},
            {"input", opts.input_path},
            {"output", opts.output_png_path},
            {"width", res.width},
            {"height", res.height},
            {"lod", res.lod_used},
            {"windowSize", res.window_size_used},
            {"tilesRendered", res.tiles_rendered},
            {"startSec", round3(res.start_sec)},
            {"endSec", round3(res.end_sec)},
            {"fminHz", round2(res.fmin_hz)},
            {"fmaxHz", round2(res.fmax_hz)},
            {"bytes", res.output_bytes},
            {"elapsedMs", round2(res.elapsed_ms)},
        };
        std::cout << (pretty_json ? j.dump(2) : j.dump()) << "\n";
    } else {
        std::cout << std::fixed << std::setprecision(1)
                  << "[OK] Rendered " << opts.output_png_path
                  << " (" << res.width << "x" << res.height
                  << ", LOD " << res.lod_used
                  << ", " << (static_cast<double>(res.output_bytes) / 1024.0) << " KiB"
                  << ", " << res.elapsed_ms << " ms)\n";
    }
    return 0;
}

int cmd_open_gui(const std::vector<std::string>& args) {
#ifdef _WIN32
    wchar_t self_buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
    std::filesystem::path gui_path = L"tonemap-gui.exe";
    if (n > 0) {
        const auto dir = std::filesystem::path(self_buf).parent_path();
        const auto sibling = dir / L"tonemap-gui.exe";
        if (std::filesystem::is_regular_file(sibling)) {
            gui_path = sibling;
        }
    }

    std::wstring cmdline = L"\"" + gui_path.wstring() + L"\"";
    for (size_t i = 2; i < args.size(); ++i) {
        cmdline += L" \"" + utf8_to_wide(args[i]) + L"\"";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::cerr << "Error: failed to launch tonemap-gui.exe (Win32 error " << GetLastError() << ").\n";
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
#else
    (void)args;
    std::cerr << "Error: tonemap-gui desktop host is currently available on Windows.\n";
    return 1;
#endif
}

int cmd_skill(const std::vector<std::string>& args) {
    std::string output_path;
    for (size_t i = 2; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "-o" || a == "--output") {
            if (i + 1 >= args.size()) {
                std::cerr << "Error: option " << a << " requires a value.\n";
                return 2;
            }
            output_path = args[++i];
        } else if (a == "-h" || a == "--help") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Error: unexpected argument '" << a << "'.\n"
                      << "Usage: tonemap skill [-o <path>]\n";
            return 2;
        }
    }

    const std::string content(tonemap::cli::embedded_skill_markdown());
    if (!emit_text_output(content, output_path)) {
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    args = get_utf8_args();
    (void)argc;
    (void)argv;
#else
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
#endif

    if (args.size() < 2) {
        print_usage();
        return 0;
    }

    const std::string& cmd = args[1];
    if (cmd == "version" || cmd == "--version" || cmd == "-V") {
        std::cout << "Tonemap " << TONEMAP_VERSION_STRING << "\n";
        return 0;
    }
    if (cmd == "help" || cmd == "--help" || cmd == "-h") {
        print_usage();
        return 0;
    }
    if (cmd == "analyze") {
        return cmd_info_or_analyze(true, args);
    }
    if (cmd == "info") {
        return cmd_info_or_analyze(false, args);
    }
    if (cmd == "render") {
        return cmd_render(args);
    }
    if (cmd == "open") {
        return cmd_open_gui(args);
    }
    if (cmd == "skill") {
        return cmd_skill(args);
    }

    std::cerr << "Error: unknown command '" << cmd << "'.\n"
              << "Expected one of: analyze, info, render, open, skill, version, help.\n";
    return 2;
}
