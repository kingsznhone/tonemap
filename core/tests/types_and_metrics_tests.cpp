#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "test_helpers.hpp"
#include "tonemap/audio_decoder.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/types.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

using namespace tonemap::test_helpers;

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

    tonemap::Engine engine;
    auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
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

        write_stereo_float_wav(tmp, sr, 32u, l, r);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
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
        write_stereo_float_wav(tmp, sr, 64u, l, r);

        tonemap::Engine engine;
        auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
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

TEST_CASE("Stereo phase correlation detects in-phase, anti-phase, quadrature, and momentary dips", "[metrics][phase]") {
    constexpr uint32_t kSr = 48000u;
    constexpr size_t kFrames = kSr * 2u;  // 2.0 s
    constexpr double kPi = 3.14159265358979323846;

    auto write_stereo_wav = [&](const std::string& tag, const std::vector<float>& interleaved) {
        const auto tmp = std::filesystem::temp_directory_path() / ("tonemap_phase_" + tag + ".wav");
        std::vector<int16_t> pcm(interleaved.size());
        for (size_t i = 0; i < interleaved.size(); ++i) {
            pcm[i] = static_cast<int16_t>(std::lround(std::clamp(interleaved[i], -1.0f, 1.0f) * 32767.0f));
        }
        const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
        const uint32_t riff_size = 36u + data_bytes;
        const uint16_t audio_fmt = 1u;
        const uint16_t num_ch = 2u;
        const uint32_t byte_rate = kSr * num_ch * 2u;
        const uint16_t block_align = num_ch * 2u;
        const uint16_t bps = 16u;
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        ofs.write("RIFF", 4);
        ofs.write(reinterpret_cast<const char*>(&riff_size), 4);
        ofs.write("WAVEfmt ", 8);
        const uint32_t fmt_size = 16u;
        ofs.write(reinterpret_cast<const char*>(&fmt_size), 4);
        ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
        ofs.write(reinterpret_cast<const char*>(&num_ch), 2);
        ofs.write(reinterpret_cast<const char*>(&kSr), 4);
        ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
        ofs.write(reinterpret_cast<const char*>(&block_align), 2);
        ofs.write(reinterpret_cast<const char*>(&bps), 2);
        ofs.write("data", 4);
        ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);
        ofs.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_bytes));
        ofs.close();
        return tmp;
    };

    // 1. In-phase 1 kHz (0..1.5 s) + inverted 1 kHz dip (1.5..2.0 s)
    std::vector<float> mixed(kFrames * 2u, 0.0f);
    for (size_t i = 0; i < kFrames; ++i) {
        const float s = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / kSr));
        const bool inverted = (i >= kSr * 3u / 2u);
        mixed[i * 2u + 0u] = s;
        mixed[i * 2u + 1u] = inverted ? -s : s;
    }
    const auto p_mix = write_stereo_wav("dip", mixed);

    // 2. Two-band stereo: 200 Hz in-phase (+1.0) + 4 kHz anti-phase (-1.0)
    std::vector<float> split_band(kFrames * 2u, 0.0f);
    for (size_t i = 0; i < kFrames; ++i) {
        const double t = static_cast<double>(i) / kSr;
        const float lo = 0.35f * static_cast<float>(std::sin(2.0 * kPi * 200.0 * t));
        const float hi = 0.35f * static_cast<float>(std::sin(2.0 * kPi * 4000.0 * t));
        split_band[i * 2u + 0u] = lo + hi;
        split_band[i * 2u + 1u] = lo - hi;
    }
    const auto p_band = write_stereo_wav("split_band", split_band);

    tonemap::Engine engine;
    {
        auto meta = engine.open_document(p_mix.string(), nullptr, false);
        REQUIRE(meta.has_value());
        auto m = engine.compute_metrics_sync(meta->doc_id);
        REQUIRE(m.has_value());
        // Global correlation: 75% (+1) + 25% (-1) = +0.50
        REQUIRE(m->phase_correlation == Catch::Approx(0.50).margin(0.02));
        // Momentary dip in last 0.5 s hits -1.00
        REQUIRE(m->min_phase_correlation == Catch::Approx(-1.00).margin(0.02));

        // Selection over first 1.0 s should be +1.00; last 0.5 s should be -1.00
        auto s_in = engine.analyze_selection(meta->doc_id, 0.0, 1.0);
        REQUIRE(s_in.has_value());
        REQUIRE(s_in->phase_correlation == Catch::Approx(1.0).margin(0.01));
        REQUIRE(s_in->min_phase_correlation == Catch::Approx(1.0).margin(0.01));

        auto s_out = engine.analyze_selection(meta->doc_id, 1.5, 2.0);
        REQUIRE(s_out.has_value());
        REQUIRE(s_out->phase_correlation == Catch::Approx(-1.0).margin(0.01));
        REQUIRE(s_out->min_phase_correlation == Catch::Approx(-1.0).margin(0.01));
        engine.close_document(meta->doc_id);
    }
    {
        auto meta = engine.open_document(p_band.string(), nullptr, false);
        REQUIRE(meta.has_value());
        auto m = engine.compute_metrics_sync(meta->doc_id);
        REQUIRE(m.has_value());
        // Equal-energy in-phase low + anti-phase high cancels globally to ~0.0
        REQUIRE(m->phase_correlation == Catch::Approx(0.0).margin(0.02));

        // Bandpass isolating 200 Hz -> +1.0; isolating 4 kHz -> -1.0
        auto s_lo = engine.analyze_selection(meta->doc_id, 0.2, 1.8, 100.0, 400.0, 24u);
        REQUIRE(s_lo.has_value());
        REQUIRE(s_lo->band_phase_correlation == Catch::Approx(1.0).margin(0.03));

        auto s_hi = engine.analyze_selection(meta->doc_id, 0.2, 1.8, 2500.0, 6000.0, 24u);
        REQUIRE(s_hi.has_value());
        REQUIRE(s_hi->band_phase_correlation == Catch::Approx(-1.0).margin(0.03));
        engine.close_document(meta->doc_id);
    }

    std::error_code ec;
    std::filesystem::remove(p_mix, ec);
    std::filesystem::remove(p_band, ec);
}
