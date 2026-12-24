#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "test_helpers.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace tonemap::test_helpers;

TEST_CASE("STFT sine wave calibration across window functions", "[dsp]") {
    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kWindowSize = 4096;
    // Choose an exact bin-centered frequency near 1000 Hz so all windows peak cleanly at bin k
    const uint32_t target_bin = static_cast<uint32_t>(std::lround(1000.0 * kWindowSize / kSampleRate));
    const double exact_freq = static_cast<double>(target_bin) * static_cast<double>(kSampleRate) / static_cast<double>(kWindowSize);

    const auto sine_0db = make_sine(kSampleRate, exact_freq, 1.0, kWindowSize);
    const auto sine_m60db = make_sine(kSampleRate, exact_freq, 0.001, kWindowSize);

    const std::vector<tonemap::WindowFunction> windows = {
        tonemap::WindowFunction::Hann,
        tonemap::WindowFunction::Hamming,
        tonemap::WindowFunction::BlackmanHarris,
        tonemap::WindowFunction::Kaiser,
        tonemap::WindowFunction::FlatTop,
    };

    for (auto wf : windows) {
        tonemap::SpectrogramConfig cfg{};
        cfg.window_size = kWindowSize;
        cfg.zero_pad_factor = 1;
        cfg.window_fn = wf;
        cfg.kaiser_beta = 8.6f;

        const auto spec0 = tonemap::dsp::compute_spectrum_db(sine_0db.data(), sine_0db.size(), cfg);
        REQUIRE(spec0.size() == kWindowSize / 2 + 1);

        auto max_it0 = std::max_element(spec0.begin(), spec0.end());
        const uint32_t peak_bin0 = static_cast<uint32_t>(std::distance(spec0.begin(), max_it0));
        REQUIRE(std::abs(static_cast<int>(peak_bin0) - static_cast<int>(target_bin)) < 1);
        REQUIRE(*max_it0 == Catch::Approx(0.0f).margin(0.1f));

        const auto spec60 = tonemap::dsp::compute_spectrum_db(sine_m60db.data(), sine_m60db.size(), cfg);
        auto max_it60 = std::max_element(spec60.begin(), spec60.end());
        const uint32_t peak_bin60 = static_cast<uint32_t>(std::distance(spec60.begin(), max_it60));
        REQUIRE(std::abs(static_cast<int>(peak_bin60) - static_cast<int>(target_bin)) < 1);
        REQUIRE(*max_it60 == Catch::Approx(-60.0f).margin(0.1f));
    }
}

TEST_CASE("LOD pyramid scales cleanly from overview to finest hop", "[dsp]") {
    tonemap::SpectrogramConfig cfg{};
    cfg.window_size = 2048;
    cfg.overlap_ratio = 0.9375f;  // hop_min = 128

    // 4 minutes at 96 kHz = 23,040,000 samples
    const auto lods = tonemap::dsp::build_lod_pyramid(23040000, 96000, cfg);
    REQUIRE(lods.size() >= 4);
    REQUIRE(lods.front().num_tiles <= 4);
    REQUIRE(lods.front().tile_height == 1025);
    for (size_t i = 1; i < lods.size(); ++i) {
        REQUIRE(lods[i].step_sec == Catch::Approx(lods[i - 1].step_sec * 0.5).margin(1e-9));
    }
}

