#pragma once

#include "tonemap/dsp.hpp"
#include "dsp/fft_backend.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <optional>
#include <vector>

namespace tonemap::dsp::detail {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kMinLinearAmp = 1e-8f;  // -160 dBFS

/// Modified Bessel function of the first kind I0(x) for Kaiser window design.
/// Series expansion accurate to < 1e-15 for x <= 25.
[[nodiscard]] inline double bessel_i0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double half_x_sq = 0.25 * x * x;
    for (int k = 1; k <= 50; ++k) {
        term *= half_x_sq / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-16 * sum) {
            break;
        }
    }
    return sum;
}

/// Ideal high-frequency harmonic bandwidth ceiling for full-band VQT.
/// Monotonically tightens both ends toward STFT as gamma_hz increases:
///   gamma = 6  (Mild):       low floor 6 Hz,  high cap ~352 Hz @ Q=24
///   gamma = 12 (Balanced):   low floor 12 Hz, high cap ~220 Hz @ Q=24
///   gamma = 20 (Aggressive): low floor 20 Hz, high cap ~147 Hz @ Q=24
inline double compute_vqt_bw_ideal_hz(double q, double gamma_hz) noexcept {
    const double g = std::clamp(gamma_hz, 4.0, 32.0);
    const double aggr_scale = 16.0 / (g + 4.0);
    return 220.0 * (24.0 / std::clamp(q, 12.0, 48.0)) * aggr_scale;
}

/// Choose octave FFT size so +/- 4.2*tau fits cleanly inside the 75% flat Tukey plateau
/// (+/- 0.375 * n_oct) across all octaves, including full-band VQT high-frequency capping.
inline uint32_t choose_vqt_octave_fft(double q, double gamma_hz, uint32_t sample_rate) noexcept {
    uint32_t n_oct = (q > 28.0) ? 2048u : ((q > 14.0) ? 1024u : 512u);
    if (gamma_hz > 0.0) {
        const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
        const double needed = 4.0 * static_cast<double>(std::min(sample_rate, 96000u)) / std::max(bw_ideal, 40.0);
        while (n_oct < 2048u && static_cast<double>(n_oct) < needed) {
            n_oct <<= 1u;
        }
    }
    return n_oct;
}

/// Ideal (unclamped) full-band VQT FWHM used before octave selection.
inline double compute_vqt_fwhm_ideal_hz(double f_hz, double q, double gamma_hz) noexcept {
    const double raw = f_hz / q + gamma_hz;
    if (gamma_hz <= 0.0) return raw;
    const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
    return (raw * bw_ideal) / (raw + bw_ideal);
}

/// Full-band Variable-Q Transform (VQT) bandwidth curve with per-octave Tukey safety floor:
/// - gamma_hz == 0: classic Constant-Q (FWHM = f / Q)
/// - gamma_hz > 0: smooth dual-bounded VQT across the entire spectrum:
///     * low frequencies  -> floor near gamma_hz (sharpens sub-bass/kick transients)
///     * mid frequencies  -> f / Q (musical constant-Q pitch resolution)
///     * high frequencies -> harmonically capped at bw_max (smooth STFT-like high harmonics,
///                           eliminating multi-harmonic beating "cheese" holes with zero seams)
///   Uses a continuous envelope sr_safe = min(sample_rate, max(sr_oct, f_hz / 0.165)) so every
///   octave respects its own decimated sample rate sr_oct without introducing any step jump at
///   octave boundaries.
inline double compute_vqt_fwhm_hz(double f_hz, double q, double gamma_hz,
                                  uint32_t sample_rate, double sr_oct, uint32_t n_oct) noexcept {
    const double raw = f_hz / q + gamma_hz;
    if (gamma_hz <= 0.0) return raw;
    const double bw_ideal = compute_vqt_bw_ideal_hz(q, gamma_hz);
    const double sr_safe = std::min(static_cast<double>(sample_rate), std::max(sr_oct, f_hz / 0.165));
    const double bw_safe_floor = 3.8 * sr_safe / static_cast<double>(std::max(n_oct, 512u));
    const double bw_max = std::max(bw_ideal, bw_safe_floor);
    return (raw * bw_max) / (raw + bw_max);
}

