#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace tonemap {

inline constexpr float kDbMin = -160.0f;
inline constexpr float kDbMax = 20.0f;
inline constexpr float kDbRange = kDbMax - kDbMin;
inline constexpr uint32_t kDefaultTileWidth = 512;
inline constexpr uint32_t kMinWindowSize = 128;
inline constexpr uint32_t kMaxWindowSize = 32768;
inline constexpr uint32_t kMaxLinearFftSize = 262144;    // 32768 x 8x padding; CPU projects >= 8192 FFT to compact Mel tiles
inline constexpr uint32_t kMaxNativeLinearBins = 2049;   // <= 4096 FFT stays native compact Linear
inline constexpr uint32_t kCompactMelTileRows = 2048;    // >= 8192 FFT projects to compact 2048-row Mel tiles on CPU
inline constexpr std::array<char, 4> kTileMagic = {'T', 'M', 'T', '1'};
inline constexpr std::array<char, 4> kTileMagicStereo = {'T', 'M', 'T', '2'};
inline constexpr std::array<char, 4> kScopeMagic = {'T', 'M', 'S', '1'};
inline constexpr std::array<char, 4> kRtaMagic = {'T', 'M', 'R', '1'};
inline constexpr std::array<char, 4> kWaveMagic = {'T', 'M', 'W', '1'};
inline constexpr uint8_t kWaveFlagFloatPcm = 0x01u;
inline constexpr uint8_t kWaveFlagHasClip = 0x02u;
inline constexpr uint32_t kRtaFlagStereo = 0x01u;
inline constexpr uint32_t kRtaFlagHasSpectrum = 0x02u;
inline constexpr uint32_t kRtaFlagHasSideMeter = 0x04u;
inline constexpr uint32_t kRtaFlagHasCorr = 0x08u;

enum class TransformMode : uint8_t {
    Stft = 0,
    MultiRes = 1,
    Wavelet = 2,
    Reassigned = 3,
};

enum class AdaptiveBias : uint8_t {
    Balanced = 0,
    Transient = 1,
    Frequency = 2,
};

enum class FreqAxisMapping : uint8_t {
    Linear = 0,
    Log = 1,
    Mel = 2,
};

enum class WindowFunction : uint8_t {
    Hann = 0,
    Hamming = 1,
    BlackmanHarris = 2,
    Kaiser = 3,
    FlatTop = 4,
};

enum class ChannelMode : uint8_t {
    MonoMix = 0,
    Left = 1,
    Right = 2,
    Mid = 3,
    Side = 4,
    ChannelIndex = 5,
    StereoPan = 6,
};

enum class ComputeBackendKind : uint8_t {
    Cpu = 0,
    VulkanDiscrete = 1,
    VulkanIntegrated = 2,
};

enum class ComputePreference : uint8_t {
    Auto = 0,
    VulkanDiscrete = 1,
    VulkanIntegrated = 2,
    Cpu = 3,
};

struct ComputeBackendInfo {
    ComputeBackendKind kind = ComputeBackendKind::Cpu;
    std::string device_name = "CPU (AVX2/PFFFT)";
    std::string api_version;
};

struct SpectrogramConfig {
    uint32_t stream_index = 0;
    ChannelMode channel_mode = ChannelMode::MonoMix;
    uint32_t channel_index = 0;
    TransformMode transform_mode = TransformMode::Stft;
    uint32_t window_size = 4096;
    uint32_t zero_pad_factor = 1;
    bool adaptive_window = false;
    AdaptiveBias adaptive_bias = AdaptiveBias::Balanced;
    bool reassigned_2d = false;       // 2D time-frequency reassignment (STFT / Multi-Res / Wavelet; off by default)
    WindowFunction window_fn = WindowFunction::Hann;
    float kaiser_beta = 8.6f;
    float overlap_ratio = 0.75f;
    float wavelet_q = 24.0f;
    uint32_t wavelet_bins_per_octave = 72;
    float wavelet_vqt_gamma = 12.0f;  // VQT ERB bandwidth floor in Hz (0 = pure Constant-Q)

