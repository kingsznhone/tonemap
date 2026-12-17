#include "tonemap/dsp.hpp"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace tonemap::dsp {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kMinLinearAmp = 1e-8f;  // -160 dBFS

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

/// Thread-safe cache of FFTW3 single-precision R2C plans keyed by fft_size.
/// fftwf_plan_* must be serialized; fftwf_execute_dft_r2c with new-array buffers is thread-safe.
class FftPlanCache {
public:
    static FftPlanCache& instance() {
        static FftPlanCache cache;
        return cache;
    }

    fftwf_plan get_plan(uint32_t fft_size) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = plans_.find(fft_size);
        if (it != plans_.end()) {
            return it->second;
        }
        float* tmp_in = fftwf_alloc_real(fft_size);
        fftwf_complex* tmp_out = fftwf_alloc_complex(fft_size / 2 + 1);
        fftwf_plan plan = fftwf_plan_dft_r2c_1d(
            static_cast<int>(fft_size), tmp_in, tmp_out, FFTW_ESTIMATE);
        fftwf_free(tmp_in);
        fftwf_free(tmp_out);
        plans_[fft_size] = plan;
        return plan;
    }

    ~FftPlanCache() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [_, plan] : plans_) {
            if (plan != nullptr) {
                fftwf_destroy_plan(plan);
            }
        }
    }

private:
    std::mutex mutex_;
    std::unordered_map<uint32_t, fftwf_plan> plans_;
};

/// Thread-local FFTW working buffers to avoid repeated allocations across columns.
struct ThreadFftBuffers {
    uint32_t fft_size = 0;
    float* in = nullptr;
    fftwf_complex* out = nullptr;

    ~ThreadFftBuffers() { release(); }

    void ensure(uint32_t n) {
        if (fft_size == n && in != nullptr && out != nullptr) return;
        release();
        fft_size = n;
        in = fftwf_alloc_real(n);
        out = fftwf_alloc_complex(n / 2 + 1);
    }

    void release() {
        if (in != nullptr) {
            fftwf_free(in);
            in = nullptr;
        }
        if (out != nullptr) {
            fftwf_free(out);
            out = nullptr;
        }
        fft_size = 0;
    }
};

ThreadFftBuffers& thread_buffers() {
    thread_local ThreadFftBuffers bufs;
    return bufs;
}

