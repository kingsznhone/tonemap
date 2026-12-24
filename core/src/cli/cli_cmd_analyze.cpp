#include "cli/cli_common.hpp"
#include "tonemap/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace tonemap::cli {

namespace {

using json = nlohmann::json;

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
    float mx = kDbMin;
    for (size_t k = b0; k <= b1; ++k) {
        if (spec[k] > mx) mx = spec[k];
    }
    return static_cast<double>(mx);
}

}  // namespace

int cmd_info_or_analyze(bool do_analyze, const std::vector<std::string>& args) {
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
        } else if (a == "-o" || a == "--output") {
            if (i + 1 >= args.size()) {
                std::cerr << "Error: option " << a << " requires a value.\n";
                return 2;
            }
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

    Engine engine;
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
            json clip_channels = json::array();
            const size_t clip_emit = std::min<size_t>(32, m->clipped_times_sec.size());
            for (size_t k = 0; k < clip_emit; ++k) {
                clip_times.push_back(round3(m->clipped_times_sec[k]));
                const uint8_t mask = (k < m->clipped_channel_masks.size()) ? m->clipped_channel_masks[k] : 0u;
                clip_channels.push_back(clip_mask_to_label(mask));
            }

            json channels_json = json::array();
            for (size_t ch = 0; ch < m->channel_metrics.size(); ++ch) {
                const auto& cm = m->channel_metrics[ch];
                std::string label;
                if (m->channel_metrics.size() == 1) label = "M";
                else if (m->channel_metrics.size() == 2) label = (ch == 0) ? "L" : "R";
                else label = "ch" + std::to_string(ch + 1);
                channels_json.push_back({
                    {"channel", label},
                    {"truePeakDbtp", round2(cm.true_peak_dbfs)},
                    {"samplePeakDbfs", round2(cm.sample_peak_dbfs)},
                    {"clippedSamples", cm.clipped_samples},
                });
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
                {"loudnessRangeLu", round2(m->loudness_range_lu)},
                {"maxShortTermLufs", round2(max_st_lufs)},
                {"truePeakDbtp", round2(m->true_peak_dbfs)},
                {"samplePeakDbfs", round2(m->sample_peak_dbfs)},
                {"drScore", round2(m->dr_score)},
                {"isFloatPcm", m->is_float_pcm},
                {"clippedSamples", m->clipped_samples},
                {"nonfiniteSamples", m->nonfinite_samples},
                {"clippedEvents", m->clipped_times_sec.size()},
                {"clippedTimesSec", clip_times},
                {"clippedChannels", clip_channels},
                {"channels", channels_json},
            };
            entry["authenticity"] = {
                {"verdict", to_string(a.verdict)},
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
                         << " | " << meta->bit_depth << (meta->is_float_pcm ? "-bit float" : "-bit")
                         << " | " << (meta->bitrate / 1000) << " kbps"
                         << " | " << meta->duration_sec << " s\n"
                         << "     Loudness (" << elapsed_ms << " ms): LUFS=" << m->integrated_lufs
                         << " | LRA=" << m->loudness_range_lu << " LU"
                         << " | MaxST=" << max_st_lufs
                         << " | TruePeak=" << m->true_peak_dbfs << " dBTP"
                         << " | SamplePeak=" << m->sample_peak_dbfs << " dBFS"
                         << " | DR=" << m->dr_score
                         << (m->is_float_pcm ? " | Over0dB=" : " | Clipped=") << m->clipped_samples
                         << " (" << m->clipped_times_sec.size() << " events)"
                         << (m->nonfinite_samples > 0 ? (" | RepairedNaN=" + std::to_string(m->nonfinite_samples)) : "")
                         << "\n";
                if (m->channel_metrics.size() >= 2) {
                    const auto& cl = m->channel_metrics[0];
                    const auto& cr = m->channel_metrics[1];
                    text_out << "     Channels: L=" << cl.true_peak_dbfs << " dBTP (" << cl.clipped_samples << " clip)"
                             << " | R=" << cr.true_peak_dbfs << " dBTP (" << cr.clipped_samples << " clip)\n";
                }
                text_out << "     Auth: verdict=" << to_string(a.verdict)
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
                         << " | " << meta->bit_depth << (meta->is_float_pcm ? "-bit float" : "-bit")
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

}  // namespace tonemap::cli
