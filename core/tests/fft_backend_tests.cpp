#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "dsp/fft_backend.hpp"
#include "tonemap/audio_metrics.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;

/// Deterministic PRNG (xorshift32) for reproducible FFT accuracy tests.
float next_unit_float(uint32_t& state) noexcept {
    state ^= state << 13u;
    state ^= state >> 17u;
    state ^= state << 5u;
    return static_cast<float>(static_cast<double>(state) / 2147483648.0 - 1.0);
}

}  // namespace

TEST_CASE("Custom AVX2+FMA R2C FFT matches fallback across all power-of-2 sizes 64..262144", "[dsp][fft]") {
    using namespace tonemap::dsp::detail;

    auto& cache = FftPlanCache::instance();
    ThreadFftBuffers bufs_primary;
    ThreadFftBuffers bufs_fallback;

    // Covers both even and odd log2(N/2):
    //   even log2(M): 128, 512, 2048, 8192, 32768, 131072
    //   odd  log2(M):  64, 256, 1024, 4096, 16384,  65536, 262144
    const uint32_t sizes[] = {
        64u, 128u, 256u, 512u, 1024u, 2048u, 4096u, 8192u, 16384u, 32768u, 65536u, 131072u, 262144u
    };

    for (uint32_t n : sizes) {
        const FftR2cPlan* primary = cache.get_r2c(n);
        auto fallback = cache.create_fallback_r2c(n);
        REQUIRE(primary != nullptr);
        REQUIRE(fallback != nullptr);

        bufs_primary.ensure(n);
        bufs_fallback.ensure(n);

        uint32_t rng = 0x12345678u ^ n;
        for (uint32_t i = 0; i < n; ++i) {
            const float x = next_unit_float(rng);
            bufs_primary.in[i] = x;
            bufs_fallback.in[i] = x;
        }

        primary->execute(bufs_primary);
        fallback->execute(bufs_fallback);

        const uint32_t bins = n / 2u + 1u;
        double sum_err2 = 0.0;
        double sum_ref2 = 0.0;
        double max_abs_err = 0.0;
        double max_ref_mag = 0.0;

        for (uint32_t k = 0; k < bins; ++k) {
            const double pr = bufs_primary.out[k][0];
            const double pi = bufs_primary.out[k][1];
            const double fr = bufs_fallback.out[k][0];
            const double fi = bufs_fallback.out[k][1];
            const double dr = pr - fr;
            const double di = pi - fi;
            const double err = std::sqrt(dr * dr + di * di);
            const double mag = std::sqrt(fr * fr + fi * fi);
            sum_err2 += dr * dr + di * di;
            sum_ref2 += fr * fr + fi * fi;
            if (err > max_abs_err) max_abs_err = err;
            if (mag > max_ref_mag) max_ref_mag = mag;
        }

        // DC and Nyquist imaginary parts must be identically zero
        REQUIRE(bufs_primary.out[0][1] == 0.0f);
        REQUIRE(bufs_primary.out[bins - 1u][1] == 0.0f);

        const double rel_rmse = std::sqrt(sum_err2 / std::max(sum_ref2, 1e-12));
        const double rel_linf = max_abs_err / std::max(max_ref_mag, 1e-12);
        INFO("N=" << n << " primary=" << primary->backend_name()
                  << " fallback=" << fallback->backend_name()
                  << " rel_rmse=" << rel_rmse << " rel_linf=" << rel_linf);
        REQUIRE(rel_rmse < 1e-5);
        REQUIRE(rel_linf < 5e-5);
    }
}