void execute_frame_db(
    const float* frame_samples,
    size_t available_samples,
    const WindowData& win,
    uint32_t fft_size,
    fftwf_plan plan,
    ThreadFftBuffers& bufs,
    float* out_db) {
    const uint32_t win_len = static_cast<uint32_t>(win.weights.size());
    const uint32_t bins = fft_size / 2 + 1;
    const size_t copy_len = std::min<size_t>(available_samples, win_len);

    for (size_t i = 0; i < copy_len; ++i) {
        bufs.in[i] = frame_samples[i] * win.weights[i];
    }
    if (copy_len < fft_size) {
        std::memset(bufs.in + copy_len, 0, (fft_size - copy_len) * sizeof(float));
    }

    fftwf_execute_dft_r2c(plan, bufs.in, bufs.out);

    const float inv_gc = static_cast<float>(1.0 / std::max(win.coherent_gain, 1e-12));
    const float inv_gc_two = 2.0f * inv_gc;

    // DC (k = 0)
    {
        const float re = bufs.out[0][0];
        const float im = bufs.out[0][1];
        const float amp = std::sqrt(re * re + im * im) * inv_gc;
        out_db[0] = 20.0f * std::log10(std::max(amp, kMinLinearAmp));
    }

    // Interior bins k in [1, bins - 2]
    for (uint32_t k = 1; k + 1 < bins; ++k) {
        const float re = bufs.out[k][0];
        const float im = bufs.out[k][1];
        const float amp = std::sqrt(re * re + im * im) * inv_gc_two;
        out_db[k] = 20.0f * std::log10(std::max(amp, kMinLinearAmp));
    }

    // Nyquist (k = bins - 1)
    if (bins > 1) {
        const uint32_t last = bins - 1;
        const float re = bufs.out[last][0];
        const float im = bufs.out[last][1];
        const float amp = std::sqrt(re * re + im * im) * inv_gc;
        out_db[last] = 20.0f * std::log10(std::max(amp, kMinLinearAmp));
    }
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

std::vector<float> compute_spectrum_db(
    const float* samples,
    size_t sample_count,
    const SpectrogramConfig& raw_config) {
    const SpectrogramConfig cfg = sanitize_config(raw_config);
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();

    const WindowData win = make_window(cfg.window_fn, cfg.window_size, cfg.kaiser_beta);
    fftwf_plan plan = FftPlanCache::instance().get_plan(fft_size);
    auto& bufs = thread_buffers();
    bufs.ensure(fft_size);

    std::vector<float> db(bins, kDbMin);
    execute_frame_db(samples, sample_count, win, fft_size, plan, bufs, db.data());
    return db;
}

std::vector<LodInfo> build_lod_pyramid(
    int64_t total_samples,
    uint32_t sample_rate,
    const SpectrogramConfig& raw_config) {
    const SpectrogramConfig cfg = sanitize_config(raw_config);
    const uint32_t sr = std::max(1u, sample_rate);
    const int64_t safe_samples = std::max<int64_t>(1, total_samples);

    // Finest hop_min and tile height depend on the active transform mode
    uint64_t hop_min = 64ULL;
    uint32_t tile_height = cfg.num_bins();
    FreqAxisMapping freq_axis = FreqAxisMapping::Linear;
    double freq_min_hz = 0.0;
    double freq_max_hz = static_cast<double>(sr) * 0.5;

    if (cfg.transform_mode == TransformMode::MultiRes) {
        const uint32_t base_win = (sr >= 80000u) ? 16384u : 8192u;
        const uint32_t short_win = base_win / 16u;
        const double hop_d = std::floor(static_cast<double>(short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        hop_min = std::max<uint64_t>(16ULL, static_cast<uint64_t>(hop_d));
        tile_height = base_win / 2u + 1u;
    } else if (cfg.transform_mode == TransformMode::Wavelet || cfg.transform_mode == TransformMode::Reassigned) {
        freq_axis = FreqAxisMapping::Log;
        freq_min_hz = 20.0;
        freq_max_hz = std::max(40.0, static_cast<double>(sr) * 0.49);
        const double octaves = std::log2(freq_max_hz / freq_min_hz);
        tile_height = static_cast<uint32_t>(std::clamp<int>(
            static_cast<int>(std::lround(octaves * static_cast<double>(cfg.wavelet_bins_per_octave))) + 1,
            64, 2048));
        // ~4 ms finest step at 75% overlap, finer at 87.5%/93.75%
        const double base_hop = static_cast<double>(sr) / 64.0;
        const double hop_d = std::floor(base_hop * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        hop_min = std::max<uint64_t>(32ULL, static_cast<uint64_t>(hop_d));
    } else {
        const double hop_min_d = std::floor(static_cast<double>(cfg.window_size) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
        hop_min = std::max<uint64_t>(16ULL, static_cast<uint64_t>(hop_min_d));
    }

    const uint64_t finest_cols = std::max<uint64_t>(
        1ULL, static_cast<uint64_t>((safe_samples + static_cast<int64_t>(hop_min) - 1) / static_cast<int64_t>(hop_min)));

    // Build levels from finest down to coarsest until total_columns <= 4 * kDefaultTileWidth (2048)
    std::vector<uint64_t> step_samples_desc;
    uint64_t step = hop_min;
    uint64_t cols = finest_cols;
    step_samples_desc.push_back(step);

    constexpr uint64_t kOverviewMaxCols = static_cast<uint64_t>(kDefaultTileWidth) * 4ULL;
    while (cols > kOverviewMaxCols && step_samples_desc.size() < 16) {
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

        LodInfo info{};
        info.lod = lod;
        info.tile_width = kDefaultTileWidth;
        info.tile_height = tile_height;
        info.num_tiles = std::max(1u, num_tiles);
        info.total_columns = total_cols;
        info.step_sec = static_cast<double>(s) / static_cast<double>(sr);
        info.freq_axis = freq_axis;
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

    if (cfg.transform_mode == TransformMode::MultiRes) {
        return detail::compute_tile_multires(decoder, cfg, info, generation_id, tile_x, is_cancelled);
    }
    if (cfg.transform_mode == TransformMode::Wavelet) {
        return detail::compute_tile_wavelet(decoder, cfg, info, generation_id, tile_x, is_cancelled);
    }
    if (cfg.transform_mode == TransformMode::Reassigned) {
        return detail::compute_tile_reassigned(decoder, cfg, info, generation_id, tile_x, is_cancelled);
    }

    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();
    const uint32_t win_len = cfg.window_size;
    const int64_t half_win = static_cast<int64_t>(win_len / 2);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) {
        return std::nullopt;
    }
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));

    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    // Peak max-pooling sub-frames for coarse LODs (docs/dsp-and-rendering.md §2.2)
    // When step_samples > window_size/2, sample up to kMaxSubFrames sub-positions per column
    // and take bin-wise max so transients/clicks are preserved even at LOD 0 overview.
    const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
    const int64_t hop_min = std::max<int64_t>(16, static_cast<int64_t>(hop_min_d));

    uint32_t sub_frames = 1;
    if (step_samples > 2 * hop_min) {
        const int64_t ratio = step_samples / std::max<int64_t>(hop_min, static_cast<int64_t>(win_len / 2));
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, 6));
    }

    // Batch-read all PCM samples needed for this entire tile in one call to AudioDecoder
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1) * step_samples +
        (sub_frames > 1 ? step_samples : 0);
    const int64_t read_start = first_center - half_win;
    const int64_t read_end = last_center + static_cast<int64_t>(win_len) - half_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));

    if (is_cancelled && is_cancelled()) {
        return std::nullopt;
    }

    std::vector<float> pcm;
    decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);

    const WindowData win = make_window(cfg.window_fn, win_len, cfg.kaiser_beta);
    fftwf_plan plan = FftPlanCache::instance().get_plan(fft_size);
    auto& bufs = thread_buffers();
    bufs.ensure(fft_size);

    RenderedTile tile;
    tile.header.generation_id = generation_id;
    tile.header.width = width;
    tile.header.height = bins;
    tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    tile.header.step_sec = info.step_sec;
    tile.quantized_db.resize(static_cast<size_t>(width) * static_cast<size_t>(bins));

    std::vector<float> col_db(bins, kDbMin);
    std::vector<float> sub_db(bins, kDbMin);

    for (uint32_t x = 0; x < width; ++x) {
        // Poll cancellation every 16 columns per docs/protocol.md §3
        if ((x & 15u) == 0u && is_cancelled && is_cancelled()) {
            return std::nullopt;
        }

        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        if (sub_frames == 1) {
            const int64_t sample_pos = col_center - half_win;
            const size_t offset = static_cast<size_t>(std::max<int64_t>(0, sample_pos - read_start));
            const size_t avail = offset < pcm.size() ? (pcm.size() - offset) : 0;
            execute_frame_db(pcm.data() + offset, avail, win, fft_size, plan, bufs, col_db.data());
        } else {
            std::fill(col_db.begin(), col_db.end(), kDbMin);
            for (uint32_t s = 0; s < sub_frames; ++s) {
                const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                const int64_t sample_pos = sub_center - half_win;
                const size_t offset = static_cast<size_t>(std::max<int64_t>(0, sample_pos - read_start));
                const size_t avail = offset < pcm.size() ? (pcm.size() - offset) : 0;
                execute_frame_db(pcm.data() + offset, avail, win, fft_size, plan, bufs, sub_db.data());
                for (uint32_t k = 0; k < bins; ++k) {
                    if (sub_db[k] > col_db[k]) {
                        col_db[k] = sub_db[k];
                    }
                }
            }
        }

        // Store row-major: y * width + x (y = 0 is 0 Hz, y = bins - 1 is Nyquist)
        for (uint32_t y = 0; y < bins; ++y) {
            tile.quantized_db[static_cast<size_t>(y) * width + x] = encode_db(col_db[y]);
        }
    }

    return tile;
}

}  // namespace tonemap::dsp
