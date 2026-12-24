#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "test_helpers.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace tonemap::test_helpers;

TEST_CASE("Variable-Q Morlet & SSWT (VQT) preserves 60 Hz calibration and sharpens low-end kick transients", "[dsp]") {
    // 1) Steady 60 Hz (-6.02 dBFS) sine: verify exact amplitude calibration under VQT (gamma = 12 & 20 Hz)
    //    for both Morlet CWT and SSWT synchrosqueezing
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vqt_sine_60hz.wav";
        write_test_wav_16bit(tmp, 48000, 2.5, 60.0);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        const float gammas[2] = {12.0f, 20.0f};
        for (float g_hz : gammas) {
            // Raw VQT Morlet
            {
                tonemap::SpectrogramConfig cfg{};
                cfg.transform_mode = tonemap::TransformMode::Wavelet;
                cfg.wavelet_q = 24.0f;
                cfg.wavelet_bins_per_octave = 48;
                cfg.wavelet_vqt_gamma = g_hz;
                auto conf = engine.configure(meta->doc_id, cfg);
                REQUIRE(conf.has_value());

                auto tile = engine.render_tile(meta->doc_id, conf->generation_id, 0, 0);
                REQUIRE(tile.status == tonemap::TileStatus::Ok);
                uint32_t w = 0, h = 0;
                std::memcpy(&w, tile.payload.data() + 8, 4);
                std::memcpy(&h, tile.payload.data() + 12, 4);
                const uint32_t mid_x = w / 2;

                uint32_t best_y = 0;
                float best_db = -160.0f;
                for (uint32_t y = 0; y < h; ++y) {
                    uint16_t q = 0;
                    std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
                    const float db = tonemap::decode_db(q);
                    if (db > best_db) {
                        best_db = db;
                        best_y = y;
                    }
                }
                const double f_min = conf->lod_levels[0].freq_min_hz;
                const double f_max = conf->lod_levels[0].freq_max_hz;
                const double peak_hz = f_min * std::pow(f_max / f_min, static_cast<double>(best_y) / static_cast<double>(h - 1));
                REQUIRE(peak_hz == Catch::Approx(60.0).margin(3.0));
                REQUIRE(best_db == Catch::Approx(-6.02f).margin(0.8f));
            }

            // Synchrosqueezed VQT (SSWT)
            {
                tonemap::SpectrogramConfig cfg{};
                cfg.transform_mode = tonemap::TransformMode::Reassigned;
                cfg.wavelet_q = 24.0f;
                cfg.wavelet_bins_per_octave = 48;
                cfg.wavelet_vqt_gamma = g_hz;
                auto conf = engine.configure(meta->doc_id, cfg);
                REQUIRE(conf.has_value());

                auto tile = engine.render_tile(meta->doc_id, conf->generation_id, 0, 0);
                REQUIRE(tile.status == tonemap::TileStatus::Ok);
                uint32_t w = 0, h = 0;
                std::memcpy(&w, tile.payload.data() + 8, 4);
                std::memcpy(&h, tile.payload.data() + 12, 4);
                const uint32_t mid_x = w / 2;

                uint32_t best_y = 0;
                float best_db = -160.0f;
                for (uint32_t y = 0; y < h; ++y) {
                    uint16_t q = 0;
                    std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
                    const float db = tonemap::decode_db(q);
                    if (db > best_db) {
                        best_db = db;
                        best_y = y;
                    }
                }
                double local_power = 0.0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const uint32_t yy = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(best_y) + dy, 0, static_cast<int>(h - 1)));
                    uint16_t q = 0;
                    std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(yy) * w + mid_x) * 2, 2);
                    local_power += std::pow(10.0, static_cast<double>(tonemap::decode_db(q)) / 10.0);
                }
                const double total_db = 10.0 * std::log10(std::max(local_power, 1e-16));
                REQUIRE(total_db == Catch::Approx(-6.02).margin(1.2));
            }
        }

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }

    // 2) Short 60 Hz kick burst at t = 1.0 s: VQT (gamma = 12 Hz) must decay dramatically faster
    //    at t = 1.15 s (150 ms off-center) than pure Constant-Q (gamma = 0 Hz)
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vqt_kick_burst.wav";
        write_test_wav_signal_16bit(tmp, 48000, 2.0, [](double t) {
            const double dt = t - 1.0;
            const double env = std::exp(-0.5 * (dt / 0.015) * (dt / 0.015));  // ~35 ms FWHM kick burst
            return 0.8 * env * std::sin(kTwoPi * 60.0 * t);
        });

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        auto measure_decay_db = [&](float gamma_hz) -> float {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Wavelet;
            cfg.wavelet_q = 24.0f;
            cfg.wavelet_bins_per_octave = 48;
            cfg.wavelet_vqt_gamma = gamma_hz;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const auto& info = conf->lod_levels[0];
            const double tile_dur = static_cast<double>(info.tile_width) * info.step_sec;
            auto sample_at = [&](double target_sec) -> float {
                const uint32_t tx = static_cast<uint32_t>(std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(target_sec / tile_dur)),
                    0, static_cast<int64_t>(info.num_tiles - 1u)));
                auto tile = engine.render_tile(meta->doc_id, conf->generation_id, 0, tx);
                REQUIRE(tile.status == tonemap::TileStatus::Ok);
                uint32_t w = 0, h = 0;
                double t0 = 0.0, step = 0.0;
                std::memcpy(&w, tile.payload.data() + 8, 4);
                std::memcpy(&h, tile.payload.data() + 12, 4);
                std::memcpy(&t0, tile.payload.data() + 16, 8);
                std::memcpy(&step, tile.payload.data() + 24, 8);
                const double row_f = std::log(60.0 / info.freq_min_hz) / std::log(info.freq_max_hz / info.freq_min_hz) * (h - 1);
                const uint32_t row60 = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(row_f)), 0, static_cast<int>(h - 1)));
                const uint32_t col = static_cast<uint32_t>(std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround((target_sec - t0) / step)),
                    0, static_cast<int64_t>(w - 1u)));
                uint16_t q = 0;
                std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(row60) * w + col) * 2, 2);
                return tonemap::decode_db(q);
            };
            return sample_at(1.0) - sample_at(1.15);
        };

        const float decay_cqt = measure_decay_db(0.0f);
        const float decay_vqt = measure_decay_db(12.0f);
        // VQT must suppress the 150 ms off-center smear by at least 20 dB more than Constant-Q!
        REQUIRE((decay_vqt - decay_cqt) > 20.0f);

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

