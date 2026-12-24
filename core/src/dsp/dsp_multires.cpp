#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace tonemap::dsp::detail {

namespace {

void run_centered_stft_db(
    const float* pcm,
    size_t pcm_len,
    int64_t pcm_origin,
    int64_t center_sample,
    const WindowData& win,
    uint32_t fft_size,
    const FftR2cPlan* plan,
    ThreadFftBuffers& bufs,
    std::vector<float>& out_db) {
    const uint32_t win_len = static_cast<uint32_t>(win.weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    out_db.resize(bins);

    const int64_t start_sample = center_sample - static_cast<int64_t>(win_len / 2);
    const int64_t rel = start_sample - pcm_origin;

    for (uint32_t i = 0; i < win_len; ++i) {
        const int64_t idx = rel + static_cast<int64_t>(i);
        const float sample = (idx >= 0 && static_cast<size_t>(idx) < pcm_len) ? pcm[idx] : 0.0f;
        bufs.in[i] = sample * win.weights[i];
    }
    if (win_len < fft_size) {
        std::memset(bufs.in + win_len, 0, (fft_size - win_len) * sizeof(float));
    }

    plan->execute(bufs);
    fft_complex_to_db(bufs.out, bins, win.coherent_gain, out_db.data());
}

inline float sample_band_interp(const std::vector<float>& band_db, float pos) noexcept {
    if (band_db.empty()) return kDbMin;
    const float max_idx = static_cast<float>(band_db.size() - 1);
    const float clamped = std::clamp(pos, 0.0f, max_idx);
    const size_t i0 = static_cast<size_t>(clamped);
    const size_t i1 = std::min(i0 + 1, band_db.size() - 1);
    const float frac = clamped - static_cast<float>(i0);
    return band_db[i0] + (band_db[i1] - band_db[i0]) * frac;
}

}  // namespace

std::optional<RenderedTile> compute_tile_multires(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const MultiResBandPlan band_plan = plan_multires_bands(cfg);
    const auto& band_wins = band_plan.win_sizes;
    const auto& band_ffts = band_plan.fft_sizes;
    const uint32_t max_win = band_plan.max_win;
    const uint32_t max_fft = band_plan.max_fft;

    const uint32_t bins = band_plan.raw_bins;
    const bool use_mel_tile = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel_tile ? info.tile_height : bins;
    MelProjectionLut mel_lut;
    if (use_mel_tile) {
        mel_lut = MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5);
    }
    const int64_t half_max_win = static_cast<int64_t>(max_win / 2u);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return std::nullopt;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const int64_t short_hop = std::max<int64_t>(
        8, static_cast<int64_t>(std::floor(static_cast<double>(band_plan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));

    uint32_t sub_frames = 1;
    if (step_samples > 2 * short_hop) {
        const int64_t ratio = step_samples / std::max<int64_t>(short_hop, static_cast<int64_t>(band_plan.short_win / 2u));
        const int64_t max_subs = (max_fft >= 16384u && step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 4;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    const bool use_reassign = cfg.reassigned_2d;
    const bool enable_time = use_reassign && (sub_frames == 1u);
    const double max_time_shift_cols = std::clamp(
        0.35 * static_cast<double>(max_win) / static_cast<double>(step_samples), 1.0, 8.0);
    const int64_t halo = enable_time ? static_cast<int64_t>(std::ceil(max_time_shift_cols)) : 0;

    constexpr size_t kMaxBatchPcmSamples = 4u * 1024u * 1024u;  // 16 MB max contiguous PCM per tile
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples -
        (sub_frames > 1u ? step_samples / 2 : 0);
    const int64_t halo_last_center = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);
    const int64_t read_start = halo_first_center - half_max_win;
    const int64_t read_end = halo_last_center + static_cast<int64_t>(max_win) - half_max_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));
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
    auto resolve_window_pcm = [&](int64_t center, const float*& ptr, size_t& len, int64_t& origin) {
        if (sparse_read) {
            origin = center - half_max_win;
            decoder.read_mono(origin, max_win, cfg.channel_mode, cfg.channel_index, sparse_buf);
            ptr = sparse_buf.data();
            len = sparse_buf.size();
        } else {
            ptr = pcm.data();
            len = pcm.size();
            origin = read_start;
        }
    };

    std::array<const FftR2cPlan*, 3> plans{};
    for (size_t b = 0; b < 3; ++b) {
        plans[b] = FftPlanCache::instance().get_r2c(band_ffts[b]);
    }

    // Precompute smooth log-frequency crossfade table centered at 750 Hz and 3000 Hz:
    //   Band 0 (< 750 Hz):       2 * W   (pure < 560 Hz, crossfade 560..1000 Hz)
    //   Band 1 (750 Hz - 3 kHz): W       (pure 1000..2250 Hz, crossfade 2250..4000 Hz)
    //   Band 2 (> 3 kHz):        W / 2   (pure >= 4000 Hz)
    struct BinBlend {
        uint8_t b0;
        uint8_t b1;
        float t;
        float pos0;
        float pos1;
    };
    std::vector<BinBlend> blend_lut;
    if (use_reassign || !use_mel_tile) {
        blend_lut.resize(bins);
        const double hz_per_bin = static_cast<double>(sr) / static_cast<double>(max_fft);

        for (uint32_t k = 0; k < bins; ++k) {
            const double f = static_cast<double>(k) * hz_per_bin;
            uint8_t b0 = 0;
            uint8_t b1 = 0;
            float t = 0.0f;
            if (f < 560.0) {
                b0 = 0; b1 = 0; t = 0.0f;
            } else if (f < 1000.0) {
                b0 = 0; b1 = 1; t = smoothstep_log(f, 560.0, 1000.0);
            } else if (f < 2250.0) {
                b0 = 1; b1 = 1; t = 0.0f;
            } else if (f < 4000.0) {
                b0 = 1; b1 = 2; t = smoothstep_log(f, 2250.0, 4000.0);
            } else {
                b0 = 2; b1 = 2; t = 0.0f;
            }
            const float r0 = static_cast<float>(band_ffts[b0]) / static_cast<float>(max_fft);
            const float r1 = static_cast<float>(band_ffts[b1]) / static_cast<float>(max_fft);
            blend_lut[k] = {b0, b1, t, static_cast<float>(k) * r0, static_cast<float>(k) * r1};
        }
    }

    auto& bufs = thread_fft_buffers();
    bufs.ensure(max_fft);

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = out_rows;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(out_rows));

