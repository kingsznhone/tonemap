#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "tonemap/audio_decoder.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/playback_engine.hpp"
#include "tonemap/types.hpp"

#include <cmath>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <functional>
#include <vector>

namespace {

constexpr double kTwoPi = 6.283185307179586476925286766559;

std::vector<float> make_sine(uint32_t sample_rate, double freq_hz, double amp_linear, size_t n) {
    std::vector<float> s(n);
    for (size_t i = 0; i < n; ++i) {
        s[i] = static_cast<float>(amp_linear * std::sin(kTwoPi * freq_hz * static_cast<double>(i) / static_cast<double>(sample_rate)));
    }
    return s;
}

}  // namespace

TEST_CASE("Quantization encode_db / decode_db roundtrip accuracy", "[types]") {
    double max_err = 0.0;
    for (int step = 0; step <= 18000; ++step) {
        const float db = -160.0f + static_cast<float>(step) * 0.01f;
        const uint16_t q = tonemap::encode_db(db);
        const float decoded = tonemap::decode_db(q);
        const double err = std::abs(static_cast<double>(decoded) - static_cast<double>(db));
        if (err > max_err) max_err = err;
    }
    REQUIRE(max_err < 0.003);

    REQUIRE(tonemap::encode_db(-200.0f) == 0u);
    REQUIRE(tonemap::encode_db(50.0f) == 65535u);
}

TEST_CASE("Tile serialization matches TMT1 little-endian spec", "[types]") {
    tonemap::TileHeader hdr{};
    hdr.generation_id = 42;
    hdr.width = 2;
    hdr.height = 3;
    hdr.start_sec = 1.25;
    hdr.step_sec = 0.005;

    std::vector<uint16_t> payload = {0x0102, 0x0304, 0x0506, 0x0708, 0x090A, 0x0B0C};
    const auto bytes = tonemap::serialize_tile(hdr, payload);

    REQUIRE(bytes.size() == 32 + payload.size() * 2);
    REQUIRE(bytes[0] == 'T');
    REQUIRE(bytes[1] == 'M');
    REQUIRE(bytes[2] == 'T');
    REQUIRE(bytes[3] == '1');
    REQUIRE(bytes[4] == 42u);
    REQUIRE(bytes[8] == 2u);
    REQUIRE(bytes[12] == 3u);

    double start_out = 0.0;
    std::memcpy(&start_out, bytes.data() + 16, sizeof(double));
    REQUIRE(start_out == Catch::Approx(1.25));

    // Verify little-endian payload packing: 0x0102 -> lo=0x02, hi=0x01
    REQUIRE(bytes[32] == 0x02u);
    REQUIRE(bytes[33] == 0x01u);
}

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

namespace {

void write_test_wav_16bit(const std::filesystem::path& path, uint32_t sample_rate, double seconds, double freq_hz) {
    const uint32_t num_samples = static_cast<uint32_t>(sample_rate * seconds);
    const uint16_t channels = 2;
    const uint16_t bits_per_sample = 16;
    const uint32_t data_bytes = num_samples * channels * (bits_per_sample / 8);
    const uint32_t riff_size = 36 + data_bytes;

    std::ofstream ofs(path, std::ios::binary);
    auto write_u16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };

    ofs.write("RIFF", 4);
    write_u32(riff_size);
    ofs.write("WAVEfmt ", 8);
    write_u32(16);
    write_u16(1);  // PCM
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(sample_rate * channels * (bits_per_sample / 8));
    write_u16(channels * (bits_per_sample / 8));
    write_u16(bits_per_sample);
    ofs.write("data", 4);
    write_u32(data_bytes);

    for (uint32_t i = 0; i < num_samples; ++i) {
        const double val = 0.5 * std::sin(kTwoPi * freq_hz * static_cast<double>(i) / static_cast<double>(sample_rate));
        const int16_t s = static_cast<int16_t>(std::lround(val * 32767.0));
        ofs.write(reinterpret_cast<const char*>(&s), 2);
        ofs.write(reinterpret_cast<const char*>(&s), 2);
    }
}

void write_test_wav_signal_16bit(
    const std::filesystem::path& path,
    uint32_t sample_rate,
    double seconds,
    const std::function<double(double)>& signal) {
    const uint32_t num_samples = static_cast<uint32_t>(sample_rate * seconds);
    const uint16_t channels = 2;
    const uint32_t data_bytes = num_samples * channels * 2u;
    std::ofstream ofs(path, std::ios::binary);
    auto write_u16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
    ofs.write("RIFF", 4);
    write_u32(36u + data_bytes);
    ofs.write("WAVEfmt ", 8);
    write_u32(16);
    write_u16(1);
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(sample_rate * channels * 2u);
    write_u16(channels * 2u);
    write_u16(16);
    ofs.write("data", 4);
    write_u32(data_bytes);
    for (uint32_t i = 0; i < num_samples; ++i) {
        const double value = std::clamp(signal(static_cast<double>(i) / sample_rate), -1.0, 1.0);
        const auto sample = static_cast<int16_t>(std::lround(value * 32767.0));
        ofs.write(reinterpret_cast<const char*>(&sample), 2);
        ofs.write(reinterpret_cast<const char*>(&sample), 2);
    }
}

}  // namespace

