#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "tonemap/engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr double kTwoPi = 6.2831853071795864769;

struct ScopeFixture {
    std::filesystem::path path;
    uint32_t sample_rate;
    std::vector<int16_t> pcm;

    ScopeFixture(uint32_t sr, const std::string& mode) : sample_rate(sr) {
        path = std::filesystem::temp_directory_path() /
            ("tonemap_scope_" + std::to_string(sr) + "_" + mode + ".wav");
        const uint32_t count = (mode == "dualband") ? (sr / 2u) : (sr / 10u);
        pcm.resize(static_cast<size_t>(count) * 2u);
        uint32_t random = 42u;
        for (uint32_t i = 0; i < count; ++i) {
            const double phase = kTwoPi * (mode == "high" ? 8000.0 : 1000.0) * i / sr;
            double l = 0.9 * std::sin(phase);
            double r = l;
            if (mode == "dualband") {
                const double low = 0.45 * std::sin(kTwoPi * 100.0 * i / sr);
                const double high = 0.45 * std::sin(kTwoPi * 4000.0 * i / sr);
                l = low + high;
                r = low - high;  // 100 Hz mono in-phase (+1), 4 kHz anti-phase (-1)
            }
            if (mode == "anti") r = -l;
            if (mode == "quadrature") r = 0.9 * std::cos(phase);
            if (mode == "left") r = 0.0;
            if (mode == "silence") l = r = 0.0;
            if (mode == "noise") {
                random = random * 1664525u + 1013904223u;
                l = 0.9 * (static_cast<double>(random) / 2147483648.0 - 1.0);
                random = random * 1664525u + 1013904223u;
                r = 0.9 * (static_cast<double>(random) / 2147483648.0 - 1.0);
            }
            pcm[i * 2u] = static_cast<int16_t>(std::lround(l * 32767.0));
            pcm[i * 2u + 1u] = static_cast<int16_t>(std::lround(r * 32767.0));
        }
        std::ofstream out(path, std::ios::binary);
        auto u16 = [&out](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
        auto u32 = [&out](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
        out.write("RIFF", 4);
        u32(36u + count * 4u);
        out.write("WAVEfmt ", 8);
        u32(16);
        u16(1);
        u16(2);
        u32(sr);
        u32(sr * 4u);
        u16(4);
        u16(16);
        out.write("data", 4);
        u32(count * 4u);
        out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size() * sizeof(int16_t)));
    }

    ~ScopeFixture() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    std::string utf8_path() const {
        const auto utf8 = path.u8string();
        return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
    }
};

template <typename T>
T field(const std::vector<uint8_t>& bytes, size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

void require_consecutive(const ScopeFixture& fixture, const std::vector<uint8_t>& scope,
                         uint32_t expected_count, size_t start) {
    REQUIRE(scope.size() == 16u + static_cast<size_t>(expected_count) * 8u);
    REQUIRE(std::memcmp(scope.data(), "TMS1", 4) == 0);
    REQUIRE(field<uint32_t>(scope, 4) == expected_count);
    for (size_t i = 0; i < static_cast<size_t>(expected_count) * 2u; ++i) {
        const float expected = static_cast<float>(fixture.pcm[start * 2u + i]) / 32768.0f;
        REQUIRE(field<float>(scope, 16u + i * 4u) == Catch::Approx(expected).margin(1e-7));
    }
}

}  // namespace

TEST_CASE("Stereo scope preserves consecutive PCM at common and high sample rates", "[scope]") {
    for (uint32_t sr : {44100u, 48000u, 96000u, 192000u, 384000u, 768000u}) {
        CAPTURE(sr);
        ScopeFixture fixture(sr, "high");
        tonemap::Engine engine;
        const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
        REQUIRE(meta.has_value());
        const auto count = std::clamp(sr / 40u, 64u, 16384u);
        const size_t start = sr / 20u - count / 2u;
        const auto full = engine.sample_stereo_scope(meta->doc_id, 0.05);
        require_consecutive(fixture, full, count, start);

        // Small callers receive the centered consecutive segment, never skipped samples.
        const auto limited = engine.sample_stereo_scope(meta->doc_id, 0.05, 256);
        require_consecutive(fixture, limited, 256, start + (count - 256u) / 2u);
        REQUIRE(field<float>(limited, 8) == field<float>(full, 8));
        REQUIRE(field<float>(limited, 12) == field<float>(full, 12));
        const auto minimum = engine.sample_stereo_scope(meta->doc_id, 0.05, 0);
        require_consecutive(fixture, minimum, 64, start + (count - 64u) / 2u);

        require_consecutive(fixture, engine.sample_stereo_scope(meta->doc_id, 0.0), count, 0);
        REQUIRE(engine.close_document(meta->doc_id));
    }
}