    [[nodiscard]] uint32_t fft_size() const noexcept {
        return window_size * zero_pad_factor;
    }

    [[nodiscard]] uint32_t num_bins() const noexcept {
        return fft_size() / 2 + 1;
    }
};

struct StreamInfo {
    uint32_t index = 0;
    std::string codec;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t bit_depth = 0;
    bool is_float_pcm = false;
    uint64_t bitrate = 0;
    std::string language;
    std::string title;
};

struct LodInfo {
    uint32_t lod = 0;
    uint32_t tile_width = kDefaultTileWidth;
    uint32_t tile_height = 0;
    uint32_t num_tiles = 0;
    uint64_t total_columns = 0;
    double step_sec = 0.0;
    uint32_t window_size = 0;  // Effective nominal window size for this LOD (STFT / Multi-Res)
    FreqAxisMapping freq_axis = FreqAxisMapping::Linear;
    double freq_min_hz = 0.0;
    double freq_max_hz = 0.0;
};

struct AudioDocumentMeta {
    std::string doc_id;
    std::string file_path;
    std::string title;
    std::string artist;
    std::string album;
    double duration_sec = 0.0;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t bit_depth = 0;
    bool is_float_pcm = false;
    uint64_t bitrate = 0;
    std::string codec;
    std::vector<StreamInfo> streams;
    uint32_t initial_generation_id = 1;
    std::vector<LodInfo> lod_levels;
};

enum class AuthenticityVerdict : uint8_t {
    Inconclusive = 0,
    VerifiedHiRes = 1,
    VerifiedLossless = 2,
    SuspectUpsampled = 3,
    SuspectTranscode = 4,
    SuspectPaddedBits = 5,
    LossyNative = 6,
    LowSampleRate = 7,
};

[[nodiscard]] inline const char* to_string(AuthenticityVerdict v) noexcept {
    switch (v) {
        case AuthenticityVerdict::VerifiedHiRes: return "verified_hires";
        case AuthenticityVerdict::VerifiedLossless: return "verified_lossless";
        case AuthenticityVerdict::SuspectUpsampled: return "suspect_upsampled";
        case AuthenticityVerdict::SuspectTranscode: return "suspect_transcode";
        case AuthenticityVerdict::SuspectPaddedBits: return "suspect_padded_bits";
        case AuthenticityVerdict::LossyNative: return "lossy_native";
        case AuthenticityVerdict::LowSampleRate: return "low_sample_rate";
        case AuthenticityVerdict::Inconclusive:
        default:
            return "inconclusive";
    }
}

struct AudioAuthenticity {
    AuthenticityVerdict verdict = AuthenticityVerdict::Inconclusive;
    bool is_lossless_codec = false;
    uint32_t reported_bit_depth = 0;
    uint32_t effective_bit_depth = 0;
    uint32_t unused_lsb_bits = 0;
    double bandwidth_hz = 0.0;
    double brickwall_cutoff_hz = 0.0;
    double brickwall_drop_db = 0.0;
    double ultrasonic_peak_db = -160.0;
};

struct ChannelAudioMetrics {
    double true_peak_dbfs = -160.0;
    double sample_peak_dbfs = -160.0;
    double rms_dbfs = -160.0;
    uint64_t clipped_samples = 0;
};

