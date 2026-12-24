#include "tonemap/dsp.hpp"
#include "dsp/dsp_internal.hpp"
#include "vulkan/vulkan_compute.hpp"

#include <algorithm>
#include <cmath>

namespace tonemap::dsp {

namespace {

using detail::kTwoPi;

double bessel_i0(double x) noexcept {
    // Series expansion for modified Bessel function I0(x), accurate to < 1e-15 for x <= 25
    double sum = 1.0;
    double term = 1.0;
    const double half_x = 0.5 * x;
    const double half_x_sq = half_x * half_x;
    for (int k = 1; k <= 50; ++k) {
        term *= half_x_sq / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-16 * sum) {
            break;
        }
    }
    return sum;
}

}  // namespace

WindowData make_window(WindowFunction fn, uint32_t window_size, float kaiser_beta) {
    WindowData wd;
    wd.weights.resize(window_size);
    if (window_size == 0) {
        wd.coherent_gain = 1.0;
        return wd;
    }
    if (window_size == 1) {
        wd.weights[0] = 1.0f;
        wd.coherent_gain = 1.0;
        return wd;
    }

    // Periodic window (denominator = N) is standard for STFT spectral analysis
    const double denom = static_cast<double>(window_size);
    const double denom_sym = static_cast<double>(window_size - 1);
    const double i0_beta = (fn == WindowFunction::Kaiser) ? bessel_i0(static_cast<double>(kaiser_beta)) : 1.0;

    double sum = 0.0;
    for (uint32_t n = 0; n < window_size; ++n) {
        double w = 1.0;
        const double phase = kTwoPi * static_cast<double>(n) / denom;
        switch (fn) {
            case WindowFunction::Hann:
                w = 0.5 * (1.0 - std::cos(phase));
                break;
            case WindowFunction::Hamming:
                w = 0.54 - 0.46 * std::cos(phase);
                break;
            case WindowFunction::BlackmanHarris:
                w = 0.35875
                    - 0.48829 * std::cos(phase)
                    + 0.14128 * std::cos(2.0 * phase)
                    - 0.01168 * std::cos(3.0 * phase);
                break;
            case WindowFunction::Kaiser: {
                const double r = (2.0 * static_cast<double>(n) / denom_sym) - 1.0;
                const double arg = std::max(0.0, 1.0 - r * r);
                w = bessel_i0(static_cast<double>(kaiser_beta) * std::sqrt(arg)) / i0_beta;
                break;
            }
            case WindowFunction::FlatTop:
                // ISO 18431-2 5-term flat-top window
                w = 0.21557895
                    - 0.41663158 * std::cos(phase)
                    + 0.277263158 * std::cos(2.0 * phase)
                    - 0.083578947 * std::cos(3.0 * phase)
                    + 0.006947368 * std::cos(4.0 * phase);
                break;
        }
        wd.weights[n] = static_cast<float>(w);
        sum += w;
    }

    wd.coherent_gain = sum;
    return wd;
}

namespace {

const WindowData& get_cached_window(WindowFunction fn, uint32_t window_size, float kaiser_beta) {
    struct CachedWindowEntry {
        bool valid = false;
        WindowFunction fn = WindowFunction::Hann;
        uint32_t window_size = 0;
        float kaiser_beta = 0.0f;
        WindowData data;
    };
    thread_local CachedWindowEntry cache;
    if (!cache.valid ||
        cache.fn != fn ||
        cache.window_size != window_size ||
        (fn == WindowFunction::Kaiser && cache.kaiser_beta != kaiser_beta)) {
        cache.data = make_window(fn, window_size, kaiser_beta);
        cache.fn = fn;
        cache.window_size = window_size;
        cache.kaiser_beta = kaiser_beta;
        cache.valid = true;
    }
    return cache.data;
}

}  // namespace

std::vector<float> compute_spectrum_db(
    const float* samples,
    size_t sample_count,
    const SpectrogramConfig& raw_config) {
    const SpectrogramConfig cfg = sanitize_config(raw_config);
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();

    const WindowData& win = get_cached_window(cfg.window_fn, cfg.window_size, cfg.kaiser_beta);
    const detail::FftR2cPlan* plan = detail::FftPlanCache::instance().get_r2c(fft_size);
    auto& bufs = detail::thread_fft_buffers();
    bufs.ensure(fft_size);

    std::vector<float> db(bins, kDbMin);
    detail::execute_frame_db(samples, sample_count, win, fft_size, plan, bufs, db.data());
    return db;
}