TEST_CASE("R2C FFT matches analytical DFT phase, DC, Nyquist, quarter-bin and arbitrary bins", "[dsp][fft]") {
    using namespace tonemap::dsp::detail;

    constexpr uint32_t N = 256u;
    constexpr uint32_t bins = N / 2u + 1u;
    const FftR2cPlan* plan = FftPlanCache::instance().get_r2c(N);
    ThreadFftBuffers bufs;
    bufs.ensure(N);

    // Composite test signal with known exact DFT bins:
    //   DC = +0.75
    //   Nyquist (k = N/2 = 128) = -0.40 * (-1)^n
    //   Quarter-point (k = N/4 = 64) = 0.60 * cos(2*pi*64*n/N) + 0.25 * sin(2*pi*64*n/N)
    //     -> X[64] = (N/2)*(0.60 - i*0.25)
    //   Interior bin (k = 19) = 0.50 * sin(2*pi*19*n/N) -> X[19] = (N/2)*(0 - i*0.50)
    //   Symmetric upper bin (k = 113 = M - 15) = 0.35 * cos(2*pi*113*n/N) -> X[113] = (N/2)*(0.35, 0)
    for (uint32_t n = 0; n < N; ++n) {
        const double t = static_cast<double>(n) / static_cast<double>(N);
        const double val =
            0.75
            + ((n & 1u) ? 0.40 : -0.40)
            + 0.60 * std::cos(kTwoPi * 64.0 * t)
            + 0.25 * std::sin(kTwoPi * 64.0 * t)
            + 0.50 * std::sin(kTwoPi * 19.0 * t)
            + 0.35 * std::cos(kTwoPi * 113.0 * t);
        bufs.in[n] = static_cast<float>(val);
    }

    plan->execute(bufs);

    const float half_n = static_cast<float>(N) * 0.5f;
    REQUIRE(bufs.out[0][0] == Catch::Approx(0.75f * static_cast<float>(N)).margin(1e-3f));
    REQUIRE(bufs.out[0][1] == 0.0f);
    REQUIRE(bufs.out[bins - 1u][0] == Catch::Approx(-0.40f * static_cast<float>(N)).margin(1e-3f));
    REQUIRE(bufs.out[bins - 1u][1] == 0.0f);
    REQUIRE(bufs.out[64][0] == Catch::Approx(0.60f * half_n).margin(1e-3f));
    REQUIRE(bufs.out[64][1] == Catch::Approx(-0.25f * half_n).margin(1e-3f));
    REQUIRE(bufs.out[19][0] == Catch::Approx(0.0f).margin(1e-3f));
    REQUIRE(bufs.out[19][1] == Catch::Approx(-0.50f * half_n).margin(1e-3f));
    REQUIRE(bufs.out[113][0] == Catch::Approx(0.35f * half_n).margin(1e-3f));
    REQUIRE(bufs.out[113][1] == Catch::Approx(0.0f).margin(1e-3f));

    for (uint32_t k = 1u; k + 1u < bins; ++k) {
        if (k == 19u || k == 64u || k == 113u) continue;
        REQUIRE(std::hypot(bufs.out[k][0], bufs.out[k][1]) < 1e-3f);
    }
}

TEST_CASE("AVX2 8-wide fft_complex_to_db matches scalar reference within 1e-4 dB", "[dsp][fft]") {
    using namespace tonemap::dsp::detail;

    // Test non-multiple-of-8 bin counts as well as standard FFT bin counts (N/2 + 1)
    const uint32_t bin_counts[] = {17u, 33u, 65u, 2049u, 4097u};
    for (uint32_t bins : bin_counts) {
        std::vector<std::array<float, 2>> spec(bins);
        uint32_t rng = 0xCAFEBABEu ^ bins;
        for (uint32_t k = 0; k < bins; ++k) {
            // Sweep full dynamic range from exact silence (0.0) and -170 dB up to +12 dB
            float amp = 0.0f;
            if (k % 13u == 0u) {
                amp = 0.0f;
            } else {
                const float exp_db = -170.0f + 185.0f * (static_cast<float>(k) / static_cast<float>(bins));
                amp = std::pow(10.0f, exp_db / 20.0f) * 2048.0f;
            }
            const float phase = next_unit_float(rng) * static_cast<float>(kPi);
            spec[k][0] = amp * std::cos(phase);
            spec[k][1] = amp * std::sin(phase);
        }

        std::vector<float> db_vec(bins, 0.0f);
        std::vector<float> db_ref(bins, 0.0f);
        constexpr double coherent_gain = 2048.0;

        fft_complex_to_db(spec.data(), bins, coherent_gain, db_vec.data());
        fft_complex_to_db_scalar(spec.data(), bins, coherent_gain, db_ref.data());

        float max_err = 0.0f;
        for (uint32_t k = 0; k < bins; ++k) {
            const float err = std::abs(db_vec[k] - db_ref[k]);
            if (err > max_err) max_err = err;
        }
        INFO("bins=" << bins << " max_db_err=" << max_err);
        REQUIRE(max_err < 1e-4f);

        // Also verify in-place power -> dBFS matches scalar reference within 1e-4 dB
        std::vector<float> pow_in(bins, 0.0f);
        for (uint32_t k = 0; k < bins; ++k) {
            pow_in[k] = spec[k][0] * spec[k][0] + spec[k][1] * spec[k][1];
        }
        fft_power_to_db_inplace(pow_in.data(), bins, coherent_gain);
        float max_pow_err = 0.0f;
        for (uint32_t k = 0; k < bins; ++k) {
            const float err = std::abs(pow_in[k] - db_ref[k]);
            if (err > max_pow_err) max_pow_err = err;
        }
        INFO("bins=" << bins << " max_pow_db_err=" << max_pow_err);
        REQUIRE(max_pow_err < 1e-4f);
    }
}