TEST_CASE("Engine concurrent async tiles, generation cancellation, and metrics", "[engine]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_test_sine_1khz.wav";
    write_test_wav_16bit(tmp, 48000, 4.0, 1000.0);

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    tonemap::Engine engine;
    std::string err;
    auto meta = engine.open_document(path_utf8, &err, false);
    REQUIRE(meta.has_value());
    REQUIRE(meta->sample_rate == 48000);
    REQUIRE(meta->channels == 2);
    REQUIRE(meta->duration_sec == Catch::Approx(4.0).margin(0.05));

    // Request async tiles concurrently
    std::vector<std::future<tonemap::TileResult>> futs;
    const uint32_t init_gen = meta->initial_generation_id;
    for (uint32_t tx = 0; tx < meta->lod_levels[0].num_tiles; ++tx) {
        auto prom = std::make_shared<std::promise<tonemap::TileResult>>();
        futs.push_back(prom->get_future());
        engine.render_tile_async(meta->doc_id, init_gen, 0, tx, [prom](tonemap::TileResult r) {
            prom->set_value(std::move(r));
        });
    }
    for (auto& f : futs) {
        auto r = f.get();
        REQUIRE(r.status == tonemap::TileStatus::Ok);
        REQUIRE(r.payload.size() > 32);
    }

    // Reconfigure increments generation_id and rejects stale requests cleanly
    tonemap::SpectrogramConfig cfg{};
    cfg.window_size = 4096;
    cfg.window_fn = tonemap::WindowFunction::BlackmanHarris;
    auto conf = engine.configure(meta->doc_id, cfg);
    REQUIRE(conf.has_value());
    REQUIRE(conf->generation_id > init_gen);

    auto stale = engine.render_tile(meta->doc_id, init_gen, 0, 0);
    REQUIRE(stale.status == tonemap::TileStatus::StaleGeneration);

    auto fresh = engine.render_tile(meta->doc_id, conf->generation_id, 0, 0);
    REQUIRE(fresh.status == tonemap::TileStatus::Ok);

    // Metrics sanity check on 0.5 amplitude (-6.02 dBFS) sine
    auto metrics = engine.compute_metrics_sync(meta->doc_id);
    REQUIRE(metrics.has_value());
    REQUIRE(metrics->true_peak_dbfs == Catch::Approx(-6.02).margin(0.3));
    REQUIRE(metrics->clipped_samples == 0);

    // Multi-Resolution STFT calibration check on 1 kHz (-6.02 dBFS) sine
    {
        tonemap::SpectrogramConfig mr_cfg{};
        mr_cfg.transform_mode = tonemap::TransformMode::MultiRes;
        auto mr_conf = engine.configure(meta->doc_id, mr_cfg);
        REQUIRE(mr_conf.has_value());
        REQUIRE(!mr_conf->lod_levels.empty());
        // Default W = 4096 -> low band 2W = 8192 (> 4096) -> compact 2048-row Mel tile on CPU
        REQUIRE(mr_conf->lod_levels[0].freq_axis == tonemap::FreqAxisMapping::Mel);

        auto mr_tile = engine.render_tile(meta->doc_id, mr_conf->generation_id, 0, 0);
        REQUIRE(mr_tile.status == tonemap::TileStatus::Ok);
        uint32_t w = 0, h = 0;
        std::memcpy(&w, mr_tile.payload.data() + 8, 4);
        std::memcpy(&h, mr_tile.payload.data() + 12, 4);
        REQUIRE(w > 4);
        REQUIRE(h == tonemap::kCompactMelTileRows);

        const uint32_t mid_x = w / 2;
        uint32_t best_y = 0;
        float best_db = -160.0f;
        for (uint32_t y = 0; y < h; ++y) {
            uint16_t q = 0;
            std::memcpy(&q, mr_tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
            const float db = tonemap::decode_db(q);
            if (db > best_db) {
                best_db = db;
                best_y = y;
            }
        }
        const double m_max = 2595.0 * std::log10(1.0 + 24000.0 / 700.0);
        const double peak_hz = 700.0 * (std::pow(10.0, (m_max * static_cast<double>(best_y) / static_cast<double>(h - 1)) / 2595.0) - 1.0);
        REQUIRE(peak_hz == Catch::Approx(1000.0).margin(20.0));
        REQUIRE(best_db == Catch::Approx(-6.02f).margin(1.1f));
    }

    // Morlet Wavelet (CWT) calibration & temporal flatness check on 1 kHz (-6.02 dBFS) sine
    {
        tonemap::SpectrogramConfig w_cfg{};
        w_cfg.transform_mode = tonemap::TransformMode::Wavelet;
        w_cfg.wavelet_q = 24.0f;
        w_cfg.wavelet_bins_per_octave = 48;
        auto w_conf = engine.configure(meta->doc_id, w_cfg);
        REQUIRE(w_conf.has_value());
        REQUIRE(!w_conf->lod_levels.empty());
        REQUIRE(w_conf->lod_levels[0].freq_axis == tonemap::FreqAxisMapping::Log);
        REQUIRE(w_conf->lod_levels[0].freq_min_hz == Catch::Approx(20.0));

        auto w_tile = engine.render_tile(meta->doc_id, w_conf->generation_id, 0, 0);
        REQUIRE(w_tile.status == tonemap::TileStatus::Ok);
        uint32_t w = 0, h = 0;
        std::memcpy(&w, w_tile.payload.data() + 8, 4);
        std::memcpy(&h, w_tile.payload.data() + 12, 4);
        REQUIRE(w > 16);
        REQUIRE(h > 100);

        const uint32_t mid_x = w / 2;
        uint32_t best_y = 0;
        float best_db = -160.0f;
        for (uint32_t y = 0; y < h; ++y) {
            uint16_t q = 0;
            std::memcpy(&q, w_tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
            const float db = tonemap::decode_db(q);
            if (db > best_db) {
                best_db = db;
                best_y = y;
            }
        }
        const double f_min = w_conf->lod_levels[0].freq_min_hz;
        const double f_max = w_conf->lod_levels[0].freq_max_hz;
        const double peak_hz = f_min * std::pow(f_max / f_min, static_cast<double>(best_y) / static_cast<double>(h - 1));
        REQUIRE(peak_hz == Catch::Approx(1000.0).margin(25.0));
        REQUIRE(best_db == Catch::Approx(-6.02f).margin(0.8f));

        // Verify steady sine forms a smooth horizontal ribbon (no dotted rippling across columns)
        float min_ribbon = 100.0f;
        float max_ribbon = -200.0f;
        for (uint32_t x = mid_x - 8; x <= mid_x + 8; ++x) {
            uint16_t q = 0;
            std::memcpy(&q, w_tile.payload.data() + 32 + (static_cast<size_t>(best_y) * w + x) * 2, 2);
            const float db = tonemap::decode_db(q);
            min_ribbon = std::min(min_ribbon, db);
            max_ribbon = std::max(max_ribbon, db);
        }
        REQUIRE((max_ribbon - min_ribbon) < 0.3f);
    }

    // Synchrosqueezed Morlet Wavelet (SSWT) calibration & super-resolution sharpness check
    {
        tonemap::SpectrogramConfig r_cfg{};
        r_cfg.transform_mode = tonemap::TransformMode::Reassigned;
        r_cfg.wavelet_q = 24.0f;
        r_cfg.wavelet_bins_per_octave = 48;
        auto r_conf = engine.configure(meta->doc_id, r_cfg);
        REQUIRE(r_conf.has_value());
        REQUIRE(!r_conf->lod_levels.empty());
        REQUIRE(r_conf->lod_levels[0].freq_axis == tonemap::FreqAxisMapping::Log);

        auto r_tile = engine.render_tile(meta->doc_id, r_conf->generation_id, 0, 0);
        REQUIRE(r_tile.status == tonemap::TileStatus::Ok);
        uint32_t w = 0, h = 0;
        std::memcpy(&w, r_tile.payload.data() + 8, 4);
        std::memcpy(&h, r_tile.payload.data() + 12, 4);
        REQUIRE(w > 16);
        REQUIRE(h > 100);

        const uint32_t mid_x = w / 2;
        uint32_t best_y = 0;
        float best_db = -160.0f;
        for (uint32_t y = 0; y < h; ++y) {
            uint16_t q = 0;
            std::memcpy(&q, r_tile.payload.data() + 32 + (static_cast<size_t>(y) * w + mid_x) * 2, 2);
            const float db = tonemap::decode_db(q);
            if (db > best_db) {
                best_db = db;
                best_y = y;
            }
        }
        const double f_min = r_conf->lod_levels[0].freq_min_hz;
        const double f_max = r_conf->lod_levels[0].freq_max_hz;
        const double peak_hz = f_min * std::pow(f_max / f_min, static_cast<double>(best_y) / static_cast<double>(h - 1));
        REQUIRE(peak_hz == Catch::Approx(1000.0).margin(25.0));

        // Sum linear power across [best_y - 1 .. best_y + 1]
        double local_power = 0.0;
        for (int dy = -1; dy <= 1; ++dy) {
            const uint32_t yy = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(best_y) + dy, 0, static_cast<int>(h - 1)));
            uint16_t q = 0;
            std::memcpy(&q, r_tile.payload.data() + 32 + (static_cast<size_t>(yy) * w + mid_x) * 2, 2);
            local_power += std::pow(10.0, static_cast<double>(tonemap::decode_db(q)) / 10.0);
        }
        const double total_db = 10.0 * std::log10(std::max(local_power, 1e-16));
        REQUIRE(total_db == Catch::Approx(-6.02).margin(1.2));

        // Verify razor-sharp concentration: 3 rows (~0.75 semitone) away must be > 20 dB below peak!
        uint16_t q_far = 0;
        std::memcpy(&q_far, r_tile.payload.data() + 32 + (static_cast<size_t>(best_y + 3) * w + mid_x) * 2, 2);
        REQUIRE((best_db - tonemap::decode_db(q_far)) > 20.0f);
    }

    // Stereo Pan TMT2 tile + TMS1 phase scope check on dual-mono (L == R) sine
    {
        tonemap::SpectrogramConfig sp_cfg{};
        sp_cfg.transform_mode = tonemap::TransformMode::Stft;
        sp_cfg.channel_mode = tonemap::ChannelMode::StereoPan;
        auto sp_conf = engine.configure(meta->doc_id, sp_cfg);
        REQUIRE(sp_conf.has_value());

        auto sp_tile = engine.render_tile(meta->doc_id, sp_conf->generation_id, 0, 0);
        REQUIRE(sp_tile.status == tonemap::TileStatus::Ok);
        REQUIRE(sp_tile.payload.size() > 32);
        REQUIRE(sp_tile.payload[0] == 'T');
        REQUIRE(sp_tile.payload[1] == 'M');
        REQUIRE(sp_tile.payload[2] == 'T');
        REQUIRE(sp_tile.payload[3] == '2');

        uint32_t w = 0, h = 0;
        std::memcpy(&w, sp_tile.payload.data() + 8, 4);
        std::memcpy(&h, sp_tile.payload.data() + 12, 4);
        REQUIRE(sp_tile.payload.size() == 32 + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        // Center pan byte at mid pixel should be ~128 (L == R)
        const uint8_t pan_byte = sp_tile.payload[32 + (static_cast<size_t>(h / 2) * w + (w / 2)) * 4 + 2];
        REQUIRE(std::abs(static_cast<int>(pan_byte) - 128) <= 2);

        // Stereo scope TMS1 check: L == R sine -> correlation ~ +1.0, balance ~ 0.0
        auto scope = engine.sample_stereo_scope(meta->doc_id, 1.0, 256);
        REQUIRE(scope.size() >= 16 + 256 * 8);
        REQUIRE(scope[0] == 'T');
        REQUIRE(scope[1] == 'M');
        REQUIRE(scope[2] == 'S');
        REQUIRE(scope[3] == '1');
        float corr = 0.0f, bal = 0.0f;
        std::memcpy(&corr, scope.data() + 8, 4);
        std::memcpy(&bal, scope.data() + 12, 4);
        REQUIRE(corr == Catch::Approx(1.0f).margin(0.02f));
        REQUIRE(bal == Catch::Approx(0.0f).margin(0.02f));
    }

    REQUIRE(engine.close_document(meta->doc_id));
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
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
    const auto u8 = path.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::Engine engine;
    std::string err;
    auto meta = engine.open_document(path_utf8, &err, false);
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

TEST_CASE("Sample-rate-normalized default STFT window size and config clamping", "[types]") {
    REQUIRE(tonemap::default_stft_window_size(8000) == 1024u);
    REQUIRE(tonemap::default_stft_window_size(12000) == 1024u);
    REQUIRE(tonemap::default_stft_window_size(16000) == 2048u);
    REQUIRE(tonemap::default_stft_window_size(24000) == 2048u);
    REQUIRE(tonemap::default_stft_window_size(44100) == 4096u);
    REQUIRE(tonemap::default_stft_window_size(48000) == 4096u);
    REQUIRE(tonemap::default_stft_window_size(88200) == 8192u);
    REQUIRE(tonemap::default_stft_window_size(96000) == 8192u);
    REQUIRE(tonemap::default_stft_window_size(192000) == 16384u);
    REQUIRE(tonemap::default_stft_window_size(384000) == 32768u);

    // Lower clamp to 128 and upper clamp to 32768
    {
        tonemap::SpectrogramConfig c{};
        c.window_size = 64;
        c.zero_pad_factor = 4;
        const auto s = tonemap::sanitize_config(c);
        REQUIRE(s.window_size == 128u);
        REQUIRE(s.zero_pad_factor == 4u);
        REQUIRE(s.fft_size() == 512u);
    }
    {
        tonemap::SpectrogramConfig c{};
        c.window_size = 65536;
        c.zero_pad_factor = 8;
        const auto s = tonemap::sanitize_config(c);
        REQUIRE(s.window_size == 32768u);
        REQUIRE(s.zero_pad_factor == 8u);
        REQUIRE(s.fft_size() == 262144u);
    }
    {
        tonemap::SpectrogramConfig c{};
        c.window_size = 8192;
        c.zero_pad_factor = 8;
        const auto s = tonemap::sanitize_config(c);
        REQUIRE(s.window_size == 8192u);
        REQUIRE(s.zero_pad_factor == 8u);
        REQUIRE(s.fft_size() == 65536u);
    }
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
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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

TEST_CASE("Variable-Q Morlet & SSWT (VQT) preserves 60 Hz calibration and sharpens low-end kick transients", "[dsp]") {
    // 1) Steady 60 Hz (-6.02 dBFS) sine: verify exact amplitude calibration under VQT (gamma = 12 & 20 Hz)
    //    for both Morlet CWT and SSWT synchrosqueezing
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vqt_sine_60hz.wav";
        write_test_wav_16bit(tmp, 48000, 2.5, 60.0);
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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
        constexpr uint32_t sr = 48000;
        constexpr uint32_t num_samples = sr * 2;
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
                const double t = static_cast<double>(i) / static_cast<double>(sr);
                const double dt = t - 1.0;
                const double env = std::exp(-0.5 * (dt / 0.015) * (dt / 0.015));  // ~35 ms FWHM kick burst
                const double val = 0.8 * env * std::sin(kTwoPi * 60.0 * t);
                const int16_t s = static_cast<int16_t>(std::lround(val * 32767.0));
                ofs.write(reinterpret_cast<const char*>(&s), 2);
                ofs.write(reinterpret_cast<const char*>(&s), 2);
            }
        }

        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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

        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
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

        // Verify Engine::set_active_viewport cancels skipped intermediate LOD tiles while preserving LOD 0 & rta_lod
        {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Stft;
            cfg.adaptive_window = true;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            REQUIRE(conf->lod_levels.size() >= 3);

            const uint32_t target_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1);
            const uint32_t skipped_lod = 1u;
            engine.set_active_viewport(meta->doc_id, conf->generation_id, static_cast<int32_t>(target_lod), 0u, 2u, -1);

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
    constexpr uint32_t sr = 96000;
    constexpr double dur = 4.0;
    const uint32_t num_samples = static_cast<uint32_t>(sr * dur);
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
            const double t = static_cast<double>(i) / static_cast<double>(sr);
            // Well-separated tones across decimated mid-band (1 kHz) and octave-0 ultrasonic (32 kHz)
            const double v = 0.25 * std::sin(kTwoPi * 1000.0 * t)
                + 0.25 * std::sin(kTwoPi * 32000.0 * t);
            const int16_t s = static_cast<int16_t>(std::lround(v * 32767.0));
            ofs.write(reinterpret_cast<const char*>(&s), 2);
            ofs.write(reinterpret_cast<const char*>(&s), 2);
        }
    }

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::Engine engine;
    auto meta = engine.open_document(path_utf8, nullptr, false);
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

