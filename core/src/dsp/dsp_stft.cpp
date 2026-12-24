#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace tonemap::dsp::detail {

ReassignWindowSet make_reassign_windows(
    WindowFunction fn,
    uint32_t win_len,
    uint32_t fft_size,
    float kaiser_beta) {
    ReassignWindowSet ws;
    ws.base = make_window(fn, win_len, kaiser_beta);
    ws.deriv.resize(win_len, 0.0f);
    ws.ramp.resize(win_len, 0.0f);

    const double denom = static_cast<double>(std::max(1u, win_len));
    const double dph_dn = kTwoPi / denom;
    const double half_w = 0.5 * static_cast<double>(win_len);

    double sum_sq = 0.0;
    for (uint32_t n = 0; n < win_len; ++n) {
        const double g = static_cast<double>(ws.base.weights[n]);
        sum_sq += g * g;
        ws.ramp[n] = static_cast<float>((static_cast<double>(n) - half_w) * g);

        if (fn != WindowFunction::Kaiser) {
            const double ph = dph_dn * static_cast<double>(n);
            double dg = 0.0;
            switch (fn) {
                case WindowFunction::Hann:
                    dg = 0.5 * std::sin(ph) * dph_dn;
                    break;
                case WindowFunction::Hamming:
                    dg = 0.46 * std::sin(ph) * dph_dn;
                    break;
                case WindowFunction::BlackmanHarris:
                    dg = (0.48829 * std::sin(ph)
                          - 2.0 * 0.14128 * std::sin(2.0 * ph)
                          + 3.0 * 0.01168 * std::sin(3.0 * ph)) * dph_dn;
                    break;
                case WindowFunction::FlatTop:
                    dg = (0.41663158 * std::sin(ph)
                          - 2.0 * 0.277263158 * std::sin(2.0 * ph)
                          + 3.0 * 0.083578947 * std::sin(3.0 * ph)
                          - 4.0 * 0.006947368 * std::sin(4.0 * ph)) * dph_dn;
                    break;
                case WindowFunction::Kaiser:
                    break;
            }
            ws.deriv[n] = static_cast<float>(dg);
        }
    }

    if (fn == WindowFunction::Kaiser && win_len >= 2u) {
        ws.deriv[0] = ws.base.weights[1] - ws.base.weights[0];
        for (uint32_t n = 1; n + 1 < win_len; ++n) {
            ws.deriv[n] = 0.5f * (ws.base.weights[n + 1] - ws.base.weights[n - 1]);
        }
        ws.deriv[win_len - 1] = ws.base.weights[win_len - 1] - ws.base.weights[win_len - 2];
    }

    const double gc2 = ws.base.coherent_gain * ws.base.coherent_gain;
    const double enbw_total = static_cast<double>(fft_size) * sum_sq / std::max(gc2, 1e-12);
    ws.inv_enbw = 1.0 / std::max(enbw_total, 1.0);
    return ws;
}