struct MorletSubFramePlan {
    uint32_t sub_frames = 1u;
    uint32_t direct_fft_size = 16384u;
    uint32_t coarse_subs = 1u;
};

/// Shared sub-frame and coarse Direct-FFT planning for CPU and Vulkan Morlet / VQT / SSWT paths
/// so both backends evaluate identical sub-frame counts at every LOD.
[[nodiscard]] inline MorletSubFramePlan plan_morlet_sub_frames(
    uint32_t sample_rate,
    int64_t step_samples) noexcept {
    MorletSubFramePlan plan{};
    const uint32_t sr = std::max(1u, sample_rate);
    const int64_t fine_hop = std::max<int64_t>(32, static_cast<int64_t>(sr / 250u));
    if (step_samples > 2 * fine_hop) {
        const int64_t ratio = step_samples / fine_hop;
        // Cap coarse overview LODs (> 50 ms/col) at 2 sub-frames to keep LOD 0 snappy
        // and reuse small cached VkFFT batch plans (<= 1024).
        const int64_t max_subs = (step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 6;
        plan.sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    plan.direct_fft_size = (sr <= 48000u) ? 16384u : ((sr <= 96000u) ? 32768u : 65536u);
    plan.coarse_subs =
        (step_samples <= static_cast<int64_t>(plan.direct_fft_size) || step_samples > static_cast<int64_t>(sr))
            ? 1u
            : std::min<uint32_t>(plan.sub_frames, 2u);
    return plan;
}

struct MorletKernelMeta {
    uint32_t row = 0;
    uint32_t m_lo = 1;
    uint32_t m_hi = 1;
    uint32_t w_offset = 0;  // Offset into octave/direct flat `weights` (and `dweights`) arrays
    double sr_oct = 48000.0;
    double max_row_shift = 2.0;
    double max_col_shift = 0.0;
};

struct MorletOctaveBank {
    std::vector<MorletKernelMeta> kernels;
    std::vector<float> weights;
    std::vector<float> dweights;  // dG/df_m for zero-extra-FFT group-delay (populated when enable_2d == true)
    int64_t halo = 0;
};

struct MorletBankPlan {
    uint32_t sr = 1;
    uint32_t rows = 0;
    double f_min = 10.0;
    double f_max = 20.0;
    double q = 24.0;
    double gamma_hz = 0.0;
    uint32_t n_oct = 1024;
    uint32_t half_n = 512;
    uint32_t num_octaves = 1;
    MorletSubFramePlan sub_plan{};
    bool enable_2d = false;
    double log_ratio = 0.0;
    double inv_log_ratio = 1.0;
    int64_t global_halo = 0;
    int64_t halo = 0;
    std::vector<MorletOctaveBank> octaves;
    std::vector<double> row_freq_hz;
    std::vector<double> row_sigma_hz;
    std::vector<double> row_max_shift;
    std::vector<float> inv_target_energy;
};

/// Builds the complete VQT / Constant-Q Morlet octave bank plan shared by CPU and Vulkan Wavelet
/// paths: octave assignment, per-row frequency/sigma/max-shift, Gaussian kernel weights/dweights,
/// 2D reassignment halo bounds, and exact discrete SSWT/2D `inv_target_energy` normalization.
[[nodiscard]] inline MorletBankPlan build_morlet_bank_plan(
    uint32_t sample_rate,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    int64_t step_samples,
    bool synchrosqueeze,
    bool reassign_time) {
    // Standard FWHM quality factor: Q = f0 / FWHM => sigma_f = f0 / (2 * sqrt(2 * ln 2) * Q)
    // Physical-time reassignment radius (~45 ms) capped at 200 columns per octave so close-zoom
    // LOD 8-9 (0.24 ms/col) still pulls full low-frequency kick tails onto the transient ridge.
    constexpr double kFwhmFactor = 2.3548200450309493;  // 2 * sqrt(2 * ln(2))
    constexpr double kMaxMorletShiftSec = 0.045;
    constexpr int64_t kMaxMorletHaloCols = 200;

    MorletBankPlan p{};
    p.sr = std::max(1u, sample_rate);
    p.rows = info.tile_height;
    p.f_min = std::max(10.0, info.freq_min_hz);
    p.f_max = std::max(p.f_min * 2.0, info.freq_max_hz);
    p.q = std::clamp(static_cast<double>(cfg.wavelet_q), 4.0, 48.0);
    p.gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
    p.n_oct = choose_vqt_octave_fft(p.q, p.gamma_hz, p.sr);
    p.half_n = p.n_oct / 2u;

    // Determine how many octave decimation stages we need so f_min sits cleanly in [0.16, 0.35] * sr_oct
    p.num_octaves = 1u;
    while (p.num_octaves < 12u) {
        const double sr_oct = static_cast<double>(p.sr) / static_cast<double>(1u << (p.num_octaves - 1u));
        if (0.175 * sr_oct <= p.f_min) break;
        ++p.num_octaves;
    }

    p.sub_plan = plan_morlet_sub_frames(p.sr, step_samples);
    p.enable_2d = synchrosqueeze && reassign_time && (p.sub_plan.sub_frames == 1u);

    p.log_ratio = std::log(p.f_max / p.f_min);
    p.inv_log_ratio = 1.0 / std::max(p.log_ratio, 1e-12);
    const double inv_rows_m1 = (p.rows > 1u) ? (1.0 / static_cast<double>(p.rows - 1u)) : 0.0;
    const double bins_per_oct =
        (p.rows > 1u) ? (static_cast<double>(p.rows - 1u) / std::log2(p.f_max / p.f_min)) : 48.0;
    const double max_shift_cap = std::max(3.0, 0.85 * bins_per_oct);
    const double max_col_cap = std::min(
        kMaxMorletShiftSec / std::max(info.step_sec, 1e-9),
        static_cast<double>(kMaxMorletHaloCols));

    p.octaves.resize(p.num_octaves);
    p.row_freq_hz.assign(p.rows, p.f_min);
    p.row_sigma_hz.assign(p.rows, 1.0);
    p.row_max_shift.assign(p.rows, 2.0);

    for (uint32_t row = 0; row < p.rows; ++row) {
        const double f_hz = p.f_min * std::exp(p.log_ratio * static_cast<double>(row) * inv_rows_m1);
        const double sigma_ideal = compute_vqt_fwhm_ideal_hz(f_hz, p.q, p.gamma_hz) / kFwhmFactor;

        uint32_t chosen_oct = 0u;
        for (uint32_t o = 1u; o < p.num_octaves; ++o) {
            const double sr_oct_cand = static_cast<double>(p.sr) / static_cast<double>(1u << o);
            if (f_hz <= 0.35 * sr_oct_cand && (f_hz + 3.5 * sigma_ideal) <= 0.45 * sr_oct_cand) {
                chosen_oct = o;
            } else {
                break;
            }
        }
        const double sr_oct = static_cast<double>(p.sr) / static_cast<double>(1u << chosen_oct);
        const double fwhm_hz = compute_vqt_fwhm_hz(f_hz, p.q, p.gamma_hz, p.sr, sr_oct, p.n_oct);
        const double sigma_hz = fwhm_hz / kFwhmFactor;
        p.row_freq_hz[row] = f_hz;
        p.row_sigma_hz[row] = sigma_hz;

        const double sigma_rel = sigma_hz / std::max(f_hz, 1.0);
        const double max_shift = std::clamp(2.8 * (bins_per_oct / std::log(2.0)) * sigma_rel, 2.0, max_shift_cap);
        p.row_max_shift[row] = max_shift;

        double col_shift_cap = 0.0;
        if (p.enable_2d) {
            const double sigma_t_sec = 1.0 / std::max(kTwoPi * sigma_hz, 1e-6);
            col_shift_cap = std::clamp(
                2.4 * sigma_t_sec / std::max(info.step_sec, 1e-9), 0.5, std::max(1.0, max_col_cap));
            const int64_t h_row = std::clamp<int64_t>(
                static_cast<int64_t>(std::ceil(col_shift_cap)), 1, kMaxMorletHaloCols);
            p.octaves[chosen_oct].halo = std::max(p.octaves[chosen_oct].halo, h_row);
            p.global_halo = std::max(p.global_halo, h_row);
        }

        const double u = f_hz / sr_oct;
        const double sigma = std::max(sigma_hz / sr_oct, 0.75 / static_cast<double>(p.n_oct));
        const int m_lo_raw = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(p.n_oct)));
        const int m_hi_raw = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(p.n_oct)));
        const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_raw, 1, static_cast<int>(p.half_n - 1u)));
        const uint32_t m_hi = static_cast<uint32_t>(
            std::clamp(m_hi_raw, static_cast<int>(m_lo), static_cast<int>(p.half_n - 1u)));

        auto& oct_bank = p.octaves[chosen_oct];
        const uint32_t w_off = static_cast<uint32_t>(oct_bank.weights.size());
        oct_bank.kernels.push_back(MorletKernelMeta{
            row, m_lo, m_hi, w_off, sr_oct, max_shift, col_shift_cap});

        const double inv_sig2 = 1.0 / (sigma * sigma);
        const double inv_2sig2 = 0.5 * inv_sig2;
        const double dc_corr = std::exp(-u * u * inv_2sig2);
        const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
        const double inv_peak_gain = 1.0 / peak_gain;
        for (uint32_t m = m_lo; m <= m_hi; ++m) {
            const double fm = static_cast<double>(m) / static_cast<double>(p.n_oct);
            const double df = fm - u;
            const double e_main = std::exp(-df * df * inv_2sig2);
            double g = e_main;
            double dg = -df * inv_sig2 * e_main;
            if (dc_corr > 1e-6) {
                const double e_dc = dc_corr * std::exp(-fm * fm * inv_2sig2);
                g = (g - e_dc) * inv_peak_gain;
                dg = (dg + fm * inv_sig2 * e_dc) * inv_peak_gain;
            }
            oct_bank.weights.push_back(static_cast<float>(g));
            if (p.enable_2d) {
                oct_bank.dweights.push_back(static_cast<float>(dg));
            }
        }
    }

    p.halo = p.enable_2d ? p.global_halo : 0;

    // Exact per-target-row discrete energy normalization for SSWT & 2D VQT Reassignment
    p.inv_target_energy.assign(p.rows, 1.0f);
    if (synchrosqueeze) {
        std::vector<double> target_energy(p.rows, 0.0);
        for (uint32_t r = 0; r < p.rows; ++r) {
            const double fr = p.row_freq_hz[r];
            const double sr_hz = std::max(p.row_sigma_hz[r], 1e-6);
            const double inv_2sig2_hz = 0.5 / (sr_hz * sr_hz);
            const double dc_r = std::exp(-fr * fr * inv_2sig2_hz);
            const double inv_pg_r = (dc_r > 1e-6) ? (1.0 / std::max(1e-6, 1.0 - dc_r * dc_r)) : 1.0;
            const int span = static_cast<int>(std::ceil(p.row_max_shift[r]));
            const int y0 = std::max(0, static_cast<int>(r) - span);
            const int y1 = std::min(static_cast<int>(p.rows) - 1, static_cast<int>(r) + span);
            for (int y = y0; y <= y1; ++y) {
                const double fy = p.row_freq_hz[static_cast<size_t>(y)];
                const double df = fy - fr;
                double g = std::exp(-df * df * inv_2sig2_hz);
                if (dc_r > 1e-6) {
                    g = (g - dc_r * std::exp(-fy * fy * inv_2sig2_hz)) * inv_pg_r;
                }
                target_energy[static_cast<size_t>(y)] += g * g;
            }
        }
        for (uint32_t y = 0; y < p.rows; ++y) {
            p.inv_target_energy[y] = static_cast<float>(1.0 / std::max(target_energy[y], 1.0));
        }
    }

    return p;
}

