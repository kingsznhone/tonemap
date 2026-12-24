#include "tonemap/audio_metrics.hpp"
#include "tonemap/biquad.hpp"
#include "tonemap/dsp.hpp"
#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace tonemap {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;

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
Biquad make_k_weight_shelf(double fs) noexcept {
    const double f0 = 1681.974450955533;
    const double g = 3.999843853973347;
    const double q = 0.7071752369554196;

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
Biquad make_k_weight_highpass(double fs) noexcept {
    const double f0 = 38.13547087602444;
    const double q = 0.5003270373238773;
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

/// Modified Bessel function of the first kind I0(x) for Kaiser window design.
double bessel_i0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double half_x_sq = 0.25 * x * x;
    for (int k = 1; k <= 24; ++k) {
        term *= half_x_sq / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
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
        const double inv_i0_beta = 1.0 / bessel_i0(kKaiserBeta);
        const double half_span = static_cast<double>(kTaps) * 0.5;
        for (int p = 0; p < kNumPhases; ++p) {
            const double offset = static_cast<double>(p + 1) / static_cast<double>(kOversample);
            double sum = 0.0;
            for (int i = 0; i < kTaps; ++i) {
                const double x = static_cast<double>(i - (kTaps / 2 - 1)) - offset;
                const double sinc = (std::abs(x) < 1e-12) ? 1.0 : std::sin(kPi * x) / (kPi * x);
                const double u = x / half_span;
                const double w = (std::abs(u) < 1.0)
                    ? (bessel_i0(kKaiserBeta * std::sqrt(1.0 - u * u)) * inv_i0_beta)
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
        std::fill(hot_countdown.begin(), hot_countdown.end(), 0);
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

bool is_lossless_codec_name(std::string codec) {
    std::transform(codec.begin(), codec.end(), codec.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (codec.rfind("pcm_", 0) == 0) return true;
    if (codec.rfind("dsd_", 0) == 0) return true;
    return codec == "flac" || codec == "alac" || codec == "wavpack" ||
           codec == "ape" || codec == "tak" || codec == "tta" ||
           codec == "mlp" || codec == "truehd" || codec == "shorten" ||
           codec == "wmalossless" || codec == "als" || codec == "dst";
}

double percentile_of_range(const std::vector<float>& vals, size_t lo, size_t hi, double p) {
    if (vals.empty() || lo > hi || lo >= vals.size()) return -160.0;
    hi = std::min(hi, vals.size() - 1);
    std::vector<float> slice(vals.begin() + static_cast<ptrdiff_t>(lo), vals.begin() + static_cast<ptrdiff_t>(hi) + 1);
    if (slice.empty()) return -160.0;
    const size_t idx = std::min(slice.size() - 1, static_cast<size_t>(std::floor(p * static_cast<double>(slice.size() - 1))));
    std::nth_element(slice.begin(), slice.begin() + static_cast<ptrdiff_t>(idx), slice.end());
    return static_cast<double>(slice[idx]);
}

AudioAuthenticity analyze_authenticity(
    const AudioDocumentMeta& meta,
    uint32_t sr,
    const std::vector<float>& peak_spec,
    const std::array<uint64_t, 16>& bit_counts,
    uint64_t nonzero_samples,
    uint64_t sub24_float_samples) {
    AudioAuthenticity auth{};
    auth.is_lossless_codec = is_lossless_codec_name(meta.codec);
    auth.reported_bit_depth = meta.bit_depth;

    // 1. Effective bit depth via 24-bit integer grid LSB activity (immune to stray clicks)
    if (auth.is_lossless_codec && nonzero_samples >= 256) {
        const double sub24_ratio = static_cast<double>(sub24_float_samples) / static_cast<double>(nonzero_samples);
        if (meta.bit_depth >= 32 && sub24_ratio > 0.01) {
            auth.effective_bit_depth = meta.is_float_pcm ? meta.bit_depth : 32u;
            auth.unused_lsb_bits = 0;
        } else {
            uint32_t unused_lsbs = 0;
            const uint64_t min_active = std::max<uint64_t>(8, nonzero_samples / 1000);  // 0.1% threshold
            while (unused_lsbs < 16u && bit_counts[unused_lsbs] < min_active) {
                ++unused_lsbs;
            }
            auth.unused_lsb_bits = unused_lsbs;
            const uint32_t eff = 24u - unused_lsbs;
            auth.effective_bit_depth = (meta.bit_depth > 0 && meta.bit_depth < 24)
                ? std::min(meta.bit_depth, eff)
                : eff;
        }
    }

    // 2. Spectral bandwidth & brickwall cutoff analysis
    const size_t bins = peak_spec.size();
    const double nyq = static_cast<double>(sr) * 0.5;
    if (bins < 32 || nyq < 4000.0) {
        auth.verdict = auth.is_lossless_codec ? AuthenticityVerdict::Inconclusive : AuthenticityVerdict::LossyNative;
        return auth;
    }

    const double hz_per_bin = nyq / static_cast<double>(bins - 1);
    auto hz_to_bin = [hz_per_bin, bins](double hz) -> size_t {
        const double b = std::clamp(hz / hz_per_bin, 0.0, static_cast<double>(bins - 1));
        return static_cast<size_t>(std::llround(b));
    };

    // Light +/- 250 Hz moving-average smoothing to suppress single-bin notches while keeping cliffs sharp
    const int half_rad = std::max(1, static_cast<int>(std::lround(250.0 / hz_per_bin)));
    std::vector<float> smooth_peak(bins, kDbMin);
    for (size_t k = 0; k < bins; ++k) {
        const size_t lo = (k > static_cast<size_t>(half_rad)) ? (k - static_cast<size_t>(half_rad)) : 0;
        const size_t hi = std::min(bins - 1, k + static_cast<size_t>(half_rad));
        double sum = 0.0;
        for (size_t j = lo; j <= hi; ++j) sum += peak_spec[j];
        smooth_peak[k] = static_cast<float>(sum / static_cast<double>(hi - lo + 1));
    }

    // Reference bands scale gracefully for low sample rates (e.g. 8 kHz / 16 kHz / 22.05 kHz)
    const double mid_lo_hz = std::min(1000.0, nyq * 0.12);
    const double mid_hi_hz = std::min(8000.0, nyq * 0.65);
    const double high_lo_hz = std::min(8000.0, nyq * 0.55);
    const double high_hi_hz = std::min(14000.0, nyq * 0.90);
    const double mid_peak_db = percentile_of_range(smooth_peak, hz_to_bin(mid_lo_hz), hz_to_bin(mid_hi_hz), 0.75);
    const double high_mid_db = percentile_of_range(smooth_peak, hz_to_bin(high_lo_hz), hz_to_bin(high_hi_hz), 0.75);

    // Effective bandwidth: highest frequency where smoothed peak stays above real signal floor
    const double bw_thresh = std::max(-94.0, mid_peak_db - 62.0);
    const size_t max_scan_bin = hz_to_bin(nyq * 0.985);
    size_t bw_bin = 0;
    for (size_t k = max_scan_bin; k > 0; --k) {
        if (smooth_peak[k] > bw_thresh) {
            bw_bin = k;
            break;
        }
    }
    auth.bandwidth_hz = static_cast<double>(bw_bin) * hz_per_bin;

    // Ultrasonic peak (24 kHz .. 42 kHz) for Hi-Res sample rates (> 48 kHz)
    if (sr > 48000u && nyq > 25000.0) {
        auth.ultrasonic_peak_db = percentile_of_range(
            smooth_peak,
            hz_to_bin(24000.0),
            hz_to_bin(std::min(42000.0, nyq * 0.94)),
            0.90);
    }

    // Scan for steep brickwall low-pass shelf between 10 kHz and min(Nyquist - 1.2 kHz, 32 kHz)
    const double scan_hi_hz = std::min(nyq - 1200.0, 32000.0);
    double best_score = 0.0;
    double best_cutoff_hz = 0.0;
    double best_drop_db = 0.0;

    if (scan_hi_hz > 10500.0) {
        const size_t nyq_guard_bin = hz_to_bin(nyq * 0.96);
        for (double f = 10000.0; f <= scan_hi_hz; f += 200.0) {
            const size_t b_lo0 = hz_to_bin(f - 1800.0);
            const size_t b_lo1 = hz_to_bin(f - 400.0);
            const size_t b_hi0 = hz_to_bin(f + 700.0);
            const size_t b_hi1 = hz_to_bin(std::min(nyq * 0.96, f + 5500.0));
            if (b_lo1 <= b_lo0 || b_hi1 <= b_hi0 || b_hi0 >= nyq_guard_bin) continue;

            const double before_db = percentile_of_range(smooth_peak, b_lo0, b_lo1, 0.60);
            const double after_db = percentile_of_range(smooth_peak, b_hi0, b_hi1, 0.85);
            const double rest_db = percentile_of_range(smooth_peak, hz_to_bin(f + 1100.0), nyq_guard_bin, 0.95);
            const double drop_db = before_db - after_db;

            // Brickwall signature: strong signal right below f, steep >= 22 dB cliff, dead all the way to Nyquist
            if (before_db > -78.0 && drop_db >= 22.0 && after_db < -86.0 && rest_db < -82.0) {
                const double score = drop_db + std::max(0.0, before_db + 78.0) * 0.25;
                if (score > best_score) {
                    best_score = score;
                    best_drop_db = drop_db;
                    // Refine cutoff to exact -10 dB drop shoulder below before_db
                    const double target_db = before_db - 10.0;
                    const size_t r0 = hz_to_bin(f - 1200.0);
                    const size_t r1 = hz_to_bin(f + 1000.0);
                    size_t cross = hz_to_bin(f);
                    for (size_t k = r0; k <= r1 && k < bins; ++k) {
                        if (smooth_peak[k] <= target_db) {
                            cross = k;
                            break;
                        }
                    }
                    best_cutoff_hz = static_cast<double>(cross) * hz_per_bin;
                }
            }
        }
    }

    auth.brickwall_cutoff_hz = best_cutoff_hz;
    auth.brickwall_drop_db = best_drop_db;

    // 3. Synthesize advisory verdict (honest, evidence-driven)
    if (!auth.is_lossless_codec) {
        auth.verdict = AuthenticityVerdict::LossyNative;
        return auth;
    }

    // Sub-CD sample rates (< 44.1 kHz, e.g. 8/16/22.05/32 kHz) physically cannot carry full-band lossless audio
    if (sr < 44100u) {
        auth.verdict = AuthenticityVerdict::LowSampleRate;
        return auth;
    }

    if (mid_peak_db < -75.0 || high_mid_db < -92.0) {
        auth.verdict = AuthenticityVerdict::Inconclusive;
        return auth;
    }

    const bool has_brickwall = auth.brickwall_cutoff_hz > 0.0;
    const bool sub_cd_cutoff = has_brickwall && auth.brickwall_cutoff_hz < 20800.0;
    const bool cd_upsample_cutoff =
        sr > 48000u && has_brickwall && auth.brickwall_cutoff_hz >= 20800.0 && auth.brickwall_cutoff_hz <= 26500.0;
    const bool dead_ultrasonic =
        sr > 48000u && auth.ultrasonic_peak_db < -104.0 && high_mid_db > -55.0 && auth.bandwidth_hz < 26500.0;
    const bool padded_24bit =
        auth.reported_bit_depth >= 24u && auth.effective_bit_depth > 0u && auth.effective_bit_depth <= 16u;

    if (sub_cd_cutoff) {
        auth.verdict = AuthenticityVerdict::SuspectTranscode;
    } else if (cd_upsample_cutoff || dead_ultrasonic) {
        auth.verdict = AuthenticityVerdict::SuspectUpsampled;
    } else if (padded_24bit) {
        auth.verdict = AuthenticityVerdict::SuspectPaddedBits;
    } else if (sr > 48000u) {
        auth.verdict = AuthenticityVerdict::VerifiedHiRes;
    } else {
        auth.verdict = AuthenticityVerdict::VerifiedLossless;
    }

    return auth;
}

}  // namespace

std::optional<AudioMetrics> compute_audio_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    const std::atomic<bool>& cancel_flag,
    const std::function<void(double decoded_ratio)>& progress_cb) {
    const uint32_t sr = decoder.sample_rate();
    const uint32_t ch = decoder.channels();
    if (sr == 0 || ch == 0) {
        return std::nullopt;
    }
    const bool is_float_pcm = decoder.meta().is_float_pcm;
    const float clip_thresh = is_float_pcm ? 1.00001f : 0.9999f;
    const float probe_max_abs = is_float_pcm ? 1.0e6f : 0.99999f;

    // ITU-R BS.1770 K-weighting filters per channel
    std::vector<Biquad> shelf(ch, make_k_weight_shelf(static_cast<double>(sr)));
    std::vector<Biquad> hp(ch, make_k_weight_highpass(static_cast<double>(sr)));

    // 100 ms step blocks (400 ms window = sum of 4 consecutive 100 ms sub-blocks)
    const uint32_t sub_block_len = std::max(1u, sr / 10u);
    std::vector<double> sub_energy(ch, 0.0);
    uint32_t sub_count = 0;
    std::vector<double> sub_block_mean_sq;

    // TT-DR 3-second blocks per channel
    const uint32_t dr_block_len = std::max(1u, sr * 3u);
    std::vector<double> dr_sq_acc(ch, 0.0);
    std::vector<double> dr_peak_acc(ch, 0.0);
    uint32_t dr_count = 0;
    std::vector<std::vector<double>> dr_rms_blocks(ch);
    std::vector<std::vector<double>> dr_peak_blocks(ch);

    // True peak + clipping + effective bit-depth quantization probe
    TruePeakDetector tp(ch);
    uint64_t clipped_samples = 0;
    std::vector<float> ch_sample_peak(ch, 0.0f);
    std::vector<double> ch_sum_sq(ch, 0.0);
    std::vector<uint64_t> ch_clipped_samples(ch, 0u);
    uint64_t total_frames_seen = 0;
    std::vector<double> raw_clip_times;
    std::vector<uint8_t> raw_clip_masks;
    double last_clip_sec = -1.0;
    std::array<uint64_t, 16> bit_counts{};
    uint64_t nonzero_samples = 0;
    uint64_t sub24_float_samples = 0;

    // Fine waveform sub-bins (~25 ms each, resampled to <= 1200 bins at end for VBR-safe alignment)
    const uint32_t wave_sub_len = std::max(128u, sr / 40u);
    float wave_pk_acc = 0.0f;
    double wave_sq_acc = 0.0;
    uint32_t wave_count = 0;
    std::vector<float> raw_wave_peak;
    std::vector<float> raw_wave_rms;

    // Spectrum envelope: exact same Hann FFT window as live TMR1 (4096 <=96k, 8192 >96k)
    // with 50% continuous overlap (capped at ~16,000 frames on multi-hour files) so transient
    // peaks are never missed and live curves stay strictly aligned with peak envelopes.
    const uint32_t env_window = (sr > 96000u) ? 8192u : 4096u;
    const uint32_t env_bins = env_window / 2u + 1u;
    uint32_t env_hop = env_window / 2u;
    const uint64_t est_total = static_cast<uint64_t>(std::max<int64_t>(0, decoder.total_samples()));
    if (est_total > static_cast<uint64_t>(env_hop) * 16000ULL) {
        env_hop = static_cast<uint32_t>(est_total / 16000ULL);
    }
    const dsp::WindowData env_win = dsp::make_window(WindowFunction::Hann, env_window, 8.6f);
    const dsp::detail::FftR2cPlan* env_plan = dsp::detail::FftPlanCache::instance().get_r2c(env_window);
    auto& env_fft_bufs = dsp::detail::thread_fft_buffers();
    env_fft_bufs.ensure(env_window);

    std::vector<float> peak_spec(env_bins, 0.0f);
    std::vector<float> peak_side_spec(ch >= 2 ? env_bins : 0, 0.0f);
    std::vector<float> peak_left_spec(ch >= 2 ? env_bins : 0, 0.0f);
    std::vector<float> peak_right_spec(ch >= 2 ? env_bins : 0, 0.0f);
    std::vector<double> avg_spec_acc(env_bins, 0.0);
    std::vector<double> side_spec_acc(ch >= 2 ? env_bins : 0, 0.0);
    std::vector<double> left_spec_acc(ch >= 2 ? env_bins : 0, 0.0);
    std::vector<double> right_spec_acc(ch >= 2 ? env_bins : 0, 0.0);
    uint64_t avg_spec_frames = 0;
    std::vector<float> env_buf;
    std::vector<float> left_env_buf;
    std::vector<float> right_env_buf;
    std::vector<std::array<float, 2>> fft_l;
    if (ch != 2) {
        env_buf.reserve(env_window);
    }
    if (ch >= 2) {
        left_env_buf.reserve(env_window);
        right_env_buf.reserve(env_window);
        fft_l.resize(env_bins);
    }
    uint64_t env_skip_counter = 0;

    const float env_inv_gc = static_cast<float>(1.0 / std::max(env_win.coherent_gain, 1e-12));
    const float env_inv_gc_sq = env_inv_gc * env_inv_gc;
    const float env_inv_gc_two_sq = 4.0f * env_inv_gc_sq;

    auto execute_r2c_raw = [&](const float* samples, size_t available) {
        const size_t copy_len = std::min<size_t>(available, env_win.weights.size());
        for (size_t k = 0; k < copy_len; ++k) {
            env_fft_bufs.in[k] = samples[k] * env_win.weights[k];
        }
        if (copy_len < env_window) {
            std::memset(env_fft_bufs.in + copy_len, 0, (env_window - copy_len) * sizeof(float));
        }
        env_plan->execute(env_fft_bufs);
    };

    auto process_env_frame = [&]() {
        if (ch == 2) {
            // Linearity of DFT: Mid = 0.5 * (L + R) and Side = 0.5 * (L - R) are computed
            // directly in the complex frequency domain from just 2 R2C FFTs (L and R) instead of 4,
            // then fused through 8-wide AVX2+FMA dB conversion + peak/avg accumulation.
            execute_r2c_raw(left_env_buf.data(), left_env_buf.size());
            std::memcpy(fft_l.data(), env_fft_bufs.out, static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
            execute_r2c_raw(right_env_buf.data(), right_env_buf.size());

            dsp::detail::accumulate_stereo_env(
                fft_l.data(),
                env_fft_bufs.out,
                env_bins,
                env_inv_gc_sq,
                env_inv_gc_two_sq,
                peak_spec.data(),
                avg_spec_acc.data(),
                peak_side_spec.data(),
                side_spec_acc.data(),
                peak_left_spec.data(),
                left_spec_acc.data(),
                peak_right_spec.data(),
                right_spec_acc.data());
        } else {
            // Linear power accumulation (Welch PSD / RMS energy average) for mono and multichannel mix
            execute_r2c_raw(env_buf.data(), env_buf.size());
            for (uint32_t k = 0; k < env_bins; ++k) {
                const float sc_sq = (k == 0u || k + 1u == env_bins) ? env_inv_gc_sq : env_inv_gc_two_sq;
                const float re = env_fft_bufs.out[k][0];
                const float im = env_fft_bufs.out[k][1];
                const float p = (re * re + im * im) * sc_sq;
                if (p > peak_spec[k]) peak_spec[k] = p;
                avg_spec_acc[k] += static_cast<double>(p);
            }
            if (ch > 2 && left_env_buf.size() >= env_buf.size()) {
                execute_r2c_raw(left_env_buf.data(), left_env_buf.size());
                std::memcpy(
                    fft_l.data(), env_fft_bufs.out, static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
                execute_r2c_raw(right_env_buf.data(), right_env_buf.size());

                dsp::detail::accumulate_stereo_env(
                    fft_l.data(),
                    env_fft_bufs.out,
                    env_bins,
                    env_inv_gc_sq,
                    env_inv_gc_two_sq,
                    nullptr,
                    nullptr,
                    peak_side_spec.data(),
                    side_spec_acc.data(),
                    peak_left_spec.data(),
                    left_spec_acc.data(),
                    peak_right_spec.data(),
                    right_spec_acc.data());
            }
        }
        ++avg_spec_frames;
    };

    constexpr uint64_t kMaxBitProbeSamples = 524288ULL;

    auto feed_stereo_envelope_block = [&](const float* p0, const float* p1, uint32_t count) {
        uint32_t pos = 0u;
        while (pos < count) {
            if (env_skip_counter > 0u) {
                const uint32_t adv = static_cast<uint32_t>(
                    std::min<uint64_t>(env_skip_counter, static_cast<uint64_t>(count - pos)));
                env_skip_counter -= adv;
                pos += adv;
                continue;
            }
            const size_t need = static_cast<size_t>(env_window) - left_env_buf.size();
            const size_t take = std::min<size_t>(need, static_cast<size_t>(count - pos));
            const size_t prev_sz = left_env_buf.size();
            left_env_buf.resize(prev_sz + take);
            right_env_buf.resize(prev_sz + take);
            std::memcpy(left_env_buf.data() + prev_sz, p0 + pos, take * sizeof(float));
            std::memcpy(right_env_buf.data() + prev_sz, p1 + pos, take * sizeof(float));
            pos += static_cast<uint32_t>(take);

            if (left_env_buf.size() >= env_window) {
                process_env_frame();
                if (env_hop < env_window) {
                    const size_t keep = static_cast<size_t>(env_window - env_hop);
                    std::memmove(left_env_buf.data(), left_env_buf.data() + env_hop, keep * sizeof(float));
                    left_env_buf.resize(keep);
                    std::memmove(right_env_buf.data(), right_env_buf.data() + env_hop, keep * sizeof(float));
                    right_env_buf.resize(keep);
                    env_skip_counter = 0u;
                } else {
                    left_env_buf.clear();
                    right_env_buf.clear();
                    env_skip_counter = env_hop - env_window;
                }
            }
        }
    };

    auto visitor = [&](const std::vector<std::vector<float>>& planes, uint32_t count) -> bool {
        if (cancel_flag.load(std::memory_order_acquire)) {
            return false;
        }

        const double inv_sr = 1.0 / static_cast<double>(sr);

        if (ch == 2u) {
            // Specialized register-resident hot loop for stereo (99% of music files):
            // eliminates indirect planes[c][i], inner channel loop, and per-sample env_buf push_back.
            const float* p0 = planes[0].data();
            const float* p1 = planes[1].data();
            Biquad sh0 = shelf[0], sh1 = shelf[1];
            Biquad hp0 = hp[0], hp1 = hp[1];
            float pk0 = ch_sample_peak[0], pk1 = ch_sample_peak[1];
            double sq0 = ch_sum_sq[0], sq1 = ch_sum_sq[1];
            uint64_t cl0 = ch_clipped_samples[0], cl1 = ch_clipped_samples[1];
            double se0 = sub_energy[0], se1 = sub_energy[1];
            double dsq0 = dr_sq_acc[0], dsq1 = dr_sq_acc[1];
            double dpk0 = dr_peak_acc[0], dpk1 = dr_peak_acc[1];
            uint32_t probe_tick = 0u;

            for (uint32_t i = 0; i < count; ++i) {
                if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                    return false;
                }
                const float s0 = p0[i];
                const float s1 = p1[i];
                const float a0 = std::abs(s0);
                const float a1 = std::abs(s1);
                if (a0 > pk0) pk0 = a0;
                if (a1 > pk1) pk1 = a1;

                uint8_t frame_clip_mask = 0u;
                if (a0 >= clip_thresh) {
                    ++clipped_samples;
                    ++cl0;
                    frame_clip_mask |= 1u;
                }
                if (a1 >= clip_thresh) {
                    ++clipped_samples;
                    ++cl1;
                    frame_clip_mask |= 2u;
                }

                // Quantization bit-depth probe (prime stride 1/17 avoids phase aliasing on 1/3/6 kHz tones,
                // bounded at 512k nonzero samples)
                const bool do_probe = (probe_tick == 0u);
                if (++probe_tick == 17u) probe_tick = 0u;
                if (do_probe && nonzero_samples < kMaxBitProbeSamples) {
                    auto probe_sample = [&](float s, float abs_s) noexcept {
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
                    };
                    probe_sample(s0, a0);
                    probe_sample(s1, a1);
                }

                tp.push(0u, s0);
                tp.push(1u, s1);

                const double ds0 = static_cast<double>(s0);
                const double ds1 = static_cast<double>(s1);
                const double kw0 = hp0.process(sh0.process(ds0));
                const double kw1 = hp1.process(sh1.process(ds1));
                se0 += kw0 * kw0;
                se1 += kw1 * kw1;

                const double d20 = ds0 * ds0;
                const double d21 = ds1 * ds1;
                dsq0 += d20;
                dsq1 += d21;
                sq0 += d20;
                sq1 += d21;
                const double ads0 = static_cast<double>(a0);
                const double ads1 = static_cast<double>(a1);
                if (ads0 > dpk0) dpk0 = ads0;
                if (ads1 > dpk1) dpk1 = ads1;

                if (frame_clip_mask != 0u) {
                    const double t_sec = static_cast<double>(total_frames_seen) * inv_sr;
                    if (last_clip_sec < 0.0 || (t_sec - last_clip_sec) >= 0.10) {
                        raw_clip_times.push_back(t_sec);
                        raw_clip_masks.push_back(frame_clip_mask);
                        last_clip_sec = t_sec;
                    } else if (!raw_clip_masks.empty()) {
                        raw_clip_masks.back() |= frame_clip_mask;
                    }
                }
                ++total_frames_seen;

                const float frame_peak = (a0 > a1) ? a0 : a1;
                if (frame_peak > wave_pk_acc) wave_pk_acc = frame_peak;
                const double mono = 0.5 * (ds0 + ds1);
                wave_sq_acc += mono * mono;
                ++wave_count;
                if (wave_count >= wave_sub_len) {
                    raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
                    raw_wave_rms.push_back(
                        std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
                    wave_pk_acc = 0.0f;
                    wave_sq_acc = 0.0;
                    wave_count = 0u;
                }

                ++sub_count;
                if (sub_count >= sub_block_len) {
                    const double inv_sc = 1.0 / static_cast<double>(sub_count);
                    sub_block_mean_sq.push_back((se0 + se1) * inv_sc);
                    se0 = 0.0;
                    se1 = 0.0;
                    sub_count = 0u;
                }

                ++dr_count;
                if (dr_count >= dr_block_len) {
                    const double inv_dr = 2.0 / static_cast<double>(dr_count);
                    dr_rms_blocks[0].push_back(std::sqrt(dsq0 * inv_dr));
                    dr_peak_blocks[0].push_back(dpk0);
                    dr_rms_blocks[1].push_back(std::sqrt(dsq1 * inv_dr));
                    dr_peak_blocks[1].push_back(dpk1);
                    dsq0 = 0.0;
                    dsq1 = 0.0;
                    dpk0 = 0.0;
                    dpk1 = 0.0;
                    dr_count = 0u;
                }
            }

            shelf[0] = sh0;
            shelf[1] = sh1;
            hp[0] = hp0;
            hp[1] = hp1;
            ch_sample_peak[0] = pk0;
            ch_sample_peak[1] = pk1;
            ch_sum_sq[0] = sq0;
            ch_sum_sq[1] = sq1;
            ch_clipped_samples[0] = cl0;
            ch_clipped_samples[1] = cl1;
            sub_energy[0] = se0;
            sub_energy[1] = se1;
            dr_sq_acc[0] = dsq0;
            dr_sq_acc[1] = dsq1;
            dr_peak_acc[0] = dpk0;
            dr_peak_acc[1] = dpk1;

            // Block-level memcpy envelope feeding + AVX2 FFT/accumulation (zero per-sample push_back!)
            feed_stereo_envelope_block(p0, p1, count);
            return !cancel_flag.load(std::memory_order_acquire);
        }

        const float inv_ch = 1.0f / static_cast<float>(ch);
        uint32_t probe_tick = 0u;
        for (uint32_t i = 0; i < count; ++i) {
            if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                return false;
            }
            const bool do_probe = (probe_tick == 0u);
            if (++probe_tick == 17u) probe_tick = 0u;
            float mono = 0.0f;
            float frame_peak = 0.0f;
            uint8_t frame_clip_mask = 0;
            for (uint32_t c = 0; c < ch; ++c) {
                const float s = planes[c][i];
                mono += s * inv_ch;
                const float abs_s = std::abs(s);
                if (abs_s > ch_sample_peak[c]) ch_sample_peak[c] = abs_s;
                if (abs_s > frame_peak) frame_peak = abs_s;

                // Clipping / Over-0dBFS check
                if (abs_s >= clip_thresh) {
                    ++clipped_samples;
                    ++ch_clipped_samples[c];
                    frame_clip_mask |= (c == 0 ? 1u : c == 1 ? 2u : 3u);
                }

                // Effective bit depth quantization probe (prime stride 1/17, bounded at 512k samples)
                if (do_probe && nonzero_samples < kMaxBitProbeSamples && s != 0.0f && abs_s < probe_max_abs) {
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

                // 8x True Peak
                tp.push(c, s);

                // K-weighted energy (skip LFE channel 3 in 5.1 if > 3 channels)
                const double kw = hp[c].process(shelf[c].process(static_cast<double>(s)));
                sub_energy[c] += kw * kw;

                // DR stats & per-channel RMS
                const double ds = static_cast<double>(s);
                const double ds2 = ds * ds;
                dr_sq_acc[c] += ds2;
                ch_sum_sq[c] += ds2;
                const double ads = std::abs(ds);
                if (ads > dr_peak_acc[c]) dr_peak_acc[c] = ads;
            }

            if (frame_clip_mask != 0) {
                const double t_sec = static_cast<double>(total_frames_seen) * inv_sr;
                if (last_clip_sec < 0.0 || (t_sec - last_clip_sec) >= 0.10) {
                    raw_clip_times.push_back(t_sec);
                    raw_clip_masks.push_back(frame_clip_mask);
                    last_clip_sec = t_sec;
                } else if (!raw_clip_masks.empty()) {
                    raw_clip_masks.back() |= frame_clip_mask;
                }
            }
            ++total_frames_seen;

            if (frame_peak > wave_pk_acc) wave_pk_acc = frame_peak;
            wave_sq_acc += static_cast<double>(mono) * static_cast<double>(mono);
            ++wave_count;
            if (wave_count >= wave_sub_len) {
                raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
                raw_wave_rms.push_back(
                    std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
                wave_pk_acc = 0.0f;
                wave_sq_acc = 0.0;
                wave_count = 0;
            }

            ++sub_count;
            if (sub_count >= sub_block_len) {
                double weighted_sum = 0.0;
                for (uint32_t c = 0; c < ch; ++c) {
                    const double mean_sq = sub_energy[c] / static_cast<double>(sub_count);
                    sub_energy[c] = 0.0;
                    if (ch >= 6 && c == 3) continue;
                    const bool is_surround = (ch == 5) ? (c == 3 || c == 4) : (ch >= 6 && c >= 4);
                    const double g = is_surround ? 1.41 : 1.0;
                    weighted_sum += g * mean_sq;
                }
                sub_block_mean_sq.push_back(weighted_sum);
                sub_count = 0;
            }

            ++dr_count;
            if (dr_count >= dr_block_len) {
                for (uint32_t c = 0; c < ch; ++c) {
                    const double rms = std::sqrt(2.0 * dr_sq_acc[c] / static_cast<double>(dr_count));
                    dr_rms_blocks[c].push_back(rms);
                    dr_peak_blocks[c].push_back(dr_peak_acc[c]);
                    dr_sq_acc[c] = 0.0;
                    dr_peak_acc[c] = 0.0;
                }
                dr_count = 0;
            }

            // Envelope spectrum sampling (mono + multichannel L/R)
            if (env_skip_counter == 0) {
                env_buf.push_back(mono);
                if (ch > 2) {
                    left_env_buf.push_back(planes[0][i]);
                    right_env_buf.push_back(planes[1][i]);
                }
                if (env_buf.size() >= env_window) {
                    process_env_frame();
                    if (env_hop < env_window) {
                        const size_t keep = static_cast<size_t>(env_window - env_hop);
                        std::memmove(env_buf.data(), env_buf.data() + env_hop, keep * sizeof(float));
                        env_buf.resize(keep);
                        if (ch > 2) {
                            std::memmove(left_env_buf.data(), left_env_buf.data() + env_hop, keep * sizeof(float));
                            left_env_buf.resize(keep);
                            std::memmove(right_env_buf.data(), right_env_buf.data() + env_hop, keep * sizeof(float));
                            right_env_buf.resize(keep);
                        }
                        env_skip_counter = 0;
                    } else {
                        env_buf.clear();
                        left_env_buf.clear();
                        right_env_buf.clear();
                        env_skip_counter = env_hop - env_window;
                    }
                }
            } else {
                --env_skip_counter;
            }
        }
        return !cancel_flag.load(std::memory_order_acquire);
    };

    if (!decoder.visit_all_chunks(visitor, progress_cb)) {
        return std::nullopt;
    }

    // Drain TruePeakDetector's 12-sample half-FIR delay at stream EOF.
    tp.flush();

    // Flush short files (< env_window) or final trailing tail so peak/avg envelopes never miss end transients
    const size_t tail_len = (ch == 2) ? left_env_buf.size() : env_buf.size();
    if (tail_len > 0 && (avg_spec_frames == 0 || tail_len >= env_window / 4u)) {
        if (ch != 2) {
            env_buf.resize(env_window, 0.0f);
        }
        if (ch >= 2) {
            left_env_buf.resize(env_window, 0.0f);
            right_env_buf.resize(env_window, 0.0f);
        }
        process_env_frame();
    }

    AudioMetrics m{};
    m.doc_id = doc_id;
    m.is_float_pcm = is_float_pcm;
    m.clipped_samples = clipped_samples;
    m.nonfinite_samples = decoder.nonfinite_samples();
    m.true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp.max_peak, 1e-8));
    m.channel_metrics.resize(ch);
    double total_sum_sq = 0.0;
    double max_sample_peak_lin = 0.0;
    const double frames_denom = static_cast<double>(std::max<uint64_t>(1u, total_frames_seen));
    for (uint32_t c = 0; c < ch; ++c) {
        m.channel_metrics[c].true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp.ch_max_peak[c], 1e-8));
        m.channel_metrics[c].sample_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_sample_peak[c], 1e-8));
        m.channel_metrics[c].rms_dbfs =
            20.0 * std::log10(std::max<double>(std::sqrt(ch_sum_sq[c] / frames_denom), 1e-8));
        m.channel_metrics[c].clipped_samples = ch_clipped_samples[c];
        total_sum_sq += ch_sum_sq[c];
        if (static_cast<double>(ch_sample_peak[c]) > max_sample_peak_lin) {
            max_sample_peak_lin = static_cast<double>(ch_sample_peak[c]);
        }
    }
    const double total_rms_lin = std::sqrt(total_sum_sq / std::max<double>(1.0, frames_denom * static_cast<double>(ch)));
    m.rms_dbfs = 20.0 * std::log10(std::max(total_rms_lin, 1e-8));
    const double max_sample_peak_db = 20.0 * std::log10(std::max(max_sample_peak_lin, 1e-8));
    m.sample_peak_dbfs = max_sample_peak_db;
    m.crest_db = std::max(0.0, max_sample_peak_db - m.rms_dbfs);

    // Integrated LUFS (400 ms overlapping blocks = 4 x 100 ms sub-blocks)
    if (sub_block_mean_sq.size() >= 4) {
        std::vector<double> block_z;
        block_z.reserve(sub_block_mean_sq.size() - 3);
        for (size_t i = 0; i + 3 < sub_block_mean_sq.size(); ++i) {
            const double z = 0.25 * (
                sub_block_mean_sq[i] +
                sub_block_mean_sq[i + 1] +
                sub_block_mean_sq[i + 2] +
                sub_block_mean_sq[i + 3]);
            const double lufs = -0.691 + 10.0 * std::log10(std::max(z, 1e-12));
            if (lufs > -70.0) {
                block_z.push_back(z);
            }
        }

        if (!block_z.empty()) {
            const double mean_z1 = std::accumulate(block_z.begin(), block_z.end(), 0.0) / static_cast<double>(block_z.size());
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
            if (count_z2 > 0) {
                m.integrated_lufs = -0.691 + 10.0 * std::log10(std::max(sum_z2 / static_cast<double>(count_z2), 1e-12));
            }
        }
    }

    // Dynamic Range (DR score averaged across channels)
    double dr_sum = 0.0;
    uint32_t dr_valid_ch = 0;
    for (uint32_t c = 0; c < ch; ++c) {
        auto& rms_v = dr_rms_blocks[c];
        auto& pk_v = dr_peak_blocks[c];
        if (rms_v.empty()) continue;

        std::sort(rms_v.begin(), rms_v.end(), std::greater<double>());
        std::sort(pk_v.begin(), pk_v.end(), std::greater<double>());

        const size_t top_n = std::max<size_t>(1, rms_v.size() / 5);  // top 20%
        double sum_sq = 0.0;
        for (size_t i = 0; i < top_n; ++i) {
            sum_sq += rms_v[i] * rms_v[i];
        }
        const double top_rms = std::sqrt(sum_sq / static_cast<double>(top_n));
        // Second highest peak (standard TT-DR avoids single stray peak)
        const double ref_peak = pk_v.size() >= 2 ? pk_v[1] : pk_v[0];
        if (top_rms > 1e-7 && ref_peak > 1e-7) {
            dr_sum += 20.0 * std::log10(ref_peak / top_rms);
            ++dr_valid_ch;
        }
    }
    m.dr_score = dr_valid_ch > 0 ? std::max(0.0, dr_sum / static_cast<double>(dr_valid_ch)) : 0.0;

    // Convert linear-power peak envelopes to dBFS once after full scan (monotone -> bit-identical peak!)
    constexpr float kMinPowF = 1e-16f;
    constexpr double kMinPowD = 1e-16;
    for (uint32_t k = 0; k < env_bins; ++k) {
        peak_spec[k] = 10.0f * std::log10(std::max(peak_spec[k], kMinPowF));
    }
    if (ch >= 2 && peak_side_spec.size() == env_bins) {
        for (uint32_t k = 0; k < env_bins; ++k) {
            peak_side_spec[k] = 10.0f * std::log10(std::max(peak_side_spec[k], kMinPowF));
            peak_left_spec[k] = 10.0f * std::log10(std::max(peak_left_spec[k], kMinPowF));
            peak_right_spec[k] = 10.0f * std::log10(std::max(peak_right_spec[k], kMinPowF));
        }
    }

    m.authenticity = analyze_authenticity(
        decoder.meta(), sr, peak_spec, bit_counts, nonzero_samples, sub24_float_samples);

    m.peak_spectrum_db = std::move(peak_spec);
    if (ch >= 2 && peak_side_spec.size() == env_bins) {
        m.peak_side_spectrum_db = std::move(peak_side_spec);
        m.peak_left_spectrum_db = std::move(peak_left_spec);
        m.peak_right_spectrum_db = std::move(peak_right_spec);
    }
    m.avg_spectrum_db.resize(env_bins, kDbMin);
    if (avg_spec_frames > 0) {
        // Welch linear-power RMS average (matches compute_selection_metrics & Parseval energy conservation)
        const double inv = 1.0 / static_cast<double>(avg_spec_frames);
        for (uint32_t k = 0; k < env_bins; ++k) {
            m.avg_spectrum_db[k] = static_cast<float>(10.0 * std::log10(std::max(avg_spec_acc[k] * inv, kMinPowD)));
        }
        if (ch >= 2 && side_spec_acc.size() == env_bins) {
            m.side_spectrum_db.resize(env_bins, kDbMin);
            m.left_spectrum_db.resize(env_bins, kDbMin);
            m.right_spectrum_db.resize(env_bins, kDbMin);
            for (uint32_t k = 0; k < env_bins; ++k) {
                m.side_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(side_spec_acc[k] * inv, kMinPowD)));
                m.left_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(left_spec_acc[k] * inv, kMinPowD)));
                m.right_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(right_spec_acc[k] * inv, kMinPowD)));
            }
        }
    }

    // Flush trailing partial waveform bin and downsample to <= 1200 bins
    if (wave_count > 0) {
        raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
        raw_wave_rms.push_back(
            std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
    }
    if (!raw_wave_peak.empty()) {
        constexpr size_t kMaxWaveBins = 1200;
        const size_t src_n = raw_wave_peak.size();
        const size_t dst_n = std::min(src_n, kMaxWaveBins);
        m.waveform_peak.resize(dst_n, 0.0f);
        m.waveform_rms.resize(dst_n, 0.0f);
        for (size_t b = 0; b < dst_n; ++b) {
            const size_t s0 = (b * src_n) / dst_n;
            const size_t s1 = std::max(s0 + 1, ((b + 1) * src_n) / dst_n);
            float pk = 0.0f;
            double sq_sum = 0.0;
            for (size_t j = s0; j < s1 && j < src_n; ++j) {
                if (raw_wave_peak[j] > pk) pk = raw_wave_peak[j];
                const double r = static_cast<double>(raw_wave_rms[j]);
                sq_sum += r * r;
            }
            m.waveform_peak[b] = pk;
            m.waveform_rms[b] = static_cast<float>(std::sqrt(sq_sum / static_cast<double>(std::max<size_t>(1, s1 - s0))));
        }
    }

    // EBU R128 Short-Term Loudness (3.0 s sliding window = 30 x 100 ms sub-blocks) + EBU Tech 3342 LRA
    if (!sub_block_mean_sq.empty()) {
        const size_t n_sub = sub_block_mean_sq.size();
        const size_t win_sub = 30;  // 3.0 s
        const size_t stride = std::max<size_t>(2, (n_sub + 599) / 600);  // >= 0.2 s step, <= 600 points
        m.short_term_step_sec = static_cast<double>(stride) * 0.1;
        m.short_term_lufs.reserve((n_sub + stride - 1) / stride);

        std::vector<double> prefix(n_sub + 1, 0.0);
        for (size_t i = 0; i < n_sub; ++i) {
            prefix[i + 1] = prefix[i] + sub_block_mean_sq[i];
        }
        for (size_t center = 0; center < n_sub; center += stride) {
            const size_t lo = (center >= win_sub / 2) ? (center - win_sub / 2) : 0;
            const size_t hi = std::min(n_sub, lo + win_sub);
            const double mean_z = (prefix[hi] - prefix[lo]) / static_cast<double>(std::max<size_t>(1, hi - lo));
            const float st_lufs = static_cast<float>(std::max(-70.0, -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12))));
            m.short_term_lufs.push_back(st_lufs);
        }

        // EBU Tech 3342 Loudness Range (LRA): 3.0 s blocks @ 100 ms hop, -70 LUFS abs gate, -20 LU rel gate, P95 - P10
        if (n_sub >= win_sub) {
            std::vector<double> st_z;
            std::vector<double> st_l;
            st_z.reserve(n_sub - win_sub + 1);
            st_l.reserve(n_sub - win_sub + 1);
            for (size_t i = 0; i + win_sub <= n_sub; ++i) {
                const double mean_z = (prefix[i + win_sub] - prefix[i]) / static_cast<double>(win_sub);
                const double lufs = -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12));
                if (lufs > -70.0) {
                    st_z.push_back(mean_z);
                    st_l.push_back(lufs);
                }
            }
            if (!st_z.empty()) {
                const double mean_z_abs = std::accumulate(st_z.begin(), st_z.end(), 0.0) / static_cast<double>(st_z.size());
                const double rel_gate = -0.691 + 10.0 * std::log10(std::max(mean_z_abs, 1e-12)) - 20.0;
                std::vector<double> gated;
                gated.reserve(st_l.size());
                for (double l : st_l) {
                    if (l > rel_gate) gated.push_back(l);
                }
                if (gated.size() >= 2) {
                    std::sort(gated.begin(), gated.end());
                    const auto pct = [&](double p) -> double {
                        const double pos = p * static_cast<double>(gated.size() - 1);
                        const size_t i0 = static_cast<size_t>(std::floor(pos));
                        const size_t i1 = std::min(gated.size() - 1, i0 + 1);
                        const double frac = pos - static_cast<double>(i0);
                        return gated[i0] * (1.0 - frac) + gated[i1] * frac;
                    };
                    m.loudness_range_lu = std::max(0.0, pct(0.95) - pct(0.10));
                }
            }
        }
    }

    // Uniformly cap navigable clipped-transient timestamps at 256 events across full song
    if (!raw_clip_times.empty()) {
        constexpr size_t kMaxClipEvents = 256;
        if (raw_clip_times.size() <= kMaxClipEvents) {
            m.clipped_times_sec = std::move(raw_clip_times);
            m.clipped_channel_masks = std::move(raw_clip_masks);
        } else {
            m.clipped_times_sec.reserve(kMaxClipEvents);
            m.clipped_channel_masks.reserve(kMaxClipEvents);
            const double step = static_cast<double>(raw_clip_times.size() - 1) / static_cast<double>(kMaxClipEvents - 1);
            for (size_t k = 0; k < kMaxClipEvents; ++k) {
                const size_t idx = std::min(raw_clip_times.size() - 1, static_cast<size_t>(std::llround(step * static_cast<double>(k))));
                m.clipped_times_sec.push_back(raw_clip_times[idx]);
                m.clipped_channel_masks.push_back(idx < raw_clip_masks.size() ? raw_clip_masks[idx] : 3u);
            }
        }
    }

    return m;
}

