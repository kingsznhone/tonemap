#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "test_helpers.hpp"
#include "tonemap/audio_decoder.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/types.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace tonemap::test_helpers;

namespace {

struct GpuStateGuard {
    bool prev = tonemap::dsp::is_gpu_compute_enabled();
    ~GpuStateGuard() { tonemap::dsp::set_gpu_compute_enabled(prev); }
};

}  // namespace

TEST_CASE("Vulkan Compute backend auto-probes hardware GPU (never software) and matches CPU FFT calibration", "[dsp][vulkan]") {
    GpuStateGuard gpu_guard;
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

    // Verify CPU vs GPU parity across ALL interactive modes (including odd last-tile width!)
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vk_parity_1khz.wav";
    write_test_wav_16bit(tmp, 48000, 1.37, 1000.0);  // non-round duration creates odd-width last tile

    tonemap::AudioDecoder dec;
    std::string err;
    REQUIRE(dec.open(path_to_utf8(tmp), &err));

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
    const std::string wav_utf8 = path_to_utf8(tmp);
    check_tail_rms(wav_utf8);

    // Also test a real FLAC file if present in local materials/ or audit tmp/
    const std::filesystem::path flac_candidates[] = {
        std::filesystem::path("materials") / "Studio_Master_96kHz.flac",
        std::filesystem::path("tmp") / "audit_1.1.0" / "seek.flac",
    };
    for (const auto& flac_mat : flac_candidates) {
        if (std::filesystem::is_regular_file(flac_mat)) {
            check_tail_rms(path_to_utf8(flac_mat));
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

TEST_CASE("Vulkan odd-batch R2C trailing tile and order-independence across boundary widths", "[dsp][vulkan][wavelet]") {
    GpuStateGuard gpu_guard;

    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vk_odd_batch_tail.wav";
    constexpr uint32_t sr = 44100u;
    // 57.6 s @ 44.1 kHz -> Wavelet LOD 1 has step=640, total_cols=3969, sub_frames=3:
    // tile 6 has width=512 (virtual_width=1536, fft_batch=2048),
    // tile 7 has width=385 (virtual_width=1155 ODD, fft_batch=2048).
    // Without clearing unused trailing R2C batches [1155, 2048), VkFFT's 2-for-1 real packing
    // pairs batch 1154 with stale batch 1155 from tile 6 and compounds it by sqrt(N) per octave.
    constexpr uint32_t total_samples = 2540160u;
    constexpr uint32_t tone_samples = 55u * sr;
    std::vector<int16_t> pcm(total_samples, 0);
    for (uint32_t i = 0; i < tone_samples; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sr);
        const double s = 0.35 * std::sin(kTwoPi * 90.0 * t) +
                         0.35 * std::sin(kTwoPi * 260.0 * t) +
                         0.25 * std::sin(kTwoPi * 720.0 * t);
        pcm[i] = static_cast<int16_t>(std::lround(s * 30000.0));
    }
    write_mono_i16_wav(tmp, sr, pcm);

    tonemap::AudioDecoder dec;
    REQUIRE(dec.open(path_to_utf8(tmp)));

    for (const tonemap::TransformMode mode : {
             tonemap::TransformMode::Wavelet,
             tonemap::TransformMode::Reassigned,
             tonemap::TransformMode::Stft,
             tonemap::TransformMode::MultiRes}) {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = mode;
        cfg.reassigned_2d = true;
        cfg.window_size = 4096u;
        const auto lods = tonemap::dsp::build_lod_pyramid(dec.total_samples(), dec.sample_rate(), cfg);
        REQUIRE(lods.size() >= 2u);

        const uint32_t lod = 1u;
        const auto& info = lods[lod];
        REQUIRE(info.num_tiles >= 2u);
        const uint32_t prev_tx = info.num_tiles - 2u;
        const uint32_t last_tx = info.num_tiles - 1u;

        // 1) Order independence: dirty GPU persistent buffers with hot full-width tile first,
        //    then immediately compute odd-width silent tail tile, and compare against CPU reference.
        tonemap::dsp::set_gpu_compute_enabled(true);
        auto hot_prev = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, prev_tx);
        REQUIRE(hot_prev.has_value());
        auto dirty_last = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, last_tx);
        REQUIRE(dirty_last.has_value());

        tonemap::dsp::set_gpu_compute_enabled(false);
        auto cpu_last = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, last_tx);
        REQUIRE(cpu_last.has_value());
        tonemap::dsp::set_gpu_compute_enabled(true);

        const uint32_t w = dirty_last->header.width;
        const uint32_t h = dirty_last->header.height;
        REQUIRE(w == cpu_last->header.width);
        REQUIRE(h == cpu_last->header.height);
        REQUIRE(w > 2u);
        REQUIRE(h > 16u);

        float max_last_col_db = -160.0f;
        float max_silent_diff_db = 0.0f;
        for (uint32_t y = 0; y < h; ++y) {
            const float g_last = tonemap::decode_db(dirty_last->quantized_db[static_cast<size_t>(y) * w + (w - 1u)]);
            const float c_last = tonemap::decode_db(cpu_last->quantized_db[static_cast<size_t>(y) * w + (w - 1u)]);
            max_last_col_db = std::max(max_last_col_db, g_last);
            max_silent_diff_db = std::max(max_silent_diff_db, std::abs(g_last - c_last));
        }
        INFO("mode=" << static_cast<int>(mode) << " last_col_max_db=" << max_last_col_db
                     << " diff_vs_cpu=" << max_silent_diff_db);
        REQUIRE(max_last_col_db < -120.0f);
        REQUIRE(max_silent_diff_db < 0.25f);
    }

    // 2) Boundary widths (width = 1, 3, 255, 511) rendered right after hot full-width buffers:
    //    forces tiny and odd widths through Wavelet/Reassigned/STFT/MultiRes GPU paths.
    constexpr uint32_t b_sr = 48000u;
    for (const uint32_t target_cols : {1u, 3u, 255u, 511u}) {
        const auto b_tmp = std::filesystem::temp_directory_path() /
            ("tonemap_boundary_w" + std::to_string(target_cols) + ".wav");
        // For Wavelet @ 48 kHz (hop_min = 11), pick exact sample count = target_cols * 11
        // so finest/only LOD has width == target_cols (1, 3, 255, 511) with pure silence.
        const uint32_t n_samp = std::max<uint32_t>(11u, target_cols * 11u);
        std::vector<int16_t> sil(n_samp, 0);
        write_mono_i16_wav(b_tmp, b_sr, sil);

        tonemap::AudioDecoder bdec;
        REQUIRE(bdec.open(path_to_utf8(b_tmp)));
        for (const tonemap::TransformMode mode : {
                 tonemap::TransformMode::Wavelet,
                 tonemap::TransformMode::Reassigned,
                 tonemap::TransformMode::Stft,
                 tonemap::TransformMode::MultiRes}) {
            tonemap::SpectrogramConfig cfg{};
            cfg.transform_mode = mode;
            cfg.reassigned_2d = true;
            cfg.window_size = 1024u;
            const auto lods = tonemap::dsp::build_lod_pyramid(bdec.total_samples(), bdec.sample_rate(), cfg);
            REQUIRE(!lods.empty());
            tonemap::dsp::set_gpu_compute_enabled(true);
            auto tile = tonemap::dsp::compute_tile(bdec, cfg, lods, 1u, 0u, 0u);
            REQUIRE(tile.has_value());
            float max_db = -160.0f;
            for (const uint16_t q : tile->quantized_db) {
                max_db = std::max(max_db, tonemap::decode_db(q));
            }
            INFO("target_cols=" << target_cols << " mode=" << static_cast<int>(mode) << " max_db=" << max_db);
            REQUIRE(max_db < -120.0f);
        }
        std::error_code bec;
        std::filesystem::remove(b_tmp, bec);
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

TEST_CASE("Vulkan GPU matches CPU FFT pixel-by-pixel across all transforms, channels, and LODs", "[dsp][vulkan][diff]") {
    GpuStateGuard gpu_guard;

    tonemap::dsp::set_gpu_compute_enabled(true);
    const auto backend = tonemap::dsp::compute_backend_info();
    if (backend.kind == tonemap::ComputeBackendKind::Cpu) {
        // Headless CI without a hardware Vulkan GPU: skip differential GPU vs CPU check cleanly.
        SUCCEED("No hardware Vulkan GPU available; skipping GPU vs CPU pixel differential check");
        return;
    }

    // 6.5 s + odd 13 samples @ 48 kHz stereo: loud multi-tone + impulse + stereo pan for [0, 4.8s),
    // followed by pure zero silence [4.8s, 6.5s] so both active spectra and silent tails are audited.
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_vk_cpu_diff.wav";
    constexpr uint32_t sr = 48000u;
    constexpr uint32_t total_frames = sr * 6u + sr / 2u + 13u;
    constexpr uint32_t active_frames = sr * 4u + (sr * 4u) / 5u;
    std::vector<double> l(total_frames, 0.0), r(total_frames, 0.0);
    for (uint32_t i = 0; i < active_frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sr);
        const double low = 0.25 * std::sin(kTwoPi * 110.0 * t);
        const double mid = 0.30 * std::sin(kTwoPi * 1200.0 * t);
        const double hi = 0.20 * std::sin(kTwoPi * 6400.0 * t);
        l[i] = low + mid + 0.3 * hi;
        r[i] = low + 0.3 * mid + hi;
    }
    // Inject a single-sample impulse at t = 2.0 s to stress 2D time reassignment
    l[sr * 2u] += 0.35;
    r[sr * 2u] += 0.35;
    write_stereo_float_wav(tmp, sr, 32u, l, r);

    tonemap::AudioDecoder dec;
    REQUIRE(dec.open(path_to_utf8(tmp)));

    struct DiffCase {
        tonemap::TransformMode mode;
        bool reassigned_2d;
        tonemap::ChannelMode ch;
    };
    const std::vector<DiffCase> cases = {
        {tonemap::TransformMode::Stft, false, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::Stft, true, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::MultiRes, false, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::MultiRes, true, tonemap::ChannelMode::Side},
        {tonemap::TransformMode::Wavelet, false, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::Wavelet, true, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::Reassigned, false, tonemap::ChannelMode::MonoMix},
        {tonemap::TransformMode::Reassigned, true, tonemap::ChannelMode::StereoPan},
    };

    for (const auto& tc : cases) {
        tonemap::SpectrogramConfig cfg{};
        cfg.transform_mode = tc.mode;
        cfg.reassigned_2d = tc.reassigned_2d;
        cfg.channel_mode = tc.ch;
        cfg.window_size = 2048u;
        const auto lods = tonemap::dsp::build_lod_pyramid(dec.total_samples(), dec.sample_rate(), cfg);
        REQUIRE(!lods.empty());

        // Audit both LOD 0 (overview / multi-subframe) and the last tile of a finer LOD (2D/odd-tail)
        std::vector<uint32_t> test_lods = {0u};
        if (lods.size() >= 2u) {
            test_lods.push_back(static_cast<uint32_t>(std::min<size_t>(2u, lods.size() - 1u)));
        }

        for (const uint32_t lod : test_lods) {
            const uint32_t last_tx = lods[lod].num_tiles - 1u;

            tonemap::dsp::set_gpu_compute_enabled(true);
            if (last_tx > 0u) {
                (void)tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, last_tx - 1u);
            }
            auto gpu = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, last_tx);

            tonemap::dsp::set_gpu_compute_enabled(false);
            auto cpu = tonemap::dsp::compute_tile(dec, cfg, lods, 1u, lod, last_tx);
            tonemap::dsp::set_gpu_compute_enabled(true);

            REQUIRE(gpu.has_value());
            REQUIRE(cpu.has_value());
            const uint32_t w = gpu->header.width;
            const uint32_t h = gpu->header.height;
            REQUIRE(w == cpu->header.width);
            REQUIRE(h == cpu->header.height);
            REQUIRE(gpu->quantized_db.size() == cpu->quantized_db.size());

            double sum_abs_active = 0.0;
            size_t count_active = 0;
            size_t count_over_half_db = 0;
            float max_active_diff = 0.0f;
            float max_tail_gpu_db = -160.0f;
            float max_tail_cpu_db = -160.0f;

            for (uint32_t x = 0; x < w; ++x) {
                const double t_col = gpu->header.start_sec + static_cast<double>(x) * gpu->header.step_sec;
                const bool in_silent_tail = (t_col > 5.8);
                for (uint32_t y = 0; y < h; ++y) {
                    const size_t idx = static_cast<size_t>(y) * w + x;
                    const float gdb = tonemap::decode_db(gpu->quantized_db[idx]);
                    const float cdb = tonemap::decode_db(cpu->quantized_db[idx]);
                    if (in_silent_tail) {
                        max_tail_gpu_db = std::max(max_tail_gpu_db, gdb);
                        max_tail_cpu_db = std::max(max_tail_cpu_db, cdb);
                    }
                    if (std::max(gdb, cdb) > -95.0f) {
                        const float diff = std::abs(gdb - cdb);
                        sum_abs_active += diff;
                        ++count_active;
                        if (diff > 0.5f) ++count_over_half_db;
                        max_active_diff = std::max(max_active_diff, diff);
                    }
                }
            }

            const double mae = count_active > 0 ? (sum_abs_active / static_cast<double>(count_active)) : 0.0;
            const double frac_over_half = count_active > 0
                ? (static_cast<double>(count_over_half_db) / static_cast<double>(count_active))
                : 0.0;
            INFO("mode=" << static_cast<int>(tc.mode) << " r2d=" << tc.reassigned_2d
                         << " ch=" << static_cast<int>(tc.ch) << " lod=" << lod
                         << " mae=" << mae << " max_diff=" << max_active_diff
                         << " frac>0.5dB=" << frac_over_half
                         << " tail_gpu=" << max_tail_gpu_db << " tail_cpu=" << max_tail_cpu_db);
            // Active pixels must match tightly (2D reassignment allows rare 1-bin float32 tie flips)
            REQUIRE(mae < (tc.reassigned_2d ? 0.15 : 0.05));
            REQUIRE(frac_over_half < (tc.reassigned_2d ? 0.015 : 0.001));
            REQUIRE(max_active_diff < (tc.reassigned_2d ? 2.5f : 0.5f));
            // Pure silent tail must stay silent on both GPU and CPU and agree tightly (catches buffer bleed)
            REQUIRE(max_tail_gpu_db < -110.0f);
            REQUIRE(max_tail_cpu_db < -110.0f);
            REQUIRE(std::abs(max_tail_gpu_db - max_tail_cpu_db) < 0.5f);

            if (tc.ch == tonemap::ChannelMode::StereoPan) {
                REQUIRE(gpu->stereo_pan.size() == cpu->stereo_pan.size());
                double pan_mae = 0.0;
                size_t pan_n = 0;
                for (size_t i = 0; i < gpu->stereo_pan.size(); ++i) {
                    if (tonemap::decode_db(cpu->quantized_db[i]) > -60.0f) {
                        pan_mae += std::abs(static_cast<int>(gpu->stereo_pan[i]) - static_cast<int>(cpu->stereo_pan[i]));
                        ++pan_n;
                    }
                }
                if (pan_n > 0) {
                    REQUIRE(pan_mae / static_cast<double>(pan_n) < 2.0);
                }
            }
        }
    }

    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}