struct MorletDirectKernelBank {
    std::vector<MorletKernelMeta> kernels;
    std::vector<float> weights;
};

/// Builds the full-rate Direct-FFT Morlet kernel table used by both CPU and Vulkan coarse-LOD sparse paths.
[[nodiscard]] inline MorletDirectKernelBank build_morlet_direct_kernels(
    const MorletBankPlan& bank,
    uint32_t n_fft) {
    MorletDirectKernelBank out{};
    const uint32_t half_fft = n_fft / 2u;
    const double sr_d = static_cast<double>(bank.sr);
    const double inv_n_fft = 1.0 / static_cast<double>(n_fft);
    out.kernels.reserve(bank.rows);

    for (uint32_t row = 0; row < bank.rows; ++row) {
        const double f_hz = bank.row_freq_hz[row];
        const double sigma_hz = bank.row_sigma_hz[row];
        const double u = f_hz / sr_d;
        const double sigma = std::max(sigma_hz / sr_d, 0.75 * inv_n_fft);
        const int m_lo_raw = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_fft)));
        const int m_hi_raw = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_fft)));
        const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_raw, 1, static_cast<int>(half_fft - 1u)));
        const uint32_t m_hi = static_cast<uint32_t>(
            std::clamp(m_hi_raw, static_cast<int>(m_lo), static_cast<int>(half_fft - 1u)));

        const uint32_t w_off = static_cast<uint32_t>(out.weights.size());
        out.kernels.push_back(MorletKernelMeta{
            row, m_lo, m_hi, w_off, sr_d, bank.row_max_shift[row], 0.0});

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
            out.weights.push_back(static_cast<float>(g));
        }
    }

    return out;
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

