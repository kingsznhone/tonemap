#pragma once

#include "tonemap/audio_metrics.hpp"
#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

namespace tonemap::metrics::detail {

inline constexpr double kPi = 3.141592653589793238462643383279502884;

struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    inline double process(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/// ITU-R BS.1770-4 Stage 1 (pre-filter high shelf: +4dB above ~1681.97 Hz)
/// generalized for arbitrary sample rate via bilinear transform.
[[nodiscard]] inline Biquad make_k_weight_shelf(double fs) noexcept {
    const double f0 = 1681.974450955533;
    const double g = 3.999843853973347;
    const double q = 0.7071752369554196;
    if (!std::isfinite(fs) || fs <= 2.1 * f0) {
        return Biquad{};
    }

    const double k = std::tan(kPi * f0 / fs);
    const double vh = std::pow(10.0, g / 20.0);
    const double vb = std::pow(vh, 0.4996667741545416);

    const double a0 = 1.0 + k / q + k * k;
    Biquad bq{};
    bq.b0 = (vh + vb * k / q + k * k) / a0;
    bq.b1 = 2.0 * (k * k - vh) / a0;
    bq.b2 = (vh - vb * k / q + k * k) / a0;
    bq.a1 = 2.0 * (k * k - 1.0) / a0;
    bq.a2 = (1.0 - k / q + k * k) / a0;
    return bq;
}

/// ITU-R BS.1770-4 Stage 2 (RLB high-pass filter at ~38.135 Hz).
/// Per BS.1770-4 Table 2 (and libebur128), numerator coefficients remain (1, -2, 1)
/// so the 48 kHz filter matches the exact standard coefficients without the -0.043 dB 1/a0 offset.
[[nodiscard]] inline Biquad make_k_weight_highpass(double fs) noexcept {
    const double f0 = 38.13547087602444;
    const double q = 0.5003270373238773;
    if (!std::isfinite(fs) || fs <= 2.1 * f0) {
        return Biquad{};
    }
    const double k = std::tan(kPi * f0 / fs);
    const double a0 = 1.0 + k / q + k * k;

    Biquad bq{};
    bq.b0 = 1.0;
    bq.b1 = -2.0;
    bq.b2 = 1.0;
    bq.a1 = 2.0 * (k * k - 1.0) / a0;
    bq.a2 = (1.0 - k / q + k * k) / a0;
    return bq;
}

/// 8x polyphase 24-tap Kaiser-windowed sinc FIR interpolator (7 fractional phases: 1/8..7/8)
/// for laboratory-grade ITU-R BS.1770-4 / EBU Tech 3341 True Peak detection (even at 18-20 kHz ISP).
/// Uses a circular ring buffer and mathematically exact Holder L1-norm pruning so real music
/// skips >90% of sub-peak evaluations with bit-identical accuracy.
struct TruePeakDetector {
    static constexpr int kOversample = 8;
    static constexpr int kNumPhases = kOversample - 1;
    static constexpr int kTaps = 24;
    static constexpr double kKaiserBeta = 6.5;

    std::array<std::array<float, kTaps>, kNumPhases> phases{};
    float max_l1_norm = 0.0f;
    // Mirrored 2*kTaps ring buffer so chronological window [wp .. wp + kTaps - 1] is always contiguous.
    std::vector<std::array<float, kTaps * 2>> history;
    std::vector<int> write_pos;
    std::vector<int> hot_countdown;
    std::vector<float> ch_max_peak;
    float max_peak = 0.0f;

    explicit TruePeakDetector(uint32_t channels)
        : history(channels), write_pos(channels, 0), hot_countdown(channels, 0), ch_max_peak(channels, 0.0f) {
        for (auto& h : history) h.fill(0.0f);
        const double inv_i0_beta = 1.0 / dsp::detail::bessel_i0(kKaiserBeta);
        const double half_span = static_cast<double>(kTaps) * 0.5;
        for (int p = 0; p < kNumPhases; ++p) {
            const double offset = static_cast<double>(p + 1) / static_cast<double>(kOversample);
            double sum = 0.0;
            for (int i = 0; i < kTaps; ++i) {
                const double x = static_cast<double>(i - (kTaps / 2 - 1)) - offset;
                const double sinc = (std::abs(x) < 1e-12) ? 1.0 : std::sin(kPi * x) / (kPi * x);
                const double u = x / half_span;
                const double w = (std::abs(u) < 1.0)
                    ? (dsp::detail::bessel_i0(kKaiserBeta * std::sqrt(1.0 - u * u)) * inv_i0_beta)
                    : 0.0;
                const double coeff = sinc * w;
                phases[p][i] = static_cast<float>(coeff);
                sum += coeff;
            }
            double l1 = 0.0;
            for (int i = 0; i < kTaps; ++i) {
                phases[p][i] = static_cast<float>(phases[p][i] / sum);
                l1 += std::abs(static_cast<double>(phases[p][i]));
            }
            if (static_cast<float>(l1) > max_l1_norm) {
                max_l1_norm = static_cast<float>(l1);
            }
        }
        // Small safety margin for float32 rounding in the Holder upper bound
        max_l1_norm *= 1.0001f;
    }

    inline void push(uint32_t ch, float sample) noexcept {
        auto& h = history[ch];
        int wp = write_pos[ch];
        h[wp] = sample;
        h[wp + kTaps] = sample;
        wp = (wp + 1 == kTaps) ? 0 : (wp + 1);
        write_pos[ch] = wp;

        const float abs_s = std::abs(sample);
        float ch_peak = ch_max_peak[ch];
        if (abs_s > ch_peak) {
            ch_peak = abs_s;
            ch_max_peak[ch] = ch_peak;
            if (ch_peak > max_peak) max_peak = ch_peak;
        }

        // O(1) exact Holder inequality pruning:
        // Any sample pushed at time t remains inside the kTaps ring buffer for [t, t + kTaps - 1].
        // Because ch_max_peak[ch] is monotonically non-decreasing, if every sample that entered the
        // current window satisfied |s| * max_l1_norm <= ch_max_peak[ch] at insertion time, then
        // max(|h|) * max_l1_norm <= ch_max_peak[ch] holds mathematically with bit-identical accuracy.
        if (abs_s * max_l1_norm > ch_peak) {
            hot_countdown[ch] = kTaps;
        }
        if (hot_countdown[ch] <= 0) {
            return;
        }
        --hot_countdown[ch];

        // Contiguous chronological slice h[wp .. wp + kTaps - 1] evaluated via 7x24 AVX2+FMA dot product.
        const float eval_peak = dsp::detail::true_peak_eval_7x24(h.data() + wp, &phases[0][0]);
        if (eval_peak > ch_peak) ch_peak = eval_peak;
        if (ch_peak > ch_max_peak[ch]) {
            ch_max_peak[ch] = ch_peak;
            if (ch_peak > max_peak) max_peak = ch_peak;
        }
    }

    /// Reset peak accumulators while preserving the warmed-up FIR ring buffer state.
    void reset_peaks() noexcept {
        max_peak = 0.0f;
        std::fill(ch_max_peak.begin(), ch_max_peak.end(), 0.0f);
        std::fill(hot_countdown.begin(), hot_countdown.end(), kTaps);
    }

    /// Flush the trailing half-filter delay (kTaps / 2 zeros per channel) at stream EOF so
    /// inter-sample peaks located within the final 12 samples are evaluated through the FIR center.
    void flush() noexcept {
        const uint32_t num_ch = static_cast<uint32_t>(history.size());
        constexpr int kFlushSamples = kTaps / 2;
        for (uint32_t c = 0; c < num_ch; ++c) {
            for (int k = 0; k < kFlushSamples; ++k) {
                push(c, 0.0f);
            }
        }
    }
};

/// Quantization bit-depth probe state (prime 1/17 stride avoids phase aliasing on 1/3/6 kHz tones,
/// bounded at 512k nonzero samples; supports f32/f64 sub-24-bit detection and 16-bit LSB activity).
struct BitDepthProbe {
    static constexpr uint32_t kStride = 17u;
    static constexpr uint64_t kMaxSamples = 524288ULL;

    std::array<uint64_t, 16> bit_counts{};
    uint64_t nonzero_samples = 0;
    uint64_t sub24_float_samples = 0;

    inline void probe_sample(float s, float abs_s, float probe_max_abs) noexcept {
        if (s != 0.0f && abs_s < probe_max_abs) {
            const double scaled = static_cast<double>(s) * 8388608.0;
            const double rounded = std::round(scaled);
            ++nonzero_samples;
            if (std::abs(scaled - rounded) > 1e-3 || std::abs(rounded) >= 1.0e15) {
                ++sub24_float_samples;
            } else {
                uint32_t q16 =
                    static_cast<uint32_t>(std::llabs(static_cast<int64_t>(rounded))) & 0xFFFFu;
                while (q16 != 0u) {
                    ++bit_counts[static_cast<size_t>(std::countr_zero(q16))];
                    q16 &= q16 - 1u;
                }
            }
        }
    }
};

/// ITU-R BS.1770-4 gated integrated loudness from 100 ms K-weighted mean-square sub-blocks
/// (400 ms overlapping blocks = 4 x 100 ms sub-blocks, -70 LUFS absolute gate, -10 LU relative gate).
/// When `total_frames > 0` and `total_kw_weighted_energy > 0`, falls back to ungated K-weighted RMS
/// loudness for short (< 400 ms) or below-gate selections; pass `(0.0, 0u)` to return `-70.0` instead.
[[nodiscard]] inline double compute_bs1770_lufs_from_subblocks(
    const std::vector<double>& sub_block_mean_sq,
    double total_kw_weighted_energy = 0.0,
    uint64_t total_frames = 0u) {
    if (sub_block_mean_sq.size() >= 4u) {
        std::vector<double> block_z;
        block_z.reserve(sub_block_mean_sq.size() - 3u);
        for (size_t i = 0; i + 3u < sub_block_mean_sq.size(); ++i) {
            const double z = 0.25 * (
                sub_block_mean_sq[i] +
                sub_block_mean_sq[i + 1u] +
                sub_block_mean_sq[i + 2u] +
                sub_block_mean_sq[i + 3u]);
            const double lufs = -0.691 + 10.0 * std::log10(std::max(z, 1e-12));
            if (lufs > -70.0) {
                block_z.push_back(z);
            }
        }
        if (!block_z.empty()) {
            const double mean_z1 =
                std::accumulate(block_z.begin(), block_z.end(), 0.0) / static_cast<double>(block_z.size());
            const double rel_thresh = -0.691 + 10.0 * std::log10(std::max(mean_z1, 1e-12)) - 10.0;
            double sum_z2 = 0.0;
            size_t count_z2 = 0;
            for (double z : block_z) {
                const double lufs = -0.691 + 10.0 * std::log10(std::max(z, 1e-12));
                if (lufs > rel_thresh) {
                    sum_z2 += z;
                    ++count_z2;
                }
            }
            if (count_z2 > 0u) {
                return -0.691 + 10.0 * std::log10(std::max(sum_z2 / static_cast<double>(count_z2), 1e-12));
            }
        }
    }
    // Short snippet fallback (< 400 ms or below gate): ungated K-weighted RMS loudness
    if (total_frames > 0u && total_kw_weighted_energy > 0.0) {
        const double mean_z = total_kw_weighted_energy / static_cast<double>(total_frames);
        return std::max(-70.0, -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12)));
    }
    return -70.0;
}