StereoRtaSpectra compute_stereo_rta_spectra(
    const float* left_samples,
    const float* right_samples,
    size_t sample_count,
    const SpectrogramConfig& raw_config) {
    const SpectrogramConfig cfg = sanitize_config(raw_config);
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();

    const WindowData& win = get_cached_window(cfg.window_fn, cfg.window_size, cfg.kaiser_beta);
    const detail::FftR2cPlan* plan = detail::FftPlanCache::instance().get_r2c(fft_size);
    auto& bufs = detail::thread_fft_buffers();
    bufs.ensure(fft_size);

    const uint32_t win_len = static_cast<uint32_t>(win.weights.size());
    const size_t copy_len = std::min<size_t>(sample_count, win_len);

    // 1. Left channel R2C FFT
    for (size_t i = 0; i < copy_len; ++i) {
        bufs.in[i] = left_samples[i] * win.weights[i];
    }
    if (copy_len < fft_size) {
        std::memset(bufs.in + copy_len, 0, (fft_size - copy_len) * sizeof(float));
    }
    plan->execute(bufs);
    std::vector<std::array<float, 2>> spec_l(bins);
    std::memcpy(spec_l.data(), bufs.out, static_cast<size_t>(bins) * sizeof(std::array<float, 2>));

    // 2. Right channel R2C FFT
    for (size_t i = 0; i < copy_len; ++i) {
        bufs.in[i] = right_samples[i] * win.weights[i];
    }
    if (copy_len < fft_size) {
        std::memset(bufs.in + copy_len, 0, (fft_size - copy_len) * sizeof(float));
    }
    plan->execute(bufs);

    StereoRtaSpectra out;
    out.mid_db.resize(bins, kDbMin);
    out.side_db.resize(bins, kDbMin);
    out.left_db.resize(bins, kDbMin);
    out.right_db.resize(bins, kDbMin);
    out.corr.resize(bins, 0.0f);

    std::vector<double> pref_ll(static_cast<size_t>(bins) + 1u, 0.0);
    std::vector<double> pref_rr(static_cast<size_t>(bins) + 1u, 0.0);
    std::vector<double> pref_re_lr(static_cast<size_t>(bins) + 1u, 0.0);

    for (uint32_t k = 0; k < bins; ++k) {
        const float l_re = spec_l[k][0];
        const float l_im = spec_l[k][1];
        const float r_re = bufs.out[k][0];
        const float r_im = bufs.out[k][1];
        const float m_re = 0.5f * (l_re + r_re);
        const float m_im = 0.5f * (l_im + r_im);
        const float s_re = 0.5f * (l_re - r_re);
        const float s_im = 0.5f * (l_im - r_im);

        const float ll = l_re * l_re + l_im * l_im;
        const float rr = r_re * r_re + r_im * r_im;
        const float mm = m_re * m_re + m_im * m_im;
        const float ss = s_re * s_re + s_im * s_im;

        out.left_db[k] = ll;
        out.right_db[k] = rr;
        out.mid_db[k] = mm;
        out.side_db[k] = ss;

        pref_ll[k + 1] = pref_ll[k] + static_cast<double>(ll);
        pref_rr[k + 1] = pref_rr[k] + static_cast<double>(rr);
        pref_re_lr[k + 1] = pref_re_lr[k] + (static_cast<double>(l_re) * r_re + static_cast<double>(l_im) * r_im);
    }

    // Vectorized 8-wide AVX2+FMA power -> dBFS conversion across all 4 stereo RTA curves
    detail::fft_power_to_db_inplace(out.left_db.data(), bins, win.coherent_gain);
    detail::fft_power_to_db_inplace(out.right_db.data(), bins, win.coherent_gain);
    detail::fft_power_to_db_inplace(out.mid_db.data(), bins, win.coherent_gain);
    detail::fft_power_to_db_inplace(out.side_db.data(), bins, win.coherent_gain);

    // Per-bin real cross-spectral correlation aggregated over a fractional-octave neighborhood
    // (3 bins at low frequencies, widening to ~+/- 1/18 oct at high frequencies for noise stability).
    for (uint32_t k = 0; k < bins; ++k) {
        const uint32_t half_w = std::max<uint32_t>(1u, k / 24u);
        const uint32_t lo = (k > half_w) ? (k - half_w) : 0u;
        const uint32_t hi = std::min<uint32_t>(bins - 1u, k + half_w);
        const double s_ll = pref_ll[hi + 1] - pref_ll[lo];
        const double s_rr = pref_rr[hi + 1] - pref_rr[lo];
        const double s_lr = pref_re_lr[hi + 1] - pref_re_lr[lo];
        const double denom = std::sqrt(s_ll * s_rr);
        if (denom > 1e-12) {
            out.corr[k] = static_cast<float>(std::clamp(s_lr / denom, -1.0, 1.0));
        } else {
            out.corr[k] = 0.0f;
        }
    }

    return out;
}