inline ThreadReassignScratch& thread_reassign_scratch() {
    thread_local ThreadReassignScratch scratch;
    return scratch;
}

/// Executes a windowed R2C FFT over `frame_samples[0..available_samples)` and writes calibrated dBFS.
inline void execute_frame_db(
    const float* frame_samples,
    size_t available_samples,
    const WindowData& win,
    uint32_t fft_size,
    const FftR2cPlan* plan,
    ThreadFftBuffers& bufs,
    float* out_db) noexcept {
    const uint32_t win_len = static_cast<uint32_t>(win.weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    const size_t copy_len = std::min<size_t>(available_samples, win_len);

    for (size_t i = 0; i < copy_len; ++i) {
        bufs.in[i] = frame_samples[i] * win.weights[i];
    }
    if (copy_len < fft_size) {
        std::memset(bufs.in + copy_len, 0, (fft_size - copy_len) * sizeof(float));
    }

    plan->execute(bufs);
    fft_complex_to_db(bufs.out, bins, win.coherent_gain, out_db);
}

/// Executes a centered windowed R2C FFT and copies the raw complex spectrum into `out_complex`.
inline void run_centered_r2c_complex(
    const float* pcm,
    size_t pcm_len,
    int64_t pcm_origin,
    int64_t center_sample,
    const std::vector<float>& weights,
    uint32_t fft_size,
    const FftR2cPlan* plan,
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

    plan->execute(bufs);
    std::memcpy(out_complex.data(), bufs.out, static_cast<size_t>(bins) * sizeof(std::array<float, 2>));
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

/// 3-band relative multi-resolution STFT plan anchored to nominal window size W (750 Hz - 3 kHz):
///   Band 0 (< 750 Hz):      2 * W  (capped at kMaxWindowSize; FFT up to kMaxLinearFftSize = 262144)
///   Band 1 (750 Hz - 3 kHz): W
///   Band 2 (> 3 kHz):       W / 2  (floored at 64)
struct MultiResBandPlan {
    std::array<uint32_t, 3> win_sizes{};
    std::array<uint32_t, 3> fft_sizes{};
    uint32_t max_win = 0;
    uint32_t max_fft = 0;
    uint32_t short_win = 0;
    uint32_t raw_bins = 0;
    uint32_t tile_height = 0;
    bool use_mel_tile = false;
};

[[nodiscard]] inline MultiResBandPlan plan_multires_bands(const SpectrogramConfig& cfg) noexcept {
    const uint32_t w_mid = cfg.window_size;
    const uint32_t w_lo = std::min<uint32_t>(w_mid * 2u, kMaxWindowSize);
    const uint32_t w_hi = std::max<uint32_t>(w_mid / 2u, 64u);

    auto padded_fft = [&](uint32_t w) noexcept -> uint32_t {
        const uint64_t f = static_cast<uint64_t>(w) * static_cast<uint64_t>(cfg.zero_pad_factor);
        return static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(w, f), kMaxLinearFftSize));
    };

    MultiResBandPlan p{};
    p.win_sizes = {w_lo, w_mid, w_hi};
    p.fft_sizes = {padded_fft(w_lo), padded_fft(w_mid), padded_fft(w_hi)};
    p.max_win = w_lo;
    p.max_fft = p.fft_sizes[0];
    p.short_win = w_hi;
    p.raw_bins = p.max_fft / 2u + 1u;
    p.use_mel_tile = (p.raw_bins > kMaxNativeLinearBins);
    p.tile_height = p.use_mel_tile ? kCompactMelTileRows : p.raw_bins;
    return p;
}