std::optional<RenderedTile> compute_tile_stft(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();
    const uint32_t win_len = cfg.window_size;
    const int64_t half_win = static_cast<int64_t>(win_len / 2);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) {
        return std::nullopt;
    }
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    // Peak max-pooling sub-frames for coarse LODs (docs/dsp-and-rendering.md):
    // When step_samples > window_size/2, sample up to 6 sub-positions per column
    // and take bin-wise max so transients/clicks are preserved even at LOD 0 overview.
    const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
    const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));

    uint32_t sub_frames = 1;
    if (step_samples > 2 * hop_min) {
        const int64_t ratio = step_samples / std::max<int64_t>(hop_min, static_cast<int64_t>(win_len / 2));
        const int64_t max_subs = (fft_size >= 16384u && step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 6;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    // Batch-read all PCM samples when the tile span fits comfortably in <= 16 MB;
    // on coarse overview LODs of multi-hour recordings, use sparse per-frame reads
    // (16-128 KB buffer instead of 650 MB+ contiguous allocation!).
    constexpr size_t kMaxBatchPcmSamples = 4u * 1024u * 1024u;
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1) * step_samples +
        (sub_frames > 1 ? step_samples : 0);
    const int64_t read_start = first_center - (sub_frames > 1u ? step_samples / 2 : 0) - half_win;
    const int64_t read_end = last_center + static_cast<int64_t>(win_len) - half_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));
    const bool sparse_read = (read_count > kMaxBatchPcmSamples);
    if (sparse_read && step_samples > static_cast<int64_t>(sr)) {
        sub_frames = std::min<uint32_t>(sub_frames, 2u);
    }

    if (is_cancelled && is_cancelled()) {
        return std::nullopt;
    }

    std::vector<float> pcm;
    if (!sparse_read) {
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
    }
    std::vector<float> sparse_buf;

    const WindowData win = make_window(cfg.window_fn, win_len, cfg.kaiser_beta);
    const FftR2cPlan* plan = FftPlanCache::instance().get_r2c(fft_size);
    auto& bufs = thread_fft_buffers();
    bufs.ensure(fft_size);

    const bool use_mel_tile = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel_tile ? info.tile_height : bins;
    MelProjectionLut mel_lut;
    if (use_mel_tile) {
        mel_lut = MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5);
    }

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = out_rows;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(out_rows));

    std::vector<float> col_db(bins, kDbMin);
    std::vector<float> sub_db(bins, kDbMin);

    auto eval_frame_at = [&](int64_t center, float* dst_db) {
        const int64_t sample_pos = center - half_win;
        if (sparse_read) {
            decoder.read_mono(sample_pos, win_len, cfg.channel_mode, cfg.channel_index, sparse_buf);
            execute_frame_db(sparse_buf.data(), sparse_buf.size(), win, fft_size, plan, bufs, dst_db);
        } else {
            const size_t offset = static_cast<size_t>(std::max<int64_t>(0, sample_pos - read_start));
            const size_t avail = offset < pcm.size() ? (pcm.size() - offset) : 0;
            execute_frame_db(pcm.data() + offset, avail, win, fft_size, plan, bufs, dst_db);
        }
    };

    for (uint32_t x = 0; x < width; ++x) {
        // Poll cancellation every 16 columns
        if ((x & 15u) == 0u && is_cancelled && is_cancelled()) {
            return std::nullopt;
        }

        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        if (sub_frames == 1) {
            eval_frame_at(col_center, col_db.data());
        } else {
            std::fill(col_db.begin(), col_db.end(), kDbMin);
            for (uint32_t s = 0; s < sub_frames; ++s) {
                const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                eval_frame_at(sub_center, sub_db.data());
                for (uint32_t k = 0; k < bins; ++k) {
                    if (sub_db[k] > col_db[k]) {
                        col_db[k] = sub_db[k];
                    }
                }
            }
        }

        // Store row-major: y * width + x (y = 0 is 0 Hz, y = out_rows - 1 is Nyquist)
        if (use_mel_tile) {
            for (uint32_t y = 0; y < out_rows; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(mel_lut.sample_db(col_db.data(), y));
            }
        } else {
            for (uint32_t y = 0; y < bins; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
            }
        }
    }

    return tile;
}