    if (!use_reassign) {
        std::array<WindowData, 3> wins;
        for (size_t b = 0; b < 3; ++b) {
            wins[b] = make_window(cfg.window_fn, band_wins[b], cfg.kaiser_beta);
        }

        std::array<std::vector<float>, 3> band_db;

        if (use_mel_tile) {
            // Direct band -> compact Mel projection avoids double linear interpolation and
            // skips the 32769-element intermediate blend pass.
            std::array<MelProjectionLut, 3> band_mel_luts;
            for (size_t b = 0; b < 3; ++b) {
                band_mel_luts[b] = MelProjectionLut::build(out_rows, band_ffts[b] / 2u + 1u, static_cast<double>(sr) * 0.5);
            }
            struct MelBandBlend {
                uint8_t b0;
                uint8_t b1;
                float t;
            };
            std::vector<MelBandBlend> mel_blend(out_rows);
            const double m_max = hz_to_mel(static_cast<double>(sr) * 0.5);
            const double inv_rows_m1 = 1.0 / static_cast<double>(std::max(1u, out_rows - 1u));
            for (uint32_t y = 0; y < out_rows; ++y) {
                const double f = mel_to_hz(m_max * static_cast<double>(y) * inv_rows_m1);
                if (f < 560.0) {
                    mel_blend[y] = {0, 0, 0.0f};
                } else if (f < 1000.0) {
                    mel_blend[y] = {0, 1, smoothstep_log(f, 560.0, 1000.0)};
                } else if (f < 2250.0) {
                    mel_blend[y] = {1, 1, 0.0f};
                } else if (f < 4000.0) {
                    mel_blend[y] = {1, 2, smoothstep_log(f, 2250.0, 4000.0)};
                } else {
                    mel_blend[y] = {2, 2, 0.0f};
                }
            }

            std::vector<float> col_db(out_rows, kDbMin);
            auto eval_multires_mel_at = [&](int64_t center, bool accumulate_max) {
                const float* src_pcm = nullptr;
                size_t src_len = 0;
                int64_t src_origin = 0;
                resolve_window_pcm(center, src_pcm, src_len, src_origin);
                for (size_t b = 0; b < 3; ++b) {
                    run_centered_stft_db(
                        src_pcm, src_len, src_origin, center,
                        wins[b], band_ffts[b], plans[b], bufs, band_db[b]);
                }
                for (uint32_t y = 0; y < out_rows; ++y) {
                    const auto& bl = mel_blend[y];
                    const float v0 = band_mel_luts[bl.b0].sample_db(band_db[bl.b0].data(), y);
                    const float val = (bl.b0 == bl.b1)
                        ? v0
                        : (v0 + (band_mel_luts[bl.b1].sample_db(band_db[bl.b1].data(), y) - v0) * bl.t);
                    if (!accumulate_max || val > col_db[y]) {
                        col_db[y] = val;
                    }
                }
            };

            for (uint32_t x = 0; x < width; ++x) {
                if ((x & 15u) == 0u && is_cancelled && is_cancelled()) return std::nullopt;
                const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
                if (sub_frames == 1u) {
                    eval_multires_mel_at(col_center, false);
                } else {
                    std::fill(col_db.begin(), col_db.end(), kDbMin);
                    for (uint32_t s = 0; s < sub_frames; ++s) {
                        const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                        const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                        eval_multires_mel_at(sub_center, true);
                    }
                }
                for (uint32_t y = 0; y < out_rows; ++y) {
                    tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
                }
            }
            return tile;
        }

        std::vector<float> col_db(bins, kDbMin);
        auto eval_multires_at = [&](int64_t center, bool accumulate_max) {
            const float* src_pcm = nullptr;
            size_t src_len = 0;
            int64_t src_origin = 0;
            resolve_window_pcm(center, src_pcm, src_len, src_origin);
            for (size_t b = 0; b < 3; ++b) {
                run_centered_stft_db(
                    src_pcm, src_len, src_origin, center,
                    wins[b], band_ffts[b], plans[b], bufs, band_db[b]);
            }
            for (uint32_t k = 0; k < bins; ++k) {
                const auto& bl = blend_lut[k];
                const float v0 = sample_band_interp(band_db[bl.b0], bl.pos0);
                const float val = (bl.b0 == bl.b1)
                    ? v0
                    : (v0 + (sample_band_interp(band_db[bl.b1], bl.pos1) - v0) * bl.t);
                if (!accumulate_max || val > col_db[k]) {
                    col_db[k] = val;
                }
            }
        };

        for (uint32_t x = 0; x < width; ++x) {
            if ((x & 15u) == 0u && is_cancelled && is_cancelled()) {
                return std::nullopt;
            }
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            if (sub_frames == 1u) {
                eval_multires_at(col_center, false);
            } else {
                std::fill(col_db.begin(), col_db.end(), kDbMin);
                for (uint32_t s = 0; s < sub_frames; ++s) {
                    const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                    const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                    eval_multires_at(sub_center, true);
                }
            }

            for (uint32_t y = 0; y < bins; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
            }
        }
        return tile;
    }