[[nodiscard]] inline double hz_to_mel(double hz) noexcept {
    return 2595.0 * std::log10(1.0 + std::max(0.0, hz) / 700.0);
}

[[nodiscard]] inline double mel_to_hz(double mel) noexcept {
    return 700.0 * (std::pow(10.0, std::max(0.0, mel) / 2595.0) - 1.0);
}

struct MelRowSpan {
    uint32_t k0 = 0;
    uint32_t k1 = 0;
    float frac = 0.0f;
    bool pool = false;  // true: peak max-pool over [k0..k1]; false: linear interp between k0 & k1
};

/// Precomputed peak-preserving linear-bin -> compact Mel-row projection LUT (0 Hz .. Nyquist).
/// Low frequencies (< 1 linear bin per Mel row) linearly interpolate; high frequencies (>= 1 bin)
/// peak max-pool so narrow sine waves & 1-bin reassigned ridges retain exact calibrated dBFS.
struct MelProjectionLut {
    uint32_t rows = 0;
    uint32_t src_bins = 0;
    std::vector<MelRowSpan> spans;

    [[nodiscard]] static MelProjectionLut build(uint32_t out_rows, uint32_t linear_bins, double nyquist_hz) {
        MelProjectionLut lut;
        lut.rows = std::max(2u, out_rows);
        lut.src_bins = std::max(2u, linear_bins);
        lut.spans.resize(lut.rows);

        const double nyq = std::max(1.0, nyquist_hz);
        const double m_max = hz_to_mel(nyq);
        const double hz_per_bin = nyq / static_cast<double>(lut.src_bins - 1u);
        const double inv_rows_m1 = 1.0 / static_cast<double>(lut.rows - 1u);
        const uint32_t max_k = lut.src_bins - 1u;

        for (uint32_t y = 0; y < lut.rows; ++y) {
            const double f_c = mel_to_hz(m_max * static_cast<double>(y) * inv_rows_m1);
            const double f_lo = (y == 0u) ? 0.0 : mel_to_hz(m_max * (static_cast<double>(y) - 0.5) * inv_rows_m1);
            const double f_hi = (y + 1u == lut.rows)
                ? nyq
                : mel_to_hz(m_max * (static_cast<double>(y) + 0.5) * inv_rows_m1);

            const double k_lo_f = f_lo / hz_per_bin;
            const double k_hi_f = f_hi / hz_per_bin;
            const double k_c_f = std::clamp(f_c / hz_per_bin, 0.0, static_cast<double>(max_k));

            MelRowSpan sp{};
            if ((k_hi_f - k_lo_f) <= 1.0) {
                sp.pool = false;
                sp.k0 = static_cast<uint32_t>(std::floor(k_c_f));
                sp.k1 = std::min(sp.k0 + 1u, max_k);
                sp.frac = static_cast<float>(k_c_f - static_cast<double>(sp.k0));
            } else {
                sp.pool = true;
                const int64_t lo_i = std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround(k_lo_f)), 0, static_cast<int64_t>(max_k));
                const int64_t hi_i = std::clamp<int64_t>(
                    static_cast<int64_t>(std::llround(k_hi_f)), lo_i, static_cast<int64_t>(max_k));
                sp.k0 = static_cast<uint32_t>(lo_i);
                sp.k1 = static_cast<uint32_t>(hi_i);
                sp.frac = 0.0f;
            }
            lut.spans[y] = sp;
        }
        return lut;
    }

    [[nodiscard]] inline float sample_db(const float* linear_db, uint32_t y) const noexcept {
        const auto& s = spans[y];
        if (!s.pool) {
            return linear_db[s.k0] + (linear_db[s.k1] - linear_db[s.k0]) * s.frac;
        }
        float best = linear_db[s.k0];
        for (uint32_t k = s.k0 + 1u; k <= s.k1; ++k) {
            if (linear_db[k] > best) best = linear_db[k];
        }
        return best;
    }

    [[nodiscard]] inline float sample_blended_power(
        const float* sq,
        const float* raw,
        float w_sq,
        float w_raw,
        uint32_t y) const noexcept {
        const auto& s = spans[y];
        if (!s.pool) {
            const float p0 = w_sq * sq[s.k0] + w_raw * raw[s.k0];
            const float p1 = w_sq * sq[s.k1] + w_raw * raw[s.k1];
            return p0 + (p1 - p0) * s.frac;
        }
        float best = w_sq * sq[s.k0] + w_raw * raw[s.k0];
        for (uint32_t k = s.k0 + 1u; k <= s.k1; ++k) {
            const float p = w_sq * sq[k] + w_raw * raw[k];
            if (p > best) best = p;
        }
        return best;
    }
};

