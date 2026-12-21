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

/// 31-tap zero-phase Blackman-Harris windowed sinc low-pass FIR (fc = 0.225 * fs).
/// Passband [0, 0.18*fs] is flat to <0.01 dB; stopband [0.275*fs, 0.5*fs] > 85 dB rejection.
const std::array<float, 31>& decimate_fir_taps() {
    static const std::array<float, 31> taps = []() {
        std::array<float, 31> h{};
        constexpr int M = 15;
        constexpr double fc = 0.225;
        double sum = 0.0;
        for (int i = 0; i < 31; ++i) {
            const int n = i - M;
            const double sinc = (n == 0)
                ? (2.0 * fc)
                : (std::sin(kTwoPi * fc * static_cast<double>(n)) / (kPi * static_cast<double>(n)));
            const double ph = kTwoPi * static_cast<double>(i) / 30.0;
            const double bh = 0.35875 - 0.48829 * std::cos(ph) + 0.14128 * std::cos(2.0 * ph) - 0.01168 * std::cos(3.0 * ph);
            const double v = sinc * bh;
            h[static_cast<size_t>(i)] = static_cast<float>(v);
            sum += v;
        }
        const float inv = static_cast<float>(1.0 / sum);
        for (float& v : h) v *= inv;
        return h;
    }();
    return taps;
}