TEST_CASE("2D time-frequency reassignment calibrates tones and sharpens impulses across STFT, Multi-Res, and Wavelet", "[dsp]") {
    // Config hash must differentiate reassigned_2d for TileLruCache isolation
    {
        tonemap::SpectrogramConfig c0{};
        tonemap::SpectrogramConfig c1 = c0;
        c1.reassigned_2d = true;
        REQUIRE(tonemap::hash_spectrogram_config(c0) != tonemap::hash_spectrogram_config(c1));
    }

    // 1) Steady 1000 Hz (-6.02 dBFS) sine: verify exact Parseval / target-row calibration
    //    across STFT 2D, 3-Band Multi-Res 2D, and VQT Wavelet 2D
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_2d_reassign_1khz.wav";
        write_test_wav_16bit(tmp, 48000, 1.5, 1000.0);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        const tonemap::TransformMode modes[3] = {
            tonemap::TransformMode::Stft,
            tonemap::TransformMode::MultiRes,
            tonemap::TransformMode::Reassigned,
        };
        for (auto mode : modes) {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = mode;
            cfg.window_size = 2048;
            cfg.zero_pad_factor = 1;
            cfg.overlap_ratio = 0.75f;
            cfg.reassigned_2d = true;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const auto& info = conf->lod_levels[fine_lod];
            const uint32_t mid_tx = info.num_tiles / 2u;

            auto tile = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, mid_tx);
            REQUIRE(tile.status == tonemap::TileStatus::Ok);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, tile.payload.data() + 8, 4);
            std::memcpy(&h, tile.payload.data() + 12, 4);
            REQUIRE(w > 16);
            const uint32_t mid_x = w / 2;

            uint32_t best_y = 0;
            float best_db = -160.0f;
            for (uint32_t y = 0; y < h; ++y) {
                uint16_t q = 0;
                std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
                const float db = tonemap::decode_db(q);
                if (db > best_db) {
                    best_db = db;
                    best_y = y;
                }
            }

            // Sum power in +/- 1 bin neighborhood around peak
            double local_power = 0.0;
            for (int dy = -1; dy <= 1; ++dy) {
                const uint32_t yy = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(best_y) + dy, 0, static_cast<int>(h - 1)));
                uint16_t q = 0;
                std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(yy) * w + mid_x) * 2, 2);
                local_power += std::pow(10.0, static_cast<double>(tonemap::decode_db(q)) / 10.0);
            }
            const double total_db = 10.0 * std::log10(std::max(local_power, 1e-16));
            REQUIRE(total_db == Catch::Approx(-6.02).margin(1.3));

            const double peak_hz = (info.freq_axis == tonemap::FreqAxisMapping::Log)
                ? (info.freq_min_hz * std::pow(info.freq_max_hz / info.freq_min_hz, static_cast<double>(best_y) / static_cast<double>(h - 1)))
                : (info.freq_axis == tonemap::FreqAxisMapping::Mel)
                    ? (700.0 * (std::pow(10.0, ((2595.0 * std::log10(1.0 + 24000.0 / 700.0)) * static_cast<double>(best_y) / static_cast<double>(h - 1)) / 2595.0) - 1.0))
                    : ((static_cast<double>(best_y) / static_cast<double>(h - 1)) * 24000.0);
            REQUIRE(peak_hz == Catch::Approx(1000.0).margin(30.0));
        }

        // Also verify RX-grade 8192 x 8x = 65536 FFT + 2D Reassignment outputs a compact 2048-row Mel tile
        // with exact 1 kHz (-6.02 dBFS) calibration and <= 2 MB tile size!
        {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Stft;
            cfg.window_size = 8192;
            cfg.zero_pad_factor = 8;
            cfg.overlap_ratio = 0.75f;
            cfg.reassigned_2d = true;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const auto& info = conf->lod_levels[fine_lod];
            REQUIRE(info.freq_axis == tonemap::FreqAxisMapping::Mel);
            REQUIRE(info.tile_height == tonemap::kCompactMelTileRows);

            auto tile = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, 0);
            REQUIRE(tile.status == tonemap::TileStatus::Ok);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, tile.payload.data() + 8, 4);
            std::memcpy(&h, tile.payload.data() + 12, 4);
            REQUIRE(h == tonemap::kCompactMelTileRows);
            const uint32_t mid_x = w / 2;

            uint32_t best_y = 0;
            float best_db = -160.0f;
            for (uint32_t y = 0; y < h; ++y) {
                uint16_t q = 0;
                std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
                const float db = tonemap::decode_db(q);
                if (db > best_db) {
                    best_db = db;
                    best_y = y;
                }
            }
            const double m_max = 2595.0 * std::log10(1.0 + 24000.0 / 700.0);
            const double peak_hz = 700.0 * (std::pow(10.0, (m_max * static_cast<double>(best_y) / static_cast<double>(h - 1)) / 2595.0) - 1.0);
            REQUIRE(peak_hz == Catch::Approx(1000.0).margin(15.0));
            // Fractional-bin bilinear scatter under peak-preserving Mel pooling splits energy across
            // two adjacent linear bins inside one Mel row (up to -1.7 dB at 0.33-bin offset).
            REQUIRE(best_db == Catch::Approx(-6.02f).margin(1.8f));
        }

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }

    // 2) Sharp impulse at t = 0.50 s: prove time-reassignment pulls energy INWARD (correct sign!)
    //    for both STFT 2D Reassignment and Wavelet VQT 2D Reassignment
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_2d_impulse.wav";
        constexpr uint32_t sr = 48000;
        constexpr uint32_t num_samples = sr;
        constexpr uint16_t channels = 2;
        constexpr uint16_t bps = 16;
        const uint32_t data_bytes = num_samples * channels * (bps / 8);
        {
            std::ofstream ofs(tmp, std::ios::binary);
            auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
            auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
            ofs.write("RIFF", 4); wu32(36 + data_bytes);
            ofs.write("WAVEfmt ", 8); wu32(16); wu16(1); wu16(channels);
            wu32(sr); wu32(sr * channels * (bps / 8)); wu16(channels * (bps / 8)); wu16(bps);
            ofs.write("data", 4); wu32(data_bytes);
            for (uint32_t i = 0; i < num_samples; ++i) {
                const int16_t s = (i == sr / 2) ? static_cast<int16_t>(30000) : static_cast<int16_t>(0);
                ofs.write(reinterpret_cast<const char*>(&s), 2);
                ofs.write(reinterpret_cast<const char*>(&s), 2);
            }
        }

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        // Compare Plain STFT vs 2D Reassigned STFT impulse drop from t = 0.50 s to t = 0.512 s (+12 ms)
        auto measure_stft_impulse_drop = [&](bool r2d) -> float {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Stft;
            cfg.window_size = 2048;  // 42.7 ms Hann
            cfg.overlap_ratio = 0.875f;  // step = 256 samples = 5.33 ms
            cfg.reassigned_2d = r2d;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const auto& info = conf->lod_levels[fine_lod];
            auto tile = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, 0);
            REQUIRE(tile.status == tonemap::TileStatus::Ok);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, tile.payload.data() + 8, 4);
            std::memcpy(&h, tile.payload.data() + 12, 4);
            const uint32_t row = h / 4;  // ~6 kHz broadband bin
            const uint32_t xc = static_cast<uint32_t>(std::lround(0.50 / info.step_sec));
            const uint32_t xo = static_cast<uint32_t>(std::lround(0.512 / info.step_sec));
            uint16_t qc = 0, qo = 0;
            std::memcpy(&qc, tile.payload.data() + 32 + (static_cast<size_t>(row) * w + xc) * 2, 2);
            std::memcpy(&qo, tile.payload.data() + 32 + (static_cast<size_t>(row) * w + xo) * 2, 2);
            return tonemap::decode_db(qc) - tonemap::decode_db(qo);
        };

        const float stft_plain_drop = measure_stft_impulse_drop(false);
        const float stft_2d_drop = measure_stft_impulse_drop(true);
        REQUIRE((stft_2d_drop - stft_plain_drop) > 8.0f);

        // Compare Wavelet 1D SSWT vs Wavelet 2D Reassigned impulse drop at 400 Hz (+18 ms off-center)
        auto measure_wavelet_impulse_drop = [&](bool r2d) -> float {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Reassigned;
            cfg.wavelet_q = 24.0f;
            cfg.wavelet_bins_per_octave = 48;
            cfg.wavelet_vqt_gamma = 12.0f;
            cfg.overlap_ratio = 0.875f;
            cfg.reassigned_2d = r2d;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const auto& info = conf->lod_levels[fine_lod];
            const double tile_dur = static_cast<double>(info.tile_width) * info.step_sec;
            const uint32_t tx_c = static_cast<uint32_t>(std::clamp<int64_t>(
                static_cast<int64_t>(std::floor(0.50 / tile_dur)), 0, static_cast<int64_t>(info.num_tiles - 1u)));
            const uint32_t tx_o = static_cast<uint32_t>(std::clamp<int64_t>(
                static_cast<int64_t>(std::floor(0.518 / tile_dur)), 0, static_cast<int64_t>(info.num_tiles - 1u)));

            auto sample_row_db = [&](uint32_t tx, double target_sec) -> float {
                auto tile = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, tx);
                REQUIRE(tile.status == tonemap::TileStatus::Ok);
                uint32_t w = 0, h = 0;
                double t0 = 0.0, step = 0.0;
                std::memcpy(&w, tile.payload.data() + 8, 4);
                std::memcpy(&h, tile.payload.data() + 12, 4);
                std::memcpy(&t0, tile.payload.data() + 16, 8);
                std::memcpy(&step, tile.payload.data() + 24, 8);
                const double row_f = std::log(400.0 / info.freq_min_hz) / std::log(info.freq_max_hz / info.freq_min_hz) * (h - 1);
                const uint32_t row = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(row_f)), 0, static_cast<int>(h - 1)));
                const uint32_t col = static_cast<uint32_t>(std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround((target_sec - t0) / step)), 0, static_cast<int64_t>(w - 1u)));
                uint16_t q = 0;
                std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(row) * w + col) * 2, 2);
                return tonemap::decode_db(q);
            };
            return sample_row_db(tx_c, 0.50) - sample_row_db(tx_o, 0.518);
        };

        const float wav_1d_drop = measure_wavelet_impulse_drop(false);
        const float wav_2d_drop = measure_wavelet_impulse_drop(true);
        REQUIRE((wav_2d_drop - wav_1d_drop) > 5.0f);

        // Verify Engine::set_active_viewport cancels skipped intermediate LOD tiles while preserving LOD 0
        {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Stft;
            cfg.adaptive_window = true;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            REQUIRE(conf->lod_levels.size() >= 3);

            const uint32_t target_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const uint32_t skipped_lod = 1u;
            engine.set_active_viewport(meta->doc_id, conf->generation_id, static_cast<int32_t>(target_lod), 0u, 2u);

            // Skipped intermediate LOD must immediately cancel
            auto skipped = engine.render_tile(meta->doc_id, conf->generation_id, skipped_lod, 0u);
            REQUIRE(skipped.status == tonemap::TileStatus::Cancelled);

            // Out-of-range tile_x at target_lod must also cancel
            if (conf->lod_levels[target_lod].num_tiles > 4u) {
                auto offscreen = engine.render_tile(meta->doc_id, conf->generation_id, target_lod, 4u);
                REQUIRE(offscreen.status == tonemap::TileStatus::Cancelled);
            }

            // LOD 0 overview and in-viewport target_lod tiles must succeed
            auto l0 = engine.render_tile(meta->doc_id, conf->generation_id, 0u, 0u);
            REQUIRE(l0.status == tonemap::TileStatus::Ok);
            auto cur = engine.render_tile(meta->doc_id, conf->generation_id, target_lod, 0u);
            REQUIRE(cur.status == tonemap::TileStatus::Ok);
        }

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