namespace {

double compute_bs1770_lufs_from_subblocks(
    const std::vector<double>& sub_block_mean_sq,
    double total_kw_weighted_energy,
    uint64_t total_frames) noexcept {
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
            if (count_z2 > 0) {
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

}  // namespace

std::optional<SelectionMetrics> compute_selection_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    double start_sec,
    double end_sec,
    double bp_low_hz,
    double bp_high_hz,
    uint32_t bp_slope_db,
    SelectionFullBandCache* fullband_cache,
    const std::atomic<bool>* cancel_flag) {
    auto is_cancelled = [&]() noexcept -> bool {
        return cancel_flag != nullptr && cancel_flag->load(std::memory_order_acquire);
    };
    if (is_cancelled()) return std::nullopt;
    const uint32_t sr = decoder.sample_rate();
    const uint32_t raw_ch = decoder.channels();
    if (sr == 0u || raw_ch == 0u) return std::nullopt;

    const bool is_stereo = raw_ch >= 2u;
    const uint32_t eff_ch = is_stereo ? 2u : 1u;
    const bool is_float_pcm = decoder.meta().is_float_pcm;
    const float clip_thresh = is_float_pcm ? 1.00001f : 0.9999f;
    const int64_t total_samples = decoder.total_samples();
    if (total_samples <= 0) return std::nullopt;

    const double t0 = std::min(start_sec, end_sec);
    const double t1 = std::max(start_sec, end_sec);
    const int64_t s0 = std::clamp<int64_t>(
        static_cast<int64_t>(std::llround(t0 * static_cast<double>(sr))), 0, total_samples);
    const int64_t s1 = std::clamp<int64_t>(
        static_cast<int64_t>(std::llround(t1 * static_cast<double>(sr))), 0, total_samples);
    if (s1 <= s0) return std::nullopt;

    const uint64_t sel_frames = static_cast<uint64_t>(s1 - s0);
    const double nyquist = 0.5 * static_cast<double>(sr);
    const bool has_bp = (bp_high_hz > 1.0 && bp_high_hz > bp_low_hz + 1.0);
    const double eff_bp_lo = std::clamp(bp_low_hz, 0.0, nyquist);
    const double eff_bp_hi = std::clamp(bp_high_hz, eff_bp_lo, nyquist);
    const uint32_t sub_block_len = std::max(1u, sr / 10u);  // 100 ms sub-blocks

    const uint64_t total_sub_blocks = sel_frames / static_cast<uint64_t>(sub_block_len);
    const bool large_file_isolated = decoder.exceeds_pcm_cache();
    const bool use_parallel =
        (sel_frames >= 262144u) && !large_file_isolated && (total_sub_blocks >= 8u);
    const uint32_t num_workers = use_parallel
        ? std::clamp<uint32_t>(std::thread::hardware_concurrency() / 2u, 2u, 6u)
        : 1u;

    // Build [rel_beg, rel_end) segment bounds aligned strictly to 100 ms sub_block_len boundaries
    std::vector<std::pair<uint64_t, uint64_t>> segments;
    segments.reserve(num_workers);
    for (uint32_t w = 0; w < num_workers; ++w) {
        const uint64_t b0 = (total_sub_blocks * w) / num_workers;
        const uint64_t b1 = (total_sub_blocks * (w + 1u)) / num_workers;
        const uint64_t rel_beg = b0 * static_cast<uint64_t>(sub_block_len);
        const uint64_t rel_end = (w + 1u == num_workers) ? sel_frames : (b1 * static_cast<uint64_t>(sub_block_len));
        if (rel_end > rel_beg) {
            segments.emplace_back(rel_beg, rel_end);
        }
    }
    const size_t n_seg = segments.size();

    // Helper: configure & warm up Butterworth bandpass (+ optional post-BP K-weighting & TruePeak) before seg_s0
    auto init_bp_at = [&](int64_t seg_s0,
                          bool warmup_downstream,
                          std::array<Biquad, 2>* out_bp_shelf,
                          std::array<Biquad, 2>* out_bp_hp,
                          TruePeakDetector* out_bp_tp) -> StereoBandpassFilter {
        StereoBandpassFilter f{};
        f.configure(static_cast<double>(sr), std::max(10.0, eff_bp_lo), eff_bp_hi, bp_slope_db, true);
        const double preroll_sec = std::clamp(3.0 / std::max(20.0, eff_bp_lo), 0.02, 0.20);
        const int64_t min_pre = warmup_downstream ? static_cast<int64_t>(sub_block_len) : 0;
        const int64_t preroll_frames = std::min<int64_t>(
            seg_s0,
            std::max<int64_t>(
                min_pre,
                std::min<int64_t>(32768, static_cast<int64_t>(std::llround(preroll_sec * static_cast<double>(sr))))));
        if (preroll_frames > 0 && !is_cancelled()) {
            std::vector<float> pre;
            size_t got = 0u;
            if (large_file_isolated) {
                pre.reserve(static_cast<size_t>(preroll_frames) * 2u);
                decoder.stream_stereo_range_isolated(
                    seg_s0 - preroll_frames,
                    static_cast<uint64_t>(preroll_frames),
                    cancel_flag,
                    [&](const float* data, size_t n) {
                        pre.insert(pre.end(), data, data + n * 2u);
                        return true;
                    });
                got = pre.size() / 2u;
            } else {
                pre.assign(static_cast<size_t>(preroll_frames) * 2u, 0.0f);
                got = decoder.read_stereo_interleaved(
                    seg_s0 - preroll_frames, static_cast<size_t>(preroll_frames), pre.data());
            }
            const size_t kw_start = (got > sub_block_len) ? (got - sub_block_len) : 0u;
            const size_t tp_start = (got > 16u) ? (got - 16u) : 0u;
            for (size_t i = 0; i < got; ++i) {
                float l = pre[i * 2u];
                float r = pre[i * 2u + 1u];
                f.process_frame(l, r);
                if (warmup_downstream && i >= kw_start && out_bp_shelf && out_bp_hp) {
                    (void)(*out_bp_hp)[0].process((*out_bp_shelf)[0].process(static_cast<double>(l)));
                    if (is_stereo) {
                        (void)(*out_bp_hp)[1].process((*out_bp_shelf)[1].process(static_cast<double>(r)));
                    }
                }
                if (warmup_downstream && i >= tp_start && out_bp_tp) {
                    out_bp_tp->push(0u, l);
                    if (is_stereo) out_bp_tp->push(1u, r);
                }
            }
            if (warmup_downstream && out_bp_tp) {
                out_bp_tp->reset_peaks();
            }
        }
        return f;
    };

    // Fast path: if [s0, s1) matches cached full-band metrics (e.g., Alt+Drag sweeping only
    // the frequency band bounds), reuse full-band LUFS/LRA/DR/TruePeak/spectrum & skip all 512 FFTs!
    if (fullband_cache != nullptr) {
        bool hit = false;
        SelectionMetrics cached_out{};
        std::vector<double> cached_parseval;
        double cached_total_pow = 0.0;
        uint32_t cached_fft_size = 0u;
        {
            std::lock_guard<std::mutex> lock(fullband_cache->mutex);
            if (fullband_cache->valid && fullband_cache->s0 == s0 && fullband_cache->s1 == s1) {
                hit = true;
                cached_out = fullband_cache->base_metrics;
                cached_parseval = fullband_cache->parseval_bins;
                cached_total_pow = fullband_cache->total_spec_pow;
                cached_fft_size = fullband_cache->fft_size;
            }
        }
        if (hit) {
            cached_out.doc_id = doc_id;
            cached_out.has_freq_band = false;
            cached_out.bp_low_hz = 0.0;
            cached_out.bp_high_hz = 0.0;
            cached_out.band_energy_pct_box = 0.0;
            cached_out.band_lufs = -70.0;
            cached_out.band_true_peak_dbfs = -160.0;
            cached_out.band_rms_dbfs = -160.0;

            if (!has_bp) {
                return cached_out;
            }

            // Recompute bandpass box energy percentage in O(bins) from cached Parseval bins
            if (!cached_parseval.empty() && cached_fft_size > 0u && cached_total_pow > 1e-16) {
                const double bin_hz = static_cast<double>(sr) / static_cast<double>(cached_fft_size);
                double box_pow = 0.0;
                for (size_t k = 1u; k < cached_parseval.size(); ++k) {
                    const double hz = static_cast<double>(k) * bin_hz;
                    if (hz >= eff_bp_lo && hz <= eff_bp_hi) {
                        box_pow += cached_parseval[k];
                    }
                }
                cached_out.band_energy_pct_box = std::clamp(100.0 * box_pow / cached_total_pow, 0.0, 100.0);
            }

            // Parallel bandpass-only time-domain pass (skips full-band 8x TruePeak, DR, K-weight, and all FFTs)
            struct BpWorkerResult {
                std::vector<double> bp_sub_block_mean_sq;
                double bp_total_kw_energy = 0.0;
                double bp_sum_sq = 0.0;
                float bp_max_peak = 0.0f;
                uint64_t frames_done = 0u;
            };
            std::vector<BpWorkerResult> bp_res(n_seg);

            auto run_bp_seg = [&](size_t wi) {
                const uint64_t rel_beg = segments[wi].first;
                const uint64_t rel_end = segments[wi].second;
                const uint64_t seg_len = rel_end - rel_beg;
                const int64_t seg_s0 = s0 + static_cast<int64_t>(rel_beg);

                std::array<Biquad, 2> bp_shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
                std::array<Biquad, 2> bp_hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
                TruePeakDetector bp_tp(eff_ch);
                StereoBandpassFilter bp_filter = init_bp_at(seg_s0, wi > 0u, &bp_shelf, &bp_hp, &bp_tp);

                std::array<double, 2> bp_sub_energy{0.0, 0.0};
                uint32_t bp_sub_count = 0u;
                auto& r = bp_res[wi];
                r.bp_sub_block_mean_sq.reserve(static_cast<size_t>(seg_len / sub_block_len) + 2u);

                uint64_t local_done = 0u;
                auto process_bp_chunk = [&](const float* data, size_t got) -> bool {
                    if (is_cancelled()) return false;
                    for (size_t i = 0; i < got; ++i) {
                        float bl = data[i * 2u];
                        float br = data[i * 2u + 1u];
                        bp_filter.process_frame(bl, br);
                        r.bp_sum_sq += static_cast<double>(bl) * static_cast<double>(bl);
                        bp_tp.push(0u, bl);
                        const double bkw0 = bp_hp[0].process(bp_shelf[0].process(static_cast<double>(bl)));
                        const double bkw0_2 = bkw0 * bkw0;
                        bp_sub_energy[0] += bkw0_2;
                        r.bp_total_kw_energy += bkw0_2;
                        if (is_stereo) {
                            r.bp_sum_sq += static_cast<double>(br) * static_cast<double>(br);
                            bp_tp.push(1u, br);
                            const double bkw1 = bp_hp[1].process(bp_shelf[1].process(static_cast<double>(br)));
                            const double bkw1_2 = bkw1 * bkw1;
                            bp_sub_energy[1] += bkw1_2;
                            r.bp_total_kw_energy += bkw1_2;
                        }
                        ++bp_sub_count;
                        if (bp_sub_count >= sub_block_len) {
                            const double inv_sc = 1.0 / static_cast<double>(bp_sub_count);
                            r.bp_sub_block_mean_sq.push_back(
                                (bp_sub_energy[0] + (is_stereo ? bp_sub_energy[1] : 0.0)) * inv_sc);
                            bp_sub_energy[0] = 0.0;
                            bp_sub_energy[1] = 0.0;
                            bp_sub_count = 0u;
                        }
                    }
                    local_done += got;
                    return !is_cancelled();
                };

                if (large_file_isolated && n_seg == 1u) {
                    decoder.stream_stereo_range_isolated(seg_s0, seg_len, cancel_flag, process_bp_chunk);
                } else {
                    constexpr size_t kChunkFrames = 65536u;
                    std::vector<float> buf(kChunkFrames * 2u, 0.0f);
                    while (local_done < seg_len && !is_cancelled()) {
                        const size_t req = static_cast<size_t>(std::min<uint64_t>(kChunkFrames, seg_len - local_done));
                        const size_t got = decoder.read_stereo_interleaved(
                            seg_s0 + static_cast<int64_t>(local_done), req, buf.data());
                        if (got == 0u) break;
                        if (!process_bp_chunk(buf.data(), got)) break;
                    }
                }
                if (wi + 1u == n_seg && local_done > 0u) {
                    bp_tp.flush();
                }
                r.bp_max_peak = bp_tp.max_peak;
                r.frames_done = local_done;
            };

            if (n_seg == 1u) {
                run_bp_seg(0u);
            } else {
                std::vector<std::thread> threads;
                threads.reserve(n_seg - 1u);
                for (size_t wi = 1u; wi < n_seg; ++wi) {
                    threads.emplace_back(run_bp_seg, wi);
                }
                run_bp_seg(0u);
                for (auto& th : threads) th.join();
            }
            if (is_cancelled()) return std::nullopt;

            std::vector<double> bp_sub_block_mean_sq;
            double bp_total_kw_energy = 0.0;
            double bp_sum_sq = 0.0;
            float bp_max_peak = 0.0f;
            uint64_t frames_done = 0u;
            for (const auto& r : bp_res) {
                bp_sub_block_mean_sq.insert(
                    bp_sub_block_mean_sq.end(), r.bp_sub_block_mean_sq.begin(), r.bp_sub_block_mean_sq.end());
                bp_total_kw_energy += r.bp_total_kw_energy;
                bp_sum_sq += r.bp_sum_sq;
                if (r.bp_max_peak > bp_max_peak) bp_max_peak = r.bp_max_peak;
                frames_done += r.frames_done;
            }

            if (frames_done > 0u) {
                cached_out.has_freq_band = true;
                cached_out.bp_low_hz = eff_bp_lo;
                cached_out.bp_high_hz = eff_bp_hi;
                cached_out.band_lufs =
                    compute_bs1770_lufs_from_subblocks(bp_sub_block_mean_sq, bp_total_kw_energy, frames_done);
                cached_out.band_true_peak_dbfs = 20.0 * std::log10(std::max<double>(bp_max_peak, 1e-8));
                const double bp_rms_lin = std::sqrt(bp_sum_sq / static_cast<double>(frames_done * eff_ch));
                cached_out.band_rms_dbfs = 20.0 * std::log10(std::max(bp_rms_lin, 1e-8));
            }
            return cached_out;
        }
    }

    // Pre-schedule up to 256 uniformly spaced FFT windows to run inline across worker chunks
    const uint32_t fft_size = (sr > 96000u) ? 8192u : 4096u;
    const uint32_t bins = fft_size / 2u + 1u;
    const auto win = dsp::make_window(WindowFunction::Hann, fft_size, 8.6f);
    const double inv_gc = 1.0 / std::max<double>(win.coherent_gain, 1e-12);
    const double inv_gc_sq = inv_gc * inv_gc;
    const double inv_gc_two_sq = 4.0 * inv_gc_sq;
    double sum_w2 = 0.0;
    for (float w : win.weights) {
        sum_w2 += static_cast<double>(w) * static_cast<double>(w);
    }
    const double parseval_scale = 1.0 / std::max(1e-12, static_cast<double>(fft_size) * sum_w2);
    const dsp::detail::FftR2cPlan* plan = dsp::detail::FftPlanCache::instance().get_r2c(fft_size);

    constexpr size_t kMaxSpecFrames = 512u;
    size_t n_frames = 1u;
    if (sel_frames > fft_size) {
        const uint64_t hop = fft_size / 2u;
        const uint64_t natural = 1u + (sel_frames - fft_size) / hop;
        n_frames = static_cast<size_t>(std::min<uint64_t>(natural, kMaxSpecFrames));
    }
    const size_t req_len = static_cast<size_t>(std::min<uint64_t>(fft_size, sel_frames));
    std::vector<uint64_t> fft_starts(n_frames, 0u);
    if (n_frames > 1u && sel_frames > fft_size) {
        for (size_t f = 0; f < n_frames; ++f) {
            const double frac = static_cast<double>(f) / static_cast<double>(n_frames - 1u);
            fft_starts[f] = static_cast<uint64_t>(std::llround(frac * static_cast<double>(sel_frames - fft_size)));
        }
    }

    struct SelWorkerResult {
        uint64_t frames_done = 0u;
        std::vector<double> sub_block_mean_sq;
        double total_kw_energy = 0.0;
        float sample_peak = 0.0f;
        double sum_sq = 0.0;
        uint64_t clipped_samples = 0u;
        float tp_max_peak = 0.0f;
        std::array<float, 2> ch_tp_peak{0.0f, 0.0f};
        std::array<float, 2> ch_sample_peak{0.0f, 0.0f};
        std::array<double, 2> ch_sum_sq{0.0, 0.0};
        std::array<uint64_t, 2> ch_clipped{0u, 0u};

        // Per-100ms DR sub-block summaries (30 consecutive sub-blocks merge into exact 3.0 s TT-DR blocks)
        std::array<std::vector<double>, 2> sub_dr_sq;
        std::array<std::vector<double>, 2> sub_dr_peak;
        std::vector<uint32_t> sub_dr_frames;

        // Bandpass metrics
        std::vector<double> bp_sub_block_mean_sq;
        double bp_total_kw_energy = 0.0;
        double bp_sum_sq = 0.0;
        float bp_tp_max_peak = 0.0f;

        // Spectrum accumulators
        size_t valid_frames = 0u;
        std::vector<double> mid_pow_acc;
        std::vector<double> side_pow_acc;
        std::vector<double> left_pow_acc;
        std::vector<double> right_pow_acc;
        std::vector<double> total_parseval_acc;
    };

    std::vector<SelWorkerResult> wres(n_seg);

    auto run_full_seg = [&](size_t wi) {
        const uint64_t rel_beg = segments[wi].first;
        const uint64_t rel_end = segments[wi].second;
        const uint64_t seg_len = rel_end - rel_beg;
        const int64_t seg_s0 = s0 + static_cast<int64_t>(rel_beg);

        auto& r = wres[wi];
        const size_t est_subs = static_cast<size_t>(seg_len / sub_block_len) + 2u;
        r.sub_block_mean_sq.reserve(est_subs);
        r.sub_dr_frames.reserve(est_subs);
        r.sub_dr_sq[0].reserve(est_subs);
        r.sub_dr_peak[0].reserve(est_subs);
        if (is_stereo) {
            r.sub_dr_sq[1].reserve(est_subs);
            r.sub_dr_peak[1].reserve(est_subs);
        }
        if (has_bp) {
            r.bp_sub_block_mean_sq.reserve(est_subs);
        }

        r.mid_pow_acc.assign(bins, 0.0);
        r.total_parseval_acc.assign(bins, 0.0);
        if (is_stereo) {
            r.side_pow_acc.assign(bins, 0.0);
            r.left_pow_acc.assign(bins, 0.0);
            r.right_pow_acc.assign(bins, 0.0);
        }

        std::array<Biquad, 2> shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
        std::array<Biquad, 2> hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
        TruePeakDetector tp(eff_ch);

        // Warm up K-weighting IIR (~100 ms) and TruePeak FIR (16 samples) for interior parallel workers
        if (wi > 0u && seg_s0 > 0) {
            const int64_t pre_n = std::min<int64_t>(seg_s0, static_cast<int64_t>(sub_block_len));
            std::vector<float> pre(static_cast<size_t>(pre_n) * 2u, 0.0f);
            const size_t got = decoder.read_stereo_interleaved(seg_s0 - pre_n, static_cast<size_t>(pre_n), pre.data());
            const size_t tp_start = (got > 16u) ? (got - 16u) : 0u;
            for (size_t i = 0; i < got; ++i) {
                const float l = pre[i * 2u];
                const float rr = pre[i * 2u + 1u];
                (void)hp[0].process(shelf[0].process(static_cast<double>(l)));
                if (is_stereo) (void)hp[1].process(shelf[1].process(static_cast<double>(rr)));
                if (i >= tp_start) {
                    tp.push(0u, l);
                    if (is_stereo) tp.push(1u, rr);
                }
            }
            tp.reset_peaks();
        }

        std::array<Biquad, 2> bp_shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
        std::array<Biquad, 2> bp_hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
        TruePeakDetector bp_tp(eff_ch);
        StereoBandpassFilter bp_filter{};
        if (has_bp) {
            bp_filter = init_bp_at(seg_s0, wi > 0u, &bp_shelf, &bp_hp, &bp_tp);
        }

        std::array<double, 2> sub_energy{0.0, 0.0};
        std::array<double, 2> sub_dr_sq_acc{0.0, 0.0};
        std::array<double, 2> sub_dr_pk_acc{0.0, 0.0};
        uint32_t sub_count = 0u;

        std::array<double, 2> bp_sub_energy{0.0, 0.0};
        uint32_t bp_sub_count = 0u;

        auto& fft_bufs = dsp::detail::thread_fft_buffers();
        fft_bufs.ensure(fft_size);
        std::vector<std::array<float, 2>> fft_l(bins);
        std::vector<float> splice_pcm(static_cast<size_t>(fft_size) * 2u, 0.0f);
        std::vector<float> prev_tail;
        uint64_t prev_tail_start = 0u;
        size_t prev_tail_len = 0u;

        auto accumulate_fft_window = [&](const float* interleaved_src, size_t valid_samples) {
            const size_t copy_n = std::min<size_t>(valid_samples, fft_size);
            auto run_r2c = [&](size_t ch_stride_offset) {
                for (size_t k = 0; k < copy_n; ++k) {
                    fft_bufs.in[k] = interleaved_src[k * 2u + ch_stride_offset] * win.weights[k];
                }
                if (copy_n < fft_size) {
                    std::memset(fft_bufs.in + copy_n, 0, (fft_size - copy_n) * sizeof(float));
                }
                plan->execute(fft_bufs);
            };

            if (is_stereo) {
                run_r2c(0u);
                std::memcpy(fft_l.data(), fft_bufs.out, static_cast<size_t>(bins) * sizeof(std::array<float, 2>));
                run_r2c(1u);
                for (uint32_t k = 0; k < bins; ++k) {
                    const double sc_sq = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
                    const double p_wt = ((k == 0u || k + 1u == bins) ? 1.0 : 2.0) * parseval_scale;
                    const double l_re = static_cast<double>(fft_l[k][0]);
                    const double l_im = static_cast<double>(fft_l[k][1]);
                    const double r_re = static_cast<double>(fft_bufs.out[k][0]);
                    const double r_im = static_cast<double>(fft_bufs.out[k][1]);
                    const double m_re = 0.5 * (l_re + r_re);
                    const double m_im = 0.5 * (l_im + r_im);
                    const double s_re = 0.5 * (l_re - r_re);
                    const double s_im = 0.5 * (l_im - r_im);

                    const double p_l = l_re * l_re + l_im * l_im;
                    const double p_r = r_re * r_re + r_im * r_im;
                    const double p_m = m_re * m_re + m_im * m_im;
                    const double p_s = s_re * s_re + s_im * s_im;

                    r.mid_pow_acc[k] += p_m * sc_sq;
                    r.side_pow_acc[k] += p_s * sc_sq;
                    r.left_pow_acc[k] += p_l * sc_sq;
                    r.right_pow_acc[k] += p_r * sc_sq;
                    r.total_parseval_acc[k] += 0.5 * (p_l + p_r) * p_wt;
                }
            } else {
                run_r2c(0u);
                for (uint32_t k = 0; k < bins; ++k) {
                    const double sc_sq = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
                    const double p_wt = ((k == 0u || k + 1u == bins) ? 1.0 : 2.0) * parseval_scale;
                    const double re = static_cast<double>(fft_bufs.out[k][0]);
                    const double im = static_cast<double>(fft_bufs.out[k][1]);
                    const double p = re * re + im * im;
                    r.mid_pow_acc[k] += p * sc_sq;
                    r.total_parseval_acc[k] += p * p_wt;
                }
            }
            ++r.valid_frames;
        };

        // Locate FFT windows assigned to this worker: [rel_beg, rel_end)
        size_t next_fft = static_cast<size_t>(
            std::lower_bound(fft_starts.begin(), fft_starts.end(), rel_beg) - fft_starts.begin());
        const size_t end_fft = static_cast<size_t>(
            std::lower_bound(fft_starts.begin(), fft_starts.end(), rel_end) - fft_starts.begin());

        uint64_t local_done = 0u;
        auto process_full_chunk = [&](const float* data, size_t got) -> bool {
            if (is_cancelled()) return false;
            const uint64_t chunk_start = rel_beg + local_done;
            const uint64_t chunk_end = chunk_start + got;

            for (size_t i = 0; i < got; ++i) {
                const float l = data[i * 2u];
                const float rr = data[i * 2u + 1u];

                // Channel 0
                {
                    const float al = std::abs(l);
                    if (al > r.sample_peak) r.sample_peak = al;
                    if (al > r.ch_sample_peak[0]) r.ch_sample_peak[0] = al;
                    if (al >= clip_thresh) {
                        ++r.clipped_samples;
                        ++r.ch_clipped[0];
                    }
                    const double dl = static_cast<double>(l);
                    const double dl2 = dl * dl;
                    r.sum_sq += dl2;
                    r.ch_sum_sq[0] += dl2;
                    sub_dr_sq_acc[0] += dl2;
                    if (static_cast<double>(al) > sub_dr_pk_acc[0]) sub_dr_pk_acc[0] = static_cast<double>(al);
                    tp.push(0u, l);
                    const double kw = hp[0].process(shelf[0].process(dl));
                    const double kw2 = kw * kw;
                    sub_energy[0] += kw2;
                    r.total_kw_energy += kw2;
                }
                // Channel 1 (stereo only)
                if (is_stereo) {
                    const float ar = std::abs(rr);
                    if (ar > r.sample_peak) r.sample_peak = ar;
                    if (ar > r.ch_sample_peak[1]) r.ch_sample_peak[1] = ar;
                    if (ar >= clip_thresh) {
                        ++r.clipped_samples;
                        ++r.ch_clipped[1];
                    }
                    const double dr = static_cast<double>(rr);
                    const double dr2 = dr * dr;
                    r.sum_sq += dr2;
                    r.ch_sum_sq[1] += dr2;
                    sub_dr_sq_acc[1] += dr2;
                    if (static_cast<double>(ar) > sub_dr_pk_acc[1]) sub_dr_pk_acc[1] = static_cast<double>(ar);
                    tp.push(1u, rr);
                    const double kw = hp[1].process(shelf[1].process(dr));
                    const double kw2 = kw * kw;
                    sub_energy[1] += kw2;
                    r.total_kw_energy += kw2;
                }

                ++sub_count;
                if (sub_count >= sub_block_len) {
                    const double inv_sc = 1.0 / static_cast<double>(sub_count);
                    r.sub_block_mean_sq.push_back((sub_energy[0] + (is_stereo ? sub_energy[1] : 0.0)) * inv_sc);
                    sub_energy[0] = 0.0;
                    sub_energy[1] = 0.0;

                    r.sub_dr_frames.push_back(sub_count);
                    r.sub_dr_sq[0].push_back(sub_dr_sq_acc[0]);
                    r.sub_dr_peak[0].push_back(sub_dr_pk_acc[0]);
                    sub_dr_sq_acc[0] = 0.0;
                    sub_dr_pk_acc[0] = 0.0;
                    if (is_stereo) {
                        r.sub_dr_sq[1].push_back(sub_dr_sq_acc[1]);
                        r.sub_dr_peak[1].push_back(sub_dr_pk_acc[1]);
                        sub_dr_sq_acc[1] = 0.0;
                        sub_dr_pk_acc[1] = 0.0;
                    }
                    sub_count = 0u;
                }

                if (has_bp) {
                    float bl = l;
                    float br = rr;
                    bp_filter.process_frame(bl, br);
                    r.bp_sum_sq += static_cast<double>(bl) * static_cast<double>(bl);
                    bp_tp.push(0u, bl);
                    const double bkw0 = bp_hp[0].process(bp_shelf[0].process(static_cast<double>(bl)));
                    const double bkw0_2 = bkw0 * bkw0;
                    bp_sub_energy[0] += bkw0_2;
                    r.bp_total_kw_energy += bkw0_2;
                    if (is_stereo) {
                        r.bp_sum_sq += static_cast<double>(br) * static_cast<double>(br);
                        bp_tp.push(1u, br);
                        const double bkw1 = bp_hp[1].process(bp_shelf[1].process(static_cast<double>(br)));
                        const double bkw1_2 = bkw1 * bkw1;
                        bp_sub_energy[1] += bkw1_2;
                        r.bp_total_kw_energy += bkw1_2;
                    }
                    ++bp_sub_count;
                    if (bp_sub_count >= sub_block_len) {
                        const double inv_sc = 1.0 / static_cast<double>(bp_sub_count);
                        r.bp_sub_block_mean_sq.push_back(
                            (bp_sub_energy[0] + (is_stereo ? bp_sub_energy[1] : 0.0)) * inv_sc);
                        bp_sub_energy[0] = 0.0;
                        bp_sub_energy[1] = 0.0;
                        bp_sub_count = 0u;
                    }
                }
            }

            // Inline spectrum FFT sampling directly off the streamed chunk
            while (next_fft < end_fft && fft_starts[next_fft] + req_len <= chunk_end) {
                const uint64_t w_start = fft_starts[next_fft];
                if (w_start >= chunk_start) {
                    const size_t off = static_cast<size_t>(w_start - chunk_start);
                    accumulate_fft_window(data + off * 2u, req_len);
                } else if (prev_tail_len > 0u && w_start >= prev_tail_start) {
                    const size_t prev_off = static_cast<size_t>(w_start - prev_tail_start);
                    const size_t from_prev = static_cast<size_t>(chunk_start - w_start);
                    const size_t from_cur = req_len - from_prev;
                    if (prev_off + from_prev <= prev_tail_len && from_cur <= got) {
                        std::memcpy(
                            splice_pcm.data(),
                            prev_tail.data() + prev_off * 2u,
                            from_prev * 2u * sizeof(float));
                        std::memcpy(
                            splice_pcm.data() + from_prev * 2u,
                            data,
                            from_cur * 2u * sizeof(float));
                        accumulate_fft_window(splice_pcm.data(), req_len);
                    }
                }
                ++next_fft;
            }

            if (next_fft < end_fft && fft_starts[next_fft] < chunk_end) {
                const uint64_t need_from = fft_starts[next_fft];
                if (need_from >= chunk_start) {
                    const size_t keep_off = static_cast<size_t>(need_from - chunk_start);
                    prev_tail.assign(data + keep_off * 2u, data + got * 2u);
                    prev_tail_start = need_from;
                    prev_tail_len = got - keep_off;
                } else {
                    prev_tail.insert(prev_tail.end(), data, data + got * 2u);
                    prev_tail_len += got;
                }
            } else {
                prev_tail_len = 0u;
            }

            local_done += got;
            return !is_cancelled();
        };

        if (large_file_isolated && n_seg == 1u) {
            decoder.stream_stereo_range_isolated(seg_s0, seg_len, cancel_flag, process_full_chunk);
        } else {
            constexpr size_t kChunkFrames = 65536u;
            std::vector<float> buf(kChunkFrames * 2u, 0.0f);
            while (local_done < seg_len && !is_cancelled()) {
                const size_t req = static_cast<size_t>(std::min<uint64_t>(kChunkFrames, seg_len - local_done));
                const size_t got = decoder.read_stereo_interleaved(
                    seg_s0 + static_cast<int64_t>(local_done), req, buf.data());
                if (got == 0u) break;
                if (!process_full_chunk(buf.data(), got)) break;
            }
        }

        // Handle any assigned FFT window whose tail crosses into the next parallel segment
        while (next_fft < end_fft && !is_cancelled() && !large_file_isolated) {
            const uint64_t w_start = fft_starts[next_fft];
            const size_t got_w = decoder.read_stereo_interleaved(
                s0 + static_cast<int64_t>(w_start), req_len, splice_pcm.data());
            if (got_w > 0u) {
                accumulate_fft_window(splice_pcm.data(), got_w);
            }
            ++next_fft;
        }

        if (wi + 1u == n_seg && local_done > 0u) {
            tp.flush();
            if (has_bp) bp_tp.flush();
        }
        r.frames_done = local_done;
        r.tp_max_peak = tp.max_peak;
        for (uint32_t c = 0; c < eff_ch; ++c) r.ch_tp_peak[c] = tp.ch_max_peak[c];
        r.bp_tp_max_peak = bp_tp.max_peak;
    };

    if (n_seg == 1u) {
        run_full_seg(0u);
    } else {
        std::vector<std::thread> threads;
        threads.reserve(n_seg - 1u);
        for (size_t wi = 1u; wi < n_seg; ++wi) {
            threads.emplace_back(run_full_seg, wi);
        }
        run_full_seg(0u);
        for (auto& th : threads) th.join();
    }
    if (is_cancelled()) return std::nullopt;

    // Reduce worker results in exact chronological order
    uint64_t frames_done = 0u;
    std::vector<double> sub_block_mean_sq;
    double total_kw_energy = 0.0;
    float sample_peak = 0.0f;
    double sum_sq = 0.0;
    uint64_t clipped_samples = 0u;
    float tp_max_peak = 0.0f;
    std::array<float, 2> ch_tp_peak{0.0f, 0.0f};
    std::array<float, 2> ch_sample_peak{0.0f, 0.0f};
    std::array<double, 2> ch_sum_sq{0.0, 0.0};
    std::array<uint64_t, 2> ch_clipped{0u, 0u};

    std::array<std::vector<double>, 2> all_sub_dr_sq;
    std::array<std::vector<double>, 2> all_sub_dr_pk;
    std::vector<uint32_t> all_sub_dr_frames;

    std::vector<double> bp_sub_block_mean_sq;
    double bp_total_kw_energy = 0.0;
    double bp_sum_sq = 0.0;
    float bp_tp_max_peak = 0.0f;

    size_t valid_frames = 0u;
    std::vector<double> mid_pow_acc(bins, 0.0);
    std::vector<double> side_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> left_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> right_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> total_parseval_acc(bins, 0.0);

    for (const auto& r : wres) {
        frames_done += r.frames_done;
        sub_block_mean_sq.insert(sub_block_mean_sq.end(), r.sub_block_mean_sq.begin(), r.sub_block_mean_sq.end());
        total_kw_energy += r.total_kw_energy;
        if (r.sample_peak > sample_peak) sample_peak = r.sample_peak;
        sum_sq += r.sum_sq;
        clipped_samples += r.clipped_samples;
        if (r.tp_max_peak > tp_max_peak) tp_max_peak = r.tp_max_peak;
        for (uint32_t c = 0; c < eff_ch; ++c) {
            if (r.ch_tp_peak[c] > ch_tp_peak[c]) ch_tp_peak[c] = r.ch_tp_peak[c];
            if (r.ch_sample_peak[c] > ch_sample_peak[c]) ch_sample_peak[c] = r.ch_sample_peak[c];
            ch_sum_sq[c] += r.ch_sum_sq[c];
            ch_clipped[c] += r.ch_clipped[c];
            all_sub_dr_sq[c].insert(all_sub_dr_sq[c].end(), r.sub_dr_sq[c].begin(), r.sub_dr_sq[c].end());
            all_sub_dr_pk[c].insert(all_sub_dr_pk[c].end(), r.sub_dr_peak[c].begin(), r.sub_dr_peak[c].end());
        }
        all_sub_dr_frames.insert(all_sub_dr_frames.end(), r.sub_dr_frames.begin(), r.sub_dr_frames.end());

        if (has_bp) {
            bp_sub_block_mean_sq.insert(
                bp_sub_block_mean_sq.end(), r.bp_sub_block_mean_sq.begin(), r.bp_sub_block_mean_sq.end());
            bp_total_kw_energy += r.bp_total_kw_energy;
            bp_sum_sq += r.bp_sum_sq;
            if (r.bp_tp_max_peak > bp_tp_max_peak) bp_tp_max_peak = r.bp_tp_max_peak;
        }

        valid_frames += r.valid_frames;
        for (uint32_t k = 0; k < bins; ++k) {
            mid_pow_acc[k] += r.mid_pow_acc[k];
            total_parseval_acc[k] += r.total_parseval_acc[k];
            if (is_stereo) {
                side_pow_acc[k] += r.side_pow_acc[k];
                left_pow_acc[k] += r.left_pow_acc[k];
                right_pow_acc[k] += r.right_pow_acc[k];
            }
        }
    }

    if (frames_done == 0u) return std::nullopt;

    // Group every 30 consecutive 100 ms sub-blocks into exact 3.0 s TT-DR blocks
    std::array<std::vector<double>, 2> dr_rms_blocks;
    std::array<std::vector<double>, 2> dr_peak_blocks;
    constexpr size_t kSubsPerDrBlock = 30u;
    const size_t num_dr_blocks = all_sub_dr_frames.size() / kSubsPerDrBlock;
    for (size_t b = 0; b < num_dr_blocks; ++b) {
        const size_t base = b * kSubsPerDrBlock;
        uint64_t blk_frames = 0u;
        for (size_t j = 0; j < kSubsPerDrBlock; ++j) blk_frames += all_sub_dr_frames[base + j];
        if (blk_frames == 0u) continue;
        const double inv_bf = 1.0 / static_cast<double>(blk_frames);
        for (uint32_t c = 0; c < eff_ch; ++c) {
            double sq_sum = 0.0;
            double pk_max = 0.0;
            for (size_t j = 0; j < kSubsPerDrBlock; ++j) {
                sq_sum += all_sub_dr_sq[c][base + j];
                if (all_sub_dr_pk[c][base + j] > pk_max) pk_max = all_sub_dr_pk[c][base + j];
            }
            // Standard TT-DR uses AES17 sine-calibrated RMS: sqrt(2 * mean(x^2))
            dr_rms_blocks[c].push_back(std::sqrt(2.0 * sq_sum * inv_bf));
            dr_peak_blocks[c].push_back(pk_max);
        }
    }

    SelectionMetrics out{};
    out.doc_id = doc_id;
    out.start_sec = static_cast<double>(s0) / static_cast<double>(sr);
    out.end_sec = static_cast<double>(s0 + static_cast<int64_t>(frames_done)) / static_cast<double>(sr);
    out.duration_sec = static_cast<double>(frames_done) / static_cast<double>(sr);
    out.sample_rate = sr;
    out.channels = raw_ch;
    out.nyquist_hz = nyquist;

    out.integrated_lufs = compute_bs1770_lufs_from_subblocks(sub_block_mean_sq, total_kw_energy, frames_done);
    out.true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp_max_peak, 1e-8));
    out.sample_peak_dbfs = 20.0 * std::log10(std::max<double>(sample_peak, 1e-8));
    const double rms_lin = std::sqrt(sum_sq / static_cast<double>(frames_done * eff_ch));
    out.rms_dbfs = 20.0 * std::log10(std::max(rms_lin, 1e-8));
    out.crest_db = std::max(0.0, out.sample_peak_dbfs - out.rms_dbfs);
    out.is_float_pcm = is_float_pcm;
    out.clipped_samples = clipped_samples;

    out.channel_metrics.resize(eff_ch);
    const double frames_d = static_cast<double>(std::max<uint64_t>(1u, frames_done));
    for (uint32_t c = 0; c < eff_ch; ++c) {
        out.channel_metrics[c].true_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_tp_peak[c], 1e-8));
        out.channel_metrics[c].sample_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_sample_peak[c], 1e-8));
        out.channel_metrics[c].rms_dbfs =
            20.0 * std::log10(std::max<double>(std::sqrt(ch_sum_sq[c] / frames_d), 1e-8));
        out.channel_metrics[c].clipped_samples = ch_clipped[c];
    }

    // Selection EBU Tech 3342 LRA when >= 3.0 s (30 x 100 ms sub-blocks)
    if (sub_block_mean_sq.size() >= 30u) {
        const size_t n_sub = sub_block_mean_sq.size();
        constexpr size_t win_sub = 30u;
        std::vector<double> prefix(n_sub + 1u, 0.0);
        for (size_t i = 0; i < n_sub; ++i) {
            prefix[i + 1u] = prefix[i] + sub_block_mean_sq[i];
        }
        std::vector<double> st_z;
        std::vector<double> st_l;
        st_z.reserve(n_sub - win_sub + 1u);
        st_l.reserve(n_sub - win_sub + 1u);
        for (size_t i = 0; i + win_sub <= n_sub; ++i) {
            const double mean_z = (prefix[i + win_sub] - prefix[i]) / static_cast<double>(win_sub);
            const double lufs = -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12));
            if (lufs > -70.0) {
                st_z.push_back(mean_z);
                st_l.push_back(lufs);
            }
        }
        if (!st_z.empty()) {
            const double mean_z_abs =
                std::accumulate(st_z.begin(), st_z.end(), 0.0) / static_cast<double>(st_z.size());
            const double rel_gate = -0.691 + 10.0 * std::log10(std::max(mean_z_abs, 1e-12)) - 20.0;
            std::vector<double> gated;
            gated.reserve(st_l.size());
            for (double l : st_l) {
                if (l > rel_gate) gated.push_back(l);
            }
            if (gated.size() >= 2u) {
                std::sort(gated.begin(), gated.end());
                const auto pct = [&](double p) -> double {
                    const double pos = p * static_cast<double>(gated.size() - 1u);
                    const size_t i0 = static_cast<size_t>(std::floor(pos));
                    const size_t i1 = std::min(gated.size() - 1u, i0 + 1u);
                    const double frac = pos - static_cast<double>(i0);
                    return gated[i0] * (1.0 - frac) + gated[i1] * frac;
                };
                out.loudness_range_lu = std::max(0.0, pct(0.95) - pct(0.10));
            }
        }
    }

    // Selection TT-DR when >= 1 full 3.0 s block is present
    if (!dr_rms_blocks[0].empty()) {
        double dr_sum = 0.0;
        uint32_t dr_valid_ch = 0u;
        for (uint32_t c = 0; c < eff_ch; ++c) {
            auto& rms_v = dr_rms_blocks[c];
            auto& pk_v = dr_peak_blocks[c];
            if (rms_v.empty()) continue;
            std::sort(rms_v.begin(), rms_v.end(), std::greater<double>());
            std::sort(pk_v.begin(), pk_v.end(), std::greater<double>());
            const size_t top_n = std::max<size_t>(1u, rms_v.size() / 5u);
            double top_sq = 0.0;
            for (size_t i = 0; i < top_n; ++i) {
                top_sq += rms_v[i] * rms_v[i];
            }
            const double top_rms = std::sqrt(top_sq / static_cast<double>(top_n));
            const double ref_peak = pk_v.size() >= 2u ? pk_v[1] : pk_v[0];
            if (top_rms > 1e-7 && ref_peak > 1e-7) {
                dr_sum += 20.0 * std::log10(ref_peak / top_rms);
                ++dr_valid_ch;
            }
        }
        if (dr_valid_ch > 0u) {
            out.dr_score = std::max(0.0, dr_sum / static_cast<double>(dr_valid_ch));
        }
    }

    if (has_bp) {
        out.has_freq_band = true;
        out.bp_low_hz = eff_bp_lo;
        out.bp_high_hz = eff_bp_hi;
        out.band_lufs = compute_bs1770_lufs_from_subblocks(bp_sub_block_mean_sq, bp_total_kw_energy, frames_done);
        out.band_true_peak_dbfs = 20.0 * std::log10(std::max<double>(bp_tp_max_peak, 1e-8));
        const double bp_rms_lin = std::sqrt(bp_sum_sq / static_cast<double>(frames_done * eff_ch));
        out.band_rms_dbfs = 20.0 * std::log10(std::max(bp_rms_lin, 1e-8));
    }

    out.avg_spectrum_db.resize(bins, kDbMin);
    if (is_stereo) {
        out.side_spectrum_db.resize(bins, kDbMin);
        out.left_spectrum_db.resize(bins, kDbMin);
        out.right_spectrum_db.resize(bins, kDbMin);
    }

    std::vector<double> parseval_bins(bins, 0.0);
    double total_spec_pow = 0.0;

    if (valid_frames > 0u) {
        const double inv_f = 1.0 / static_cast<double>(valid_frames);
        const double bin_hz = static_cast<double>(sr) / static_cast<double>(fft_size);
        constexpr double kMinPow = 1e-16;

        std::array<double, 5> band_pow{};
        double box_pow = 0.0;

        for (uint32_t k = 0; k < bins; ++k) {
            out.avg_spectrum_db[k] = static_cast<float>(
                10.0 * std::log10(std::max(mid_pow_acc[k] * inv_f, kMinPow)));
            if (is_stereo) {
                out.side_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(side_pow_acc[k] * inv_f, kMinPow)));
                out.left_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(left_pow_acc[k] * inv_f, kMinPow)));
                out.right_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(right_pow_acc[k] * inv_f, kMinPow)));
            }

            if (k == 0u) continue;  // exclude DC offset from acoustic energy shares
            const double hz = static_cast<double>(k) * bin_hz;
            const double p_bin = total_parseval_acc[k] * inv_f;
            parseval_bins[k] = p_bin;
            total_spec_pow += p_bin;

            if (hz >= 20.0 && hz < 60.0) band_pow[0] += p_bin;
            else if (hz >= 60.0 && hz < 250.0) band_pow[1] += p_bin;
            else if (hz >= 250.0 && hz < 2000.0) band_pow[2] += p_bin;
            else if (hz >= 2000.0 && hz < 8000.0) band_pow[3] += p_bin;
            else if (hz >= 8000.0 && hz <= 20000.0) band_pow[4] += p_bin;

            if (has_bp && hz >= eff_bp_lo && hz <= eff_bp_hi) {
                box_pow += p_bin;
            }
        }

        const double five_band_sum =
            band_pow[0] + band_pow[1] + band_pow[2] + band_pow[3] + band_pow[4];
        for (size_t b = 0; b < 5u; ++b) {
            out.band_energy_pct[b] = (five_band_sum > 1e-16)
                ? (100.0 * band_pow[b] / five_band_sum)
                : 0.0;
            out.band_energy_db[b] = (band_pow[b] > 1e-16)
                ? (10.0 * std::log10(band_pow[b]))
                : -160.0;
        }
        if (has_bp) {
            out.band_energy_pct_box = (total_spec_pow > 1e-16)
                ? std::clamp(100.0 * box_pow / total_spec_pow, 0.0, 100.0)
                : 0.0;
        }
    }

    if (fullband_cache != nullptr) {
        std::lock_guard<std::mutex> lock(fullband_cache->mutex);
        fullband_cache->valid = true;
        fullband_cache->s0 = s0;
        fullband_cache->s1 = s1;
        fullband_cache->fft_size = fft_size;
        fullband_cache->base_metrics = out;
        fullband_cache->parseval_bins = std::move(parseval_bins);
        fullband_cache->total_spec_pow = total_spec_pow;
    }

    return out;
}

}  // namespace tonemap