TEST_CASE("MultiRes keeps calibrated tone level across 750 Hz and 3 kHz crossovers", "[dsp][multires]") {
    constexpr uint32_t sr = 48000;
    constexpr double segment = 1.0;
    const std::array<double, 8> freqs = {500.0, 560.0, 750.0, 1000.0, 2250.0, 3000.0, 4000.0, 4500.0};
    const auto path = std::filesystem::temp_directory_path() / "tonemap_multires_crossover.wav";
    write_test_wav_signal_16bit(path, sr, segment * freqs.size(), [&](double t) {
        const size_t i = std::min(static_cast<size_t>(t / segment), freqs.size() - 1u);
        const double local_t = t - static_cast<double>(i) * segment;
        return 0.5 * std::sin(kTwoPi * freqs[i] * local_t);
    });
    tonemap::Engine engine;
    std::string err;
    auto meta = engine.open_document(path_to_utf8(path), &err, false);
    REQUIRE(meta.has_value());
    tonemap::SpectrogramConfig cfg{};
    cfg.transform_mode = tonemap::TransformMode::MultiRes;
    cfg.window_size = 4096;
    auto conf = engine.configure(meta->doc_id, cfg);
    REQUIRE(conf.has_value());
    for (size_t i = 0; i < freqs.size(); ++i) {
        const double target_time = static_cast<double>(i) * segment + 0.5;
        const auto& lod = conf->lod_levels[0];
        const uint32_t tile_x = static_cast<uint32_t>(target_time / (lod.tile_width * lod.step_sec));
        auto result = engine.render_tile(meta->doc_id, conf->generation_id, 0, tile_x);
        REQUIRE(result.status == tonemap::TileStatus::Ok);
        uint32_t width = 0, height = 0;
        std::memcpy(&width, result.payload.data() + 8, 4);
        std::memcpy(&height, result.payload.data() + 12, 4);
        double start_sec = 0.0, step_sec = 0.0;
        std::memcpy(&start_sec, result.payload.data() + 16, 8);
        std::memcpy(&step_sec, result.payload.data() + 24, 8);
        const auto column = std::clamp(
            std::llround((target_time - start_sec) / step_sec), 0LL, static_cast<long long>(width - 1u));
        const uint32_t x = static_cast<uint32_t>(column);
        const int expected_y = (lod.freq_axis == tonemap::FreqAxisMapping::Mel)
            ? static_cast<int>(std::lround(
                  (2595.0 * std::log10(1.0 + freqs[i] / 700.0)) /
                  (2595.0 * std::log10(1.0 + (sr * 0.5) / 700.0)) *
                  static_cast<double>(height - 1u)))
            : static_cast<int>(std::lround(freqs[i] * static_cast<double>(height - 1u) / (sr * 0.5)));
        float peak_db = -160.0f;
        for (int dy = -10; dy <= 10; ++dy) {
            const uint32_t y = static_cast<uint32_t>(std::clamp(expected_y + dy, 0, static_cast<int>(height - 1u)));
            uint16_t q = 0;
            std::memcpy(&q, result.payload.data() + 32 + (static_cast<size_t>(y) * width + x) * 2, 2);
            peak_db = std::max(peak_db, tonemap::decode_db(q));
        }
        INFO("tone frequency " << freqs[i] << " Hz measured " << peak_db << " dBFS");
        REQUIRE(peak_db == Catch::Approx(-6.02f).margin(1.5f));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST_CASE("STFT 128/32768 bounds and 3-band Multi-Res with zero-padding", "[dsp]") {
    // 128-point window with 93.75% overlap -> hop_min = 8 samples
    {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::Stft;
        cfg.window_size = 128;
        cfg.overlap_ratio = 0.9375f;
        const auto lods = tonemap::dsp::build_lod_pyramid(48000, 48000, cfg);
        REQUIRE(!lods.empty());
        REQUIRE(lods.back().freq_axis == tonemap::FreqAxisMapping::Linear);
        REQUIRE(lods.back().tile_height == 65u);
        REQUIRE(lods.back().step_sec == Catch::Approx(8.0 / 48000.0).margin(1e-9));
    }

    // 32768-point window with 8x pad (262144 FFT) -> projects on CPU to compact 2048-row Mel tile (never giant GPU texture!)
    {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::Stft;
        cfg.window_size = 32768;
        cfg.zero_pad_factor = 8;
        const auto lods = tonemap::dsp::build_lod_pyramid(192000, 192000, cfg);
        REQUIRE(!lods.empty());
        REQUIRE(lods.front().freq_axis == tonemap::FreqAxisMapping::Mel);
        REQUIRE(lods.front().tile_height == tonemap::kCompactMelTileRows);
    }

    // 3-band Multi-Res calibration across <750 Hz, 750-3 kHz, and >3 kHz + 8x zero-pad (65536 FFT) on compact Mel tiles
    struct BandCase {
        double freq_hz;
        const char* tag;
    };
    const BandCase cases[] = {
        {250.0, "low_250hz"},
        {1500.0, "mid_1500hz"},
        {6000.0, "high_6000hz"},
    };

    for (const auto& tc : cases) {
        const auto tmp = std::filesystem::temp_directory_path() / (std::string("tonemap_mr3_") + tc.tag + ".wav");
        write_test_wav_16bit(tmp, 48000, 1.5, tc.freq_hz);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        // Nominal W = 2048 with 2x zero-pad -> low band win=4096, fft=8192 -> compact 2048-row Mel tile
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::MultiRes;
        cfg.window_size = 2048;
        cfg.zero_pad_factor = 2;
        auto conf = engine.configure(meta->doc_id, cfg);
        REQUIRE(conf.has_value());
        REQUIRE(conf->lod_levels[0].freq_axis == tonemap::FreqAxisMapping::Mel);
        REQUIRE(conf->lod_levels[0].tile_height == tonemap::kCompactMelTileRows);

        auto tile = engine.render_tile(meta->doc_id, conf->generation_id, 0, 0);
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
        REQUIRE(peak_hz == Catch::Approx(tc.freq_hz).margin(25.0));
        REQUIRE(best_db == Catch::Approx(-6.02f).margin(0.8f));

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

TEST_CASE("Per-LOD adaptive STFT window sizing, bias tiers, and tile calibration", "[dsp]") {
    // 48 kHz Balanced: base = 4096 across span tiers (<3s /2, 3..20s 1x, >20s *2)
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 0.20, tonemap::AdaptiveBias::Balanced) == 2048u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 0.60, tonemap::AdaptiveBias::Balanced) == 2048u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 1.80, tonemap::AdaptiveBias::Balanced) == 2048u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 10.0, tonemap::AdaptiveBias::Balanced) == 4096u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 45.0, tonemap::AdaptiveBias::Balanced) == 8192u);

    // Bias adjustments: Transient (/2, reaches /4 = 1024 on close zoom) and Frequency (*2)
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 0.40, tonemap::AdaptiveBias::Transient) == 1024u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 10.0, tonemap::AdaptiveBias::Transient) == 2048u);
    REQUIRE(tonemap::adaptive_stft_window_size(48000, 10.0, tonemap::AdaptiveBias::Frequency) == 8192u);

    // Extreme clamping: 384 kHz + Frequency + >20s caps at 32768; 8 kHz + Transient + <3s yields 256
    REQUIRE(tonemap::adaptive_stft_window_size(384000, 60.0, tonemap::AdaptiveBias::Frequency) == 32768u);
    REQUIRE(tonemap::adaptive_stft_window_size(8000, 0.10, tonemap::AdaptiveBias::Transient) == 256u);

    // Config hash must differentiate adaptive flags and bias for TileLruCache isolation
    {
        tonemap::SpectrogramConfig c0{};
        tonemap::SpectrogramConfig c1 = c0;
        c1.adaptive_window = true;
        tonemap::SpectrogramConfig c2 = c1;
        c2.adaptive_bias = tonemap::AdaptiveBias::Transient;
        REQUIRE(tonemap::hash_spectrogram_config(c0) != tonemap::hash_spectrogram_config(c1));
        REQUIRE(tonemap::hash_spectrogram_config(c1) != tonemap::hash_spectrogram_config(c2));
    }

    // 4-minute 48 kHz pyramid with Per-LOD adaptive STFT: coarse LOD uses 8192, finest LOD converges at 2048 (/2)
    {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::Stft;
        cfg.adaptive_window = true;
        cfg.adaptive_bias = tonemap::AdaptiveBias::Balanced;
        cfg.overlap_ratio = 0.75f;
        const auto lods = tonemap::dsp::build_lod_pyramid(48000LL * 240LL, 48000, cfg);
        REQUIRE(lods.size() >= 8);
        REQUIRE(lods.front().window_size == 8192u);
        REQUIRE(lods.front().freq_axis == tonemap::FreqAxisMapping::Mel);
        REQUIRE(lods.front().tile_height == tonemap::kCompactMelTileRows);
        REQUIRE(lods.back().window_size == 2048u);
        REQUIRE(lods.back().freq_axis == tonemap::FreqAxisMapping::Linear);
        REQUIRE(lods.back().tile_height == 1025u);
        for (size_t i = 1; i < lods.size(); ++i) {
            REQUIRE(lods[i].window_size <= lods[i - 1].window_size);
            const uint32_t raw_bins = lods[i].window_size / 2u + 1u;
            const uint32_t expected_h = raw_bins > tonemap::kMaxNativeLinearBins ? tonemap::kCompactMelTileRows : raw_bins;
            REQUIRE(lods[i].tile_height == expected_h);
        }
    }

    // End-to-end Engine tile calibration at BOTH coarse LOD 0 and fine LOD_max in Adaptive + Multi-Res mode
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_adaptive_mr_1khz.wav";
        write_test_wav_16bit(tmp, 48000, 12.0, 1000.0);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
        REQUIRE(meta.has_value());

        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::MultiRes;
        cfg.adaptive_window = true;
        cfg.adaptive_bias = tonemap::AdaptiveBias::Balanced;
        auto conf = engine.configure(meta->doc_id, cfg);
        REQUIRE(conf.has_value());
        REQUIRE(conf->lod_levels.size() >= 4);
        REQUIRE(conf->lod_levels.front().window_size > conf->lod_levels.back().window_size);

        const uint32_t test_lods[2] = {0u, static_cast<uint32_t>(conf->lod_levels.size() - 1)};
        for (uint32_t lod : test_lods) {
            const auto& info = conf->lod_levels[lod];
            auto tile = engine.render_tile(meta->doc_id, conf->generation_id, lod, 0);
            REQUIRE(tile.status == tonemap::TileStatus::Ok);
            uint32_t w = 0, h = 0;
            std::memcpy(&w, tile.payload.data() + 8, 4);
            std::memcpy(&h, tile.payload.data() + 12, 4);
            REQUIRE(h == info.tile_height);
            REQUIRE(w > 8);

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
            const double peak_hz = (info.freq_axis == tonemap::FreqAxisMapping::Mel)
                ? (700.0 * (std::pow(10.0, ((2595.0 * std::log10(1.0 + 24000.0 / 700.0)) * static_cast<double>(best_y) / static_cast<double>(h - 1)) / 2595.0) - 1.0))
                : ((static_cast<double>(best_y) / static_cast<double>(h - 1)) * 24000.0);
            REQUIRE(peak_hz == Catch::Approx(1000.0).margin(50.0));
            REQUIRE(best_db == Catch::Approx(-6.02f).margin(1.0f));
        }

        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}