TEST_CASE("Stereo scope metering matches known stereo signals", "[scope]") {
    for (const std::string mode : {"mono", "anti", "quadrature", "left", "silence", "noise"}) {
        CAPTURE(mode);
        ScopeFixture fixture(48000, mode);
        tonemap::Engine engine;
        const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
        REQUIRE(meta.has_value());
        const auto scope = engine.sample_stereo_scope(meta->doc_id, 0.05);
        require_consecutive(fixture, scope, 1200, 1800);
        const float corr = field<float>(scope, 8);
        const float bal = field<float>(scope, 12);
        REQUIRE(std::isfinite(corr));
        REQUIRE(std::isfinite(bal));
        const float expected_corr = mode == "mono" ? 1.0f : mode == "anti" ? -1.0f : 0.0f;
        REQUIRE(corr == Catch::Approx(expected_corr).margin(mode == "noise" ? 0.1 : 0.001));
        REQUIRE(bal == Catch::Approx(mode == "left" ? -1.0f : 0.0f).margin(mode == "noise" ? 0.1 : 0.001));
        REQUIRE(engine.close_document(meta->doc_id));
    }
}

TEST_CASE("Stereo scope bandpass filtering isolates per-band phase correlation", "[scope]") {
    ScopeFixture fixture(48000, "dualband");
    tonemap::Engine engine;
    const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
    REQUIRE(meta.has_value());

    // Unfiltered composite (equal-energy +1 low band and -1 high band) cancels near 0.0 correlation.
    const auto full = engine.sample_stereo_scope(meta->doc_id, 0.30);
    REQUIRE(field<float>(full, 8) == Catch::Approx(0.0f).margin(0.05));

    // Bandpass around 100 Hz isolates the mono in-phase low band (+1.0 correlation).
    const auto low_band = engine.sample_stereo_scope(meta->doc_id, 0.30, 16384, 50.0, 250.0, 48);
    REQUIRE(field<float>(low_band, 8) > 0.97f);

    // Low-pass from 0 Hz (dragged to bottom edge) must still apply filtering.
    const auto low_from_zero = engine.sample_stereo_scope(meta->doc_id, 0.30, 16384, 0.0, 250.0, 48);
    REQUIRE(field<float>(low_from_zero, 8) > 0.97f);

    // Bandpass around 4 kHz isolates the anti-phase high band (-1.0 correlation).
    const auto high_band = engine.sample_stereo_scope(meta->doc_id, 0.30, 16384, 2000.0, 8000.0, 48);
    REQUIRE(field<float>(high_band, 8) < -0.97f);

    REQUIRE(engine.close_document(meta->doc_id));
}