/// EBU Tech 3342 Loudness Range (LRA): 3.0 s blocks @ 100 ms hop (30 x 100 ms sub-blocks),
/// -70 LUFS absolute gate, -20 LU relative gate, P95 - P10 linear-interpolated percentiles.
/// Returns std::nullopt when fewer than 30 sub-blocks or fewer than 2 gated blocks exist.
[[nodiscard]] inline std::optional<double> compute_ebu_lra(
    const std::vector<double>& sub_block_mean_sq) {
    constexpr size_t kWinSub = 30u;  // 3.0 s
    const size_t n_sub = sub_block_mean_sq.size();
    if (n_sub < kWinSub) {
        return std::nullopt;
    }

    std::vector<double> prefix(n_sub + 1u, 0.0);
    for (size_t i = 0; i < n_sub; ++i) {
        prefix[i + 1u] = prefix[i] + sub_block_mean_sq[i];
    }

    std::vector<double> st_z;
    std::vector<double> st_l;
    st_z.reserve(n_sub - kWinSub + 1u);
    st_l.reserve(n_sub - kWinSub + 1u);
    for (size_t i = 0; i + kWinSub <= n_sub; ++i) {
        const double mean_z = (prefix[i + kWinSub] - prefix[i]) / static_cast<double>(kWinSub);
        const double lufs = -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12));
        if (lufs > -70.0) {
            st_z.push_back(mean_z);
            st_l.push_back(lufs);
        }
    }
    if (st_z.empty()) {
        return std::nullopt;
    }

    const double mean_z_abs =
        std::accumulate(st_z.begin(), st_z.end(), 0.0) / static_cast<double>(st_z.size());
    const double rel_gate = -0.691 + 10.0 * std::log10(std::max(mean_z_abs, 1e-12)) - 20.0;
    std::vector<double> gated;
    gated.reserve(st_l.size());
    for (double l : st_l) {
        if (l > rel_gate) gated.push_back(l);
    }
    if (gated.size() < 2u) {
        return std::nullopt;
    }

    std::sort(gated.begin(), gated.end());
    const auto pct = [&](double p) -> double {
        const double pos = p * static_cast<double>(gated.size() - 1u);
        const size_t i0 = static_cast<size_t>(std::floor(pos));
        const size_t i1 = std::min(gated.size() - 1u, i0 + 1u);
        const double frac = pos - static_cast<double>(i0);
        return gated[i0] * (1.0 - frac) + gated[i1] * frac;
    };
    return std::max(0.0, pct(0.95) - pct(0.10));
}