TEST_CASE("Single-pass compute_selection_metrics and SelectionFullBandCache match uncached baseline", "[dsp][metrics]") {
    // 1.8 s stereo 48 kHz WAV (> 65536 frames so FFT windows straddle streaming chunk boundaries!)
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_sel_cache_parity.wav";
    constexpr uint32_t sr = 48000u;
    constexpr uint32_t num_samples = 86400u;  // 1.8 s
    constexpr uint16_t channels = 2u;
    constexpr uint16_t bps = 16u;
    const uint32_t data_bytes = num_samples * channels * (bps / 8u);
    {
        std::ofstream ofs(tmp, std::ios::binary);
        auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
        auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
        ofs.write("RIFF", 4); wu32(36u + data_bytes);
        ofs.write("WAVEfmt ", 8); wu32(16u); wu16(1u); wu16(channels);
        wu32(sr); wu32(sr * channels * (bps / 8u)); wu16(channels * (bps / 8u)); wu16(bps);
        ofs.write("data", 4); wu32(data_bytes);
        for (uint32_t i = 0; i < num_samples; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(sr);
            const double l = 0.35 * std::sin(kTwoPi * 220.0 * t) + 0.25 * std::sin(kTwoPi * 2400.0 * t);
            const double r = 0.25 * std::sin(kTwoPi * 220.0 * t) + 0.35 * std::sin(kTwoPi * 6000.0 * t);
            const int16_t sl = static_cast<int16_t>(std::lround(l * 32767.0));
            const int16_t sr_s = static_cast<int16_t>(std::lround(r * 32767.0));
            ofs.write(reinterpret_cast<const char*>(&sl), 2);
            ofs.write(reinterpret_cast<const char*>(&sr_s), 2);
        }
    }

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::AudioDecoder dec;
    std::string err;
    REQUIRE(dec.open(path_utf8, &err));

    tonemap::SelectionFullBandCache cache;
    // 1) Initial full-band call populates cache
    auto full_cached = tonemap::compute_selection_metrics(dec, "doc-1", 0.05, 1.75, 0.0, 0.0, 24u, &cache);
    REQUIRE(full_cached.has_value());
    REQUIRE(!full_cached->has_freq_band);
    REQUIRE(full_cached->avg_spectrum_db.size() == 2049u);

    // 2) Same [t0, t1], now sweeping a bandpass box [1000, 4000] Hz -> hits cache fast path!
    auto bp_cached = tonemap::compute_selection_metrics(dec, "doc-1", 0.05, 1.75, 1000.0, 4000.0, 24u, &cache);
    auto bp_uncached = tonemap::compute_selection_metrics(dec, "doc-1", 0.05, 1.75, 1000.0, 4000.0, 24u, nullptr);
    REQUIRE(bp_cached.has_value());
    REQUIRE(bp_uncached.has_value());
    REQUIRE(bp_cached->has_freq_band);

    REQUIRE(bp_cached->integrated_lufs == Catch::Approx(bp_uncached->integrated_lufs).margin(1e-6));
    REQUIRE(bp_cached->true_peak_dbfs == Catch::Approx(bp_uncached->true_peak_dbfs).margin(1e-6));
    REQUIRE(bp_cached->band_lufs == Catch::Approx(bp_uncached->band_lufs).margin(1e-6));
    REQUIRE(bp_cached->band_true_peak_dbfs == Catch::Approx(bp_uncached->band_true_peak_dbfs).margin(1e-6));
    REQUIRE(bp_cached->band_rms_dbfs == Catch::Approx(bp_uncached->band_rms_dbfs).margin(1e-6));
    REQUIRE(bp_cached->band_energy_pct_box == Catch::Approx(bp_uncached->band_energy_pct_box).margin(1e-6));
    REQUIRE(bp_cached->avg_spectrum_db.size() == bp_uncached->avg_spectrum_db.size());
    for (size_t k = 0; k < bp_cached->avg_spectrum_db.size(); ++k) {
        REQUIRE(bp_cached->avg_spectrum_db[k] == Catch::Approx(bp_uncached->avg_spectrum_db[k]).margin(1e-4f));
    }

    // 3) Returning to full-band on same [t0, t1] hits cache with zero recomputation
    auto full_again = tonemap::compute_selection_metrics(dec, "doc-1", 0.05, 1.75, 0.0, 0.0, 24u, &cache);
    REQUIRE(full_again.has_value());
    REQUIRE(!full_again->has_freq_band);
    REQUIRE(full_again->integrated_lufs == Catch::Approx(full_cached->integrated_lufs).margin(1e-6));

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("AVX2 true_peak_eval_7x24 and accumulate_stereo_env match scalar references", "[dsp][metrics][simd]") {
    using namespace tonemap::dsp::detail;

    // 1) true_peak_eval_7x24 parity
    std::array<float, 7u * 24u> phases{};
    uint32_t rng = 0x55AA1234u;
    for (float& c : phases) c = next_unit_float(rng) * 0.5f;

    for (int trial = 0; trial < 32; ++trial) {
        std::array<float, 24u> src{};
        for (float& s : src) s = next_unit_float(rng);

        float ref_max = 0.0f;
        for (size_t p = 0; p < 7u; ++p) {
            float acc = 0.0f;
            const float* coef = phases.data() + p * 24u;
            for (size_t k = 0; k < 24u; ++k) acc += src[k] * coef[k];
            const float a = std::abs(acc);
            if (a > ref_max) ref_max = a;
        }
        const float got = true_peak_eval_7x24(src.data(), phases.data());
        REQUIRE(got == Catch::Approx(ref_max).margin(1e-5f));
    }

    // 2) accumulate_stereo_env parity (both full 4-curve and null-Mid multichannel mode)
    constexpr uint32_t bins = 2049u;
    std::vector<std::array<float, 2>> spec_l(bins);
    std::vector<std::array<float, 2>> spec_r(bins);
    for (uint32_t k = 0; k < bins; ++k) {
        if (k % 17u == 0u) {
            spec_l[k] = {0.0f, 0.0f};
            spec_r[k] = {0.0f, 0.0f};
        } else {
            const float exp_db = -165.0f + 175.0f * (static_cast<float>(k) / static_cast<float>(bins));
            const float amp = std::pow(10.0f, exp_db / 20.0f) * 2048.0f;
            const float pl = next_unit_float(rng) * static_cast<float>(kPi);
            const float pr = next_unit_float(rng) * static_cast<float>(kPi);
            spec_l[k] = {amp * std::cos(pl), amp * std::sin(pl)};
            spec_r[k] = {amp * 0.8f * std::cos(pr), amp * 0.8f * std::sin(pr)};
        }
    }

    constexpr float inv_gc = 1.0f / 2048.0f;
    constexpr float inv_gc_sq = inv_gc * inv_gc;
    constexpr float inv_gc_two_sq = (2.0f * inv_gc) * (2.0f * inv_gc);

    auto run_scalar_ref = [&](bool with_mid,
                              std::vector<float>& pm, std::vector<double>& am,
                              std::vector<float>& ps, std::vector<double>& as,
                              std::vector<float>& pl, std::vector<double>& al,
                              std::vector<float>& pr, std::vector<double>& ar) {
        for (uint32_t k = 0; k < bins; ++k) {
            const float scale = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
            const float lr = spec_l[k][0], li = spec_l[k][1];
            const float rr = spec_r[k][0], ri = spec_r[k][1];
            const float mr = 0.5f * (lr + rr), mi = 0.5f * (li + ri);
            const float sr = 0.5f * (lr - rr), si = 0.5f * (li - ri);
            const float pm_v = (mr * mr + mi * mi) * scale;
            const float ps_v = (sr * sr + si * si) * scale;
            const float pl_v = (lr * lr + li * li) * scale;
            const float pr_v = (rr * rr + ri * ri) * scale;
            if (with_mid) {
                if (pm_v > pm[k]) pm[k] = pm_v;
                am[k] += static_cast<double>(pm_v);
            }
            if (ps_v > ps[k]) ps[k] = ps_v;
            as[k] += static_cast<double>(ps_v);
            if (pl_v > pl[k]) pl[k] = pl_v;
            al[k] += static_cast<double>(pl_v);
            if (pr_v > pr[k]) pr[k] = pr_v;
            ar[k] += static_cast<double>(pr_v);
        }
    };

    for (bool with_mid : {true, false}) {
        std::vector<float> pm(bins, 0.0f), ps(bins, 0.0f), pl(bins, 0.0f), pr(bins, 0.0f);
        std::vector<double> am(bins, 0.0), as(bins, 0.0), al(bins, 0.0), ar(bins, 0.0);
        std::vector<float> rm(bins, 0.0f), rs(bins, 0.0f), rl(bins, 0.0f), rr(bins, 0.0f);
        std::vector<double> ram(bins, 0.0), ras(bins, 0.0), ral(bins, 0.0), rar(bins, 0.0);

        accumulate_stereo_env(
            spec_l.data(), spec_r.data(), bins, inv_gc_sq, inv_gc_two_sq,
            with_mid ? pm.data() : nullptr, with_mid ? am.data() : nullptr,
            ps.data(), as.data(), pl.data(), al.data(), pr.data(), ar.data());
        run_scalar_ref(with_mid, rm, ram, rs, ras, rl, ral, rr, rar);

        auto to_db = [](double p) { return 10.0 * std::log10(std::max(p, 1e-16)); };
        double max_err = 0.0;
        for (uint32_t k = 0; k < bins; ++k) {
            if (with_mid) {
                max_err = std::max(max_err, std::abs(to_db(pm[k]) - to_db(rm[k])));
                max_err = std::max(max_err, std::abs(to_db(am[k]) - to_db(ram[k])));
            }
            max_err = std::max(max_err, std::abs(to_db(ps[k]) - to_db(rs[k])));
            max_err = std::max(max_err, std::abs(to_db(as[k]) - to_db(ras[k])));
            max_err = std::max(max_err, std::abs(to_db(pl[k]) - to_db(rl[k])));
            max_err = std::max(max_err, std::abs(to_db(al[k]) - to_db(ral[k])));
            max_err = std::max(max_err, std::abs(to_db(pr[k]) - to_db(rr[k])));
            max_err = std::max(max_err, std::abs(to_db(ar[k]) - to_db(rar[k])));
        }
        INFO("with_mid=" << with_mid << " max_db_err=" << max_err);
        REQUIRE(max_err < 1e-4);
    }
}

TEST_CASE("Multi-threaded long compute_selection_metrics matches full-song metrics and cached bandpass", "[dsp][metrics]") {
    // 6.5 s stereo 48 kHz WAV = 312,000 frames (> 262,144 threshold -> actively exercises worker threads!)
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_sel_parallel_parity.wav";
    constexpr uint32_t sr = 48000u;
    constexpr uint32_t num_samples = 312000u;  // 6.5 s -> >= 2 full 3.0 s TT-DR blocks and LRA window
    constexpr uint16_t channels = 2u;
    constexpr uint16_t bps = 16u;
    const uint32_t data_bytes = num_samples * channels * (bps / 8u);
    {
        std::ofstream ofs(tmp, std::ios::binary);
        auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
        auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
        ofs.write("RIFF", 4); wu32(36u + data_bytes);
        ofs.write("WAVEfmt ", 8); wu32(16u); wu16(1u); wu16(channels);
        wu32(sr); wu32(sr * channels * (bps / 8u)); wu16(channels * (bps / 8u)); wu16(bps);
        ofs.write("data", 4); wu32(data_bytes);
        for (uint32_t i = 0; i < num_samples; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(sr);
            // Modulate amplitude across time so LRA > 0 and DR is well-defined
            const double env = (t < 3.25) ? 0.65 : 0.25;
            const double l = env * (0.55 * std::sin(kTwoPi * 300.0 * t) + 0.35 * std::sin(kTwoPi * 3200.0 * t));
            const double r = env * (0.35 * std::sin(kTwoPi * 300.0 * t) + 0.55 * std::sin(kTwoPi * 5400.0 * t));
            const int16_t sl = static_cast<int16_t>(std::lround(l * 32767.0));
            const int16_t sr_s = static_cast<int16_t>(std::lround(r * 32767.0));
            ofs.write(reinterpret_cast<const char*>(&sl), 2);
            ofs.write(reinterpret_cast<const char*>(&sr_s), 2);
        }
    }

    const auto u8 = tmp.u8string();
    const std::string path_utf8(reinterpret_cast<const char*>(u8.data()), u8.size());
    tonemap::AudioDecoder dec;
    std::string err;
    REQUIRE(dec.open(path_utf8, &err));

    std::atomic<bool> cancel{false};
    auto full_song = tonemap::compute_audio_metrics(dec, "doc-par", cancel);
    REQUIRE(full_song.has_value());

    tonemap::SelectionFullBandCache cache;
    auto sel_full = tonemap::compute_selection_metrics(dec, "doc-par", 0.0, 6.5, 0.0, 0.0, 24u, &cache);
    REQUIRE(sel_full.has_value());
    REQUIRE(sel_full->loudness_range_lu >= 0.0);
    REQUIRE(sel_full->dr_score >= 0.0);
    REQUIRE(sel_full->integrated_lufs == Catch::Approx(full_song->integrated_lufs).margin(0.05));
    REQUIRE(sel_full->true_peak_dbfs == Catch::Approx(full_song->true_peak_dbfs).margin(0.05));
    REQUIRE(sel_full->rms_dbfs == Catch::Approx(full_song->rms_dbfs).margin(0.05));
    REQUIRE(sel_full->loudness_range_lu == Catch::Approx(full_song->loudness_range_lu).margin(0.25));
    REQUIRE(sel_full->dr_score == Catch::Approx(full_song->dr_score).margin(0.15));

    // Welch linear-power average parity: full-song AVG curves (M/S/L/R) must match full-song selection AVG closely!
    REQUIRE(sel_full->avg_spectrum_db.size() == full_song->avg_spectrum_db.size());
    REQUIRE(sel_full->side_spectrum_db.size() == full_song->side_spectrum_db.size());
    REQUIRE(sel_full->left_spectrum_db.size() == full_song->left_spectrum_db.size());
    REQUIRE(sel_full->right_spectrum_db.size() == full_song->right_spectrum_db.size());
    // Check the 3 dominant tone bins (300 Hz, 3200 Hz, 5400 Hz) match closely across all 4 LRMS curves
    // (within 0.15 dB on active signal bins > -40 dB, and within 0.6 dB on -90 dB quantization floor).
    const double bin_hz = 48000.0 / 4096.0;
    for (double f_hz : {300.0, 3200.0, 5400.0}) {
        const size_t k = static_cast<size_t>(std::llround(f_hz / bin_hz));
        auto check_bin = [](float got, float ref) {
            const float tol = (ref > -40.0f) ? 0.15f : 0.6f;
            REQUIRE(got == Catch::Approx(ref).margin(tol));
        };
        check_bin(sel_full->avg_spectrum_db[k], full_song->avg_spectrum_db[k]);
        check_bin(sel_full->side_spectrum_db[k], full_song->side_spectrum_db[k]);
        check_bin(sel_full->left_spectrum_db[k], full_song->left_spectrum_db[k]);
        check_bin(sel_full->right_spectrum_db[k], full_song->right_spectrum_db[k]);
    }

    // Parallel bandpass fast path (cached) vs parallel uncached full+bandpass path
    auto bp_cached = tonemap::compute_selection_metrics(dec, "doc-par", 0.0, 6.5, 1500.0, 6500.0, 24u, &cache);
    auto bp_uncached = tonemap::compute_selection_metrics(dec, "doc-par", 0.0, 6.5, 1500.0, 6500.0, 24u, nullptr);
    REQUIRE(bp_cached.has_value());
    REQUIRE(bp_uncached.has_value());
    REQUIRE(bp_cached->has_freq_band);
    REQUIRE(bp_cached->band_lufs == Catch::Approx(bp_uncached->band_lufs).margin(1e-4));
    REQUIRE(bp_cached->band_true_peak_dbfs == Catch::Approx(bp_uncached->band_true_peak_dbfs).margin(1e-4));
    REQUIRE(bp_cached->band_rms_dbfs == Catch::Approx(bp_uncached->band_rms_dbfs).margin(1e-4));
    REQUIRE(bp_cached->band_energy_pct_box == Catch::Approx(bp_uncached->band_energy_pct_box).margin(1e-4));
    REQUIRE(bp_cached->integrated_lufs == Catch::Approx(bp_uncached->integrated_lufs).margin(1e-4));

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Benchmark full-song and long selection metrics on Innocence.flac", "[.][bench][metrics]") {
    using Clock = std::chrono::steady_clock;
    const std::string path = "d:/Coding/tonemap/materials/Innocence.flac";
    REQUIRE(std::filesystem::exists(path));

    tonemap::AudioDecoder dec;
    std::string err;
    auto t0 = Clock::now();
    REQUIRE(dec.open(path, &err));
    const double open_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();

    std::atomic<bool> cancel{false};
    auto t1 = Clock::now();
    auto m_cold = tonemap::compute_audio_metrics(dec, "bench", cancel);
    const double metrics_cold_ms = std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
    REQUIRE(m_cold.has_value());

    // Warm PCM cache run (all chunks already in RAM LRU)
    auto t2 = Clock::now();
    auto m_warm = tonemap::compute_audio_metrics(dec, "bench", cancel);
    const double metrics_warm_ms = std::chrono::duration<double, std::milli>(Clock::now() - t2).count();
    REQUIRE(m_warm.has_value());

    // Full-song selection (Ctrl+Double-Click 0..233s): 44.74M frames @ 192 kHz!
    tonemap::SelectionFullBandCache cache;
    const double dur = dec.meta().duration_sec;
    auto t3 = Clock::now();
    auto sel_full = tonemap::compute_selection_metrics(dec, "bench", 0.0, dur, 0.0, 0.0, 24u, &cache);
    const double sel_full_ms = std::chrono::duration<double, std::milli>(Clock::now() - t3).count();
    REQUIRE(sel_full.has_value());

    // Alt+Drag bandpass sweep on full song (hits SelectionFullBandCache + parallel bandpass)
    auto t4 = Clock::now();
    auto sel_bp_cached = tonemap::compute_selection_metrics(dec, "bench", 0.0, dur, 500.0, 8000.0, 24u, &cache);
    const double sel_bp_cached_ms = std::chrono::duration<double, std::milli>(Clock::now() - t4).count();
    REQUIRE(sel_bp_cached.has_value());

    // Typical 30 s selection
    tonemap::SelectionFullBandCache cache30;
    auto t5 = Clock::now();
    auto sel_30 = tonemap::compute_selection_metrics(dec, "bench", 30.0, 60.0, 0.0, 0.0, 24u, &cache30);
    const double sel_30_ms = std::chrono::duration<double, std::milli>(Clock::now() - t5).count();
    REQUIRE(sel_30.has_value());

    std::printf(
        "\n=== Innocence.flac (192kHz/24-bit/233s) Benchmark ===\n"
        "  open()                            : %7.1f ms\n"
        "  compute_audio_metrics (cold dec)  : %7.1f ms  (LUFS=%.2f TP=%.2f LRA=%.2f DR=%.2f)\n"
        "  compute_audio_metrics (warm RAM)  : %7.1f ms\n"
        "  selection full-song (233s)        : %7.1f ms  (LUFS=%.2f TP=%.2f LRA=%.2f DR=%.2f)\n"
        "  selection full-song Alt+Drag BP   : %7.1f ms  (BP LUFS=%.2f TP=%.2f)\n"
        "  selection 30s full-band           : %7.1f ms\n\n",
        open_ms,
        metrics_cold_ms, m_cold->integrated_lufs, m_cold->true_peak_dbfs, m_cold->loudness_range_lu, m_cold->dr_score,
        metrics_warm_ms,
        sel_full_ms, sel_full->integrated_lufs, sel_full->true_peak_dbfs, sel_full->loudness_range_lu, sel_full->dr_score,
        sel_bp_cached_ms, sel_bp_cached->band_lufs, sel_bp_cached->band_true_peak_dbfs,
        sel_30_ms);
}

TEST_CASE("Benchmark AVX2+FMA vs PFFFT fallback and vectorized complex_to_db", "[.][bench][fft]") {
    using namespace tonemap::dsp::detail;
    using Clock = std::chrono::steady_clock;

    auto& cache = FftPlanCache::instance();
    ThreadFftBuffers bufs;

    const uint32_t sizes[] = {512u, 1024u, 2048u, 4096u, 8192u, 16384u, 65536u};
    std::printf("\n=== CPU R2C FFT Benchmark (Active: %s vs Fallback) ===\n", cpu_fft_backend_name());
    for (uint32_t n : sizes) {
        const FftR2cPlan* primary = cache.get_r2c(n);
        auto fallback = cache.create_fallback_r2c(n);
        bufs.ensure(n);

        uint32_t rng = 0x9E3779B9u ^ n;
        for (uint32_t i = 0; i < n; ++i) bufs.in[i] = next_unit_float(rng);

        const int iters = (n <= 4096u) ? 20000 : ((n <= 16384u) ? 4000 : 1000);
        // Warmup
        for (int i = 0; i < 100; ++i) {
            primary->execute(bufs);
            fallback->execute(bufs);
        }

        auto t0 = Clock::now();
        volatile float sink = 0.0f;
        for (int i = 0; i < iters; ++i) {
            primary->execute(bufs);
            sink += bufs.out[1][0];
        }
        const double us_primary =
            std::chrono::duration<double, std::micro>(Clock::now() - t0).count() / static_cast<double>(iters);

        auto t1 = Clock::now();
        for (int i = 0; i < iters; ++i) {
            fallback->execute(bufs);
            sink += bufs.out[1][0];
        }
        const double us_fallback =
            std::chrono::duration<double, std::micro>(Clock::now() - t1).count() / static_cast<double>(iters);

        std::printf(
            "  N=%6u: %-8s = %7.2f us | %-6s = %7.2f us | speedup = %.2fx\n",
            n,
            primary->backend_name(),
            us_primary,
            fallback->backend_name(),
            us_fallback,
            us_fallback / std::max(us_primary, 1e-9));
        (void)sink;
    }

    // fft_complex_to_db benchmark (4097 bins, typical 8192 FFT)
    constexpr uint32_t bins = 4097u;
    std::vector<std::array<float, 2>> spec(bins);
    std::vector<float> out_db(bins);
    uint32_t rng = 0xABCDEF01u;
    for (uint32_t k = 0; k < bins; ++k) {
        spec[k][0] = next_unit_float(rng) * 100.0f;
        spec[k][1] = next_unit_float(rng) * 100.0f;
    }
    constexpr int db_iters = 20000;
    volatile float db_sink = 0.0f;
    auto td0 = Clock::now();
    for (int i = 0; i < db_iters; ++i) {
        fft_complex_to_db(spec.data(), bins, 4096.0, out_db.data());
        db_sink += out_db[10];
    }
    const double us_db_vec =
        std::chrono::duration<double, std::micro>(Clock::now() - td0).count() / static_cast<double>(db_iters);

    auto td1 = Clock::now();
    for (int i = 0; i < db_iters; ++i) {
        fft_complex_to_db_scalar(spec.data(), bins, 4096.0, out_db.data());
        db_sink += out_db[10];
    }
    const double us_db_scalar =
        std::chrono::duration<double, std::micro>(Clock::now() - td1).count() / static_cast<double>(db_iters);
    std::printf(
        "\n=== fft_complex_to_db (bins=%u) ===\n  AVX2 8-wide = %6.2f us | Scalar = %6.2f us | speedup = %.2fx\n\n",
        bins,
        us_db_vec,
        us_db_scalar,
        us_db_scalar / std::max(us_db_vec, 1e-9));
    (void)db_sink;
    REQUIRE(us_db_vec > 0.0);
}