    // 3-Band Multi-Resolution 2D Reassignment:
    // Each band scatters its own continuous (t_hat, f_hat) weighted by the smooth 750 Hz / 3 kHz partition
    // directly onto the unified (width, bins) output power grid, preventing double-line split ridges at crossovers.
    std::array<ReassignWindowSet, 3> rwins;
    std::array<std::vector<float>, 3> band_weights;
    std::array<uint32_t, 3> k_begin{};
    std::array<uint32_t, 3> k_end{};
    std::array<double, 3> band_max_dx{};
    std::array<double, 3> band_max_dk{};
    std::array<double, 3> band_to_out_y{};

    for (size_t b = 0; b < 3; ++b) {
        rwins[b] = make_reassign_windows(cfg.window_fn, band_wins[b], band_ffts[b], cfg.kaiser_beta);
        const uint32_t b_bins = band_ffts[b] / 2u + 1u;
        const double b_hz_per_bin = static_cast<double>(sr) / static_cast<double>(band_ffts[b]);
        band_weights[b].resize(b_bins, 0.0f);
        uint32_t first_nz = b_bins;
        uint32_t last_nz = 0u;
        for (uint32_t k = 0; k < b_bins; ++k) {
            const double f = static_cast<double>(k) * b_hz_per_bin;
            float w = 0.0f;
            if (b == 0u) {
                w = (f < 560.0) ? 1.0f : (f < 1000.0 ? (1.0f - smoothstep_log(f, 560.0, 1000.0)) : 0.0f);
            } else if (b == 1u) {
                if (f >= 560.0 && f < 1000.0) w = smoothstep_log(f, 560.0, 1000.0);
                else if (f >= 1000.0 && f < 2250.0) w = 1.0f;
                else if (f >= 2250.0 && f < 4000.0) w = 1.0f - smoothstep_log(f, 2250.0, 4000.0);
            } else {
                w = (f >= 4000.0) ? 1.0f : (f >= 2250.0 ? smoothstep_log(f, 2250.0, 4000.0) : 0.0f);
            }
            band_weights[b][k] = w;
            if (w > 1e-5f) {
                first_nz = std::min(first_nz, k);
                last_nz = k + 1u;
            }
        }
        k_begin[b] = first_nz;
        k_end[b] = last_nz;
        const double zp_b = static_cast<double>(band_ffts[b]) / static_cast<double>(std::max(1u, band_wins[b]));
        band_max_dk[b] = std::max(2.5, 2.5 * zp_b);
        band_max_dx[b] = std::clamp(0.35 * static_cast<double>(band_wins[b]) / static_cast<double>(step_samples), 1.0, 8.0);
        band_to_out_y[b] = static_cast<double>(max_fft) / static_cast<double>(band_ffts[b]);
    }