std::vector<LodInfo> build_lod_pyramid(
    int64_t total_samples,
    uint32_t sample_rate,
    const SpectrogramConfig& raw_config) {
    const SpectrogramConfig cfg = sanitize_config(raw_config);
    const uint32_t sr = std::max(1u, sample_rate);
    const int64_t safe_samples = std::max<int64_t>(1, total_samples);

    const bool is_stft_family =
        (cfg.transform_mode == TransformMode::Stft || cfg.transform_mode == TransformMode::MultiRes);
    const bool use_adaptive = is_stft_family && cfg.adaptive_window;

    // Reference logical CSS viewport width used to map each LOD's step_sec into an equivalent
    // visible time span for Per-LOD adaptive window selection (matches TileManager CSS-px LOD selection
    // so 100%, 150%, and 200% DPI monitors trigger adaptive tiers at the exact same visible span).
    constexpr double kAdaptiveRefViewportCols = 1200.0;
    constexpr double kAdaptiveTargetFinestSpanSec = 0.25;

    // Finest hop_min and tile height depend on the active transform mode
    uint64_t hop_min = 64ULL;
    const bool stft_mel_default = is_stft_family && (cfg.num_bins() > kMaxNativeLinearBins);
    uint32_t tile_height = stft_mel_default ? kCompactMelTileRows : cfg.num_bins();
    FreqAxisMapping freq_axis = stft_mel_default ? FreqAxisMapping::Mel : FreqAxisMapping::Linear;
    double freq_min_hz = 0.0;
    double freq_max_hz = static_cast<double>(sr) * 0.5;

    if (cfg.transform_mode == TransformMode::MultiRes) {
        if (use_adaptive) {
            const uint32_t finest_win = adaptive_stft_window_size(sr, 0.1, cfg.adaptive_bias);
            const uint32_t finest_short = std::max<uint32_t>(finest_win / 2u, 64u);
            const uint64_t win_hop = std::max<uint64_t>(
                8ULL, static_cast<uint64_t>(std::floor(static_cast<double>(finest_short) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
            const uint64_t zoom_hop = std::max<uint64_t>(
                1ULL, static_cast<uint64_t>(std::floor(static_cast<double>(sr) * (kAdaptiveTargetFinestSpanSec / kAdaptiveRefViewportCols))));
            hop_min = std::min(win_hop, zoom_hop);
        } else {
            const auto plan = detail::plan_multires_bands(cfg);
            const double hop_d = std::floor(static_cast<double>(plan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
            hop_min = std::max<uint64_t>(8ULL, static_cast<uint64_t>(hop_d));
            tile_height = plan.tile_height;
            freq_axis = plan.use_mel_tile ? FreqAxisMapping::Mel : FreqAxisMapping::Linear;
        }
    } else if (cfg.transform_mode == TransformMode::Wavelet || cfg.transform_mode == TransformMode::Reassigned) {
        freq_axis = FreqAxisMapping::Log;
        freq_min_hz = 20.0;
        freq_max_hz = std::max(40.0, static_cast<double>(sr) * 0.49);
        const double octaves = std::log2(freq_max_hz / freq_min_hz);
        tile_height = static_cast<uint32_t>(std::clamp<int>(
            static_cast<int>(std::lround(octaves * static_cast<double>(cfg.wavelet_bins_per_octave))) + 1,
            64, 2048));
        // ~0.24 ms finest step at default 75% overlap (zooms cleanly to LOD 8-9 for ultrasonic transients,
        // matching Adaptive STFT close-zoom granularity; coarser at 50%, finer down to ~0.12 ms at 93.75%).
        const double base_hop = static_cast<double>(sr) / 1024.0;
        const double hop_d = std::floor(base_hop * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        const uint64_t min_floor = std::max<uint64_t>(
            4ULL, static_cast<uint64_t>(std::floor(static_cast<double>(sr) * 0.00012)));
        hop_min = std::max<uint64_t>(min_floor, static_cast<uint64_t>(hop_d));
    } else {
        if (use_adaptive) {
            const uint32_t finest_win = adaptive_stft_window_size(sr, 0.1, cfg.adaptive_bias);
            const uint64_t win_hop = std::max<uint64_t>(
                8ULL, static_cast<uint64_t>(std::floor(static_cast<double>(finest_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
            const uint64_t zoom_hop = std::max<uint64_t>(
                1ULL, static_cast<uint64_t>(std::floor(static_cast<double>(sr) * (kAdaptiveTargetFinestSpanSec / kAdaptiveRefViewportCols))));
            hop_min = std::min(win_hop, zoom_hop);
        } else {
            const double hop_min_d = std::floor(static_cast<double>(cfg.window_size) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
            hop_min = std::max<uint64_t>(8ULL, static_cast<uint64_t>(hop_min_d));
        }
    }

    const uint64_t finest_cols = std::max<uint64_t>(
        1ULL, static_cast<uint64_t>((safe_samples + static_cast<int64_t>(hop_min) - 1) / static_cast<int64_t>(hop_min)));

    // Build levels from finest down to coarsest until total_columns <= 4 * kDefaultTileWidth (2048)
    std::vector<uint64_t> step_samples_desc;
    uint64_t step = hop_min;
    uint64_t cols = finest_cols;
    step_samples_desc.push_back(step);

    constexpr uint64_t kOverviewMaxCols = static_cast<uint64_t>(kDefaultTileWidth) * 4ULL;
    while (cols > kOverviewMaxCols && step_samples_desc.size() < 28) {
        step *= 2ULL;
        cols = std::max<uint64_t>(
            1ULL, static_cast<uint64_t>((safe_samples + static_cast<int64_t>(step) - 1) / static_cast<int64_t>(step)));
        step_samples_desc.push_back(step);
    }

    // Reverse so LOD 0 is coarsest overview and LOD_max is finest resolution
    std::reverse(step_samples_desc.begin(), step_samples_desc.end());

    std::vector<LodInfo> levels;
    levels.reserve(step_samples_desc.size());

    for (uint32_t lod = 0; lod < static_cast<uint32_t>(step_samples_desc.size()); ++lod) {
        const uint64_t s = step_samples_desc[lod];
        const uint64_t total_cols = std::max<uint64_t>(
            1ULL, static_cast<uint64_t>((safe_samples + static_cast<int64_t>(s) - 1) / static_cast<int64_t>(s)));
        const uint32_t num_tiles = static_cast<uint32_t>((total_cols + kDefaultTileWidth - 1) / kDefaultTileWidth);
        const double step_sec = static_cast<double>(s) / static_cast<double>(sr);

        uint32_t lod_window_size = is_stft_family ? cfg.window_size : 0u;
        uint32_t lod_tile_height = tile_height;
        FreqAxisMapping lod_freq_axis = freq_axis;
        if (use_adaptive) {
            const double span_sec = step_sec * kAdaptiveRefViewportCols;
            SpectrogramConfig lod_cfg = cfg;
            lod_cfg.window_size = adaptive_stft_window_size(sr, span_sec, cfg.adaptive_bias);
            lod_cfg = sanitize_config(lod_cfg);
            lod_window_size = lod_cfg.window_size;
            if (cfg.transform_mode == TransformMode::MultiRes) {
                const auto plan = detail::plan_multires_bands(lod_cfg);
                lod_tile_height = plan.tile_height;
                lod_freq_axis = plan.use_mel_tile ? FreqAxisMapping::Mel : FreqAxisMapping::Linear;
            } else {
                const bool use_mel = (lod_cfg.num_bins() > kMaxNativeLinearBins);
                lod_tile_height = use_mel ? kCompactMelTileRows : lod_cfg.num_bins();
                lod_freq_axis = use_mel ? FreqAxisMapping::Mel : FreqAxisMapping::Linear;
            }
        }

        LodInfo info{};
        info.lod = lod;
        info.tile_width = kDefaultTileWidth;
        info.tile_height = lod_tile_height;
        info.num_tiles = std::max(1u, num_tiles);
        info.total_columns = total_cols;
        info.step_sec = step_sec;
        info.window_size = lod_window_size;
        info.freq_axis = lod_freq_axis;
        info.freq_min_hz = freq_min_hz;
        info.freq_max_hz = freq_max_hz;
        levels.push_back(info);
    }

    return levels;
}

std::optional<RenderedTile> compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& raw_config,
    const std::vector<LodInfo>& lod_levels,
    uint32_t generation_id,
    uint32_t lod,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled) {
    if (lod >= lod_levels.size()) {
        return std::nullopt;
    }

    const LodInfo& info = lod_levels[lod];
    if (tile_x >= info.num_tiles) {
        return std::nullopt;
    }

    const SpectrogramConfig cfg = sanitize_config(raw_config);

    // Stereo Pan color mode: fuse Left and Right channels seamlessly across ALL 4 transform modes!
    if (cfg.channel_mode == ChannelMode::StereoPan) {
        SpectrogramConfig left_cfg = cfg;
        left_cfg.channel_mode = (decoder.channels() >= 2u) ? ChannelMode::Left : ChannelMode::MonoMix;
        auto tile_l = compute_tile(decoder, left_cfg, lod_levels, generation_id, lod, tile_x, is_cancelled);
        if (!tile_l.has_value()) return std::nullopt;

        if (decoder.channels() < 2u) {
            tile_l->stereo_pan.assign(tile_l->quantized_db.size(), 128u);
            return tile_l;
        }

        SpectrogramConfig right_cfg = cfg;
        right_cfg.channel_mode = ChannelMode::Right;
        auto tile_r = compute_tile(decoder, right_cfg, lod_levels, generation_id, lod, tile_x, is_cancelled);
        if (!tile_r.has_value()) return std::nullopt;

        const size_t n = std::min(tile_l->quantized_db.size(), tile_r->quantized_db.size());
        tile_l->stereo_pan.resize(n, 128u);
        for (size_t i = 0; i < n; ++i) {
            const float db_l = decode_db(tile_l->quantized_db[i]);
            const float db_r = decode_db(tile_r->quantized_db[i]);
            const double p_l = std::pow(10.0, static_cast<double>(db_l) * 0.1);
            const double p_r = std::pow(10.0, static_cast<double>(db_r) * 0.1);
            const double p_sum = p_l + p_r;
            const float db_avg = static_cast<float>(10.0 * std::log10(std::max(0.5 * p_sum, 1e-16)));
            tile_l->quantized_db[i] = encode_db(db_avg);

            // Pan in [-1, +1] (-1 = hard Left, 0 = Center, +1 = hard Right)
            const double pan = (p_sum > 1e-15) ? ((p_r - p_l) / p_sum) : 0.0;
            const int pan_q = static_cast<int>(std::lround((pan * 0.5 + 0.5) * 255.0));
            tile_l->stereo_pan[i] = static_cast<uint8_t>(std::clamp(pan_q, 0, 255));
        }
        return tile_l;
    }

    SpectrogramConfig eff_cfg = cfg;
    if ((eff_cfg.transform_mode == TransformMode::Stft || eff_cfg.transform_mode == TransformMode::MultiRes) &&
        info.window_size > 0u) {
        eff_cfg.window_size = info.window_size;
        eff_cfg = sanitize_config(eff_cfg);
    }

    // Try auto-probed Vulkan Compute backend (Discrete GPU -> Integrated GPU), falling back to CPU FFT
    {
        RenderedTile vk_tile;
        const auto vk_res = vk::try_compute_tile(
            decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, vk_tile);
        if (vk_res == vk::DispatchResult::Rendered) {
            return vk_tile;
        }
        if (vk_res == vk::DispatchResult::Cancelled) {
            return std::nullopt;
        }
    }

    if (eff_cfg.transform_mode == TransformMode::MultiRes) {
        return detail::compute_tile_multires(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled);
    }
    if (eff_cfg.transform_mode == TransformMode::Wavelet) {
        return detail::compute_tile_morlet(
            decoder, eff_cfg, info, generation_id, tile_x, eff_cfg.reassigned_2d, eff_cfg.reassigned_2d, is_cancelled);
    }
    if (eff_cfg.transform_mode == TransformMode::Reassigned) {
        return detail::compute_tile_morlet(
            decoder, eff_cfg, info, generation_id, tile_x, true, eff_cfg.reassigned_2d, is_cancelled);
    }
    if (eff_cfg.reassigned_2d) {
        return detail::compute_tile_stft_reassigned(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled);
    }
    return detail::compute_tile_stft(decoder, eff_cfg, info, generation_id, tile_x, is_cancelled);
}

ComputeBackendInfo compute_backend_info() {
    if (!vk::is_enabled()) {
        return ComputeBackendInfo{
            ComputeBackendKind::Cpu,
            std::string("CPU (") + detail::cpu_fft_backend_name() + ")",
            "",
        };
    }
    auto info = vk::backend_info();
    if (info.kind == ComputeBackendKind::Cpu) {
        info.device_name = std::string("CPU (") + detail::cpu_fft_backend_name() + ")";
    }
    return info;
}

void set_gpu_compute_enabled(bool enabled) noexcept {
    vk::set_enabled(enabled);
}

bool is_gpu_compute_enabled() noexcept {
    return vk::is_enabled();
}

void prewarm_cpu_plans() {
    (void)detail::FftPlanCache::instance().get_r2c(4096u);
    (void)detail::FftPlanCache::instance().get_r2c(8192u);
}

}  // namespace tonemap::dsp
