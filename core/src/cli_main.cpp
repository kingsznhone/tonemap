#include "tonemap/engine.hpp"

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

int inspect_file(tonemap::Engine& engine, const std::string& utf8_path, bool run_metrics) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();

    std::string err;
    auto meta = engine.open_document(utf8_path, &err, false);
    if (!meta.has_value()) {
        std::cerr << "[FAIL] " << utf8_path << ": " << err << "\n";
        return 1;
    }

    const auto t_open = clock::now();

    // Render all LOD 0 tiles (overview)
    uint64_t lod0_bytes = 0;
    uint32_t lod0_tiles = 0;
    if (!meta->lod_levels.empty()) {
        const auto& l0 = meta->lod_levels[0];
        for (uint32_t tx = 0; tx < l0.num_tiles; ++tx) {
            auto tile = engine.render_tile(meta->doc_id, meta->initial_generation_id, 0, tx);
            if (tile.status != tonemap::TileStatus::Ok) {
                std::cerr << "[FAIL] LOD 0 tile " << tx << " failed\n";
                engine.close_document(meta->doc_id);
                return 1;
            }
            lod0_bytes += tile.payload.size();
            ++lod0_tiles;
        }
    }
    const auto t_lod0 = clock::now();

    // Render 1 tile at LOD_max (high-density zoom)
    const uint32_t max_lod = static_cast<uint32_t>(meta->lod_levels.size() > 0 ? meta->lod_levels.size() - 1 : 0);
    const auto t_zoom_start = clock::now();
    auto ztile = engine.render_tile(meta->doc_id, meta->initial_generation_id, max_lod, 0);
    const auto t_zoom_end = clock::now();

    const double open_ms = std::chrono::duration<double, std::milli>(t_open - t0).count();
    const double lod0_ms = std::chrono::duration<double, std::milli>(t_lod0 - t_open).count();
    const double zoom_ms = std::chrono::duration<double, std::milli>(t_zoom_end - t_zoom_start).count();

    std::cout << std::fixed << std::setprecision(2)
              << "[OK] " << utf8_path << "\n"
              << "     Codec: " << meta->codec
              << " | " << meta->sample_rate << " Hz"
              << " | " << meta->channels << " ch"
              << " | " << meta->bit_depth << "-bit"
              << " | " << (meta->bitrate / 1000) << " kbps"
              << " | " << meta->duration_sec << " s\n"
              << "     LODs: " << meta->lod_levels.size()
              << " | Open: " << open_ms << " ms"
              << " | LOD0 (" << lod0_tiles << " tiles, " << (lod0_bytes / 1024) << " KiB): " << lod0_ms << " ms"
              << " | LOD" << max_lod << " (1 tile, " << (ztile.payload.size() / 1024) << " KiB): " << zoom_ms << " ms\n";

    if (run_metrics) {
        const auto tm0 = clock::now();
        auto m = engine.compute_metrics_sync(meta->doc_id);
        const auto tm1 = clock::now();
        const double metrics_ms = std::chrono::duration<double, std::milli>(tm1 - tm0).count();
        if (m.has_value()) {
            const auto& a = m->authenticity;
            const char* v_str = "inconclusive";
            switch (a.verdict) {
                case tonemap::AuthenticityVerdict::VerifiedHiRes: v_str = "verified_hires"; break;
                case tonemap::AuthenticityVerdict::VerifiedLossless: v_str = "verified_lossless"; break;
                case tonemap::AuthenticityVerdict::SuspectUpsampled: v_str = "suspect_upsampled"; break;
                case tonemap::AuthenticityVerdict::SuspectTranscode: v_str = "suspect_transcode"; break;
                case tonemap::AuthenticityVerdict::SuspectPaddedBits: v_str = "suspect_padded_bits"; break;
                case tonemap::AuthenticityVerdict::LossyNative: v_str = "lossy_native"; break;
                case tonemap::AuthenticityVerdict::LowSampleRate: v_str = "low_sample_rate"; break;
                default: break;
            }
            std::cout << "     Metrics (" << metrics_ms << " ms): "
                      << "LUFS=" << m->integrated_lufs
                      << " | TruePeak=" << m->true_peak_dbfs << " dBFS"
                      << " | DR=" << m->dr_score
                      << " | Clipped=" << m->clipped_samples << "\n"
                      << "     Auth: verdict=" << v_str
                      << " | effBit=" << a.effective_bit_depth << "/" << a.reported_bit_depth
                      << " (padLSB=" << a.unused_lsb_bits << ")"
                      << " | bw=" << (a.bandwidth_hz / 1000.0) << " kHz"
                      << " | cutoff=" << (a.brickwall_cutoff_hz / 1000.0) << " kHz (drop=" << a.brickwall_drop_db << " dB)"
                      << " | ultra=" << a.ultrasonic_peak_db << " dBFS\n";
        }
    }

    engine.close_document(meta->doc_id);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    bool run_metrics = false;
    std::vector<std::string> targets;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--version" || arg == "-V") {
            std::cout << "Tonemap " << TONEMAP_VERSION_STRING << "\n";
            return 0;
        } else if (arg == "--metrics") {
            run_metrics = true;
        } else {
            targets.push_back(std::move(arg));
        }
    }

    if (targets.empty()) {
        std::cout << "Tonemap " << TONEMAP_VERSION_STRING << "\n"
                  << "Usage: tonemap-cli [--version] [--metrics] <audio-file-or-dir> [...]\n";
        return 0;
    }

    tonemap::Engine engine;
    int failures = 0;

    for (const auto& t : targets) {
        // std::filesystem::path(const char*) converts native locale (e.g. Windows ACP) to internal wide path,
        // and u8string() yields canonical UTF-8 for FFmpeg without needing platform headers.
        const std::filesystem::path p(t);
        if (std::filesystem::is_directory(p)) {
            for (const auto& entry : std::filesystem::directory_iterator(p)) {
                if (entry.is_regular_file()) {
                    const auto u8 = entry.path().u8string();
                    const std::string path_str(reinterpret_cast<const char*>(u8.data()), u8.size());
                    failures += inspect_file(engine, path_str, run_metrics);
                }
            }
        } else {
            const auto u8 = p.u8string();
            const std::string path_str(reinterpret_cast<const char*>(u8.data()), u8.size());
            failures += inspect_file(engine, path_str, run_metrics);
        }
    }

    return failures == 0 ? 0 : 1;
}