    const float inv_step_samples = static_cast<float>(1.0 / static_cast<double>(step_samples));
    constexpr float kMinPower = 1e-16f;
    // Blend linear power directly for the 12% raw bed (eliminates millions of sqrt/log10/pow calls per tile!)
    auto& scratch = thread_reassign_scratch();
    auto& band_pow_raw = scratch.band_pow_raw;
    auto& vg = scratch.vg;
    auto& vdg = scratch.vdg;

    auto exec_window_inplace = [&](const float* src_pcm, size_t src_len, int64_t src_origin, int64_t center_sample, const std::vector<float>& weights, uint32_t b_fft, const FftR2cPlan* b_plan) {
        const uint32_t wlen = static_cast<uint32_t>(weights.size());
        const int64_t rel = (center_sample - static_cast<int64_t>(wlen / 2u)) - src_origin;
        for (uint32_t i = 0; i < wlen; ++i) {
            const int64_t idx = rel + static_cast<int64_t>(i);
            const float sample = (idx >= 0 && static_cast<size_t>(idx) < src_len) ? src_pcm[idx] : 0.0f;
            bufs.in[i] = sample * weights[i];
        }
        if (wlen < b_fft) {
            std::memset(bufs.in + wlen, 0, (b_fft - wlen) * sizeof(float));
        }
        b_plan->execute(bufs);
    };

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
            const bool in_tile = (rel_x >= 0 && rel_x < static_cast<int64_t>(width));
            const int64_t min_valid_col = rel_x - halo;
            const float* src_pcm = nullptr;
            size_t src_len = 0;
            int64_t src_origin = 0;
            resolve_window_pcm(col_center, src_pcm, src_len, src_origin);