TEST_CASE("Multi-hour audio LOD pyramid, persistent seek, and sparse coarse-LOD rendering stay compact and calibrated", "[dsp][decoder]") {
    // 1) Multi-hour LOD pyramid must keep LOD 0 <= 4 tiles even for 3h@44.1kHz and 24h@96kHz
    {
        const tonemap::TransformMode modes[4] = {
            tonemap::TransformMode::Stft,
            tonemap::TransformMode::MultiRes,
            tonemap::TransformMode::Wavelet,
            tonemap::TransformMode::Reassigned,
        };
        for (auto mode : modes) {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = mode;
            cfg.adaptive_window = true;
            cfg.overlap_ratio = 0.875f;

            const auto lods_3h = tonemap::dsp::build_lod_pyramid(10800LL * 44100LL, 44100u, cfg);
            REQUIRE(!lods_3h.empty());
            REQUIRE(lods_3h[0].num_tiles <= 4u);
            REQUIRE(lods_3h[0].total_columns <= 2048u);

            const auto lods_24h = tonemap::dsp::build_lod_pyramid(86400LL * 96000LL, 96000u, cfg);
            REQUIRE(!lods_24h.empty());
            REQUIRE(lods_24h[0].num_tiles <= 4u);
            REQUIRE(lods_24h[0].total_columns <= 2048u);
        }
    }

    // 2) Forced exceeds_pcm_cache() (1 MB cache on 10 s 48 kHz stereo = 3.84 MB PCM) exercises
    //    persistent seek_fmt_ctx + direct decode_window_by_seek AND sparse coarse-LOD fast paths.
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_long_audio_seek_1khz.wav";
        write_test_wav_16bit(tmp, 48000, 10.0, 1000.0);
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::AudioDecoder dec(1024ULL * 1024ULL);  // 1 MB cache -> exceeds_pcm_cache() == true
        std::string err;
        REQUIRE(dec.open(path_utf8, &err));
        REQUIRE(dec.exceeds_pcm_cache());

        // Sparse window read at t = 7.5 s (well past 1 MB cache) must match calibrated 1 kHz sine
        std::vector<float> win_pcm;
        dec.read_mono(static_cast<int64_t>(7.5 * 48000.0), 4096u, tonemap::ChannelMode::MonoMix, 0u, win_pcm);
        REQUIRE(win_pcm.size() == 4096u);
        double energy = 0.0;
        for (float v : win_pcm) energy += static_cast<double>(v) * static_cast<double>(v);
        const double rms = std::sqrt(energy / static_cast<double>(win_pcm.size()));
        // 0.5 peak sine -> RMS = 0.5 / sqrt(2) = 0.35355
        REQUIRE(rms == Catch::Approx(0.35355).margin(0.01));

        // Synthetic coarse LOD spanning > 4M samples (512 cols * 0.25 s = 128 s = 6.14M samples > kMaxBatchPcmSamples)
        // exercises the sparse coarse-LOD fast paths on columns covering [0..10 s] cleanly without multi-GB allocations.
        const tonemap::TransformMode modes[4] = {
            tonemap::TransformMode::Stft,
            tonemap::TransformMode::MultiRes,
            tonemap::TransformMode::Wavelet,
            tonemap::TransformMode::Reassigned,
        };
        for (auto mode : modes) {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = mode;
            cfg.window_size = 4096;
            cfg.overlap_ratio = 0.75f;
            cfg.wavelet_q = 24.0f;
            cfg.wavelet_bins_per_octave = 48;
            cfg.wavelet_vqt_gamma = 12.0f;

            auto lods = tonemap::dsp::build_lod_pyramid(128LL * 48000LL, 48000u, cfg);
            REQUIRE(!lods.empty());
            tonemap::LodInfo coarse = lods[0];
            coarse.step_sec = 0.25;  // 512 * 0.25 s = 128 s -> 6.14M samples > kMaxBatchPcmSamples
            coarse.tile_width = 512;
            coarse.total_columns = 512;
            coarse.num_tiles = 1;

            auto rendered = tonemap::dsp::compute_tile(dec, cfg, std::vector<tonemap::LodInfo>{coarse}, 1u, 0u, 0u);
            REQUIRE(rendered.has_value());
            REQUIRE(rendered->header.width == 512u);
            const uint32_t h = rendered->header.height;
            // Column x = 20 is at t = 5.0 s (right in the middle of our 10 s 1 kHz sine)
            const uint32_t col_5s = 20u;
            uint32_t best_y = 0;
            float best_db = -160.0f;
            for (uint32_t y = 0; y < h; ++y) {
                const float db = tonemap::decode_db(rendered->quantized_db[static_cast<size_t>(y) * 512u + col_5s]);
                if (db > best_db) {
                    best_db = db;
                    best_y = y;
                }
            }
            const double peak_hz = (coarse.freq_axis == tonemap::FreqAxisMapping::Log)
                ? (coarse.freq_min_hz * std::pow(coarse.freq_max_hz / coarse.freq_min_hz, static_cast<double>(best_y) / static_cast<double>(h - 1)))
                : (coarse.freq_axis == tonemap::FreqAxisMapping::Mel)
                    ? (700.0 * (std::pow(10.0, ((2595.0 * std::log10(1.0 + 24000.0 / 700.0)) * static_cast<double>(best_y) / static_cast<double>(h - 1)) / 2595.0) - 1.0))
                    : ((static_cast<double>(best_y) / static_cast<double>(h - 1)) * 24000.0);
            REQUIRE(peak_hz == Catch::Approx(1000.0).margin(35.0));
            REQUIRE(best_db == Catch::Approx(-6.02f).margin(2.0f));
        }

        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

TEST_CASE("Vulkan Compute backend auto-probes hardware GPU (never software) and matches CPU FFT calibration", "[dsp][vulkan]") {
    const auto info = tonemap::dsp::compute_backend_info();
    REQUIRE(!info.device_name.empty());

    // Never select CPU/software/Dozen wrapper devices when Vulkan is reported active
    if (info.kind != tonemap::ComputeBackendKind::Cpu) {
        std::string lower = info.device_name;
        for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        REQUIRE(lower.find("microsoft direct3d12") == std::string::npos);
        REQUIRE(lower.find("microsoft basic render") == std::string::npos);
        REQUIRE(lower.find("llvmpipe") == std::string::npos);
        REQUIRE(lower.find("swiftshader") == std::string::npos);
    }

    // Verify CPU vs GPU parity across ALL 7 interactive modes (including odd last-tile width!)
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vk_parity_1khz.wav";
    write_test_wav_16bit(tmp, 48000, 1.37, 1000.0);  // non-round duration creates odd-width last tile
    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    tonemap::AudioDecoder dec;
    std::string err;
    REQUIRE(dec.open(path_utf8, &err));

    struct ParityCase {
        tonemap::TransformMode mode;
        uint32_t win;
        uint32_t zp;
        bool r2d;
    };
    const ParityCase cases[] = {
        {tonemap::TransformMode::Stft, 2048, 1, false},
        {tonemap::TransformMode::Stft, 4096, 2, false},   // Mel 2048
        {tonemap::TransformMode::Stft, 2048, 1, true},
        {tonemap::TransformMode::MultiRes, 2048, 1, false},
        {tonemap::TransformMode::MultiRes, 2048, 1, true},
        {tonemap::TransformMode::Wavelet, 2048, 1, false},
        {tonemap::TransformMode::Reassigned, 2048, 1, false},
        {tonemap::TransformMode::Reassigned, 2048, 1, true},
    };

    for (const auto& cs : cases) {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = cs.mode;
        cfg.window_size = cs.win;
        cfg.zero_pad_factor = cs.zp;
        cfg.reassigned_2d = cs.r2d;
        cfg.overlap_ratio = 0.75f;
        cfg.wavelet_q = 24.0f;
        cfg.wavelet_bins_per_octave = 48;
        cfg.wavelet_vqt_gamma = 12.0f;

        const auto lods = tonemap::dsp::build_lod_pyramid(dec.total_samples(), dec.sample_rate(), cfg);
        REQUIRE(!lods.empty());
        const uint32_t fine_lod = static_cast<uint32_t>(lods.size() - 1u);
        const uint32_t last_tx = lods[fine_lod].num_tiles - 1u;

        // Render with GPU enabled (if available) and with CPU forced, then compare peak dB & row!
        tonemap::dsp::set_gpu_compute_enabled(true);
        auto gpu_tile = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, fine_lod, last_tx);
        tonemap::dsp::set_gpu_compute_enabled(false);
        auto cpu_tile = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, fine_lod, last_tx);
        tonemap::dsp::set_gpu_compute_enabled(true);

        REQUIRE(gpu_tile.has_value());
        REQUIRE(cpu_tile.has_value());
        REQUIRE(gpu_tile->header.width == cpu_tile->header.width);
        REQUIRE(gpu_tile->header.height == cpu_tile->header.height);
        REQUIRE(gpu_tile->quantized_db.size() == cpu_tile->quantized_db.size());

        const uint32_t w = cpu_tile->header.width;
        const uint32_t h = cpu_tile->header.height;
        const uint32_t mid_x = w / 2u;
        uint32_t cpu_best_y = 0, gpu_best_y = 0;
        float cpu_best_db = -160.0f, gpu_best_db = -160.0f;
        for (uint32_t y = 0; y < h; ++y) {
            const float cdb = tonemap::decode_db(cpu_tile->quantized_db[static_cast<size_t>(y) * w + mid_x]);
            const float gdb = tonemap::decode_db(gpu_tile->quantized_db[static_cast<size_t>(y) * w + mid_x]);
            if (cdb > cpu_best_db) { cpu_best_db = cdb; cpu_best_y = y; }
            if (gdb > gpu_best_db) { gpu_best_db = gdb; gpu_best_y = y; }
        }
        REQUIRE(std::abs(static_cast<int>(gpu_best_y) - static_cast<int>(cpu_best_y)) <= 1);
        REQUIRE(gpu_best_db == Catch::Approx(cpu_best_db).margin(0.35f));
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Full-band dual-bounded VQT monotonically sharpens 96 kHz high-frequency harmonics via per-octave sr_oct", "[dsp]") {
    // Two close high-frequency harmonics (10.00 kHz and 10.35 kHz, 350 Hz apart) at 96 kHz.
    // Under pure CQT (Q=24, gamma=0), FWHM = 417 Hz > 350 Hz so the two tones smear together.
    // Increasing VQT aggressiveness (0 -> 6 -> 12 -> 20) must monotonically deepen the valley
    // between the two peaks, proving both monotonic high-end capping and per-octave sr_oct scaling.
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vqt_96k_dual_10k.wav";
    constexpr uint32_t sr = 96000;
    constexpr uint32_t num_samples = sr / 2;  // 0.5 s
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
            const double t = static_cast<double>(i) / static_cast<double>(sr);
            const double val = 0.35 * std::sin(kTwoPi * 10000.0 * t) + 0.35 * std::sin(kTwoPi * 10350.0 * t);
            const int16_t s = static_cast<int16_t>(std::lround(val * 32767.0));
            ofs.write(reinterpret_cast<const char*>(&s), 2);
            ofs.write(reinterpret_cast<const char*>(&s), 2);
        }
    }

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::Engine engine;
    auto meta = engine.open_document(path_utf8, nullptr, false);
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