TEST_CASE("Stereo RTA TMR1 returns calibrated L/R/M/S spectra and meter-only header", "[rta]") {
    ScopeFixture fixture(48000, "left");
    tonemap::Engine engine;
    const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
    REQUIRE(meta.has_value());

    // 1. Meter-only payload is 56 bytes (includes Side peak/RMS) with zero FFT bins.
    const auto meter = engine.sample_stereo_rta(meta->doc_id, 0.05, true);
    REQUIRE(meter.size() == 56u);
    REQUIRE(std::memcmp(meter.data(), "TMR1", 4) == 0);
    REQUIRE(field<uint32_t>(meter, 4) == (tonemap::kRtaFlagStereo | tonemap::kRtaFlagHasSideMeter));
    REQUIRE(field<uint32_t>(meter, 8) == 0u);
    REQUIRE(field<float>(meter, 12) == Catch::Approx(24000.0f).margin(0.1f));
    REQUIRE(field<float>(meter, 16) == Catch::Approx(0.9f).margin(0.02f));   // peakL
    REQUIRE(field<float>(meter, 20) == Catch::Approx(0.0f).margin(0.001f));  // peakR
    REQUIRE(field<float>(meter, 24) == Catch::Approx(0.9f / std::sqrt(2.0f)).margin(0.03f));  // rmsL
    REQUIRE(field<float>(meter, 28) == Catch::Approx(0.0f).margin(0.001f));  // rmsR
    REQUIRE(field<float>(meter, 32) == Catch::Approx(0.45f).margin(0.02f));  // peakM = 0.5*(L+0)
    REQUIRE(field<float>(meter, 48) == Catch::Approx(0.45f).margin(0.02f));  // peakS = 0.5*(L-0)
    REQUIRE(field<float>(meter, 52) == Catch::Approx(0.45f / std::sqrt(2.0f)).margin(0.02f));  // rmsS

    // 2. Full stereo RTA returns 4 curves (Mid, Side, Left, Right) x 2049 uint16 bins + 2049 uint8 corr bins.
    const auto rta = engine.sample_stereo_rta(meta->doc_id, 0.05, false);
    const uint32_t bins = 2049u;
    REQUIRE(rta.size() == 56u + 4u * bins * 2u + bins);
    REQUIRE(std::memcmp(rta.data(), "TMR1", 4) == 0);
    REQUIRE(field<uint32_t>(rta, 4) ==
        (tonemap::kRtaFlagStereo | tonemap::kRtaFlagHasSpectrum | tonemap::kRtaFlagHasSideMeter | tonemap::kRtaFlagHasCorr));
    REQUIRE(field<uint32_t>(rta, 8) == bins);

    // 1000 Hz at 48 kHz / 4096-pt FFT -> bin ~85
    const uint32_t target_bin = static_cast<uint32_t>(std::lround(1000.0 * 4096.0 / 48000.0));
    auto curve_peak_db = [&](uint32_t curve_idx) -> float {
        float best = -200.0f;
        for (uint32_t b = target_bin - 2u; b <= target_bin + 2u; ++b) {
            const size_t off = 56u + (static_cast<size_t>(curve_idx) * bins + b) * 2u;
            const uint16_t q = field<uint16_t>(rta, off);
            best = std::max(best, tonemap::decode_db(q));
        }
        return best;
    };

    const float mid_db = curve_peak_db(0);
    const float side_db = curve_peak_db(1);
    const float left_db = curve_peak_db(2);
    const float right_db = curve_peak_db(3);
    REQUIRE(left_db == Catch::Approx(20.0f * std::log10(0.9f)).margin(1.2f));
    REQUIRE(mid_db == Catch::Approx(left_db - 6.02f).margin(0.8f));
    REQUIRE(side_db == Catch::Approx(left_db - 6.02f).margin(0.8f));
    REQUIRE(right_db < -90.0f);

    // 3. Full-track metrics peaks use the exact same 4096-pt Hann FFT and track L/R/M/S independently.
    const auto metrics = engine.compute_metrics_sync(meta->doc_id);
    REQUIRE(metrics.has_value());
    REQUIRE(metrics->peak_spectrum_db.size() == bins);
    REQUIRE(metrics->peak_side_spectrum_db.size() == bins);
    REQUIRE(metrics->peak_left_spectrum_db.size() == bins);
    REQUIRE(metrics->peak_right_spectrum_db.size() == bins);
    auto metrics_peak = [&](const std::vector<float>& spec) -> float {
        float best = -200.0f;
        for (uint32_t b = target_bin - 2u; b <= target_bin + 2u; ++b) {
            best = std::max(best, spec[b]);
        }
        return best;
    };
    const float m_peak_mid = metrics_peak(metrics->peak_spectrum_db);
    const float m_peak_side = metrics_peak(metrics->peak_side_spectrum_db);
    const float m_peak_left = metrics_peak(metrics->peak_left_spectrum_db);
    const float m_peak_right = metrics_peak(metrics->peak_right_spectrum_db);
    REQUIRE(m_peak_left == Catch::Approx(left_db).margin(0.35f));
    REQUIRE(m_peak_mid == Catch::Approx(mid_db).margin(0.35f));
    REQUIRE(m_peak_side == Catch::Approx(side_db).margin(0.35f));
    REQUIRE(m_peak_right < -90.0f);
    // Live curves must stay within their corresponding peak envelope.
    REQUIRE(left_db <= m_peak_left + 0.35f);
    REQUIRE(mid_db <= m_peak_mid + 0.35f);

    // 4. Per-channel True Peak / Sample Peak / Clipped metrics separate L vs R cleanly.
    REQUIRE(metrics->channel_metrics.size() == 2u);
    REQUIRE(metrics->channel_metrics[0].sample_peak_dbfs == Catch::Approx(20.0 * std::log10(0.9)).margin(0.15));
    REQUIRE(metrics->channel_metrics[0].true_peak_dbfs >= metrics->channel_metrics[0].sample_peak_dbfs - 0.05);
    REQUIRE(metrics->channel_metrics[1].sample_peak_dbfs < -120.0);
    REQUIRE(metrics->channel_metrics[1].true_peak_dbfs < -120.0);
    REQUIRE(metrics->loudness_range_lu >= 0.0);

    REQUIRE(engine.close_document(meta->doc_id));
}