TEST_CASE("Wavelet Smooth, SSWT 1D, and 2D VQT Reassignment are seamless across tile boundaries at 96 kHz", "[dsp]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_wavelet_seam_96k.wav";
    // Well-separated tones across decimated mid-band (1 kHz) and octave-0 ultrasonic (32 kHz)
    write_test_wav_signal_16bit(tmp, 96000, 4.0, [](double t) {
        return 0.25 * std::sin(kTwoPi * 1000.0 * t) + 0.25 * std::sin(kTwoPi * 32000.0 * t);
    });

    tonemap::Engine engine;
    auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
    REQUIRE(meta.has_value());

    struct CaseSpec {
        tonemap::TransformMode mode;
        bool reassigned_2d;
    };
    const CaseSpec cases[] = {
        {tonemap::TransformMode::Wavelet, false},
        {tonemap::TransformMode::Reassigned, false},
        {tonemap::TransformMode::Reassigned, true},
    };

    for (const auto& cs : cases) {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = cs.mode;
        cfg.reassigned_2d = cs.reassigned_2d;
        cfg.wavelet_q = 24.0f;
        cfg.wavelet_bins_per_octave = 48;
        cfg.wavelet_vqt_gamma = 12.0f;
        cfg.overlap_ratio = 0.75f;
        auto conf = engine.configure(meta->doc_id, cfg);
        REQUIRE(conf.has_value());

        const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
        const auto& info = conf->lod_levels[fine_lod];
        // Verify close-zoom Wavelet step reaches <= 0.3 ms (matching Adaptive STFT close-zoom depth)
        REQUIRE(info.step_sec <= 0.0003);
        REQUIRE(info.num_tiles >= 4u);

        const uint32_t tx_a = info.num_tiles / 2u - 1u;
        const uint32_t tx_b = tx_a + 1u;
        auto t0 = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, tx_a);
        auto t1 = engine.render_tile(meta->doc_id, conf->generation_id, fine_lod, tx_b);
        REQUIRE(t0.status == tonemap::TileStatus::Ok);
        REQUIRE(t1.status == tonemap::TileStatus::Ok);

        uint32_t w0 = 0, h0 = 0, w1 = 0, h1 = 0;
        double start0 = 0.0, step0 = 0.0, start1 = 0.0, step1 = 0.0;
        std::memcpy(&w0, t0.payload.data() + 8, 4);
        std::memcpy(&h0, t0.payload.data() + 12, 4);
        std::memcpy(&start0, t0.payload.data() + 16, 8);
        std::memcpy(&step0, t0.payload.data() + 24, 8);
        std::memcpy(&w1, t1.payload.data() + 8, 4);
        std::memcpy(&h1, t1.payload.data() + 12, 4);
        std::memcpy(&start1, t1.payload.data() + 16, 8);
        std::memcpy(&step1, t1.payload.data() + 24, 8);
        REQUIRE(h0 == h1);
        REQUIRE(w0 == 512u);
        REQUIRE(w1 >= 2u);
        REQUIRE((start0 + static_cast<double>(w0) * step0) == Catch::Approx(start1).margin(1e-9));

        // On well-separated steady tones far from file boundaries, adjacent columns across the tile
        // boundary must match interior steady columns with near-zero discontinuity.
        auto read_db = [](const std::vector<uint8_t>& p, uint32_t w, uint32_t x, uint32_t row) {
            uint16_t q = 0;
            std::memcpy(&q, p.data() + 32 + (static_cast<size_t>(row) * w + x) * 2, 2);
            return tonemap::decode_db(q);
        };
        float max_seam_err_db = 0.0f;
        for (uint32_t y = 0; y < h0; ++y) {
            const float edge_right = read_db(t0.payload, w0, 511u, y);
            const float edge_left = read_db(t1.payload, w1, 0u, y);
            const float inner_left = read_db(t0.payload, w0, 510u, y);
            if (std::max({inner_left, edge_right, edge_left}) < -70.0f) continue;
            max_seam_err_db = std::max(max_seam_err_db, std::abs(edge_left - edge_right));
        }
        REQUIRE(max_seam_err_db < 0.2f);
    }

    REQUIRE(engine.close_document(meta->doc_id));
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Full-band dual-bounded VQT monotonically sharpens 96 kHz high-frequency harmonics via per-octave sr_oct", "[dsp]") {
    // Two close high-frequency harmonics (10.00 kHz and 10.35 kHz, 350 Hz apart) at 96 kHz.
    // Under pure CQT (Q=24, gamma=0), FWHM = 417 Hz > 350 Hz so the two tones smear together.
    // Increasing VQT aggressiveness (0 -> 6 -> 12 -> 20) must monotonically deepen the valley
    // between the two peaks, proving both monotonic high-end capping and per-octave sr_oct scaling.
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vqt_96k_dual_10k.wav";
    write_test_wav_signal_16bit(tmp, 96000, 0.5, [](double t) {
        return 0.35 * std::sin(kTwoPi * 10000.0 * t) + 0.35 * std::sin(kTwoPi * 10350.0 * t);
    });

    tonemap::Engine engine;
    auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
    REQUIRE(meta.has_value());

    auto measure_valley_depth_db = [&](float gamma_hz) -> float {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::Wavelet;
        cfg.wavelet_q = 24.0f;
        cfg.wavelet_bins_per_octave = 72;
        cfg.wavelet_vqt_gamma = gamma_hz;
        auto conf = engine.configure(meta->doc_id, cfg);
        REQUIRE(conf.has_value());
        const uint32_t lod = static_cast<uint32_t>(conf->lod_levels.size() - 1u);
        const auto& info = conf->lod_levels[lod];
        auto tile = engine.render_tile(meta->doc_id, conf->generation_id, lod, info.num_tiles / 2u);
        REQUIRE(tile.status == tonemap::TileStatus::Ok);
        uint32_t w = 0, h = 0;
        std::memcpy(&w, tile.payload.data() + 8, 4);
        std::memcpy(&h, tile.payload.data() + 12, 4);
        const uint32_t mid_x = w / 2u;

        auto row_for = [&](double hz) -> uint32_t {
            const double r = std::log(hz / info.freq_min_hz) / std::log(info.freq_max_hz / info.freq_min_hz) * (h - 1u);
            return static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(r)), 0, static_cast<int>(h - 1u)));
        };
        auto db_at = [&](uint32_t y) -> float {
            uint16_t q = 0;
            std::memcpy(&q, tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
            return tonemap::decode_db(q);
        };
        const uint32_t y1 = row_for(10000.0);
        const uint32_t y2 = row_for(10350.0);
        const uint32_t ymid = row_for(10173.5);
        const float peak_avg = 0.5f * (db_at(y1) + db_at(y2));
        return peak_avg - db_at(ymid);
    };

    const float d0 = measure_valley_depth_db(0.0f);
    const float d6 = measure_valley_depth_db(6.0f);
    const float d12 = measure_valley_depth_db(12.0f);
    const float d20 = measure_valley_depth_db(20.0f);
    INFO("10k/10.35k valley depths (dB): g0=" << d0 << " g6=" << d6 << " g12=" << d12 << " g20=" << d20);
    REQUIRE(d6 > d0 + 3.0f);
    REQUIRE(d12 > d6 + 2.0f);
    REQUIRE(d20 > d12 + 2.0f);

    REQUIRE(engine.close_document(meta->doc_id));
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}