struct AudioMetrics {
    std::string doc_id;
    double integrated_lufs = -70.0;
    double loudness_range_lu = 0.0;
    double true_peak_dbfs = -160.0;
    double sample_peak_dbfs = -160.0;
    double rms_dbfs = -160.0;
    double crest_db = 0.0;
    double dr_score = 0.0;
    double phase_correlation = 1.0;      // Global L·R / sqrt(ΣL² ΣR²) in [-1, +1] (1.0 for mono/silence)
    double min_phase_correlation = 1.0;  // Minimum active 100 ms stereo block correlation in [-1, +1]
    bool is_float_pcm = false;
    uint64_t clipped_samples = 0;
    uint64_t nonfinite_samples = 0;
    std::vector<ChannelAudioMetrics> channel_metrics;
    std::vector<float> peak_spectrum_db;
    std::vector<float> peak_side_spectrum_db;
    std::vector<float> peak_left_spectrum_db;
    std::vector<float> peak_right_spectrum_db;
    std::vector<float> avg_spectrum_db;
    std::vector<float> side_spectrum_db;
    std::vector<float> left_spectrum_db;
    std::vector<float> right_spectrum_db;
    std::vector<float> waveform_peak;      // [0..1] linear peak per bin across full track
    std::vector<float> waveform_rms;       // [0..1] linear RMS per bin across full track
    std::vector<float> short_term_lufs;    // EBU R128 3s sliding window LUFS timeline
    double short_term_step_sec = 0.5;
    std::vector<double> clipped_times_sec; // Coalesced timestamps (sec) of clipped transients
    std::vector<uint8_t> clipped_channel_masks; // Parallel bitmask per clip pin: 1=L, 2=R, 3=L+R
    AudioAuthenticity authenticity{};
};

/// Local acoustic analysis computed over an A-B time selection (and optional frequency band).
struct SelectionMetrics {
    std::string doc_id;
    double start_sec = 0.0;
    double end_sec = 0.0;
    double duration_sec = 0.0;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;

    // Full-band time-selection loudness & dynamics
    double integrated_lufs = -70.0;
    double loudness_range_lu = -1.0;  // >= 0 when selection >= 3 s; -1.0 if too short for EBU LRA
    double true_peak_dbfs = -160.0;
    double sample_peak_dbfs = -160.0;
    double rms_dbfs = -160.0;
    double crest_db = 0.0;
    double dr_score = -1.0;           // >= 0 when selection >= 3 s; -1.0 if too short for TT-DR
    double phase_correlation = 1.0;
    double min_phase_correlation = 1.0;
    bool is_float_pcm = false;
    uint64_t clipped_samples = 0;
    std::vector<ChannelAudioMetrics> channel_metrics;

    // 5-band Parseval energy distribution: [Sub 20-60, Bass 60-250, Mid 250-2k, High 2k-8k, Air 8k-20k]
    std::array<double, 5> band_energy_pct{};
    std::array<double, 5> band_energy_db{{-160.0, -160.0, -160.0, -160.0, -160.0}};

    // Optional bandpass box metrics when a frequency band [bp_low_hz, bp_high_hz] is active
    bool has_freq_band = false;
    double bp_low_hz = 0.0;
    double bp_high_hz = 0.0;
    double band_energy_pct_box = 0.0;
    double band_lufs = -70.0;
    double band_true_peak_dbfs = -160.0;
    double band_rms_dbfs = -160.0;
    double band_phase_correlation = 1.0;

    // Selection RMS power-averaged spectrum curves (linear 0..Nyquist grid matching RTA)
    double nyquist_hz = 0.0;
    std::vector<float> avg_spectrum_db;
    std::vector<float> side_spectrum_db;
    std::vector<float> left_spectrum_db;
    std::vector<float> right_spectrum_db;
};

struct PlaybackClockAnchor {
    std::string doc_id;
    bool playing = false;
    double audio_time_sec = 0.0;
    double host_mono_ms = 0.0;
    double playback_rate = 1.0;
};

struct TileHeader {
    uint32_t generation_id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    double start_sec = 0.0;
    double step_sec = 0.0;
};

[[nodiscard]] inline uint16_t encode_db(float db) noexcept {
    if (!std::isfinite(db)) {
        return (db > 0.0f) ? 65535u : 0u;
    }
    const float norm = std::clamp((db - kDbMin) / kDbRange, 0.0f, 1.0f);
    return static_cast<uint16_t>(std::lround(norm * 65535.0f));
}