            for (size_t b = 0; b < 3; ++b) {
                const int64_t band_halo = static_cast<int64_t>(std::ceil(band_max_dx[b]));
                if (!in_tile && (rel_x < -band_halo || rel_x >= static_cast<int64_t>(width) + band_halo)) {
                    continue;
                }
                const uint32_t b_fft = band_ffts[b];
                const uint32_t b_bins = b_fft / 2u + 1u;
                const auto& rw = rwins[b];
                const float inv_gc = static_cast<float>(1.0 / std::max(rw.base.coherent_gain, 1e-12));
                const float pow_scale_edge = inv_gc * inv_gc;
                const float pow_scale_int = 4.0f * pow_scale_edge;

                run_centered_r2c_complex(src_pcm, src_len, src_origin, col_center, rw.base.weights, b_fft, plans[b], bufs, vg);
                if (in_tile) {
                    band_pow_raw[b].resize(b_bins);
                    for (uint32_t k = 0; k < b_bins; ++k) {
                        const float sc = (k == 0u || k + 1u == b_bins) ? pow_scale_edge : pow_scale_int;
                        band_pow_raw[b][k] = (vg[k][0] * vg[k][0] + vg[k][1] * vg[k][1]) * sc;
                    }
                }
                if (k_begin[b] >= k_end[b]) continue;

                run_centered_r2c_complex(src_pcm, src_len, src_origin, col_center, rw.deriv, b_fft, plans[b], bufs, vdg);
                exec_window_inplace(src_pcm, src_len, src_origin, col_center, rw.ramp, b_fft, plans[b]);

                const float dk_factor = static_cast<float>(static_cast<double>(b_fft) / kTwoPi);
                const float max_dk = static_cast<float>(band_max_dk[b]);
                const float max_dx = static_cast<float>(band_max_dx[b]);
                const double y_scale = band_to_out_y[b];
                const float inv_enbw_f = static_cast<float>(rw.inv_enbw);

                for (uint32_t k = k_begin[b]; k < k_end[b]; ++k) {
                    const float bw = band_weights[b][k];
                    if (bw <= 1e-5f) continue;
                    const float re_g = vg[k][0];
                    const float im_g = vg[k][1];
                    const float mag2 = re_g * re_g + im_g * im_g;
                    const float p_scale = (k == 0u || k + 1u == b_bins) ? pow_scale_edge : pow_scale_int;
                    const float p_raw = mag2 * p_scale;
                    if (p_raw <= 1e-14f) continue;

                    const float inv_mag2 = 1.0f / mag2;
                    const float dk_raw = dk_factor * (vdg[k][0] * im_g - vdg[k][1] * re_g) * inv_mag2;
                    const float dk = std::clamp(dk_raw, -max_dk, max_dk);
                    const float dt_samples = (bufs.out[k][0] * re_g + bufs.out[k][1] * im_g) * inv_mag2;
                    const float dx = std::clamp(dt_samples * inv_step_samples, -max_dx, max_dx);

                    const double ty = (static_cast<double>(k) + static_cast<double>(dk)) * y_scale;
                    scatter_bilinear_2d_ring(
                        ring_sq, ring_slots, bins, width, min_valid_col,
                        static_cast<double>(rel_x) + dx, ty, p_raw * inv_enbw_f * bw);
                }
            }