TEST_CASE("Stereo RTA per-frequency correlation strip separates in-phase low band from anti-phase high band", "[rta]") {
    ScopeFixture fixture(48000, "dualband");
    tonemap::Engine engine;
    const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
    REQUIRE(meta.has_value());

    const auto rta = engine.sample_stereo_rta(meta->doc_id, 0.25, false);
    const uint32_t bins = 2049u;
    REQUIRE(rta.size() == 56u + 4u * bins * 2u + bins);
    const size_t corr_base = 56u + 4u * bins * 2u;

    const uint32_t bin_100 = static_cast<uint32_t>(std::lround(100.0 * 4096.0 / 48000.0));
    const uint32_t bin_4k = static_cast<uint32_t>(std::lround(4000.0 * 4096.0 / 48000.0));
    const float corr_100 = static_cast<float>(rta[corr_base + bin_100]) / 127.5f - 1.0f;
    const float corr_4k = static_cast<float>(rta[corr_base + bin_4k]) / 127.5f - 1.0f;
    REQUIRE(corr_100 > 0.95f);
    REQUIRE(corr_4k < -0.95f);

    REQUIRE(engine.close_document(meta->doc_id));
}

TEST_CASE("A-B selection analysis computes local LUFS, 5-band energy shares, bandpass share, and selection average spectrum", "[selection]") {
    ScopeFixture fixture(48000, "dualband");
    tonemap::Engine engine;
    const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
    REQUIRE(meta.has_value());

    // 1. Analyze 0.05s..0.45s with bandpass box isolating the 100 Hz tone [50, 300 Hz]
    const auto sel = engine.analyze_selection(meta->doc_id, 0.05, 0.45, 50.0, 300.0, 24u);
    REQUIRE(sel.has_value());
    REQUIRE(sel->duration_sec == Catch::Approx(0.40).margin(0.01));
    REQUIRE(sel->integrated_lufs > -25.0);
    REQUIRE(sel->integrated_lufs < 0.0);
    REQUIRE(sel->true_peak_dbfs >= sel->sample_peak_dbfs - 0.05);
    REQUIRE(sel->crest_db > 1.0);

    // Equal-amplitude 100 Hz (Bass 60-250 Hz) + 4 kHz (High 2k-8k Hz) => ~50% Bass, ~50% High
    REQUIRE(sel->band_energy_pct[0] < 1.0);
    REQUIRE(sel->band_energy_pct[1] == Catch::Approx(50.0).margin(3.0));
    REQUIRE(sel->band_energy_pct[2] < 1.0);
    REQUIRE(sel->band_energy_pct[3] == Catch::Approx(50.0).margin(3.0));
    REQUIRE(sel->band_energy_pct[4] < 1.0);

    // Bandpass box [50, 300 Hz] captures ~50% of total energy and isolates the 100 Hz tone
    REQUIRE(sel->has_freq_band);
    REQUIRE(sel->band_energy_pct_box == Catch::Approx(50.0).margin(3.0));
    REQUIRE(sel->band_lufs < sel->integrated_lufs - 1.5);
    REQUIRE(sel->band_true_peak_dbfs < sel->true_peak_dbfs - 2.0);

    // Selection average spectrum: 100 Hz in-phase -> Mid peak, 4 kHz anti-phase -> Side peak
    REQUIRE(sel->avg_spectrum_db.size() == 2049u);
    REQUIRE(sel->side_spectrum_db.size() == 2049u);
    const uint32_t bin_100 = static_cast<uint32_t>(std::lround(100.0 * 4096.0 / 48000.0));
    const uint32_t bin_4k = static_cast<uint32_t>(std::lround(4000.0 * 4096.0 / 48000.0));
    REQUIRE(sel->avg_spectrum_db[bin_100] > -20.0f);
    REQUIRE(sel->side_spectrum_db[bin_4k] > -20.0f);
    REQUIRE(sel->avg_spectrum_db[bin_4k] < sel->side_spectrum_db[bin_4k] - 25.0f);

    // 2. Short snippet (< 400 ms) falls back cleanly to ungated K-weighted RMS loudness
    const auto short_sel = engine.analyze_selection(meta->doc_id, 0.10, 0.25);
    REQUIRE(short_sel.has_value());
    REQUIRE(!short_sel->has_freq_band);
    REQUIRE(short_sel->integrated_lufs == Catch::Approx(sel->integrated_lufs).margin(1.5));

    REQUIRE(engine.close_document(meta->doc_id));
}
