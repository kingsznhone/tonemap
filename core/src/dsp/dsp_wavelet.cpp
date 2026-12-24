#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace tonemap::dsp::detail {

namespace {

inline void scatter_bilinear_2d(
    std::vector<float>& grid,
    uint32_t width,
    uint32_t height,
    double tx,
    double ty,
    float energy) noexcept {
    const int x0 = static_cast<int>(std::floor(tx));
    const int x1 = x0 + 1;
    const float fx = static_cast<float>(tx - static_cast<double>(x0));
    const float wx0 = 1.0f - fx;
    const float wx1 = fx;

    const double cy = std::clamp(ty, 0.0, static_cast<double>(height - 1u));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(cy));
    const uint32_t y1 = std::min(y0 + 1u, height - 1u);
    const float fy = static_cast<float>(cy - static_cast<double>(y0));
    const float wy0 = 1.0f - fy;
    const float wy1 = fy;

    const int w_i = static_cast<int>(width);
    if (x0 >= 0 && x0 < w_i) {
        const size_t ux0 = static_cast<size_t>(x0);
        grid[static_cast<size_t>(y0) * width + ux0] += energy * (wx0 * wy0);
        grid[static_cast<size_t>(y1) * width + ux0] += energy * (wx0 * wy1);
    }
    if (x1 >= 0 && x1 < w_i) {
        const size_t ux1 = static_cast<size_t>(x1);
        grid[static_cast<size_t>(y0) * width + ux1] += energy * (wx1 * wy0);
        grid[static_cast<size_t>(y1) * width + ux1] += energy * (wx1 * wy1);
    }
}

/// Zero-phase 2x decimation: out[k] corresponds to exact sample position in[2*k].
void decimate_by_2(const std::vector<float>& in, std::vector<float>& out) {
    static const std::array<float, 31> h = make_decimate_fir_taps();
    constexpr int M = 15;
    const size_t n_in = in.size();
    const size_t n_out = (n_in + 1) / 2;
    out.resize(n_out);

    for (size_t k = 0; k < n_out; ++k) {
        const int64_t center = static_cast<int64_t>(k) * 2;
        float acc = 0.0f;
        if (center >= M && center + M < static_cast<int64_t>(n_in)) {
            const float* src = in.data() + (center - M);
            for (int j = 0; j < 31; ++j) {
                acc += src[j] * h[static_cast<size_t>(j)];
            }
        } else {
            for (int j = -M; j <= M; ++j) {
                const int64_t idx = center + j;
                if (idx >= 0 && idx < static_cast<int64_t>(n_in)) {
                    acc += in[static_cast<size_t>(idx)] * h[static_cast<size_t>(j + M)];
                }
            }
        }
        out[k] = acc;
    }
}

}  // namespace

