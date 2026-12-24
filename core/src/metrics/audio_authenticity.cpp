#include "metrics/metrics_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

namespace tonemap::metrics::detail {

namespace {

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
    hi = std::min(hi, vals.size() - 1u);
    std::vector<float> slice(
        vals.begin() + static_cast<ptrdiff_t>(lo),
        vals.begin() + static_cast<ptrdiff_t>(hi) + 1);
    if (slice.empty()) return -160.0;
    const size_t idx = std::min(
        slice.size() - 1u,
        static_cast<size_t>(std::floor(p * static_cast<double>(slice.size() - 1u))));
    std::nth_element(slice.begin(), slice.begin() + static_cast<ptrdiff_t>(idx), slice.end());
    return static_cast<double>(slice[idx]);
}

}  // namespace

AudioAuthenticity analyze_audio_authenticity(
    const AudioDocumentMeta& meta,
    uint32_t sr,
    const std::vector<float>& peak_spec,
    const BitDepthProbe& probe) {
    AudioAuthenticity auth{};
    auth.is_lossless_codec = is_lossless_codec_name(meta.codec);
    auth.reported_bit_depth = meta.bit_depth;

    // 1. Effective bit depth via 24-bit integer grid LSB activity (immune to stray clicks)
    if (auth.is_lossless_codec && probe.nonzero_samples >= 256u) {
        const double sub24_ratio =
            static_cast<double>(probe.sub24_float_samples) / static_cast<double>(probe.nonzero_samples);
        if (meta.bit_depth >= 32u && sub24_ratio > 0.01) {
            auth.effective_bit_depth = meta.is_float_pcm ? meta.bit_depth : 32u;
            auth.unused_lsb_bits = 0u;
        } else {
            uint32_t unused_lsbs = 0u;
            const uint64_t min_active = std::max<uint64_t>(8u, probe.nonzero_samples / 1000u);  // 0.1% threshold
            while (unused_lsbs < 16u && probe.bit_counts[unused_lsbs] < min_active) {
                ++unused_lsbs;
            }
            auth.unused_lsb_bits = unused_lsbs;
            const uint32_t eff = 24u - unused_lsbs;
            auth.effective_bit_depth = (meta.bit_depth > 0u && meta.bit_depth < 24u)
                ? std::min(meta.bit_depth, eff)
                : eff;
        }
    }

    // 2. Spectral bandwidth & brickwall cutoff analysis
    const size_t bins = peak_spec.size();
    const double nyq = static_cast<double>(sr) * 0.5;
    if (bins < 32u || nyq < 4000.0) {
        auth.verdict = auth.is_lossless_codec ? AuthenticityVerdict::Inconclusive : AuthenticityVerdict::LossyNative;
        return auth;
    }

    const double hz_per_bin = nyq / static_cast<double>(bins - 1u);
    auto hz_to_bin = [hz_per_bin, bins](double hz) -> size_t {
        const double b = std::clamp(hz / hz_per_bin, 0.0, static_cast<double>(bins - 1u));
        return static_cast<size_t>(std::llround(b));
    };

    // Light +/- 250 Hz moving-average smoothing to suppress single-bin notches while keeping cliffs sharp
    const int half_rad = std::max(1, static_cast<int>(std::lround(250.0 / hz_per_bin)));
    std::vector<float> smooth_peak(bins, kDbMin);
    for (size_t k = 0; k < bins; ++k) {
        const size_t lo = (k > static_cast<size_t>(half_rad)) ? (k - static_cast<size_t>(half_rad)) : 0u;
        const size_t hi = std::min(bins - 1u, k + static_cast<size_t>(half_rad));
        double sum = 0.0;
        for (size_t j = lo; j <= hi; ++j) sum += peak_spec[j];
        smooth_peak[k] = static_cast<float>(sum / static_cast<double>(hi - lo + 1u));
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
    size_t bw_bin = 0u;
    for (size_t k = max_scan_bin; k > 0u; --k) {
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

}  // namespace tonemap::metrics::detail