            if (in_tile) {
                float* raw_dst = ring_raw.data() + (static_cast<size_t>(rel_x) % ring_slots) * static_cast<size_t>(bins);
                for (uint32_t k = 0; k < bins; ++k) {
                    const auto& bl = blend_lut[k];
                    const float v0 = sample_band_interp(band_pow_raw[bl.b0], bl.pos0);
                    raw_dst[k] = (bl.b0 == bl.b1)
                        ? v0
                        : (v0 + (sample_band_interp(band_pow_raw[bl.b1], bl.pos1) - v0) * bl.t);
                }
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

    // Coarse LOD 3-band 1D FSST fallback (pure linear-power blending, zero sqrt/log10/pow roundtrip)
    std::vector<float> sq_col(bins, 0.0f);
    std::vector<float> col_db(bins, kDbMin);
    for (uint32_t x = 0; x < width; ++x) {
        if ((x & 15u) == 0u && is_cancelled && is_cancelled()) return std::nullopt;
        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        std::fill(col_db.begin(), col_db.end(), kDbMin);

        for (uint32_t s = 0; s < sub_frames; ++s) {
            const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
            const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
            std::fill(sq_col.begin(), sq_col.end(), 0.0f);
            const float* src_pcm = nullptr;
            size_t src_len = 0;
            int64_t src_origin = 0;
            resolve_window_pcm(sub_center, src_pcm, src_len, src_origin);

            for (size_t b = 0; b < 3; ++b) {
                const uint32_t b_fft = band_ffts[b];
                const uint32_t b_bins = b_fft / 2u + 1u;
                const auto& rw = rwins[b];
                const float inv_gc = static_cast<float>(1.0 / std::max(rw.base.coherent_gain, 1e-12));
                const float pow_scale_edge = inv_gc * inv_gc;
                const float pow_scale_int = 4.0f * pow_scale_edge;

                run_centered_r2c_complex(src_pcm, src_len, src_origin, sub_center, rw.base.weights, b_fft, plans[b], bufs, vg);
                band_pow_raw[b].resize(b_bins);
                for (uint32_t k = 0; k < b_bins; ++k) {
                    const float sc = (k == 0u || k + 1u == b_bins) ? pow_scale_edge : pow_scale_int;
                    band_pow_raw[b][k] = (vg[k][0] * vg[k][0] + vg[k][1] * vg[k][1]) * sc;
                }
                if (k_begin[b] >= k_end[b]) continue;

                exec_window_inplace(src_pcm, src_len, src_origin, sub_center, rw.deriv, b_fft, plans[b]);
                const float dk_factor = static_cast<float>(static_cast<double>(b_fft) / kTwoPi);
                const float max_dk = static_cast<float>(band_max_dk[b]);
                const float y_scale = static_cast<float>(band_to_out_y[b]);
                const float inv_enbw_f = static_cast<float>(rw.inv_enbw);

                for (uint32_t k = k_begin[b]; k < k_end[b]; ++k) {
                    const float bw = band_weights[b][k];
                    if (bw <= 1e-5f) continue;
                    const float re_g = vg[k][0];
                    const float im_g = vg[k][1];
                    const float mag2 = re_g * re_g + im_g * im_g;
                    const float p_raw = band_pow_raw[b][k];
                    if (p_raw <= 1e-14f) continue;

                    const float dk_raw = dk_factor * (bufs.out[k][0] * im_g - bufs.out[k][1] * re_g) / mag2;
                    const float ty = std::clamp((static_cast<float>(k) + std::clamp(dk_raw, -max_dk, max_dk)) * y_scale, 0.0f, static_cast<float>(bins - 1u));
                    const uint32_t y0 = static_cast<uint32_t>(ty);
                    const uint32_t y1 = std::min(y0 + 1u, bins - 1u);
                    const float fy = ty - static_cast<float>(y0);
                    const float p_norm = p_raw * inv_enbw_f * bw;
                    sq_col[y0] += p_norm * (1.0f - fy);
                    sq_col[y1] += p_norm * fy;
                }
            }

            for (uint32_t k = 0; k < bins; ++k) {
                const auto& bl = blend_lut[k];
                const float v0 = sample_band_interp(band_pow_raw[bl.b0], bl.pos0);
                const float p_raw = (bl.b0 == bl.b1)
                    ? v0
                    : (v0 + (sample_band_interp(band_pow_raw[bl.b1], bl.pos1) - v0) * bl.t);
                const float blended = 0.88f * sq_col[k] + 0.12f * p_raw;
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