std::optional<RenderedTile> compute_tile_stft_reassigned(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint32_t win_len = cfg.window_size;
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();
    const int64_t half_win = static_cast<int64_t>(win_len / 2u);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return std::nullopt;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
    const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));

    uint32_t sub_frames = 1;
    if (step_samples > 2 * hop_min) {
        const int64_t ratio = step_samples / std::max<int64_t>(hop_min, static_cast<int64_t>(win_len / 2u));
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 4));
    }

    // Fine LODs (sub_frames == 1) use full 2D time-frequency reassignment with tile-edge halo columns.
    // Coarse overview LODs (sub_frames > 1) automatically fall back to 1D FSST so peak-pooling never drops energy.
    const bool enable_time = (sub_frames == 1u);
    const double max_time_shift_cols = std::clamp(
        0.35 * static_cast<double>(win_len) / static_cast<double>(step_samples), 1.0, 8.0);
    const int64_t halo = enable_time ? static_cast<int64_t>(std::ceil(max_time_shift_cols)) : 0;

    constexpr size_t kMaxBatchPcmSamples = 4u * 1024u * 1024u;  // 16 MB max contiguous PCM per tile
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples -
        (sub_frames > 1u ? step_samples / 2 : 0);
    const int64_t halo_last_center = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);
    const int64_t read_start = halo_first_center - half_win;
    const int64_t read_end = halo_last_center + static_cast<int64_t>(win_len) - half_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));
    const bool sparse_read = (read_count > kMaxBatchPcmSamples);
    if (sparse_read && step_samples > static_cast<int64_t>(sr)) {
        sub_frames = std::min<uint32_t>(sub_frames, 2u);
    }

    if (is_cancelled && is_cancelled()) return std::nullopt;

    std::vector<float> pcm;
    if (!sparse_read) {
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
    }
    std::vector<float> sparse_buf;

    const ReassignWindowSet rwin = make_reassign_windows(cfg.window_fn, win_len, fft_size, cfg.kaiser_beta);
    const FftR2cPlan* plan = FftPlanCache::instance().get_r2c(fft_size);
    auto& bufs = thread_fft_buffers();
    bufs.ensure(fft_size);

    const bool use_mel_tile = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel_tile ? info.tile_height : bins;
    MelProjectionLut mel_lut;
    if (use_mel_tile) {
        mel_lut = MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5);
    }

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = out_rows;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(out_rows));

    const float inv_gc = static_cast<float>(1.0 / std::max(rwin.base.coherent_gain, 1e-12));
    const float pow_scale_edge = inv_gc * inv_gc;
    const float pow_scale_int = 4.0f * pow_scale_edge;
    const float dk_factor = static_cast<float>(static_cast<double>(fft_size) / kTwoPi);
    const float inv_step_samples = static_cast<float>(1.0 / static_cast<double>(step_samples));
    const float inv_enbw_f = static_cast<float>(rwin.inv_enbw);
    const float max_bin_shift = static_cast<float>(std::max(2.5, 2.5 * static_cast<double>(cfg.zero_pad_factor)));
    const float max_time_shift_f = static_cast<float>(max_time_shift_cols);
    constexpr float kMinPower = 1e-16f;

    auto& scratch = thread_reassign_scratch();
    auto& vg = scratch.vg;
    auto& vdg = scratch.vdg;

    if (enable_time) {
        const size_t ring_slots = static_cast<size_t>(2 * halo + 2);
        const size_t ring_elems = ring_slots * static_cast<size_t>(bins);
        auto& ring_raw = scratch.raw_power;
        auto& ring_sq = scratch.sq_power;
        ring_raw.assign(ring_elems, 0.0f);
        ring_sq.assign(ring_elems, 0.0f);

        const int64_t x_begin = -halo;
        const int64_t x_end = static_cast<int64_t>(width) + halo;
        uint32_t iter = 0;
        for (int64_t rel_x = x_begin; rel_x < x_end; ++rel_x, ++iter) {
            if ((iter & 15u) == 0u && is_cancelled && is_cancelled()) return std::nullopt;
            const int64_t col_center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
            const float* src_pcm = pcm.data();
            size_t src_len = pcm.size();
            int64_t src_origin = read_start;
            if (sparse_read) {
                src_origin = col_center - half_win;
                decoder.read_mono(src_origin, win_len, cfg.channel_mode, cfg.channel_index, sparse_buf);
                src_pcm = sparse_buf.data();
                src_len = sparse_buf.size();
            }
            run_centered_r2c_complex(src_pcm, src_len, src_origin, col_center, rwin.base.weights, fft_size, plan, bufs, vg);
            run_centered_r2c_complex(src_pcm, src_len, src_origin, col_center, rwin.deriv, fft_size, plan, bufs, vdg);
            // Execute 3rd FFT (time-ramp) directly into bufs.out without an extra copy
            {
                const int64_t rel = (col_center - half_win) - src_origin;
                for (uint32_t i = 0; i < win_len; ++i) {
                    const int64_t idx = rel + static_cast<int64_t>(i);
                    const float sample = (idx >= 0 && static_cast<size_t>(idx) < src_len) ? src_pcm[idx] : 0.0f;
                    bufs.in[i] = sample * rwin.ramp[i];
                }
                if (win_len < fft_size) {
                    std::memset(bufs.in + win_len, 0, (fft_size - win_len) * sizeof(float));
                }
                plan->execute(bufs);
            }

            const bool in_tile = (rel_x >= 0 && rel_x < static_cast<int64_t>(width));
            float* raw_dst = in_tile
                ? (ring_raw.data() + (static_cast<size_t>(rel_x) % ring_slots) * static_cast<size_t>(bins))
                : nullptr;
            const int64_t min_valid_col = rel_x - halo;

            for (uint32_t k = 0; k < bins; ++k) {
                const float re_g = vg[k][0];
                const float im_g = vg[k][1];
                const float mag2 = re_g * re_g + im_g * im_g;
                const float p_scale = (k == 0u || k + 1u == bins) ? pow_scale_edge : pow_scale_int;
                const float p_raw = mag2 * p_scale;
                if (raw_dst != nullptr) {
                    raw_dst[k] = p_raw;
                }
                if (p_raw <= 1e-14f) continue;

                const float inv_mag2 = 1.0f / mag2;
                const float dk_raw = dk_factor * (vdg[k][0] * im_g - vdg[k][1] * re_g) * inv_mag2;
                const float dk = std::clamp(dk_raw, -max_bin_shift, max_bin_shift);
                const float dt_samples = (bufs.out[k][0] * re_g + bufs.out[k][1] * im_g) * inv_mag2;
                const float dx = std::clamp(dt_samples * inv_step_samples, -max_time_shift_f, max_time_shift_f);

                scatter_bilinear_2d_ring(
                    ring_sq, ring_slots, bins, width, min_valid_col,
                    static_cast<double>(rel_x) + dx, static_cast<double>(k) + dk, p_raw * inv_enbw_f);
            }

            const int64_t out_x = rel_x - halo;
            if (out_x >= 0 && out_x < static_cast<int64_t>(width)) {
                const size_t slot = static_cast<size_t>(out_x) % ring_slots;
                float* sq_col = ring_sq.data() + slot * static_cast<size_t>(bins);
                float* raw_col = ring_raw.data() + slot * static_cast<size_t>(bins);
                const size_t ux = static_cast<size_t>(out_x);
                if (use_mel_tile) {
                    for (uint32_t y = 0; y < out_rows; ++y) {
                        const float blended = mel_lut.sample_blended_power(sq_col, raw_col, 0.88f, 0.12f, y);
                        const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                        tile.quantized_db[static_cast<size_t>(y) * width + ux] = encode_db(db);
                    }
                } else {
                    for (uint32_t y = 0; y < bins; ++y) {
                        const float blended = 0.88f * sq_col[y] + 0.12f * raw_col[y];
                        const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                        tile.quantized_db[static_cast<size_t>(y) * width + ux] = encode_db(db);
                    }
                }
                std::memset(sq_col, 0, static_cast<size_t>(bins) * sizeof(float));
                std::memset(raw_col, 0, static_cast<size_t>(bins) * sizeof(float));
            }
        }
        return tile;
    }

    // Coarse LOD 1D FSST fallback (2 FFTs per sub-frame, peak max-pooled across sub-frames)
    std::vector<float> raw_col(bins, 0.0f);
    std::vector<float> sq_col(bins, 0.0f);
    std::vector<float> col_db(bins, kDbMin);

    for (uint32_t x = 0; x < width; ++x) {
        if ((x & 15u) == 0u && is_cancelled && is_cancelled()) return std::nullopt;
        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        std::fill(col_db.begin(), col_db.end(), kDbMin);

        for (uint32_t s = 0; s < sub_frames; ++s) {
            const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
            const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
            const float* src_pcm = pcm.data();
            size_t src_len = pcm.size();
            int64_t src_origin = read_start;
            if (sparse_read) {
                src_origin = sub_center - half_win;
                decoder.read_mono(src_origin, win_len, cfg.channel_mode, cfg.channel_index, sparse_buf);
                src_pcm = sparse_buf.data();
                src_len = sparse_buf.size();
            }
            run_centered_r2c_complex(src_pcm, src_len, src_origin, sub_center, rwin.base.weights, fft_size, plan, bufs, vg);
            {
                const int64_t rel = (sub_center - half_win) - src_origin;
                for (uint32_t i = 0; i < win_len; ++i) {
                    const int64_t idx = rel + static_cast<int64_t>(i);
                    const float sample = (idx >= 0 && static_cast<size_t>(idx) < src_len) ? src_pcm[idx] : 0.0f;
                    bufs.in[i] = sample * rwin.deriv[i];
                }
                if (win_len < fft_size) {
                    std::memset(bufs.in + win_len, 0, (fft_size - win_len) * sizeof(float));
                }
                plan->execute(bufs);
            }

            std::fill(raw_col.begin(), raw_col.end(), 0.0f);
            std::fill(sq_col.begin(), sq_col.end(), 0.0f);
            for (uint32_t k = 0; k < bins; ++k) {
                const float re_g = vg[k][0];
                const float im_g = vg[k][1];
                const float mag2 = re_g * re_g + im_g * im_g;
                const float p_scale = (k == 0u || k + 1u == bins) ? pow_scale_edge : pow_scale_int;
                const float p_raw = mag2 * p_scale;
                raw_col[k] = p_raw;
                if (p_raw <= 1e-14f) continue;

                const float dk_raw = dk_factor * (bufs.out[k][0] * im_g - bufs.out[k][1] * re_g) / mag2;
                const float ty = std::clamp(static_cast<float>(k) + std::clamp(dk_raw, -max_bin_shift, max_bin_shift), 0.0f, static_cast<float>(bins - 1u));
                const uint32_t y0 = static_cast<uint32_t>(ty);
                const uint32_t y1 = std::min(y0 + 1u, bins - 1u);
                const float fy = ty - static_cast<float>(y0);
                const float p_norm = p_raw * inv_enbw_f;
                sq_col[y0] += p_norm * (1.0f - fy);
                sq_col[y1] += p_norm * fy;
            }
            for (uint32_t k = 0; k < bins; ++k) {
                const float blended = 0.88f * sq_col[k] + 0.12f * raw_col[k];
                const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                if (db > col_db[k]) col_db[k] = db;
            }
        }

        if (use_mel_tile) {
            for (uint32_t y = 0; y < out_rows; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(mel_lut.sample_db(col_db.data(), y));
            }
        } else {
            for (uint32_t y = 0; y < bins; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
            }
        }
    }

    return tile;
}

}  // namespace tonemap::dsp::detail