/// Repairs NaN / ±Inf samples in-place via neighbor linear interpolation so malformed float PCM
/// never poisons downstream K-weighting IIR states, TruePeak FIR windows, or audio device output:
///   - Clean block fast path: single finite check scan returns 0 immediately.
///   - Single bad sample: exact midpoint `(vL + vR) * 0.5f`.
///   - Short bad run (<= 64 samples with valid right anchor): linear interpolation `lerp(vL, vR, t)`.
///   - Long bad run (> 64 samples) or corrupted tail with no right anchor: smooth 16-sample ramp
///     down to 0.0f (and back up to vR if a valid sample follows) to avoid both clicks and DC offset.
/// Returns the number of repaired non-finite samples and updates `last_valid`.
[[nodiscard]] inline uint64_t sanitize_float_samples(float* buf, size_t count, float& last_valid) noexcept {
    if (buf == nullptr || count == 0u) return 0u;
    if (!std::isfinite(last_valid)) last_valid = 0.0f;

    bool any_bad = false;
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(buf[i])) {
            any_bad = true;
            break;
        }
    }
    if (!any_bad) {
        last_valid = buf[count - 1u];
        return 0u;
    }

    constexpr size_t kMaxDirectLerpRun = 64u;
    constexpr size_t kFadeLen = 16u;
    uint64_t repaired = 0u;
    size_t i = 0u;
    while (i < count) {
        if (std::isfinite(buf[i])) {
            last_valid = buf[i];
            ++i;
            continue;
        }
        size_t j = i + 1u;
        while (j < count && !std::isfinite(buf[j])) {
            ++j;
        }
        const size_t run_len = j - i;
        repaired += run_len;
        const bool has_right = (j < count);
        const float v_left = last_valid;
        const float v_right = has_right ? buf[j] : 0.0f;

        if (has_right && run_len <= kMaxDirectLerpRun) {
            const float denom = static_cast<float>(run_len + 1u);
            for (size_t k = 0; k < run_len; ++k) {
                const float t = static_cast<float>(k + 1u) / denom;
                buf[i + k] = v_left + (v_right - v_left) * t;
            }
        } else {
            const size_t fade_out = std::min(run_len, kFadeLen);
            const size_t fade_in = has_right ? std::min(run_len - fade_out, kFadeLen) : 0u;
            for (size_t k = 0; k < run_len; ++k) {
                if (k < fade_out) {
                    const float t = static_cast<float>(k + 1u) / static_cast<float>(fade_out + 1u);
                    buf[i + k] = v_left * (1.0f - t);
                } else if (has_right && k >= run_len - fade_in) {
                    const size_t r_idx = k - (run_len - fade_in);
                    const float t = static_cast<float>(r_idx + 1u) / static_cast<float>(fade_in + 1u);
                    buf[i + k] = v_right * t;
                } else {
                    buf[i + k] = 0.0f;
                }
            }
        }
        last_valid = buf[j - 1u];
        i = j;
    }
    return repaired;
}

[[nodiscard]] inline float decode_db(uint16_t quantized) noexcept {
    return kDbMin + (static_cast<float>(quantized) / 65535.0f) * kDbRange;
}

[[nodiscard]] inline uint64_t hash_spectrogram_config(const SpectrogramConfig& cfg) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&h](uint64_t v) noexcept {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(cfg.stream_index);
    mix(static_cast<uint64_t>(cfg.channel_mode));
    mix(cfg.channel_index);
    mix(static_cast<uint64_t>(cfg.transform_mode));
    mix(cfg.window_size);
    mix(cfg.zero_pad_factor);
    mix(static_cast<uint64_t>(cfg.adaptive_window));
    mix(static_cast<uint64_t>(cfg.adaptive_bias));
    mix(static_cast<uint64_t>(cfg.reassigned_2d));
    mix(static_cast<uint64_t>(cfg.window_fn));
    uint32_t beta_bits = 0;
    std::memcpy(&beta_bits, &cfg.kaiser_beta, sizeof(beta_bits));
    mix(beta_bits);
    uint32_t overlap_bits = 0;
    std::memcpy(&overlap_bits, &cfg.overlap_ratio, sizeof(overlap_bits));
    mix(overlap_bits);
    uint32_t q_bits = 0;
    std::memcpy(&q_bits, &cfg.wavelet_q, sizeof(q_bits));
    mix(q_bits);
    mix(cfg.wavelet_bins_per_octave);
    uint32_t gamma_bits = 0;
    std::memcpy(&gamma_bits, &cfg.wavelet_vqt_gamma, sizeof(gamma_bits));
    mix(gamma_bits);
    return h;
}

