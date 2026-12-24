#include "cli/cli_common.hpp"
#include "cli/cli_png_render.hpp"
#include "tonemap/engine.hpp"

#include <iomanip>
#include <iostream>

namespace tonemap::cli {

int cmd_render(const std::vector<std::string>& args) {
    using json = nlohmann::json;

    RenderOptions opts{};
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
            if (*v == "reassigned" || *v == "sswt") opts.transform_mode = TransformMode::Reassigned;
            else if (*v == "wavelet") opts.transform_mode = TransformMode::Wavelet;
            else if (*v == "multires") opts.transform_mode = TransformMode::MultiRes;
            else if (*v == "stft") opts.transform_mode = TransformMode::Stft;
            else { std::cerr << "Error: unknown --mode '" << *v << "'\n"; return 2; }
        } else if (a == "--window-size" || a == "--fft-size") {
            const auto* v = need_val("--window-size");
            if (!v || !parse_uint_flag("--window-size", *v, opts.window_size)) return 2;
        } else if (a == "--zero-pad") {
            const auto* v = need_val("--zero-pad");
            if (!v || !parse_uint_flag("--zero-pad", *v, opts.zero_pad_factor, 1u)) return 2;
        } else if (a == "--adaptive") {
            opts.adaptive_window = true;
        } else if (a == "--adaptive-bias") {
            const auto* v = need_val("--adaptive-bias");
            if (!v) return 2;
            opts.adaptive_window = true;
            if (*v == "balanced" || *v == "default") opts.adaptive_bias = AdaptiveBias::Balanced;
            else if (*v == "transient") opts.adaptive_bias = AdaptiveBias::Transient;
            else if (*v == "frequency" || *v == "freq") opts.adaptive_bias = AdaptiveBias::Frequency;
            else { std::cerr << "Error: unknown --adaptive-bias '" << *v << "'\n"; return 2; }
        } else if (a == "--reassigned-2d" || a == "--2d") {
            opts.reassigned_2d = true;
        } else if (a == "--no-reassigned-2d" || a == "--smooth") {
            opts.reassigned_2d = false;
        } else if (a == "--bpo" || a == "--wavelet-bpo") {
            const auto* v = need_val("--bpo");
            uint32_t bpo = 0;
            if (!v || !parse_uint_flag("--bpo", *v, bpo)) return 2;
            if (bpo != 48u && bpo != 72u && bpo != 96u) {
                std::cerr << "Error: --bpo must be one of 48, 72, or 96.\n";
                return 2;
            }
            opts.wavelet_bins_per_octave = bpo;
        } else if (a == "--wavelet-q") {
            const auto* v = need_val("--wavelet-q");
            if (!v || !parse_float_flag("--wavelet-q", *v, opts.wavelet_q)) return 2;
            if (opts.wavelet_q <= 0.0f) {
                std::cerr << "Error: --wavelet-q must be positive.\n";
                return 2;
            }
        } else if (a == "--vqt-gamma") {
            const auto* v = need_val("--vqt-gamma");
            if (!v || !parse_float_flag("--vqt-gamma", *v, opts.wavelet_vqt_gamma)) return 2;
            if (opts.wavelet_vqt_gamma < 0.0f) {
                std::cerr << "Error: --vqt-gamma must be non-negative.\n";
                return 2;
            }
        } else if (a == "--cpu") {
            opts.force_cpu = true;
        } else if (a == "--scale") {
            const auto* v = need_val("--scale");
            if (!v) return 2;
            if (*v == "mel") opts.freq_scale = FreqScale::Mel;
            else if (*v == "linear" || *v == "lin") opts.freq_scale = FreqScale::Linear;
            else if (*v == "log") opts.freq_scale = FreqScale::Log;
            else { std::cerr << "Error: unknown --scale '" << *v << "'\n"; return 2; }
        } else if (a == "--palette") {
            const auto* v = need_val("--palette");
            if (!v) return 2;
            opts.palette = *v;
        } else if (a == "--channel") {
            const auto* v = need_val("--channel");
            if (!v) return 2;
            if (*v == "mono" || *v == "mono_mix") opts.channel_mode = ChannelMode::MonoMix;
            else if (*v == "stereo_pan" || *v == "pan") opts.channel_mode = ChannelMode::StereoPan;
            else if (*v == "mid") opts.channel_mode = ChannelMode::Mid;
            else if (*v == "side") opts.channel_mode = ChannelMode::Side;
            else if (*v == "left" || *v == "l") opts.channel_mode = ChannelMode::Left;
            else if (*v == "right" || *v == "r") opts.channel_mode = ChannelMode::Right;
            else { std::cerr << "Error: unknown --channel '" << *v << "'\n"; return 2; }
        } else if (a == "--width") {
            const auto* v = need_val("--width");
            if (!v || !parse_uint_flag("--width", *v, opts.width, 1u)) return 2;
        } else if (a == "--height") {
            const auto* v = need_val("--height");
            if (!v || !parse_uint_flag("--height", *v, opts.height, 1u)) return 2;
        } else if (a == "--floor") {
            const auto* v = need_val("--floor");
            if (!v || !parse_double_flag("--floor", *v, opts.floor_db)) return 2;
        } else if (a == "--ceiling") {
            const auto* v = need_val("--ceiling");
            if (!v || !parse_double_flag("--ceiling", *v, opts.ceiling_db)) return 2;
        } else if (a == "--gamma") {
            const auto* v = need_val("--gamma");
            if (!v || !parse_double_flag("--gamma", *v, opts.gamma)) return 2;
            if (opts.gamma <= 0.0) {
                std::cerr << "Error: --gamma must be greater than 0.\n";
                return 2;
            }
        } else if (a == "--start") {
            const auto* v = need_val("--start");
            if (!v || !parse_double_flag("--start", *v, opts.start_sec)) return 2;
            if (opts.start_sec < 0.0) {
                std::cerr << "Error: --start must be non-negative.\n";
                return 2;
            }
        } else if (a == "--end") {
            const auto* v = need_val("--end");
            if (!v || !parse_double_flag("--end", *v, opts.end_sec)) return 2;
            if (opts.end_sec < 0.0) {
                std::cerr << "Error: --end must be non-negative.\n";
                return 2;
            }
        } else if (a == "--fmin") {
            const auto* v = need_val("--fmin");
            if (!v || !parse_double_flag("--fmin", *v, opts.fmin_hz)) return 2;
            if (opts.fmin_hz < 0.0) {
                std::cerr << "Error: --fmin must be non-negative.\n";
                return 2;
            }
        } else if (a == "--fmax") {
            const auto* v = need_val("--fmax");
            if (!v || !parse_double_flag("--fmax", *v, opts.fmax_hz)) return 2;
            if (opts.fmax_hz <= 0.0) {
                std::cerr << "Error: --fmax must be greater than 0.\n";
                return 2;
            }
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

    if (opts.floor_db >= opts.ceiling_db) {
        std::cerr << "Error: --floor (" << opts.floor_db << ") must be less than --ceiling ("
                  << opts.ceiling_db << ").\n";
        return 2;
    }

    if (opts.gamma <= 0.0) {
        std::cerr << "Error: --gamma must be greater than 0.\n";
        return 2;
    }

    if (opts.input_path.empty() || opts.output_png_path.empty()) {
        std::cerr << "Error: render requires an input audio file and -o <out.png>.\n"
                  << "Example: tonemap render song.flac -o spectrogram.png\n";
        return 2;
    }

    Engine engine;
    const auto res = render_spectrogram_png(engine, opts);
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
            {"reassigned2d", res.reassigned_2d_used},
            {"backend", {
                {"kind", backend_kind_to_string(res.backend.kind)},
                {"device", res.backend.device_name},
                {"apiVersion", res.backend.api_version},
            }},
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
                  << ", " << res.backend.device_name
                  << ", " << (static_cast<double>(res.output_bytes) / 1024.0) << " KiB"
                  << ", " << res.elapsed_ms << " ms)\n";
    }
    return 0;
}

}  // namespace tonemap::cli