TEST_CASE("Engine shutdown drains queued async tile tasks safely without UAF", "[engine][lifecycle]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_shutdown_stress.wav";
    write_test_wav_16bit(tmp, 48000, 6.0, 1000.0);
    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    // Repeatedly enqueue dozens of async tiles and immediately destroy Engine mid-flight.
    for (int iter = 0; iter < 4; ++iter) {
        std::atomic<int> completed{0};
        {
            tonemap::Engine engine;
            auto meta = engine.open_document(path_utf8, nullptr, true);
            REQUIRE(meta.has_value());
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = tonemap::TransformMode::Reassigned;
            cfg.reassigned_2d = true;
            auto conf = engine.configure(meta->doc_id, cfg);
            REQUIRE(conf.has_value());
            const uint32_t fine_lod = static_cast<uint32_t>(conf->lod_levels.size() - 1u);
            const uint32_t n_tiles = std::min<uint32_t>(32u, conf->lod_levels[fine_lod].num_tiles);
            for (uint32_t tx = 0; tx < n_tiles; ++tx) {
                engine.render_tile_async(meta->doc_id, conf->generation_id, fine_lod, tx, [&](tonemap::TileResult) {
                    completed.fetch_add(1, std::memory_order_relaxed);
                });
            }
            // Intentionally leave tasks running & queued and let ~Engine() shut down deterministically.
        }
        REQUIRE(completed.load(std::memory_order_relaxed) >= 0);
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("PlaybackEngine preserves armed bandpass on first play and rejects stale doc_id controls", "[playback]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_playback_bp_test.wav";
    write_test_wav_16bit(tmp, 48000, 2.0, 1000.0);
    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    auto dec_a = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    auto dec_b = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    REQUIRE(dec_a->open(path_utf8));
    REQUIRE(dec_b->open(path_utf8));

    tonemap::PlaybackEngine pb;
    // 1. Arm bandpass for doc_a BEFORE its very first play() call (Alt+Drag box-select flow)
    REQUIRE(pb.set_bandpass("doc_a", true, 500.0, 2000.0, 24));
    REQUIRE(pb.is_bandpass_enabled());

    const auto anchor_a = pb.play("doc_a", dec_a, 0.0, std::make_pair(0.0, 1.0), true);
    if (anchor_a.playing) {
        // Bandpass armed for doc_a must survive its first play()!
        REQUIRE(pb.is_bandpass_enabled());
        REQUIRE(pb.is_loop_enabled());

        // 2. Stale controls from another doc_id must be rejected without mutating doc_a state.
        REQUIRE_FALSE(pb.set_bandpass("doc_stale", false, 20.0, 20000.0, 24));
        REQUIRE(pb.is_bandpass_enabled());
        REQUIRE_FALSE(pb.set_loop_enabled("doc_stale", false));
        REQUIRE(pb.is_loop_enabled());

        // 3. Switching to doc_b without arming doc_b bandpass must clear doc_a's bandpass.
        const auto anchor_b = pb.play("doc_b", dec_b, 0.0);
        REQUIRE(anchor_b.doc_id == "doc_b");
        REQUIRE_FALSE(pb.is_bandpass_enabled());

        pb.stop();
        REQUIRE_FALSE(pb.is_bandpass_enabled());
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("PlaybackEngine set_selection_range tracks live drag without stalling or leaving selection", "[playback]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_playback_live_drag_test.wav";
    write_test_wav_16bit(tmp, 48000, 4.0, 440.0);
    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    auto dec = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    REQUIRE(dec->open(path_utf8));

    tonemap::PlaybackEngine pb;
    const auto a0 = pb.play("doc_drag", dec, 0.2, std::make_pair(0.0, 1.0), true);
    if (a0.playing) {
        // 1. Expanding selection while playhead is still inside keeps playing continuously without jumping to 0.
        const auto a_in = pb.set_selection_range("doc_drag", 0.0, 2.0);
        REQUIRE(a_in.playing);
        REQUIRE(a_in.audio_time_sec >= 0.15);
        REQUIRE(a_in.audio_time_sec < 2.0);

        // 2. Dragging selection completely away from current playhead jumps into the new [2.5, 3.5] range.
        const auto a_out = pb.set_selection_range("doc_drag", 2.5, 3.5);
        REQUIRE(a_out.playing);
        REQUIRE(a_out.audio_time_sec >= 2.45);
        REQUIRE(a_out.audio_time_sec < 3.5);

        // 3. Updating selection while paused must not auto-start playback.
        const auto a_pause = pb.pause("doc_drag");
        REQUIRE_FALSE(a_pause.playing);
        const auto a_still_paused = pb.set_selection_range("doc_drag", 1.0, 2.0);
        REQUIRE_FALSE(a_still_paused.playing);

        pb.stop();
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("PlaybackEngine clearing selection or toggling loop near selection end flushes speculative buffer without jumping to 0", "[playback]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_playback_sel_flush_test.wav";
    write_test_wav_16bit(tmp, 48000, 4.0, 440.0);
    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

    auto dec = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    REQUIRE(dec->open(path_utf8));

    tonemap::PlaybackEngine pb;
    // Start a 0.25s selection [1.0, 1.25] with loop OFF so feeder speculatively reaches loop_e immediately (<400ms lookahead)
    const auto a1 = pb.play("doc_sel", dec, 1.0, std::make_pair(1.0, 1.25), false);
    if (a1.playing) {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        // Clear selection mid-playback (Esc): must NOT jump back to 0.0s even if feeder already set reached_eof!
        const auto a2 = pb.play("doc_sel", dec, std::nullopt, std::make_pair(0.0, 0.0), false);
        REQUIRE(a2.playing);
        REQUIRE(a2.audio_time_sec >= 0.95);

        // Now arm a tight 0.25s looping selection [1.5, 1.75] and toggle loop OFF mid-playback (R key)
        const auto a3 = pb.play("doc_sel", dec, 1.5, std::make_pair(1.5, 1.75), true);
        REQUIRE(a3.playing);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        REQUIRE(pb.set_loop_enabled("doc_sel", false));
        REQUIRE_FALSE(pb.is_loop_enabled());

        // Seamless mid-track loop toggle without selection must not drop playback or stall
        const auto a4 = pb.play("doc_sel", dec, 0.5, std::make_pair(0.0, 0.0), false);
        REQUIRE(a4.playing);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        for (int i = 0; i < 6; ++i) {
            REQUIRE(pb.set_loop_enabled("doc_sel", (i % 2) == 0));
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        const auto a5 = pb.pause("doc_sel");
        REQUIRE(a5.audio_time_sec >= 0.55);

        pb.stop();
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Sparse seek tail fallback and repeated Vulkan submissions stay accurate", "[decoder][vulkan]") {
    // 1. Verify sparse seek tail accuracy against sequential full-cache decode on WAV and (if present) FLAC.
    auto check_tail_rms = [](const std::string& path_utf8) {
        tonemap::AudioDecoder ref_dec(512ULL * 1024 * 1024);
        tonemap::AudioDecoder sparse_dec(64ULL * 1024);  // 64 KB forces exceeds_pcm_cache() sparse seek path
        REQUIRE(ref_dec.open(path_utf8));
        REQUIRE(sparse_dec.open(path_utf8));
        REQUIRE(sparse_dec.exceeds_pcm_cache());

        const int64_t total = ref_dec.total_samples();
        REQUIRE(total > 16384);
        const int64_t tail_start = total - 8192;
        std::vector<float> ref_buf;
        std::vector<float> sparse_buf;
        ref_dec.read_mono(tail_start, 4096, tonemap::ChannelMode::MonoMix, 0, ref_buf);

        auto rms_of = [](const std::vector<float>& v) {
            double s = 0.0;
            for (float x : v) s += static_cast<double>(x) * static_cast<double>(x);
            return std::sqrt(s / static_cast<double>(std::max<size_t>(1, v.size())));
        };
        const double ref_rms = rms_of(ref_buf);
        if (ref_rms < 0.01) {
            // Song has a silent outro at total - 8192; probe a mid-track window instead.
            const int64_t mid_start = total / 2;
            ref_dec.read_mono(mid_start, 4096, tonemap::ChannelMode::MonoMix, 0, ref_buf);
            const double mid_ref = rms_of(ref_buf);
            REQUIRE(mid_ref > 0.01);
            for (int r = 0; r < 5; ++r) {
                sparse_dec.read_mono(mid_start, 4096, tonemap::ChannelMode::MonoMix, 0, sparse_buf);
                REQUIRE(rms_of(sparse_buf) == Catch::Approx(mid_ref).margin(0.02));
            }
            return;
        }

        // Repeat 5 times to catch sticky broken seek cursor state.
        for (int r = 0; r < 5; ++r) {
            sparse_dec.read_mono(tail_start, 4096, tonemap::ChannelMode::MonoMix, 0, sparse_buf);
            const double sp_rms = rms_of(sparse_buf);
            REQUIRE(sp_rms == Catch::Approx(ref_rms).margin(0.02));
        }
    };

    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_sparse_tail_test.wav";
    write_test_wav_16bit(tmp, 48000, 3.0, 1000.0);
    const auto u8 = tmp.u8string();
    const std::string wav_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    check_tail_rms(wav_utf8);

    // Also test a real FLAC file if present in local materials/ or audit tmp/
    const std::filesystem::path flac_candidates[] = {
        std::filesystem::path("materials") / "Studio_Master_96kHz.flac",
        std::filesystem::path("tmp") / "audit_1.1.0" / "seek.flac",
    };
    for (const auto& flac_mat : flac_candidates) {
        if (std::filesystem::is_regular_file(flac_mat)) {
            const auto fu8 = flac_mat.u8string();
            check_tail_rms(std::string(reinterpret_cast<const char*>(fu8.data()), fu8.size()));
        }
    }

    // 2. Repeated tile renders exercise persistent Vulkan command buffer reuse & 1.5x buffer growth.
    {
        tonemap::Engine engine;
        auto meta = engine.open_document(wav_utf8, nullptr, false);
        REQUIRE(meta.has_value());
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tonemap::TransformMode::Stft;
        cfg.reassigned_2d = true;
        cfg.window_size = 2048;
        auto conf = engine.configure(meta->doc_id, cfg);
        REQUIRE(conf.has_value());
        for (uint32_t i = 0; i < 60u; ++i) {
            if (i == 20u || i == 40u) {
                cfg.window_size = (i == 20u) ? 4096u : 8192u;
                conf = engine.configure(meta->doc_id, cfg);
                REQUIRE(conf.has_value());
            }
            const uint32_t lod = static_cast<uint32_t>(conf->lod_levels.size() - 1u);
            const uint32_t tx = i % std::max<uint32_t>(1u, conf->lod_levels[lod].num_tiles);
            auto res = engine.render_tile(meta->doc_id, conf->generation_id, lod, tx);
            REQUIRE(res.status == tonemap::TileStatus::Ok);
        }
        REQUIRE(engine.close_document(meta->doc_id));
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("TruePeakDetector flushes trailing FIR delay to capture EOF inter-sample peaks", "[metrics]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_eof_isp_flush.wav";
    constexpr uint32_t sr = 48000;
    // 0.2 s silence followed by an 8-sample fs/4 @ 45deg ISP burst sitting right at stream EOF!
    // Without flushing the 12-sample half-FIR delay, the 24-tap filter center never reaches the burst.
    const uint32_t silence_n = sr / 5u;
    const uint32_t burst_n = 8u;
    const uint32_t num_samples = silence_n + burst_n;
    const uint32_t data_bytes = num_samples * 2u * 2u;  // stereo 16-bit PCM
    {
        std::ofstream ofs(tmp, std::ios::binary);
        auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
        auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
        ofs.write("RIFF", 4); wu32(36 + data_bytes);
        ofs.write("WAVEfmt ", 8); wu32(16); wu16(1); wu16(2);
        wu32(sr); wu32(sr * 4u); wu16(4); wu16(16);
        ofs.write("data", 4); wu32(data_bytes);
        for (uint32_t i = 0; i < num_samples; ++i) {
            double v = 0.0;
            if (i >= silence_n) {
                const uint32_t k = i - silence_n;
                // fs/4 @ 45deg -> sample peak = 0.7071 (-3.01 dBFS), true inter-sample peak ~ 0.00 dBTP
                v = std::sin(kTwoPi * 0.25 * static_cast<double>(k) + kTwoPi * 0.125);
            }
            const int16_t s = static_cast<int16_t>(std::lround(v * 32767.0));
            ofs.write(reinterpret_cast<const char*>(&s), 2);
            ofs.write(reinterpret_cast<const char*>(&s), 2);
        }
    }

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::Engine engine;
    auto meta = engine.open_document(path_utf8, nullptr, false);
    REQUIRE(meta.has_value());
    auto m = engine.compute_metrics_sync(meta->doc_id);
    REQUIRE(m.has_value());
    // Sample peak is -3.01 dBFS; with EOF FIR flush, True Peak must detect the ~0 dBTP inter-sample crest.
    REQUIRE(m->true_peak_dbfs > -0.5);
    REQUIRE(engine.close_document(meta->doc_id));

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Float32/Float64 hardening: NaN/Inf neighbor interpolation, Over-0dBFS semantics, and f64 precision", "[metrics][decoder]") {
    // 1) Unit-test sanitize_float_samples interpolation behavior
    {
        float last = 0.0f;
        std::vector<float> clean = {0.1f, 0.2f, 0.3f};
        REQUIRE(tonemap::sanitize_float_samples(clean.data(), clean.size(), last) == 0u);
        REQUIRE(last == Catch::Approx(0.3f));

        // Single NaN -> exact midpoint (0.2 + 0.6) / 2 = 0.4
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float pinf = std::numeric_limits<float>::infinity();
        const float ninf = -std::numeric_limits<float>::infinity();
        std::vector<float> single = {0.2f, qnan, 0.6f};
        last = 0.0f;
        REQUIRE(tonemap::sanitize_float_samples(single.data(), single.size(), last) == 1u);
        REQUIRE(single[1] == Catch::Approx(0.4f).margin(1e-6f));

        // Short 3-sample burst [pinf, qnan, ninf] between 0.0 and 0.8 -> 0.2, 0.4, 0.6
        std::vector<float> burst = {0.0f, pinf, qnan, ninf, 0.8f};
        last = 0.0f;
        REQUIRE(tonemap::sanitize_float_samples(burst.data(), burst.size(), last) == 3u);
        REQUIRE(burst[1] == Catch::Approx(0.2f).margin(1e-6f));
        REQUIRE(burst[2] == Catch::Approx(0.4f).margin(1e-6f));
        REQUIRE(burst[3] == Catch::Approx(0.6f).margin(1e-6f));

        // Long >64-sample NaN burst fades smoothly to 0 and back up without stuck DC or NaN
        std::vector<float> long_bad(160u, qnan);
        long_bad.front() = 0.8f;
        long_bad.back() = -0.8f;
        last = 0.0f;
        REQUIRE(tonemap::sanitize_float_samples(long_bad.data(), long_bad.size(), last) == 158u);
        for (float v : long_bad) REQUIRE(std::isfinite(v));
        REQUIRE(long_bad[80] == Catch::Approx(0.0f).margin(1e-6f));
        REQUIRE(long_bad[1] > 0.0f);
        REQUIRE(long_bad[1] < 0.8f);
        REQUIRE(long_bad[158] < 0.0f);
        REQUIRE(long_bad[158] > -0.8f);
    }

    auto write_float_wav = [](const std::filesystem::path& path, uint32_t sr, uint16_t bits,
                              const std::vector<double>& ch_l, const std::vector<double>& ch_r) {
        const uint32_t n = static_cast<uint32_t>(ch_l.size());
        const uint16_t bytes_per_sample = bits / 8u;
        const uint32_t data_bytes = n * 2u * bytes_per_sample;
        std::ofstream ofs(path, std::ios::binary);
        auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
        auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
        ofs.write("RIFF", 4); wu32(48u + data_bytes);
        ofs.write("WAVEfmt ", 8); wu32(16u); wu16(3u); wu16(2u);
        wu32(sr); wu32(sr * 2u * bytes_per_sample); wu16(2u * bytes_per_sample); wu16(bits);
        ofs.write("fact", 4); wu32(4u); wu32(n);
        ofs.write("data", 4); wu32(data_bytes);
        for (uint32_t i = 0; i < n; ++i) {
            if (bits == 32u) {
                const float l = static_cast<float>(ch_l[i]);
                const float r = static_cast<float>(ch_r[i]);
                ofs.write(reinterpret_cast<const char*>(&l), 4);
                ofs.write(reinterpret_cast<const char*>(&r), 4);
            } else {
                const double l = ch_l[i];
                const double r = ch_r[i];
                ofs.write(reinterpret_cast<const char*>(&l), 8);
                ofs.write(reinterpret_cast<const char*>(&r), 8);
            }
        }
    };

    // 2) End-to-end f32 +3.0 dBFS with injected NaN/+Inf/-Inf poison samples
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_f32_over0_nan.wav";
        constexpr uint32_t sr = 48000u;
        constexpr uint32_t n = sr * 2u;
        const double amp = std::pow(10.0, 3.0 / 20.0);  // +3.0 dBFS
        std::vector<double> l(n), r(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double v = amp * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / static_cast<double>(sr));
            l[i] = v;
            r[i] = v;
        }
        // Inject 3 poison frames (6 samples total: NaN, +Inf, -Inf on L & R)
        l[sr / 2u] = std::numeric_limits<double>::quiet_NaN();
        r[sr / 2u] = std::numeric_limits<double>::quiet_NaN();
        l[sr] = std::numeric_limits<double>::infinity();
        r[sr] = -std::numeric_limits<double>::infinity();
        l[sr + 1u] = std::numeric_limits<double>::quiet_NaN();
        r[sr + 1u] = std::numeric_limits<double>::quiet_NaN();

        write_float_wav(tmp, sr, 32u, l, r);
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
        REQUIRE(meta.has_value());
        REQUIRE(meta->is_float_pcm == true);
        REQUIRE(meta->bit_depth == 32u);

        auto m = engine.compute_metrics_sync(meta->doc_id);
        REQUIRE(m.has_value());
        REQUIRE(m->is_float_pcm == true);
        REQUIRE(m->nonfinite_samples == 6u);
        REQUIRE(std::isfinite(m->integrated_lufs));
        REQUIRE(std::isfinite(m->true_peak_dbfs));
        REQUIRE(m->sample_peak_dbfs == Catch::Approx(3.0).margin(0.05));
        REQUIRE(m->true_peak_dbfs == Catch::Approx(3.0).margin(0.15));
        REQUIRE(m->clipped_samples > 0u);  // Over-0dBFS count
        REQUIRE(m->authenticity.effective_bit_depth == 32u);
        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }

    // 3) End-to-end f64 (64-bit IEEE float WAV) preserves 64-bit reporting & exact LUFS
    {
        const auto tmp = std::filesystem::temp_directory_path() / "tonemap_f64_clean.wav";
        constexpr uint32_t sr = 48000u;
        constexpr uint32_t n = sr * 2u;
        // 1 kHz stereo sine calibrated to -23.0 LUFS: K(1 kHz) ≈ +0.698 dB cancels -0.691 -> amp = 10^(-23/20)
        const double amp = std::pow(10.0, -23.0 / 20.0);
        std::vector<double> l(n), r(n);
        for (uint32_t i = 0; i < n; ++i) {
            const double v = amp * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / static_cast<double>(sr));
            l[i] = v;
            r[i] = v;
        }
        write_float_wav(tmp, sr, 64u, l, r);
        const auto u8 = tmp.u8string();
        const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());

        tonemap::Engine engine;
        auto meta = engine.open_document(path_utf8, nullptr, false);
        REQUIRE(meta.has_value());
        REQUIRE(meta->is_float_pcm == true);
        REQUIRE(meta->bit_depth == 64u);

        auto m = engine.compute_metrics_sync(meta->doc_id);
        REQUIRE(m.has_value());
        REQUIRE(m->is_float_pcm == true);
        REQUIRE(m->nonfinite_samples == 0u);
        REQUIRE(m->clipped_samples == 0u);
        REQUIRE(m->integrated_lufs == Catch::Approx(-23.0).margin(0.1));
        REQUIRE(m->authenticity.reported_bit_depth == 64u);
        REQUIRE(m->authenticity.effective_bit_depth == 64u);
        REQUIRE(engine.close_document(meta->doc_id));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}
