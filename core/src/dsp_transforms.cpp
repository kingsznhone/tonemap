#include "dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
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

void run_centered_r2c_complex(
    const float* pcm,
    size_t pcm_len,
    int64_t pcm_origin,
    int64_t center_sample,
    const std::vector<float>& weights,
    uint32_t fft_size,
    fftwf_plan plan,
    ThreadFftBuffers& bufs,
    std::vector<std::array<float, 2>>& out_complex) {
    const uint32_t win_len = static_cast<uint32_t>(weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    out_complex.resize(bins);

    const int64_t start_sample = center_sample - static_cast<int64_t>(win_len / 2);
    const int64_t rel = start_sample - pcm_origin;

    for (uint32_t i = 0; i < win_len; ++i) {
        const int64_t idx = rel + static_cast<int64_t>(i);
        const float sample = (idx >= 0 && static_cast<size_t>(idx) < pcm_len) ? pcm[idx] : 0.0f;
        bufs.in[i] = sample * weights[i];
    }
    if (win_len < fft_size) {
        std::memset(bufs.in + win_len, 0, (fft_size - win_len) * sizeof(float));
    }

    fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
    for (uint32_t k = 0; k < bins; ++k) {
        out_complex[k][0] = bufs.out[k][0];
        out_complex[k][1] = bufs.out[k][1];
    }
}

struct ReassignWindowSet {
    WindowData base;
    std::vector<float> deriv;
    std::vector<float> ramp;
    double inv_enbw = 1.0;  // Parseval normalization: (sum g)^2 / (fft_size * sum g^2)
};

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

/// Column-major sliding ring-buffer 2D bilinear scatter for STFT / Multi-Res reassignment.
/// Keeps only `ring_slots = 2 * halo + 2` contiguous columns (<= 4.7 MB even at 65536 FFT)
/// instead of a full `width * bins` matrix (134 MB), staying inside L3 CPU cache.
inline void scatter_bilinear_2d_ring(
    std::vector<float>& ring,
    size_t ring_slots,
    uint32_t bins,
    uint32_t tile_width,
    int64_t min_valid_col,
    double tx,
    double ty,
    float energy) noexcept {
    const int64_t x0 = static_cast<int64_t>(std::floor(tx));
    const int64_t x1 = x0 + 1;
    const float fx = static_cast<float>(tx - static_cast<double>(x0));
    const float wx0 = 1.0f - fx;
    const float wx1 = fx;

    const double cy = std::clamp(ty, 0.0, static_cast<double>(bins - 1u));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(cy));
    const uint32_t y1 = std::min(y0 + 1u, bins - 1u);
    const float fy = static_cast<float>(cy - static_cast<double>(y0));
    const float wy0 = 1.0f - fy;
    const float wy1 = fy;

    const int64_t lo = std::max<int64_t>(0, min_valid_col);
    const int64_t hi = static_cast<int64_t>(tile_width);
    if (x0 >= lo && x0 < hi) {
        const size_t base = (static_cast<size_t>(x0) % ring_slots) * static_cast<size_t>(bins);
        ring[base + y0] += energy * (wx0 * wy0);
        ring[base + y1] += energy * (wx0 * wy1);
    }
    if (x1 >= lo && x1 < hi) {
        const size_t base = (static_cast<size_t>(x1) % ring_slots) * static_cast<size_t>(bins);
        ring[base + y0] += energy * (wx1 * wy0);
        ring[base + y1] += energy * (wx1 * wy1);
    }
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

/// Reusable per-worker scratch buffers for 2D reassignment to avoid 30-67 MB VirtualAlloc/VirtualFree
/// kernel page-fault storms on every tile during rapid zooming.
struct ThreadReassignScratch {
    std::vector<float> raw_power;
    std::vector<float> sq_power;
    std::vector<std::array<float, 2>> vg;
    std::vector<std::array<float, 2>> vdg;
    std::array<std::vector<float>, 3> band_pow_raw;
};

ThreadReassignScratch& thread_reassign_scratch() {
    thread_local ThreadReassignScratch scratch;
    return scratch;
}

}  // namespace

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
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples;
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
    fftwf_plan plan = FftPlanCache::instance().get_r2c(fft_size);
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
                fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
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
                fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);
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
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 4));
    }

    const bool use_reassign = cfg.reassigned_2d;
    const bool enable_time = use_reassign && (sub_frames == 1u);
    const double max_time_shift_cols = std::clamp(
        0.35 * static_cast<double>(max_win) / static_cast<double>(step_samples), 1.0, 8.0);
    const int64_t halo = enable_time ? static_cast<int64_t>(std::ceil(max_time_shift_cols)) : 0;

    constexpr size_t kMaxBatchPcmSamples = 4u * 1024u * 1024u;  // 16 MB max contiguous PCM per tile
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first_center = (static_cast<int64_t>(col_start) - halo) * step_samples;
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

    std::array<fftwf_plan, 3> plans{};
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

    auto exec_window_inplace = [&](const float* src_pcm, size_t src_len, int64_t src_origin, int64_t center_sample, const std::vector<float>& weights, uint32_t b_fft, fftwf_plan b_plan) {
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
        fftwf_execute_dft_r2c(b_plan, bufs.in, bufs.out);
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

    // Variable-Q Transform (VQT): FWHM_f(f) = f / Q + gamma_hz (gamma_hz == 0 -> classic Constant-Q).
    const double gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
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
        const double fwhm_hz = f_hz / q + gamma_hz;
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

        uint32_t chosen_oct = 0;
        for (uint32_t o = 1; o < num_octaves; ++o) {
            const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << o);
            if (f_hz <= 0.35 * sr_oct && (f_hz + 3.5 * sigma_hz) <= 0.45 * sr_oct) {
                chosen_oct = o;
            } else {
                break;
            }
        }

        if (enable_2d) {
            const int64_t h_row = std::clamp<int64_t>(
                static_cast<int64_t>(std::ceil(col_shift_cap)), 1, kMaxMorletHaloCols);
            if (h_row > oct_halo[chosen_oct]) oct_halo[chosen_oct] = h_row;
            if (h_row > global_halo) global_halo = h_row;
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