/// Sample-rate-normalized default STFT window size (~85 ms physical window across rates).
[[nodiscard]] inline uint32_t default_stft_window_size(uint32_t sample_rate) noexcept {
    if (sample_rate <= 12000u) return 1024u;
    if (sample_rate <= 24000u) return 2048u;
    if (sample_rate <= 48000u) return 4096u;
    if (sample_rate <= 96000u) return 8192u;
    if (sample_rate <= 192000u) return 16384u;
    return 32768u;
}

/// Zoom-span and sample-rate adaptive nominal STFT window size:
///   < 3.0 s -> /2 | 3.0..20.0 s -> 1x | > 20.0 s -> *2
/// Combined with bias (Transient: /2 -> /4 at close zoom ~21 ms, Balanced: 1x -> /2 ~43 ms, Frequency: *2),
/// clamped to [128, 32768]. Keeping Balanced close-zoom floored at /2 prevents abrupt harmonic coarsening
/// and low-frequency beat ripples at deepest LODs while preserving crisp /4 transient zoom under Transient bias.
[[nodiscard]] inline uint32_t adaptive_stft_window_size(
    uint32_t sample_rate,
    double visible_span_sec,
    AdaptiveBias bias = AdaptiveBias::Balanced) noexcept {
    uint64_t ws = default_stft_window_size(sample_rate);
    int shift = 0;

    if (visible_span_sec < 3.00) {
        shift -= 1;
    } else if (visible_span_sec > 20.0) {
        shift += 1;
    }

    if (bias == AdaptiveBias::Transient) {
        shift -= 1;
    } else if (bias == AdaptiveBias::Frequency) {
        shift += 1;
    }

    if (shift > 0) {
        ws <<= static_cast<unsigned>(shift);
    } else if (shift < 0) {
        ws >>= static_cast<unsigned>(-shift);
    }

    return static_cast<uint32_t>(std::clamp<uint64_t>(ws, kMinWindowSize, kMaxWindowSize));
}

[[nodiscard]] inline SpectrogramConfig sanitize_config(SpectrogramConfig cfg) noexcept {
    if (static_cast<uint8_t>(cfg.channel_mode) > static_cast<uint8_t>(ChannelMode::StereoPan)) {
        cfg.channel_mode = ChannelMode::MonoMix;
    }
    if (static_cast<uint8_t>(cfg.transform_mode) > static_cast<uint8_t>(TransformMode::Reassigned)) {
        cfg.transform_mode = TransformMode::Stft;
    }
    if (static_cast<uint8_t>(cfg.window_fn) > static_cast<uint8_t>(WindowFunction::FlatTop)) {
        cfg.window_fn = WindowFunction::Hann;
    }
    if (static_cast<uint8_t>(cfg.adaptive_bias) > static_cast<uint8_t>(AdaptiveBias::Frequency)) {
        cfg.adaptive_bias = AdaptiveBias::Balanced;
    }

    // Clamp window_size to power of two in [kMinWindowSize, kMaxWindowSize] (128..32768)
    uint32_t ws = kMinWindowSize;
    while (ws < cfg.window_size && ws < kMaxWindowSize) {
        ws <<= 1;
    }
    cfg.window_size = std::clamp(ws, kMinWindowSize, kMaxWindowSize);

    if (cfg.zero_pad_factor != 1 && cfg.zero_pad_factor != 2 &&
        cfg.zero_pad_factor != 4 && cfg.zero_pad_factor != 8) {
        cfg.zero_pad_factor = 1;
    }
    // Keep FFT size within kMaxLinearFftSize (262144, e.g. 32768 x 8x padding);
    // tiles with > 2049 bins are projected onto compact 2048-row Mel grids on CPU.
    while (cfg.zero_pad_factor > 1 &&
           static_cast<uint64_t>(cfg.window_size) * static_cast<uint64_t>(cfg.zero_pad_factor) > kMaxLinearFftSize) {
        cfg.zero_pad_factor /= 2u;
    }

    cfg.kaiser_beta = std::isfinite(cfg.kaiser_beta) ? std::clamp(cfg.kaiser_beta, 0.5f, 20.0f) : 8.6f;
    cfg.overlap_ratio = std::isfinite(cfg.overlap_ratio) ? std::clamp(cfg.overlap_ratio, 0.5f, 0.9375f) : 0.75f;
    cfg.wavelet_q = std::isfinite(cfg.wavelet_q) ? std::clamp(cfg.wavelet_q, 4.0f, 48.0f) : 24.0f;
    cfg.wavelet_bins_per_octave = std::clamp(cfg.wavelet_bins_per_octave, 12u, 96u);
    cfg.wavelet_vqt_gamma = std::isfinite(cfg.wavelet_vqt_gamma) ? std::clamp(cfg.wavelet_vqt_gamma, 0.0f, 40.0f) : 12.0f;
    return cfg;
}

