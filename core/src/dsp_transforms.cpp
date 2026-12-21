#include "dsp_internal.hpp"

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
    fftwf_plan plan,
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

    fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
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

inline float smoothstep_log(double f, double f0, double f1) noexcept {
    if (f <= f0) return 0.0f;
    if (f >= f1) return 1.0f;
    const double u = std::log(f / f0) / std::log(f1 / f0);
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * u));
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

    const uint32_t bins = info.tile_height;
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
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 4));
    }

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1) * step_samples +
        (sub_frames > 1 ? step_samples : 0);
    const int64_t read_start = first_center - half_max_win;
    const int64_t read_end = last_center + static_cast<int64_t>(max_win) - half_max_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));

    if (is_cancelled && is_cancelled()) return std::nullopt;

    std::vector<float> pcm;
    decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);

    std::array<WindowData, 3> wins;
    std::array<fftwf_plan, 3> plans{};
    for (size_t b = 0; b < 3; ++b) {
        wins[b] = make_window(cfg.window_fn, band_wins[b], cfg.kaiser_beta);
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
    std::vector<BinBlend> blend_lut(bins);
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

    auto& bufs = thread_fft_buffers();
    bufs.ensure(max_fft);

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = bins;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(bins));

    std::array<std::vector<float>, 3> band_db;
    std::vector<float> col_db(bins, kDbMin);

    auto eval_multires_at = [&](int64_t center, bool accumulate_max) {
        for (size_t b = 0; b < 3; ++b) {
            run_centered_stft_db(
                pcm.data(), pcm.size(), read_start, center,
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
        if (sub_frames == 1) {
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

std::optional<RenderedTile> compute_tile_morlet(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    const std::function<bool()>& is_cancelled) {
    // Evaluates the Complex Morlet CWT octave pyramid, and when `synchrosqueeze` is enabled,
    // computes each row's instantaneous frequency via frequency-weighted inner product (SSWT)
    // to collapse harmonics onto razor-sharp ridges above a velvet 6% broadband bed.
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
    const uint32_t n_oct = (q > 28.0) ? 2048u : ((q > 14.0) ? 1024u : 512u);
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

    // Compute exact PCM read margin needed for the lowest octave + FIR edge guard
    const int64_t max_decim = 1LL << (num_octaves - 1u);
    const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1u) * step_samples +
        (sub_frames > 1 ? step_samples : 0);

    // Align read_start down to a multiple of max_decim so every octave's sample 0 shares exact phase alignment
    auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
        const int64_t r = v % align;
        return r < 0 ? (v - r - align) : (v - r);
    };
    const int64_t read_start = floor_align(first_center - margin_samples, max_decim);
    const int64_t read_end = last_center + margin_samples + max_decim;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

    if (is_cancelled && is_cancelled()) return std::nullopt;

    // Build zero-phase octave decimation pyramid once for the whole tile
    std::vector<std::vector<float>> oct_pcm(num_octaves);
    decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, oct_pcm[0]);
    for (uint32_t o = 1; o < num_octaves; ++o) {
        decimate_by_2(oct_pcm[o - 1], oct_pcm[o]);
    }

    struct MorletKernel {
        uint32_t row = 0;
        uint32_t m_lo = 1;
        uint32_t m_hi = 1;
        double sr_oct = 48000.0;
        double max_row_shift = 2.0;
        std::vector<float> weights;
    };
    std::vector<std::vector<MorletKernel>> oct_kernels(num_octaves);

    const double log_ratio = std::log(f_max / f_min);
    const double inv_log_ratio = 1.0 / std::max(log_ratio, 1e-12);
    const double inv_rows_m1 = (rows > 1u) ? (1.0 / static_cast<double>(rows - 1u)) : 0.0;
    const double bins_per_oct = (rows > 1u) ? (static_cast<double>(rows - 1u) / std::log2(f_max / f_min)) : 48.0;

    // Variable-Q Transform (VQT): FWHM_f(f) = f / Q + gamma_hz (gamma_hz == 0 -> classic Constant-Q).
    // Adding an ERB-like constant bandwidth floor caps low-frequency temporal smearing (e.g. kick drums)
    // while keeping high-frequency logarithmic pitch resolution virtually identical to Constant-Q.
    const double gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
    const double max_shift_cap = std::max(3.0, 0.85 * bins_per_oct);

    std::vector<double> row_freq_hz(rows, f_min);
    std::vector<double> row_sigma_hz(rows, 1.0);
    std::vector<double> row_max_shift(rows, 2.0);

    for (uint32_t row = 0; row < rows; ++row) {
        const double f_hz = f_min * std::exp(log_ratio * static_cast<double>(row) * inv_rows_m1);
        const double fwhm_hz = f_hz / q + gamma_hz;
        const double sigma_hz = fwhm_hz / kFwhmFactor;
        row_freq_hz[row] = f_hz;
        row_sigma_hz[row] = sigma_hz;

        // Clamp per-row instantaneous-frequency reassignment radius to ~2.8 sigma (capped at 0.85 oct)
        const double sigma_rel_row = sigma_hz / std::max(f_hz, 1.0);
        const double max_shift = std::clamp(2.8 * (bins_per_oct / std::log(2.0)) * sigma_rel_row, 2.0, max_shift_cap);
        row_max_shift[row] = max_shift;

        uint32_t chosen_oct = 0;
        for (uint32_t o = 1; o < num_octaves; ++o) {
            const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << o);
            if (f_hz <= 0.35 * sr_oct && (f_hz + 3.5 * sigma_hz) <= 0.45 * sr_oct) {
                chosen_oct = o;
            } else {
                break;
            }
        }

        const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << chosen_oct);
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
        kern.weights.resize(m_hi - m_lo + 1u);

        const double inv_2sig2 = 0.5 / (sigma * sigma);
        const double dc_corr = std::exp(-u * u * inv_2sig2);
        const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
        const double inv_peak_gain = 1.0 / peak_gain;
        for (uint32_t m = m_lo; m <= m_hi; ++m) {
            const double fm = static_cast<double>(m) / static_cast<double>(n_oct);
            const double df = fm - u;
            double g = std::exp(-df * df * inv_2sig2);
            if (dc_corr > 1e-6) {
                // Exact Morlet zero-mean admissibility correction with exact unity peak gain at fm = u
                g = (g - dc_corr * std::exp(-fm * fm * inv_2sig2)) * inv_peak_gain;
            }
            kern.weights[m - m_lo] = static_cast<float>(g);
        }
        oct_kernels[chosen_oct].push_back(std::move(kern));
    }

    // Exact per-target-row discrete energy normalization for SSWT (works for both CQT and VQT!):
    // For a unit sine at target row y, sum |g_r(f_y)|^2 across every source row r whose
    // reassignment radius reaches y, so a 0 dBFS sine squeezes to total power = 1.0 (0.0 dBFS).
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

    const std::vector<float> tukey = make_tukey_window(n_oct, 0.25);
    fftwf_plan plan = FftPlanCache::instance().get_r2c(n_oct);
    auto& bufs = thread_fft_buffers();
    bufs.ensure(n_oct);

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = rows;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(rows));

    std::vector<float> raw_power(synchrosqueeze ? rows : 0u, 0.0f);
    std::vector<float> squeezed_power(synchrosqueeze ? rows : 0u, 0.0f);
    std::vector<float> col_db(rows, kDbMin);

    const float amp_scale = 2.0f / static_cast<float>(n_oct);
    const float pow_scale = amp_scale * amp_scale;
    const double inv_n_oct = 1.0 / static_cast<double>(n_oct);
    constexpr float kMinPower = 1e-16f;

    auto eval_morlet_at = [&](int64_t center_sample, bool accumulate_max) {
        if (synchrosqueeze) {
            std::fill(raw_power.begin(), raw_power.end(), 0.0f);
            std::fill(squeezed_power.begin(), squeezed_power.end(), 0.0f);
        }

        const int64_t rel_base = center_sample - read_start;
        for (uint32_t o = 0; o < num_octaves; ++o) {
            const auto& kernels = oct_kernels[o];
            if (kernels.empty()) continue;

            const auto& pcm_o = oct_pcm[o];
            const size_t pcm_len = pcm_o.size();
            const int64_t decim = 1LL << o;
            const int64_t c = (rel_base + (decim / 2)) / decim;

            // Load Tukey-tapered frame with fftshift so t = 0 (center) sits at index 0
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
        if (sub_frames == 1) {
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