struct ReassignWindowSet {
    WindowData base;
    std::vector<float> deriv;
    std::vector<float> ramp;
    double inv_enbw = 1.0;  // Parseval normalization: (sum g)^2 / (fft_size * sum g^2)
};

[[nodiscard]] ReassignWindowSet make_reassign_windows(
    WindowFunction fn,
    uint32_t win_len,
    uint32_t fft_size,
    float kaiser_beta);

[[nodiscard]] inline float smoothstep_log(double f, double f0, double f1) noexcept {
    if (f <= f0) return 0.0f;
    if (f >= f1) return 1.0f;
    const double u = std::log(f / f0) / std::log(f1 / f0);
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * u));
}

[[nodiscard]] inline std::vector<float> make_tukey_window_shared(uint32_t n, double alpha = 0.25) {
    std::vector<float> w(n, 1.0f);
    if (n < 4u) return w;
    const double edge = 0.5 * alpha * static_cast<double>(n - 1u);
    for (uint32_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(i);
        const double last = static_cast<double>(n - 1u);
        if (d < edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * d / edge)));
        } else if (d > last - edge) {
            w[i] = static_cast<float>(0.5 * (1.0 - std::cos(kPi * (last - d) / edge)));
        }
    }
    return w;
}

[[nodiscard]] inline std::array<float, 31> make_decimate_fir_taps() noexcept {
    std::array<float, 31> h{};
    constexpr int M = 15;
    constexpr double fc = 0.225;
    double sum = 0.0;
    for (int i = 0; i < 31; ++i) {
        const int n = i - M;
        const double sinc = (n == 0) ? (2.0 * fc) : (std::sin(kTwoPi * fc * n) / (kPi * n));
        const double ph = kTwoPi * static_cast<double>(i) / 30.0;
        const double bh = 0.35875 - 0.48829 * std::cos(ph)
            + 0.14128 * std::cos(2.0 * ph) - 0.01168 * std::cos(3.0 * ph);
        h[static_cast<size_t>(i)] = static_cast<float>(sinc * bh);
        sum += sinc * bh;
    }
    for (float& v : h) v = static_cast<float>(v / sum);
    return h;
}

[[nodiscard]] std::optional<RenderedTile> compute_tile_stft(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_stft_reassigned(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_multires(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled);

[[nodiscard]] std::optional<RenderedTile> compute_tile_morlet(
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    bool reassign_time,
    const std::function<bool()>& is_cancelled);

}  // namespace tonemap::dsp::detail