/// TT-DR Dynamic Range score (top 20% RMS blocks vs second-highest peak, averaged across channels).
/// Sorts each channel's block vectors in-place. Returns std::nullopt if no channel has valid blocks.
[[nodiscard]] inline std::optional<double> compute_tt_dr(
    std::span<std::vector<double>> dr_rms_blocks,
    std::span<std::vector<double>> dr_peak_blocks) {
    const size_t ch = std::min(dr_rms_blocks.size(), dr_peak_blocks.size());
    double dr_sum = 0.0;
    uint32_t dr_valid_ch = 0u;
    for (size_t c = 0; c < ch; ++c) {
        auto& rms_v = dr_rms_blocks[c];
        auto& pk_v = dr_peak_blocks[c];
        if (rms_v.empty() || pk_v.empty()) continue;

        std::sort(rms_v.begin(), rms_v.end(), std::greater<double>());
        std::sort(pk_v.begin(), pk_v.end(), std::greater<double>());

        const size_t top_n = std::max<size_t>(1u, rms_v.size() / 5u);  // top 20%
        double sum_sq = 0.0;
        for (size_t i = 0; i < top_n; ++i) {
            sum_sq += rms_v[i] * rms_v[i];
        }
        const double top_rms = std::sqrt(sum_sq / static_cast<double>(top_n));
        // Second highest peak (standard TT-DR avoids single stray peak)
        const double ref_peak = pk_v.size() >= 2u ? pk_v[1] : pk_v[0];
        if (top_rms > 1e-7 && ref_peak > 1e-7) {
            dr_sum += 20.0 * std::log10(ref_peak / top_rms);
            ++dr_valid_ch;
        }
    }
    if (dr_valid_ch == 0u) {
        return std::nullopt;
    }
    return std::max(0.0, dr_sum / static_cast<double>(dr_valid_ch));
}

/// Evaluates effective bit depth, spectral bandwidth, brickwall low-pass cutoff, and
/// lossless/Hi-Res/transcode/upsampling/padded-bits authenticity verdict.
[[nodiscard]] AudioAuthenticity analyze_audio_authenticity(
    const AudioDocumentMeta& meta,
    uint32_t sr,
    const std::vector<float>& peak_spec,
    const BitDepthProbe& probe);

}  // namespace tonemap::metrics::detail
