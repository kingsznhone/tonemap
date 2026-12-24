#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "test_helpers.hpp"
#include "tonemap/audio_decoder.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/playback_engine.hpp"
#include "tonemap/types.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tonemap::test_helpers;

TEST_CASE("Engine concurrent async tiles, generation cancellation, and metrics", "[engine]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_test_sine_1khz.wav";
    write_test_wav_16bit(tmp, 48000, 4.0, 1000.0);

    tonemap::Engine engine;
    std::string err;
    auto meta = engine.open_document(path_to_utf8(tmp), &err, false);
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

        tonemap::AudioDecoder dec(1024ULL * 1024ULL);  // 1 MB cache -> exceeds_pcm_cache() == true
        std::string err;
        REQUIRE(dec.open(path_to_utf8(tmp), &err));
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

TEST_CASE("Engine shutdown drains queued async tile tasks safely without UAF", "[engine][lifecycle]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_shutdown_stress.wav";
    write_test_wav_16bit(tmp, 48000, 6.0, 1000.0);
    const std::string path_utf8 = path_to_utf8(tmp);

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
    const std::string path_utf8 = path_to_utf8(tmp);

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

    auto dec = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    REQUIRE(dec->open(path_to_utf8(tmp)));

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

    auto dec = std::make_shared<tonemap::AudioDecoder>(16ULL * 1024 * 1024);
    REQUIRE(dec->open(path_to_utf8(tmp)));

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

TEST_CASE("Engine sample_waveform_range returns calibrated TMW1 envelope and raw PCM across channel modes and Over-0dBFS float", "[engine][waveform]") {
    const auto tmp = std::filesystem::temp_directory_path() / "tonemap_wave_tmw1_test.wav";
    constexpr uint32_t sr = 48000u;
    constexpr uint32_t n = sr * 2u;
    const double over_amp = std::pow(10.0, 3.0 / 20.0);  // +3.0 dBFS (~1.4125) on L, 0.5 (-6 dBFS) on R
    std::vector<double> l(n), r(n);
    for (uint32_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sr);
        l[i] = over_amp * std::sin(kTwoPi * 440.0 * t);
        r[i] = 0.5 * std::sin(kTwoPi * 440.0 * t);
    }
    write_stereo_float_wav(tmp, sr, 32u, l, r);

    tonemap::Engine engine;
    auto meta = engine.open_document(path_to_utf8(tmp), nullptr, false);
    REQUIRE(meta.has_value());

    // 1) Envelope mode over full 2.0 s (dual stereo lanes L + R, world-aligned power-of-2 buckets)
    {
        const auto env = engine.sample_waveform_range(meta->doc_id, 0.0, 2.0, 512u, tonemap::ChannelMode::MonoMix);
        REQUIRE(env.size() >= 36u);
        REQUIRE(env[0] == 'T');
        REQUIRE(env[1] == 'M');
        REQUIRE(env[2] == 'W');
        REQUIRE(env[3] == '1');
        REQUIRE(env[4] == 0u);  // envelope mode
        REQUIRE(env[5] == 2u);  // stereo dual lanes
        REQUIRE((env[6] & tonemap::kWaveFlagFloatPcm) != 0u);
        REQUIRE((env[6] & tonemap::kWaveFlagHasClip) != 0u);

        uint32_t env_cols = 0;
        std::memcpy(&env_cols, env.data() + 8, 4);
        REQUIRE(env_cols >= 256u);
        REQUIRE(env_cols <= 512u);
        REQUIRE(env.size() == 36u + 2u * static_cast<size_t>(env_cols) * 3u * sizeof(float));

        float max_peak = 0.0f;
        std::memcpy(&max_peak, env.data() + 32, 4);
        REQUIRE(max_peak == Catch::Approx(static_cast<float>(over_amp)).margin(0.02f));

        const uint32_t mid_c = env_cols / 2u;
        float l_max = 0.0f, r_max = 0.0f;
        std::memcpy(&l_max, env.data() + 36u + (mid_c * 3u + 1u) * 4u, 4);
        std::memcpy(&r_max, env.data() + 36u + ((env_cols + mid_c) * 3u + 1u) * 4u, 4);
        REQUIRE(l_max == Catch::Approx(static_cast<float>(over_amp)).margin(0.05f));
        REQUIRE(r_max == Catch::Approx(0.5f).margin(0.03f));

        // Translation invariance: overlapping world-aligned buckets across shifted windows match bit-for-bit
        const auto w_a = engine.sample_waveform_range(meta->doc_id, 0.20, 1.20, 512u, tonemap::ChannelMode::MonoMix);
        const auto w_b = engine.sample_waveform_range(meta->doc_id, 0.37, 1.37, 512u, tonemap::ChannelMode::MonoMix);
        double a_t0 = 0.0, a_t1 = 0.0, b_t0 = 0.0, b_t1 = 0.0;
        uint32_t a_n = 0, b_n = 0;
        std::memcpy(&a_n, w_a.data() + 8, 4);
        std::memcpy(&b_n, w_b.data() + 8, 4);
        std::memcpy(&a_t0, w_a.data() + 16, 8);
        std::memcpy(&a_t1, w_a.data() + 24, 8);
        std::memcpy(&b_t0, w_b.data() + 16, 8);
        std::memcpy(&b_t1, w_b.data() + 24, 8);
        const double col_dt_a = (a_t1 - a_t0) / static_cast<double>(a_n);
        const double col_dt_b = (b_t1 - b_t0) / static_cast<double>(b_n);
        REQUIRE(col_dt_a == Catch::Approx(col_dt_b).margin(1e-9));
        const int shift = static_cast<int>(std::llround((b_t0 - a_t0) / col_dt_a));
        REQUIRE(shift > 0);
        REQUIRE(shift + 10 < static_cast<int>(a_n));
        for (int k = 0; k < 10; ++k) {
            float a_mx = 0.0f, b_mx = 0.0f;
            std::memcpy(&a_mx, w_a.data() + 36u + (static_cast<size_t>(shift + k) * 3u + 1u) * 4u, 4);
            std::memcpy(&b_mx, w_b.data() + 36u + (static_cast<size_t>(k) * 3u + 1u) * 4u, 4);
            REQUIRE(a_mx == Catch::Approx(b_mx).margin(1e-6f));
        }
    }

    // 2) Deep-zoom raw PCM mode over 5 ms (240 frames <= 2 * 512) + single Side lane
    {
        const auto raw = engine.sample_waveform_range(meta->doc_id, 0.5, 0.505, 512u, tonemap::ChannelMode::Side);
        REQUIRE(raw.size() > 36u);
        REQUIRE(raw[4] == 1u);  // raw sample mode
        REQUIRE(raw[5] == 1u);  // single lane for Side
        uint32_t count = 0;
        std::memcpy(&count, raw.data() + 8, 4);
        REQUIRE(count >= 238u);
        REQUIRE(count <= 242u);
        REQUIRE(raw.size() == 36u + static_cast<size_t>(count) * sizeof(float));

        float max_peak = 0.0f;
        std::memcpy(&max_peak, raw.data() + 32, 4);
        REQUIRE(max_peak == Catch::Approx(0.5f * (static_cast<float>(over_amp) - 0.5f)).margin(0.02f));
    }

    REQUIRE(engine.close_document(meta->doc_id));
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}
