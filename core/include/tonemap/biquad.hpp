#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace tonemap {

/// Direct Form II Transposed stereo biquad section (zero-allocation, real-time safe).
struct StereoBiquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float z1[2] = {0.0f, 0.0f};
    float z2[2] = {0.0f, 0.0f};

    static constexpr double kPi = 3.141592653589793238462643383279502884;

    void reset() noexcept {
        z1[0] = z1[1] = 0.0f;
        z2[0] = z2[1] = 0.0f;
    }

    void set_highpass(double fs, double fc, double q) noexcept {
        if (!std::isfinite(fs) || fs <= 0.0 || !std::isfinite(fc) || !std::isfinite(q) || q <= 0.0) {
            b0 = 1.0f; b1 = 0.0f; b2 = 0.0f;
            a1 = 0.0f; a2 = 0.0f;
            return;
        }
        const double max_fc = fs * 0.48;
        const double min_fc = std::min(10.0, max_fc);
        const double clamped = std::clamp(fc, min_fc, max_fc);
        const double w0 = 2.0 * kPi * clamped / fs;
        const double cos_w = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = static_cast<float>(((1.0 + cos_w) * 0.5) / a0);
        b1 = static_cast<float>((-(1.0 + cos_w)) / a0);
        b2 = static_cast<float>(((1.0 + cos_w) * 0.5) / a0);
        a1 = static_cast<float>((-2.0 * cos_w) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
    }

    void set_lowpass(double fs, double fc, double q) noexcept {
        if (!std::isfinite(fs) || fs <= 0.0 || !std::isfinite(fc) || !std::isfinite(q) || q <= 0.0) {
            b0 = 1.0f; b1 = 0.0f; b2 = 0.0f;
            a1 = 0.0f; a2 = 0.0f;
            return;
        }
        const double max_fc = fs * 0.48;
        const double min_fc = std::min(20.0, max_fc);
        const double clamped = std::clamp(fc, min_fc, max_fc);
        const double w0 = 2.0 * kPi * clamped / fs;
        const double cos_w = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = static_cast<float>(((1.0 - cos_w) * 0.5) / a0);
        b1 = static_cast<float>((1.0 - cos_w) / a0);
        b2 = static_cast<float>(((1.0 - cos_w) * 0.5) / a0);
        a1 = static_cast<float>((-2.0 * cos_w) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
    }

    inline float process(int ch, float x) noexcept {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }
};

/// Cascaded Butterworth stereo bandpass filter supporting 12 / 24 / 48 dB/oct slopes
/// (2nd / 4th / 8th-order HP + LP). Shared between live PlaybackEngine and Vectorscope sampling.
struct StereoBandpassFilter {
    uint32_t stages = 2;
    std::array<StereoBiquad, 4> hp{};
    std::array<StereoBiquad, 4> lp{};

    void reset() noexcept {
        for (auto& s : hp) s.reset();
        for (auto& s : lp) s.reset();
    }

    /// Configures coefficients without clearing delay state unless stage count changed
    /// (preserves click-free live sweep when dragging frequency bounds).
    void configure(double fs, double low_hz, double high_hz, uint32_t slope_db, bool force_reset = false) noexcept {
        static constexpr double kQ12[1] = {0.70710678};
        static constexpr double kQ24[2] = {0.54119610, 1.30656296};
        static constexpr double kQ48[4] = {0.50979558, 0.60134489, 0.89997622, 2.56291545};

        const double* qs = kQ24;
        uint32_t new_stages = 2;
        if (slope_db <= 12u) {
            qs = kQ12;
            new_stages = 1;
        } else if (slope_db >= 48u) {
            qs = kQ48;
            new_stages = 4;
        }

        if (force_reset || new_stages != stages) {
            reset();
            stages = new_stages;
        }

        if (!std::isfinite(fs) || fs <= 0.0) {
            for (uint32_t k = 0; k < stages; ++k) {
                hp[k].set_highpass(0.0, 0.0, 1.0);
                lp[k].set_lowpass(0.0, 0.0, 1.0);
            }
            return;
        }
        const double safe_lo_in = std::isfinite(low_hz) ? low_hz : 10.0;
        const double safe_hi_in = std::isfinite(high_hz) ? high_hz : fs * 0.48;
        const double lo = std::max(10.0, std::min(safe_lo_in, safe_hi_in));
        const double hi = std::max(lo + 20.0, std::max(safe_lo_in, safe_hi_in));
        for (uint32_t k = 0; k < stages; ++k) {
            hp[k].set_highpass(fs, lo, qs[k]);
            lp[k].set_lowpass(fs, hi, qs[k]);
        }
    }

    inline void process_frame(float& l, float& r) noexcept {
        for (uint32_t k = 0; k < stages; ++k) {
            l = hp[k].process(0, l);
            r = hp[k].process(1, r);
        }
        for (uint32_t k = 0; k < stages; ++k) {
            l = lp[k].process(0, l);
            r = lp[k].process(1, r);
        }
    }
};

}  // namespace tonemap