inline void append_le_u16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void append_le_u32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void append_le_f32(std::vector<uint8_t>& out, float v) {
    uint32_t bits = 0;
    static_assert(sizeof(float) == sizeof(uint32_t));
    std::memcpy(&bits, &v, sizeof(bits));
    append_le_u32(out, bits);
}

inline void append_le_f64(std::vector<uint8_t>& out, double v) {
    uint64_t bits = 0;
    static_assert(sizeof(double) == sizeof(uint64_t));
    std::memcpy(&bits, &v, sizeof(bits));
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
    }
}

inline void append_tile_header(
    std::vector<uint8_t>& out,
    const std::array<char, 4>& magic,
    const TileHeader& header) {
    out.insert(out.end(), magic.begin(), magic.end());
    append_le_u32(out, header.generation_id);
    append_le_u32(out, header.width);
    append_le_u32(out, header.height);
    append_le_f64(out, header.start_sec);
    append_le_f64(out, header.step_sec);
}

/// Serializes TileHeader + uint16 row-major payload into explicit little-endian bytes
/// conforming to docs/protocol.md.
[[nodiscard]] inline std::vector<uint8_t> serialize_tile(
    const TileHeader& header,
    const std::vector<uint16_t>& quantized_db) {
    std::vector<uint8_t> out;
    out.reserve(32 + quantized_db.size() * sizeof(uint16_t));
    append_tile_header(out, kTileMagic, header);
    for (uint16_t q : quantized_db) {
        out.push_back(static_cast<uint8_t>(q & 0xFFu));
        out.push_back(static_cast<uint8_t>((q >> 8) & 0xFFu));
    }
    return out;
}

/// Serializes a Stereo Pan tile (`TMT2`): 32-byte header + RGBA8 little-endian pixels
/// where R,G = 16-bit dBFS, B = L/R pan (0=Left, 128=Center, 255=Right), A = 255.
[[nodiscard]] inline std::vector<uint8_t> serialize_stereo_tile(
    const TileHeader& header,
    const std::vector<uint16_t>& quantized_db,
    const std::vector<uint8_t>& stereo_pan) {
    std::vector<uint8_t> out;
    out.reserve(32 + quantized_db.size() * 4);
    append_tile_header(out, kTileMagicStereo, header);
    const size_t n = quantized_db.size();
    for (size_t i = 0; i < n; ++i) {
        const uint16_t q = quantized_db[i];
        const uint8_t pan = (i < stereo_pan.size()) ? stereo_pan[i] : 128u;
        out.push_back(static_cast<uint8_t>(q & 0xFFu));
        out.push_back(static_cast<uint8_t>((q >> 8) & 0xFFu));
        out.push_back(pan);
        out.push_back(255u);
    }
    return out;
}

}  // namespace tonemap