std::optional<RenderedTile> compute_tile_morlet(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    bool reassign_time,
    const std::function<bool()>& is_cancelled) {
    // Evaluates the Variable-Q / Constant-Q Complex Morlet octave pyramid.
    // - `synchrosqueeze`: collapses harmonics onto exact instantaneous frequency ridges (1D SSWT).
    // - `reassign_time`: additionally shifts energy horizontally using frequency-derivative group delay (2D VQT Reassignment)
    //   with zero extra FFTs, tile-edge halo columns for seamless joins, and automatic coarse-LOD 1D fallback.
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return std::nullopt;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    if (is_cancelled && is_cancelled()) return std::nullopt;
    const MorletBankPlan bank = build_morlet_bank_plan(
        sr, cfg, info, step_samples, synchrosqueeze, reassign_time);
    if (is_cancelled && is_cancelled()) return std::nullopt;

    const uint32_t rows = bank.rows;
    const double f_min = bank.f_min;
    const double f_max = bank.f_max;
    const uint32_t n_oct = bank.n_oct;
    const uint32_t half_n = bank.half_n;
    const uint32_t num_octaves = bank.num_octaves;
    const uint32_t sub_frames = bank.sub_plan.sub_frames;
    const bool enable_2d = bank.enable_2d;
    const double inv_log_ratio = bank.inv_log_ratio;
    const int64_t halo = bank.halo;
    const auto& inv_target_energy = bank.inv_target_energy;

    // Compute exact PCM read margin needed for the lowest octave + FIR edge guard + halo columns
    const int64_t max_decim = 1LL << (num_octaves - 1u);
    const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples -
        (sub_frames > 1u ? step_samples / 2 : 0);
    const int64_t halo_last_center = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);

    auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
        const int64_t r = v % align;
        return r < 0 ? (v - r - align) : (v - r);
    };
    const int64_t read_start = floor_align(halo_first_center - margin_samples, max_decim);
    const int64_t read_end = halo_last_center + margin_samples + max_decim;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = rows;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(rows));
    constexpr float kMinPower = 1e-16f;

    // Sparse coarse-LOD fast path for long audio (multi-hour files):
    // When a single tile spans > 4M samples (~90 s at 44.1 kHz / ~42 s at 96 kHz),
    // skip building the giant multi-hundred-MB octave decimation pyramid and evaluate
    // VQT Morlet / 1D SSWT directly on a centered Tukey FFT window per column.
    constexpr size_t kMaxBatchPcmSamples = 4u * 1024u * 1024u;
    if (!enable_2d && read_count > kMaxBatchPcmSamples) {
        const uint32_t n_fft = bank.sub_plan.direct_fft_size;
        const uint32_t half_fft = n_fft / 2u;
        const std::vector<float> tukey_sparse = make_tukey_window_shared(n_fft, 0.25);
        const FftR2cPlan* plan_sparse = FftPlanCache::instance().get_r2c(n_fft);
        auto& bufs_sparse = thread_fft_buffers();
        bufs_sparse.ensure(n_fft);

        const MorletDirectKernelBank direct = build_morlet_direct_kernels(bank, n_fft);
        const double sr_d = static_cast<double>(sr);
        const double inv_n_fft = 1.0 / static_cast<double>(n_fft);

        const float amp_scale_sparse = 2.0f / static_cast<float>(n_fft);
        const float pow_scale_sparse = amp_scale_sparse * amp_scale_sparse;
        const uint32_t coarse_subs = bank.sub_plan.coarse_subs;

        std::vector<float> frame_pcm(n_fft, 0.0f);
        std::vector<float> raw_power(synchrosqueeze ? rows : 0u, 0.0f);
        std::vector<float> squeezed_power(synchrosqueeze ? rows : 0u, 0.0f);
        std::vector<float> col_db(rows, kDbMin);

        auto eval_direct_at = [&](int64_t center_sample, bool accumulate_max) {
            decoder.read_mono(
                center_sample - static_cast<int64_t>(half_fft),
                n_fft,
                cfg.channel_mode,
                cfg.channel_index,
                frame_pcm);
            const float* right_src = frame_pcm.data() + half_fft;
            const float* left_src = frame_pcm.data();
            for (uint32_t i = 0; i < half_fft; ++i) {
                bufs_sparse.in[i] = right_src[i] * tukey_sparse[half_fft + i];
            }
            for (uint32_t i = 0; i < half_fft; ++i) {
                bufs_sparse.in[half_fft + i] = left_src[i] * tukey_sparse[i];
            }
            plan_sparse->execute(bufs_sparse);

            if (synchrosqueeze) {
                std::fill(raw_power.begin(), raw_power.end(), 0.0f);
                std::fill(squeezed_power.begin(), squeezed_power.end(), 0.0f);
            }

            for (const auto& kern : direct.kernels) {
                float re = 0.0f;
                float im = 0.0f;
                float re_f = 0.0f;
                float im_f = 0.0f;
                const float* w_ptr = direct.weights.data() + kern.w_offset;
                const uint32_t len = kern.m_hi - kern.m_lo + 1u;
                for (uint32_t i = 0; i < len; ++i) {
                    const uint32_t m = kern.m_lo + i;
                    const float w = w_ptr[i];
                    const float xr = bufs_sparse.out[m][0] * w;
                    const float xi = bufs_sparse.out[m][1] * w;
                    re += xr;
                    im += xi;
                    if (synchrosqueeze) {
                        const float mf = static_cast<float>(m);
                        re_f += xr * mf;
                        im_f += xi * mf;
                    }
                }

                if (!synchrosqueeze) {
                    const float amp = std::sqrt(re * re + im * im) * amp_scale_sparse;
                    const float db = 20.0f * std::log10(std::max(amp, kMinLinearAmp));
                    if (!accumulate_max || db > col_db[kern.row]) {
                        col_db[kern.row] = db;
                    }
                    continue;
                }

                const float mag2 = re * re + im * im;
                const float p_raw = mag2 * pow_scale_sparse;
                raw_power[kern.row] = p_raw;
                if (p_raw <= 1e-14f) continue;

                const double u_hat = (static_cast<double>(re_f) * re + static_cast<double>(im_f) * im) *
                    inv_n_fft / static_cast<double>(mag2);
                const double f_hat = u_hat * sr_d;

                double target_row = static_cast<double>(kern.row);
                if (f_hat >= f_min * 0.9 && f_hat <= f_max * 1.1) {
                    const double mapped = std::log(std::max(f_hat, f_min) / f_min) * inv_log_ratio *
                        static_cast<double>(rows - 1u);
                    const double delta = std::clamp(mapped - static_cast<double>(kern.row), -kern.max_row_shift, kern.max_row_shift);
                    target_row = std::clamp(static_cast<double>(kern.row) + delta, 0.0, static_cast<double>(rows - 1u));
                }

                const uint32_t r0 = static_cast<uint32_t>(std::floor(target_row));
                const uint32_t r1 = std::min(r0 + 1u, rows - 1u);
                const float frac = static_cast<float>(target_row - static_cast<double>(r0));
                squeezed_power[r0] += p_raw * (1.0f - frac);
                squeezed_power[r1] += p_raw * frac;
            }

            if (synchrosqueeze) {
                for (uint32_t y = 0; y < rows; ++y) {
                    const float sq_norm = squeezed_power[y] * inv_target_energy[y];
                    const float blended = 0.94f * sq_norm + 0.06f * raw_power[y];
                    const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                    if (!accumulate_max || db > col_db[y]) {
                        col_db[y] = db;
                    }
                }
            }
        };

        for (uint32_t x = 0; x < width; ++x) {
            if ((x & 7u) == 0u && is_cancelled && is_cancelled()) {
                return std::nullopt;
            }
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            if (coarse_subs == 1u) {
                eval_direct_at(col_center, false);
            } else {
                std::fill(col_db.begin(), col_db.end(), kDbMin);
                for (uint32_t s = 0; s < coarse_subs; ++s) {
                    const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5;
                    const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                    eval_direct_at(sub_center, true);
                }
            }
            for (uint32_t y = 0; y < rows; ++y) {
                tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
            }
        }
        return tile;
    }

    // Build zero-phase octave decimation pyramid once for the whole tile
    std::vector<std::vector<float>> oct_pcm(num_octaves);
    decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, oct_pcm[0]);
    for (uint32_t o = 1; o < num_octaves; ++o) {
        decimate_by_2(oct_pcm[o - 1], oct_pcm[o]);
    }

    const std::vector<float> tukey = make_tukey_window_shared(n_oct, 0.25);
    const FftR2cPlan* plan = FftPlanCache::instance().get_r2c(n_oct);
    auto& bufs = thread_fft_buffers();
    bufs.ensure(n_oct);

    const float amp_scale = 2.0f / static_cast<float>(n_oct);
    const float pow_scale = amp_scale * amp_scale;
    const double inv_n_oct = 1.0 / static_cast<double>(n_oct);
    const double inv_step_samples = 1.0 / static_cast<double>(step_samples);

    auto load_octave_fft = [&](uint32_t o, int64_t center_sample) {
        const auto& pcm_o = oct_pcm[o];
        const size_t pcm_len = pcm_o.size();
        const int64_t decim = 1LL << o;
        const int64_t c = (center_sample - read_start + (decim / 2)) / decim;

        if (c >= static_cast<int64_t>(half_n) && c + static_cast<int64_t>(half_n) <= static_cast<int64_t>(pcm_len)) {
            const float* right_src = pcm_o.data() + c;
            const float* left_src = pcm_o.data() + (c - static_cast<int64_t>(half_n));
            for (uint32_t i = 0; i < half_n; ++i) {
                bufs.in[i] = right_src[i] * tukey[half_n + i];
            }
            for (uint32_t i = 0; i < half_n; ++i) {
                bufs.in[half_n + i] = left_src[i] * tukey[i];
            }
        } else {
            for (uint32_t i = 0; i < half_n; ++i) {
                const int64_t idx = c + static_cast<int64_t>(i);
                const float s = (idx >= 0 && static_cast<size_t>(idx) < pcm_len) ? pcm_o[static_cast<size_t>(idx)] : 0.0f;
                bufs.in[i] = s * tukey[half_n + i];
            }
            for (uint32_t i = 0; i < half_n; ++i) {
                const int64_t idx = c - static_cast<int64_t>(half_n) + static_cast<int64_t>(i);
                const float s = (idx >= 0 && static_cast<size_t>(idx) < pcm_len) ? pcm_o[static_cast<size_t>(idx)] : 0.0f;
                bufs.in[half_n + i] = s * tukey[i];
            }
        }
        plan->execute(bufs);
    };

    if (enable_2d) {
        const size_t total_px = static_cast<size_t>(width) * static_cast<size_t>(rows);
        auto& scratch = thread_reassign_scratch();
        auto& raw_2d = scratch.raw_power;
        auto& sq_2d = scratch.sq_power;
        raw_2d.assign(total_px, 0.0f);
        sq_2d.assign(total_px, 0.0f);

        struct CachedKernEval {
            float p_raw = 0.0f;
            double target_row = 0.0;
            double tau_samples = 0.0;  // group delay in full-rate samples relative to eval_sample
            bool active = false;
        };
        std::vector<CachedKernEval> eval_cache;

        uint32_t cancel_tick = 0;
        for (uint32_t o = 0; o < num_octaves; ++o) {
            const auto& oct = bank.octaves[o];
            const auto& kernels = oct.kernels;
            if (kernels.empty()) continue;

            const int64_t decim = 1LL << o;
            const double decim_d = static_cast<double>(decim);
            const int64_t o_halo = oct.halo;
            const int64_t x_begin = -o_halo;
            const int64_t x_end = static_cast<int64_t>(width) + o_halo;

            eval_cache.resize(kernels.size());
            int64_t last_c = std::numeric_limits<int64_t>::min();

            for (int64_t rel_x = x_begin; rel_x < x_end; ++rel_x, ++cancel_tick) {
                if ((cancel_tick & 31u) == 0u && is_cancelled && is_cancelled()) return std::nullopt;
                const int64_t col_center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
                const int64_t c = (col_center - read_start + (decim / 2)) / decim;

                // Reuse FFT + Morlet kernel dot-products whenever consecutive fine-LOD columns
                // map to the same decimated octave sample (3x..40x fewer FFTs on low octaves!)
                if (c != last_c) {
                    last_c = c;
                    load_octave_fft(o, col_center);

                    for (size_t ki = 0; ki < kernels.size(); ++ki) {
                        const auto& kern = kernels[ki];
                        float re = 0.0f;
                        float im = 0.0f;
                        float re_f = 0.0f;
                        float im_f = 0.0f;
                        float re_dg = 0.0f;
                        float im_dg = 0.0f;
                        const float* w_ptr = oct.weights.data() + kern.w_offset;
                        const float* dw_ptr = oct.dweights.data() + kern.w_offset;
                        const uint32_t len = kern.m_hi - kern.m_lo + 1u;
                        for (uint32_t i = 0; i < len; ++i) {
                            const uint32_t m = kern.m_lo + i;
                            const float br = bufs.out[m][0];
                            const float bi = bufs.out[m][1];
                            const float w = w_ptr[i];
                            const float xr = br * w;
                            const float xi = bi * w;
                            re += xr;
                            im += xi;
                            const float mf = static_cast<float>(m);
                            re_f += xr * mf;
                            im_f += xi * mf;
                            const float dw = dw_ptr[i];
                            re_dg += br * dw;
                            im_dg += bi * dw;
                        }

                        const float mag2 = re * re + im * im;
                        const float p_raw = mag2 * pow_scale;
                        auto& ev = eval_cache[ki];
                        ev.p_raw = p_raw;
                        if (p_raw <= 1e-14f) {
                            ev.active = false;
                            continue;
                        }
                        ev.active = true;

                        const double inv_mag2 = 1.0 / static_cast<double>(mag2);
                        const double u_hat = (static_cast<double>(re_f) * re + static_cast<double>(im_f) * im) *
                            inv_n_oct * inv_mag2;
                        const double f_hat = u_hat * kern.sr_oct;

                        double target_row = static_cast<double>(kern.row);
                        if (f_hat >= f_min * 0.9 && f_hat <= f_max * 1.1) {
                            const double mapped = std::log(std::max(f_hat, f_min) / f_min) * inv_log_ratio *
                                static_cast<double>(rows - 1u);
                            const double delta = std::clamp(mapped - static_cast<double>(kern.row), -kern.max_row_shift, kern.max_row_shift);
                            target_row = std::clamp(static_cast<double>(kern.row) + delta, 0.0, static_cast<double>(rows - 1u));
                        }
                        ev.target_row = target_row;

                        // Group delay (in full-rate samples) relative to eval_sample
                        const double tau_oct = (static_cast<double>(im_dg) * re - static_cast<double>(re_dg) * im) *
                            inv_mag2 / kTwoPi;
                        ev.tau_samples = tau_oct * decim_d;
                    }
                }

                const bool in_tile = (rel_x >= 0 && rel_x < static_cast<int64_t>(width));
                const size_t ux = in_tile ? static_cast<size_t>(rel_x) : 0u;

                for (size_t ki = 0; ki < kernels.size(); ++ki) {
                    const auto& ev = eval_cache[ki];
                    const auto& kern = kernels[ki];
                    if (in_tile) {
                        raw_2d[static_cast<size_t>(kern.row) * width + ux] = ev.p_raw;
                    }
                    if (!ev.active) continue;

                    const double dx = std::clamp(
                        ev.tau_samples * inv_step_samples,
                        -kern.max_col_shift,
                        kern.max_col_shift);
                    scatter_bilinear_2d(
                        sq_2d, width, rows, static_cast<double>(rel_x) + dx, ev.target_row, ev.p_raw);
                }
            }
        }

        // Preserve a 12% raw VQT bed underneath 88% 2D-reassigned ridges to suppress noise speckles
        for (uint32_t y = 0; y < rows; ++y) {
            const float inv_e = inv_target_energy[y];
            const size_t row_off = static_cast<size_t>(y) * width;
            for (uint32_t x = 0; x < width; ++x) {
                const size_t idx = row_off + x;
                const float sq_norm = sq_2d[idx] * inv_e;
                const float blended = 0.88f * sq_norm + 0.12f * raw_2d[idx];
                const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                tile.quantized_db[idx] = encode_db(db);
            }
        }
        return tile;
    }

    // Standard VQT Morlet or 1D SSWT path
    std::vector<float> raw_power(synchrosqueeze ? rows : 0u, 0.0f);
    std::vector<float> squeezed_power(synchrosqueeze ? rows : 0u, 0.0f);
    std::vector<float> col_db(rows, kDbMin);

    auto eval_morlet_at = [&](int64_t center_sample, bool accumulate_max) {
        if (synchrosqueeze) {
            std::fill(raw_power.begin(), raw_power.end(), 0.0f);
            std::fill(squeezed_power.begin(), squeezed_power.end(), 0.0f);
        }

        for (uint32_t o = 0; o < num_octaves; ++o) {
            const auto& oct = bank.octaves[o];
            const auto& kernels = oct.kernels;
            if (kernels.empty()) continue;
            load_octave_fft(o, center_sample);

            for (const auto& kern : kernels) {
                float re = 0.0f;
                float im = 0.0f;
                float re_f = 0.0f;
                float im_f = 0.0f;
                const float* w_ptr = oct.weights.data() + kern.w_offset;
                const uint32_t len = kern.m_hi - kern.m_lo + 1u;
                for (uint32_t i = 0; i < len; ++i) {
                    const uint32_t m = kern.m_lo + i;
                    const float w = w_ptr[i];
                    const float xr = bufs.out[m][0] * w;
                    const float xi = bufs.out[m][1] * w;
                    re += xr;
                    im += xi;
                    if (synchrosqueeze) {
                        const float mf = static_cast<float>(m);
                        re_f += xr * mf;
                        im_f += xi * mf;
                    }
                }

                if (!synchrosqueeze) {
                    const float amp = std::sqrt(re * re + im * im) * amp_scale;
                    const float db = 20.0f * std::log10(std::max(amp, kMinLinearAmp));
                    if (!accumulate_max || db > col_db[kern.row]) {
                        col_db[kern.row] = db;
                    }
                    continue;
                }

                const float mag2 = re * re + im * im;
                const float p_raw = mag2 * pow_scale;
                raw_power[kern.row] = p_raw;
                if (p_raw <= 1e-14f) continue;

                // Instantaneous frequency: u_hat = Re(W_f * conj(W)) / (N * |W|^2)
                const double u_hat = (static_cast<double>(re_f) * re + static_cast<double>(im_f) * im) *
                    inv_n_oct / static_cast<double>(mag2);
                const double f_hat = u_hat * kern.sr_oct;

                double target_row = static_cast<double>(kern.row);
                if (f_hat >= f_min * 0.9 && f_hat <= f_max * 1.1) {
                    const double mapped = std::log(std::max(f_hat, f_min) / f_min) * inv_log_ratio *
                        static_cast<double>(rows - 1u);
                    const double delta = std::clamp(mapped - static_cast<double>(kern.row), -kern.max_row_shift, kern.max_row_shift);
                    target_row = std::clamp(static_cast<double>(kern.row) + delta, 0.0, static_cast<double>(rows - 1u));
                }

                const uint32_t r0 = static_cast<uint32_t>(std::floor(target_row));
                const uint32_t r1 = std::min(r0 + 1u, rows - 1u);
                const float frac = static_cast<float>(target_row - static_cast<double>(r0));
                squeezed_power[r0] += p_raw * (1.0f - frac);
                squeezed_power[r1] += p_raw * frac;
            }
        }

        if (synchrosqueeze) {
            // Normalize squeezed energy per target row and preserve a 6% raw CWT/VQT bed to avoid black holes
            for (uint32_t y = 0; y < rows; ++y) {
                const float sq_norm = squeezed_power[y] * inv_target_energy[y];
                const float blended = 0.94f * sq_norm + 0.06f * raw_power[y];
                const float db = 10.0f * std::log10(std::max(blended, kMinPower));
                if (!accumulate_max || db > col_db[y]) {
                    col_db[y] = db;
                }
            }
        }
    };

    for (uint32_t x = 0; x < width; ++x) {
        if ((x & 15u) == 0u && is_cancelled && is_cancelled()) {
            return std::nullopt;
        }
        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        if (sub_frames == 1u) {
            eval_morlet_at(col_center, false);
        } else {
            std::fill(col_db.begin(), col_db.end(), kDbMin);
            for (uint32_t s = 0; s < sub_frames; ++s) {
                const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                eval_morlet_at(sub_center, true);
            }
        }

        for (uint32_t y = 0; y < rows; ++y) {
            tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
        }
    }

    return tile;
}

}  // namespace tonemap::dsp::detail
