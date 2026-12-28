#include "cli/cli_common.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>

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

namespace tonemap::cli {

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

bool parse_uint_flag(
    const char* flag_name,
    const std::string& raw,
    uint32_t& out,
    uint32_t min_val,
    uint32_t max_val) {
    if (raw.empty() || !std::isdigit(static_cast<unsigned char>(raw[0]))) {
        std::cerr << "Error: invalid integer value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
    try {
        size_t pos = 0;
        const unsigned long long val = std::stoull(raw, &pos, 10);
        if (pos != raw.size() ||
            val < static_cast<unsigned long long>(min_val) ||
            val > static_cast<unsigned long long>(max_val)) {
            std::cerr << "Error: invalid integer value '" << raw << "' for " << flag_name << ".\n";
            return false;
        }
        out = static_cast<uint32_t>(val);
        return true;
    } catch (const std::exception&) {
        std::cerr << "Error: invalid integer value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
}

bool parse_float_flag(const char* flag_name, const std::string& raw, float& out) {
    if (raw.empty() || std::isspace(static_cast<unsigned char>(raw[0]))) {
        std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
    try {
        size_t pos = 0;
        const float val = std::stof(raw, &pos);
        if (pos != raw.size() || !std::isfinite(val)) {
            std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
            return false;
        }
        out = val;
        return true;
    } catch (const std::exception&) {
        std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
}

bool parse_double_flag(const char* flag_name, const std::string& raw, double& out) {
    if (raw.empty() || std::isspace(static_cast<unsigned char>(raw[0]))) {
        std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
    try {
        size_t pos = 0;
        const double val = std::stod(raw, &pos);
        if (pos != raw.size() || !std::isfinite(val)) {
            std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
            return false;
        }
        out = val;
        return true;
    } catch (const std::exception&) {
        std::cerr << "Error: invalid numeric value '" << raw << "' for " << flag_name << ".\n";
        return false;
    }
}

const char* backend_kind_to_string(ComputeBackendKind kind) noexcept {
    switch (kind) {
        case ComputeBackendKind::VulkanDiscrete: return "vulkan_discrete";
        case ComputeBackendKind::VulkanIntegrated: return "vulkan_integrated";
        case ComputeBackendKind::Cpu:
        default:
            return "cpu";
    }
}

std::string clip_mask_to_label(uint8_t mask) {
    if (mask == 1u) return "L";
    if (mask == 2u) return "R";
    if (mask == 3u) return "L+R";
    return "M";
}

void print_usage() {
    std::cout
        << "Tonemap " << TONEMAP_VERSION_STRING << " — Audio Spectrogram & Mastering CLI\n\n"
        << "Usage:\n"
        << "  tonemap <command> [options] <arguments>\n\n"
        << "Commands:\n"
        << "  analyze <file|dir> [...]   Full loudness, clipping, Hi-Res check & 8-band spectral analysis\n"
        << "  info    <file|dir> [...]   Fast container & stream metadata probe (< 5 ms)\n"
        << "  render  <file> -o <png>    Headless spectrogram, waveform & 2D slice PNG renderer (SSWT / Wavelet / STFT / Waveform / Slice)\n"
        << "  open    [file ...]         Launch the Tonemap desktop GUI (tonemap-gui)\n"
        << "  skill   [-o <path>]        Print or export the bundled Agent Skill (SKILL.md)\n"
        << "  version [--json|--pretty]  Print Tonemap version (and compute backend in JSON mode)\n"
        << "  help                       Show this help message\n\n"
        << "Common Options (analyze / info):\n"
        << "  --json                     Output machine-readable JSON\n"
        << "  --pretty                   Pretty-print JSON output (implies --json)\n"
        << "  -o, --output <path>        Write output directly to a UTF-8 file (avoids stdout truncation)\n"
        << "  -r, --recursive            Recursively scan subdirectories\n\n"
        << "Analyze Options (tonemap analyze <file|dir> [...] [options]):\n"
        << "  --stream <index>           Select audio stream index in multi-track containers (from `tonemap info`)\n"
        << "  --range <start>:<end>      Also analyze A-B time selection in seconds (emits `selection` JSON)\n"
        << "  --bandpass <lo>:<hi>[:<dB>] Also run cascaded Butterworth bandpass (slope: 12 | 24 | 48 dB/oct, default 24)\n\n"
        << "Render Options (tonemap render <file> -o <out.png>):\n"
        << "  -o, --output <png>         Output PNG file path (required)\n"
        << "  --stream <index>           Select audio stream index in multi-track containers (from `tonemap info`)\n"
        << "  --mode <name>              reassigned (default) | wavelet | multires | stft | waveform | slice\n"
        << "  --time, --at <sec>         Timestamp in seconds for instantaneous 2D slice snapshot (--mode slice)\n"
        << "  --tilt <dB/oct>            2D slice slope compensation 0..7.5 dB/oct at 1 kHz with ±3 dB target corridor\n"
        << "  --amp <val>                Waveform Y-axis linear ceiling (0, 16] (default: auto with 0 dBFS headroom)\n"
        << "  --no-clip-markers          Disable red/orange clipping & over-0 dBFS highlights in waveform mode\n"
        << "  --window-size <N>          STFT/Multi-Res nominal window size 128..32768 (default: auto by sample rate)\n"
        << "  --zero-pad <1|2|4|8>       STFT/Multi-Res zero-padding factor (default: 1)\n"
        << "  --window-fn <name>         STFT/Multi-Res window: hann (default) | hamming | blackman_harris | kaiser | flattop\n"
        << "  --adaptive                 Enable Per-LOD zoom-adaptive STFT window size\n"
        << "  --adaptive-bias <mode>     balanced (default) | transient (/2) | frequency (*2) (implies --adaptive)\n"
        << "  --reassigned-2d            Enable 2D time-frequency reassignment (default: on, aligned with GUI)\n"
        << "  --no-reassigned-2d         Disable 2D reassignment (use smooth STFT / Wavelet or 1D SSWT)\n"
        << "  --bpo <48|72|96>           Wavelet pitch grid density in bins/octave (default: 72)\n"
        << "  --wavelet-q <Q>            Wavelet Q factor 4..48 (default: 24; GUI presets: 12/16/24/32/48)\n"
        << "  --vqt-gamma <Hz>           Full-band dual-bounded VQT aggressiveness 0..40 (default: 12; 0=Off, 6=Mild, 12=Balanced, 20=Aggressive)\n"
        << "  --backend <name>           Compute backend: auto (default) | dgpu | igpu | cpu\n"
        << "  --cpu                      Alias for --backend cpu (AVX2+FMA / vDSP / PFFFT; skip Vulkan GPU)\n"
        << "  --scale <name>             mel (default) | linear | log\n"
        << "  --palette <name>           inferno (default) | magma | plasma | rx_classic | viridis | turbo | ice | sox | grayscale\n"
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
        ".flac", ".wav", ".mp3", ".m4a", ".m4b", ".aac", ".adts",
        ".opus", ".ogg", ".oga", ".wv", ".ape", ".tak", ".tta",
        ".shn", ".mpc", ".dsf", ".dff", ".aiff", ".aif", ".aifc",
        ".caf", ".w64", ".rf64", ".au", ".snd", ".alac", ".ac3",
        ".eac3", ".dts", ".thd", ".mlp", ".mp2", ".m2a", ".wma",
        ".amr", ".oma", ".ra", ".mka",
        // Video containers carrying audio tracks
        ".mkv", ".mp4", ".mov", ".webm", ".avi", ".m4v", ".ts",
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

nlohmann::json build_meta_json(const AudioDocumentMeta& meta) {
    using json = nlohmann::json;
    json streams = json::array();
    for (const auto& s : meta.streams) {
        streams.push_back({
            {"index", s.index},
            {"codec", s.codec},
            {"sampleRate", s.sample_rate},
            {"channels", s.channels},
            {"bitDepth", s.bit_depth},
            {"isFloatPcm", s.is_float_pcm},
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
        {"isFloatPcm", meta.is_float_pcm},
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

}  // namespace tonemap::cli