/// Zero-phase 2x decimation: out[k] corresponds to exact sample position in[2*k].
void decimate_by_2(const std::vector<float>& in, std::vector<float>& out) {
    const auto& h = decimate_fir_taps();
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

/// Smooth Tukey window (alpha = 0.25): inner 75% is exact 1.0, outer 12.5% tapers to 0.
std::vector<float> make_tukey_window(uint32_t n, double alpha = 0.25) {
    std::vector<float> w(n, 1.0f);
    if (n <= 2) return w;
    const double edge = 0.5 * alpha * static_cast<double>(n - 1);
    for (uint32_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(i);
        const double last = static_cast<double>(n - 1);
        if (d < edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * d / edge)));
        } else if (d > last - edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * (last - d) / edge)));
        }
    }
    return w;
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
    const uint32_t rows = info.tile_height;
    const double f_min = std::max(10.0, info.freq_min_hz);
    const double f_max = std::max(f_min * 2.0, info.freq_max_hz);
    const double q = static_cast<double>(cfg.wavelet_q);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return std::nullopt;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    // Standard FWHM quality factor: Q = f0 / FWHM => sigma_f = f0 / (2 * sqrt(2 * ln 2) * Q)
    // Choose n_oct so +/- 4.2*tau fits well inside the 75% flat Tukey plateau (+/- 0.375 * n_oct).
    constexpr double kFwhmFactor = 2.3548200450309493;  // 2 * sqrt(2 * ln(2))
    const double gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
    const uint32_t n_oct = detail::choose_vqt_octave_fft(q, gamma_hz, sr);
    const uint32_t half_n = n_oct / 2u;

    // Determine how many octave decimation stages we need so f_min sits cleanly in [0.16, 0.35] * sr_oct
    uint32_t num_octaves = 1;
    while (num_octaves < 12u) {
        const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << (num_octaves - 1u));
        if (0.175 * sr_oct <= f_min) break;
        ++num_octaves;
    }

    // Dense sub-frame peak pooling at coarse LODs so short high-frequency wavelets form smooth bands
    const int64_t fine_hop = std::max<int64_t>(32, static_cast<int64_t>(sr / 250u));
    uint32_t sub_frames = 1;
    if (step_samples > 2 * fine_hop) {
        const int64_t ratio = step_samples / fine_hop;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 8));
    }

    const bool enable_2d = synchrosqueeze && reassign_time && (sub_frames == 1u);
    // Physical-time reassignment radius (~45 ms) capped at 200 columns per octave so close-zoom
    // LOD 8-9 (0.24 ms/col) still pulls full low-frequency kick tails onto the transient ridge.
    constexpr double kMaxMorletShiftSec = 0.045;
    constexpr int64_t kMaxMorletHaloCols = 200;

    struct MorletKernel {
        uint32_t row = 0;
        uint32_t m_lo = 1;
        uint32_t m_hi = 1;
        double sr_oct = 48000.0;
        double max_row_shift = 2.0;
        double max_col_shift = 0.0;
        std::vector<float> weights;
        std::vector<float> dweights;  // dG/df_m for zero-extra-FFT group-delay (2D reassignment)
    };
    std::vector<std::vector<MorletKernel>> oct_kernels(num_octaves);
    std::vector<int64_t> oct_halo(num_octaves, 0);

    const double log_ratio = std::log(f_max / f_min);
    const double inv_log_ratio = 1.0 / std::max(log_ratio, 1e-12);
    const double inv_rows_m1 = (rows > 1u) ? (1.0 / static_cast<double>(rows - 1u)) : 0.0;
    const double bins_per_oct = (rows > 1u) ? (static_cast<double>(rows - 1u) / std::log2(f_max / f_min)) : 48.0;

    // Full-band Variable-Q Transform (VQT): low-end floor gamma_hz + high-end harmonic cap (gamma_hz == 0 -> classic CQT).
    const double max_shift_cap = std::max(3.0, 0.85 * bins_per_oct);
    const double max_col_cap = std::min(
        kMaxMorletShiftSec / std::max(info.step_sec, 1e-9),
        static_cast<double>(kMaxMorletHaloCols));

    std::vector<double> row_freq_hz(rows, f_min);
    std::vector<double> row_sigma_hz(rows, 1.0);
    std::vector<double> row_max_shift(rows, 2.0);
    int64_t global_halo = 0;

    for (uint32_t row = 0; row < rows; ++row) {
        const double f_hz = f_min * std::exp(log_ratio * static_cast<double>(row) * inv_rows_m1);
        const double sigma_ideal = detail::compute_vqt_fwhm_ideal_hz(f_hz, q, gamma_hz) / kFwhmFactor;

        uint32_t chosen_oct = 0;
        for (uint32_t o = 1; o < num_octaves; ++o) {
            const double sr_oct_cand = static_cast<double>(sr) / static_cast<double>(1u << o);
            if (f_hz <= 0.35 * sr_oct_cand && (f_hz + 3.5 * sigma_ideal) <= 0.45 * sr_oct_cand) {
                chosen_oct = o;
            } else {
                break;
            }
        }
        const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << chosen_oct);
        const double fwhm_hz = detail::compute_vqt_fwhm_hz(f_hz, q, gamma_hz, sr, sr_oct, n_oct);
        const double sigma_hz = fwhm_hz / kFwhmFactor;
        row_freq_hz[row] = f_hz;
        row_sigma_hz[row] = sigma_hz;

        const double sigma_rel_row = sigma_hz / std::max(f_hz, 1.0);
        const double max_shift = std::clamp(2.8 * (bins_per_oct / std::log(2.0)) * sigma_rel_row, 2.0, max_shift_cap);
        row_max_shift[row] = max_shift;

        double col_shift_cap = 0.0;
        if (enable_2d) {
            const double sigma_t_sec = 1.0 / std::max(kTwoPi * sigma_hz, 1e-6);
            col_shift_cap = std::clamp(2.4 * sigma_t_sec / std::max(info.step_sec, 1e-9), 0.5, std::max(1.0, max_col_cap));
        }

        if (enable_2d) {
            const int64_t h_row = std::clamp<int64_t>(
                static_cast<int64_t>(std::ceil(col_shift_cap)), 1, kMaxMorletHaloCols);
            if (h_row > oct_halo[chosen_oct]) oct_halo[chosen_oct] = h_row;
            if (h_row > global_halo) global_halo = h_row;
        }

        const double u = f_hz / sr_oct;
        const double sigma = std::max(sigma_hz / sr_oct, 0.75 / static_cast<double>(n_oct));

        const int m_lo_raw = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_oct)));
        const int m_hi_raw = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_oct)));
        const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_raw, 1, static_cast<int>(half_n - 1u)));
        const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_raw, static_cast<int>(m_lo), static_cast<int>(half_n - 1u)));

        MorletKernel kern;
        kern.row = row;
        kern.m_lo = m_lo;
        kern.m_hi = m_hi;
        kern.sr_oct = sr_oct;
        kern.max_row_shift = max_shift;
        kern.max_col_shift = col_shift_cap;
        const uint32_t klen = m_hi - m_lo + 1u;
        kern.weights.resize(klen);
        if (enable_2d) kern.dweights.resize(klen);

        const double inv_sig2 = 1.0 / (sigma * sigma);
        const double inv_2sig2 = 0.5 * inv_sig2;
        const double dc_corr = std::exp(-u * u * inv_2sig2);
        const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
        const double inv_peak_gain = 1.0 / peak_gain;
        for (uint32_t m = m_lo; m <= m_hi; ++m) {
            const double fm = static_cast<double>(m) / static_cast<double>(n_oct);
            const double df = fm - u;
            const double e_main = std::exp(-df * df * inv_2sig2);
            double g = e_main;
            double dg = -df * inv_sig2 * e_main;
            if (dc_corr > 1e-6) {
                const double e_dc = dc_corr * std::exp(-fm * fm * inv_2sig2);
                g = (g - e_dc) * inv_peak_gain;
                dg = (dg + fm * inv_sig2 * e_dc) * inv_peak_gain;
            }
            kern.weights[m - m_lo] = static_cast<float>(g);
            if (enable_2d) {
                kern.dweights[m - m_lo] = static_cast<float>(dg);
            }
        }
        oct_kernels[chosen_oct].push_back(std::move(kern));
    }

    const int64_t halo = enable_2d ? global_halo : 0;

    // Compute exact PCM read margin needed for the lowest octave + FIR edge guard + halo columns
    const int64_t max_decim = 1LL << (num_octaves - 1u);
    const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples;
    const int64_t halo_last_center = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);

    auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
        const int64_t r = v % align;
        return r < 0 ? (v - r - align) : (v - r);
    };
    const int64_t read_start = floor_align(halo_first_center - margin_samples, max_decim);
    const int64_t read_end = halo_last_center + margin_samples + max_decim;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

    if (is_cancelled && is_cancelled()) return std::nullopt;

    // Exact per-target-row discrete energy normalization for SSWT & 2D VQT Reassignment
    std::vector<float> inv_target_energy(synchrosqueeze ? rows : 0u, 1.0f);
    if (synchrosqueeze) {
        std::vector<double> target_energy(rows, 0.0);
        for (uint32_t r = 0; r < rows; ++r) {
            const double fr = row_freq_hz[r];
            const double sr_hz = std::max(row_sigma_hz[r], 1e-6);
            const double inv_2sig2_hz = 0.5 / (sr_hz * sr_hz);
            const double dc_r = std::exp(-fr * fr * inv_2sig2_hz);
            const double inv_pg_r = (dc_r > 1e-6) ? (1.0 / std::max(1e-6, 1.0 - dc_r * dc_r)) : 1.0;
            const int span = static_cast<int>(std::ceil(row_max_shift[r]));
            const int y0 = std::max(0, static_cast<int>(r) - span);
            const int y1 = std::min(static_cast<int>(rows) - 1, static_cast<int>(r) + span);
            for (int y = y0; y <= y1; ++y) {
                const double fy = row_freq_hz[static_cast<size_t>(y)];
                const double df = fy - fr;
                double g = std::exp(-df * df * inv_2sig2_hz);
                if (dc_r > 1e-6) {
                    g = (g - dc_r * std::exp(-fy * fy * inv_2sig2_hz)) * inv_pg_r;
                }
                target_energy[static_cast<size_t>(y)] += g * g;
            }
        }
        for (uint32_t y = 0; y < rows; ++y) {
            inv_target_energy[y] = static_cast<float>(1.0 / std::max(target_energy[y], 1.0));
        }
    }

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
        const uint32_t n_fft = (sr <= 48000u) ? 16384u : ((sr <= 96000u) ? 32768u : 65536u);
        const uint32_t half_fft = n_fft / 2u;
        const std::vector<float> tukey_sparse = make_tukey_window(n_fft, 0.25);
        fftwf_plan plan_sparse = FftPlanCache::instance().get_r2c(n_fft);
        auto& bufs_sparse = thread_fft_buffers();
        bufs_sparse.ensure(n_fft);

        struct DirectMorletKernel {
            uint32_t row = 0;
            uint32_t m_lo = 1;
            uint32_t m_hi = 1;
            double max_row_shift = 2.0;
            std::vector<float> weights;
        };
        std::vector<DirectMorletKernel> direct_kernels;
        direct_kernels.reserve(rows);

        const double sr_d = static_cast<double>(sr);
        const double inv_n_fft = 1.0 / static_cast<double>(n_fft);
        for (uint32_t row = 0; row < rows; ++row) {
            const double f_hz = row_freq_hz[row];
            const double sigma_hz = row_sigma_hz[row];
            const double u = f_hz / sr_d;
            const double sigma = std::max(sigma_hz / sr_d, 0.75 * inv_n_fft);

            const int m_lo_raw = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_fft)));
            const int m_hi_raw = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_fft)));
            const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_raw, 1, static_cast<int>(half_fft - 1u)));
            const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_raw, static_cast<int>(m_lo), static_cast<int>(half_fft - 1u)));

            DirectMorletKernel kern;
            kern.row = row;
            kern.m_lo = m_lo;
            kern.m_hi = m_hi;
            kern.max_row_shift = row_max_shift[row];
            kern.weights.resize(m_hi - m_lo + 1u);

            const double inv_2sig2 = 0.5 / (sigma * sigma);
            const double dc_corr = std::exp(-u * u * inv_2sig2);
            const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
            const double inv_peak_gain = 1.0 / peak_gain;
            for (uint32_t m = m_lo; m <= m_hi; ++m) {
                const double fm = static_cast<double>(m) * inv_n_fft;
                const double df = fm - u;
                double g = std::exp(-df * df * inv_2sig2);
                if (dc_corr > 1e-6) {
                    g = (g - dc_corr * std::exp(-fm * fm * inv_2sig2)) * inv_peak_gain;
                }
                kern.weights[m - m_lo] = static_cast<float>(g);
            }
            direct_kernels.push_back(std::move(kern));
        }

        const float amp_scale_sparse = 2.0f / static_cast<float>(n_fft);
        const float pow_scale_sparse = amp_scale_sparse * amp_scale_sparse;
        const uint32_t coarse_subs = (step_samples > static_cast<int64_t>(sr))
            ? 1u
            : std::min<uint32_t>(sub_frames, 2u);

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
            fftwf_execute_dft_r2c(plan_sparse, bufs_sparse.in, bufs_sparse.out);

            if (synchrosqueeze) {
                std::fill(raw_power.begin(), raw_power.end(), 0.0f);
                std::fill(squeezed_power.begin(), squeezed_power.end(), 0.0f);
            }

            for (const auto& kern : direct_kernels) {
                float re = 0.0f;
                float im = 0.0f;
                float re_f = 0.0f;
                float im_f = 0.0f;
                const float* w_ptr = kern.weights.data();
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

    const std::vector<float> tukey = make_tukey_window(n_oct, 0.25);
    fftwf_plan plan = FftPlanCache::instance().get_r2c(n_oct);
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
        fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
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
            const auto& kernels = oct_kernels[o];
            if (kernels.empty()) continue;

            const int64_t decim = 1LL << o;
            const double decim_d = static_cast<double>(decim);
            const int64_t o_halo = oct_halo[o];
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
                        const float* w_ptr = kern.weights.data();
                        const float* dw_ptr = kern.dweights.data();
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
                    scatter_bilinear_2d(sq_2d, width, rows, static_cast<double>(rel_x) + dx, ev.target_row, ev.p_raw);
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
            const auto& kernels = oct_kernels[o];
            if (kernels.empty()) continue;
            load_octave_fft(o, center_sample);

            for (const auto& kern : kernels) {
                float re = 0.0f;
                float im = 0.0f;
                float re_f = 0.0f;
                float im_f = 0.0f;
                const float* w_ptr = kern.weights.data();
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
