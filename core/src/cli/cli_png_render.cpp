#include "cli/cli_png_render.hpp"
#include "tonemap/dsp.hpp"

#include <png.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace tonemap::cli {

namespace {

struct ColorStop {
    double t;
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

using Lut256 = std::array<std::array<uint8_t, 3>, 256>;

Lut256 build_lut(const std::vector<ColorStop>& stops) {
    Lut256 lut{};
    for (size_t i = 0; i < 256; ++i) {
        const double t = static_cast<double>(i) / 255.0;
        ColorStop s0 = stops.front();
        ColorStop s1 = stops.back();
        for (size_t j = 0; j + 1 < stops.size(); ++j) {
            if (t >= stops[j].t && t <= stops[j + 1].t) {
                s0 = stops[j];
                s1 = stops[j + 1];
                break;
            }
        }
        const double span = std::max(1e-6, s1.t - s0.t);
        const double u = std::clamp((t - s0.t) / span, 0.0, 1.0);
        lut[i][0] = static_cast<uint8_t>(std::lround(s0.r + (s1.r - s0.r) * u));
        lut[i][1] = static_cast<uint8_t>(std::lround(s0.g + (s1.g - s0.g) * u));
        lut[i][2] = static_cast<uint8_t>(std::lround(s0.b + (s1.b - s0.b) * u));
    }
    return lut;
}

Lut256 make_palette(const std::string& name) {
    if (name == "magma") {
        return build_lut({
            {0.0, 0, 0, 4}, {0.14, 24, 15, 61}, {0.29, 68, 15, 118},
            {0.43, 114, 31, 129}, {0.57, 158, 47, 127}, {0.71, 205, 64, 113},
            {0.86, 241, 96, 93}, {0.94, 253, 154, 106}, {1.0, 252, 253, 191},
        });
    }
    if (name == "plasma") {
        return build_lut({
            {0.0, 13, 8, 135}, {0.14, 70, 3, 159}, {0.29, 114, 1, 168},
            {0.43, 156, 23, 158}, {0.57, 189, 55, 134}, {0.71, 216, 87, 107},
            {0.86, 237, 121, 83}, {0.94, 251, 159, 58}, {1.0, 240, 249, 33},
        });
    }
    if (name == "rx_classic" || name == "rx") {
        return build_lut({
            {0.0, 4, 6, 14}, {0.16, 14, 18, 52}, {0.32, 48, 22, 92},
            {0.48, 114, 28, 110}, {0.64, 184, 52, 54}, {0.78, 236, 110, 22},
            {0.90, 252, 184, 48}, {0.97, 255, 236, 160}, {1.0, 255, 255, 245},
        });
    }
    if (name == "viridis") {
        return build_lut({
            {0.0, 68, 1, 84}, {0.17, 72, 40, 120}, {0.33, 62, 74, 137},
            {0.50, 49, 104, 142}, {0.67, 38, 130, 142}, {0.83, 53, 183, 121},
            {0.93, 144, 215, 67}, {1.0, 253, 231, 37},
        });
    }
    if (name == "turbo") {
        return build_lut({
            {0.0, 48, 18, 59}, {0.10, 67, 79, 188}, {0.20, 70, 145, 254},
            {0.30, 27, 208, 213}, {0.40, 49, 237, 148}, {0.50, 138, 254, 79},
            {0.60, 216, 230, 50}, {0.70, 253, 174, 53}, {0.80, 246, 107, 24},
            {0.90, 212, 49, 5}, {1.0, 122, 4, 3},
        });
    }
    if (name == "ice") {
        return build_lut({
            {0.0, 2, 4, 12}, {0.16, 8, 20, 52}, {0.32, 12, 48, 102},
            {0.48, 14, 92, 158}, {0.64, 18, 148, 206}, {0.78, 56, 204, 238},
            {0.90, 152, 238, 252}, {1.0, 244, 252, 255},
        });
    }
    if (name == "sox") {
        return build_lut({
            {0.0, 0, 0, 0}, {0.18, 24, 0, 72}, {0.36, 96, 0, 136},
            {0.54, 180, 18, 92}, {0.72, 232, 82, 18}, {0.88, 252, 196, 24},
            {1.0, 255, 255, 255},
        });
    }
    if (name == "grayscale" || name == "gray") {
        return build_lut({{0.0, 0, 0, 0}, {1.0, 255, 255, 255}});
    }
    // Default: inferno
    return build_lut({
        {0.0, 0, 0, 4}, {0.14, 27, 12, 65}, {0.29, 74, 12, 107},
        {0.43, 120, 28, 109}, {0.57, 165, 44, 96}, {0.71, 207, 68, 70},
        {0.86, 237, 105, 37}, {0.94, 251, 155, 6}, {1.0, 252, 255, 164},
    });
}

inline double hz_to_mel(double hz) noexcept {
    return 2595.0 * std::log10(1.0 + hz / 700.0);
}

inline double mel_to_hz(double mel) noexcept {
    return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0);
}

inline double y_norm_to_hz(double v, double fmin, double fmax, FreqScale scale) noexcept {
    // v in [0, 1], 0 = bottom (fmin), 1 = top (fmax)
    if (scale == FreqScale::Log) {
        const double lo = std::max(20.0, fmin);
        const double hi = std::max(lo + 1.0, fmax);
        return lo * std::pow(hi / lo, v);
    }
    if (scale == FreqScale::Mel) {
        const double m0 = hz_to_mel(fmin);
        const double m1 = hz_to_mel(fmax);
        return mel_to_hz(m0 + v * (m1 - m0));
    }
    return fmin + v * (fmax - fmin);
}

struct DecodedTile {
    uint32_t width = 0;
    uint32_t height = 0;
    double start_sec = 0.0;
    double step_sec = 0.0;
    bool is_stereo = false;
    std::vector<uint8_t> payload;  // raw bytes starting after 32-byte header

    double end_sec() const noexcept {
        return start_sec + static_cast<double>(width) * step_sec;
    }

    float db_at(uint32_t x, uint32_t y) const noexcept {
        const size_t idx = static_cast<size_t>(y) * width + x;
        if (is_stereo) {
            const uint16_t lo = payload[idx * 4 + 0];
            const uint16_t hi = payload[idx * 4 + 1];
            return decode_db(static_cast<uint16_t>(lo | (hi << 8)));
        }
        const uint16_t lo = payload[idx * 2 + 0];
        const uint16_t hi = payload[idx * 2 + 1];
        return decode_db(static_cast<uint16_t>(lo | (hi << 8)));
    }

    float pan_at(uint32_t x, uint32_t y) const noexcept {
        if (!is_stereo) return 0.0f;
        const size_t idx = static_cast<size_t>(y) * width + x;
        return (static_cast<float>(payload[idx * 4 + 2]) / 255.0f) * 2.0f - 1.0f;
    }
};

bool parse_tile_bytes(const std::vector<uint8_t>& raw, DecodedTile& out) {
    if (raw.size() < 32) return false;
    const bool is_tmt1 = (raw[0] == 'T' && raw[1] == 'M' && raw[2] == 'T' && raw[3] == '1');
    const bool is_tmt2 = (raw[0] == 'T' && raw[1] == 'M' && raw[2] == 'T' && raw[3] == '2');
    if (!is_tmt1 && !is_tmt2) return false;
    out.is_stereo = is_tmt2;
    std::memcpy(&out.width, raw.data() + 8, 4);
    std::memcpy(&out.height, raw.data() + 12, 4);
    std::memcpy(&out.start_sec, raw.data() + 16, 8);
    std::memcpy(&out.step_sec, raw.data() + 24, 8);
    const size_t bpp = is_tmt2 ? 4u : 2u;
    const size_t expected = 32u + static_cast<size_t>(out.width) * out.height * bpp;
    if (raw.size() < expected || out.width == 0 || out.height == 0) return false;
    out.payload.assign(raw.begin() + 32, raw.begin() + static_cast<std::ptrdiff_t>(expected));
    return true;
}

// --- libpng 1.6 simplified API RGB24 encoder (zero setjmp, UTF-8 / Unicode path safe) ---
bool write_png_rgb24(
    const std::filesystem::path& out_path,
    uint32_t width,
    uint32_t height,
    const std::vector<uint8_t>& rgb,
    uint64_t& bytes_written,
    std::string& err) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = width;
    image.height = height;
    image.format = PNG_FORMAT_RGB;

    const png_int_32 row_stride = static_cast<png_int_32>(width * 3u);
    png_alloc_size_t encoded_size = 0;
    if (!png_image_write_to_memory(&image, nullptr, &encoded_size, 0, rgb.data(), row_stride, nullptr) ||
        encoded_size == 0) {
        err = image.message[0] ? std::string(image.message) : std::string("libpng size query failed");
        png_image_free(&image);
        return false;
    }

    std::vector<uint8_t> png_buf(static_cast<size_t>(encoded_size));
    if (!png_image_write_to_memory(&image, png_buf.data(), &encoded_size, 0, rgb.data(), row_stride, nullptr)) {
        err = image.message[0] ? std::string(image.message) : std::string("libpng encode failed");
        png_image_free(&image);
        return false;
    }
    png_image_free(&image);

    if (out_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        err = "Failed to open output PNG file for writing";
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(png_buf.data()), static_cast<std::streamsize>(encoded_size));
    if (!ofs.good()) {
        err = "Failed while writing PNG file";
        return false;
    }
    bytes_written = static_cast<uint64_t>(encoded_size);
    return true;
}

struct ScopedGpuComputeToggle {
    bool prev_enabled = true;
    bool active = false;

    explicit ScopedGpuComputeToggle(bool disable_gpu) noexcept
        : prev_enabled(tonemap::dsp::is_gpu_compute_enabled()), active(disable_gpu) {
        if (active) {
            tonemap::dsp::set_gpu_compute_enabled(false);
        }
    }

    ~ScopedGpuComputeToggle() {
        if (active) {
            tonemap::dsp::set_gpu_compute_enabled(prev_enabled);
        }
    }

    ScopedGpuComputeToggle(const ScopedGpuComputeToggle&) = delete;
    ScopedGpuComputeToggle& operator=(const ScopedGpuComputeToggle&) = delete;
};

uint32_t resolve_default_stream_index(const AudioDocumentMeta& meta) noexcept {
    if (meta.streams.empty()) return 0u;
    if (meta.streams.size() == 1u) return meta.streams[0].index;

    // AudioDocumentMeta's top-level fields reflect FFmpeg's selected default stream
    // (av_find_best_stream); match against meta.streams instead of blindly overriding
    // with streams[0], which may be a secondary/commentary track.
    for (const auto& s : meta.streams) {
        if (s.codec == meta.codec &&
            s.sample_rate == meta.sample_rate &&
            s.channels == meta.channels &&
            s.bit_depth == meta.bit_depth &&
            s.is_float_pcm == meta.is_float_pcm &&
            s.bitrate == meta.bitrate) {
            return s.index;
        }
    }
    for (const auto& s : meta.streams) {
        if (s.codec == meta.codec &&
            s.sample_rate == meta.sample_rate &&
            s.channels == meta.channels) {
            return s.index;
        }
    }
    return meta.streams[0].index;
}

}  // namespace

RenderSummary render_spectrogram_png(Engine& engine, const RenderOptions& opts) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    RenderSummary summary{};

    if (!std::isfinite(opts.floor_db) || !std::isfinite(opts.ceiling_db) || opts.floor_db >= opts.ceiling_db) {
        summary.error = "Invalid dynamic range: floor_db must be finite and less than ceiling_db";
        return summary;
    }
    if (!std::isfinite(opts.gamma) || opts.gamma <= 0.0) {
        summary.error = "Invalid gamma: must be finite and greater than 0";
        return summary;
    }

    std::string err;
    auto meta = engine.open_document(opts.input_path, &err, false);
    if (!meta.has_value()) {
        summary.error = err.empty() ? "Failed to open audio file" : err;
        return summary;
    }

    ScopedGpuComputeToggle gpu_guard(opts.force_cpu);

    SpectrogramConfig cfg{};
    cfg.stream_index = resolve_default_stream_index(*meta);
    cfg.channel_mode = opts.channel_mode;
    cfg.transform_mode = opts.transform_mode;
    cfg.window_size = opts.window_size > 0 ? opts.window_size : default_stft_window_size(meta->sample_rate);
    cfg.zero_pad_factor = opts.zero_pad_factor;
    cfg.adaptive_window = opts.adaptive_window;
    cfg.adaptive_bias = opts.adaptive_bias;
    cfg.reassigned_2d = opts.reassigned_2d;
    cfg.window_fn = WindowFunction::Hann;
    cfg.overlap_ratio = 0.75f;
    cfg.wavelet_q = std::clamp(opts.wavelet_q, 4.0f, 48.0f);
    cfg.wavelet_bins_per_octave = std::clamp(opts.wavelet_bins_per_octave, 48u, 96u);
    cfg.wavelet_vqt_gamma = std::clamp(opts.wavelet_vqt_gamma, 0.0f, 40.0f);

    auto conf = engine.configure(meta->doc_id, cfg, &err);
    if (!conf.has_value() || conf->lod_levels.empty()) {
        engine.close_document(meta->doc_id);
        summary.error = err.empty() ? "Failed to configure spectrogram engine" : err;
        return summary;
    }

    const double dur = std::max(0.05, meta->duration_sec);
    const double nyq = std::max(1000.0, static_cast<double>(meta->sample_rate) * 0.5);
    const double t_start = std::clamp(opts.start_sec, 0.0, dur);
    const double t_end = (opts.end_sec > t_start) ? std::min(dur, opts.end_sec) : dur;
    const double min_allowed_f = (opts.freq_scale == FreqScale::Log) ? 20.0 : 0.0;
    const double f_min = std::clamp(opts.fmin_hz, min_allowed_f, nyq - 10.0);
    const double f_max = (opts.fmax_hz > f_min) ? std::min(nyq, opts.fmax_hz) : nyq;

    const uint32_t out_w = std::clamp(opts.width, 128u, 4096u);
    const uint32_t out_h = std::clamp(opts.height, 64u, 2160u);

    // Pick finest LOD whose column step matches output pixel resolution
    const double sec_per_px = (t_end - t_start) / static_cast<double>(out_w);
    size_t chosen_idx = 0;
    for (size_t i = 0; i < conf->lod_levels.size(); ++i) {
        chosen_idx = i;
        if (conf->lod_levels[i].step_sec <= sec_per_px * 1.1) {
            break;
        }
    }
    const LodInfo& lod_info = conf->lod_levels[chosen_idx];
    const uint32_t chosen_lod = lod_info.lod;
    if (lod_info.num_tiles == 0u || lod_info.tile_width == 0u || lod_info.step_sec <= 0.0) {
        engine.close_document(meta->doc_id);
        summary.error = "Selected LOD contains no renderable tiles";
        return summary;
    }

    const double tile_span_sec = std::max(1e-9, static_cast<double>(lod_info.tile_width) * lod_info.step_sec);
    const double max_tile_d = static_cast<double>(lod_info.num_tiles - 1u);
    const uint32_t tx1 = static_cast<uint32_t>(std::clamp(std::floor(t_end / tile_span_sec), 0.0, max_tile_d));
    const uint32_t tx0 = std::min(
        static_cast<uint32_t>(std::clamp(std::floor(t_start / tile_span_sec), 0.0, max_tile_d)),
        tx1);

    std::vector<DecodedTile> tiles;
    tiles.reserve(static_cast<size_t>(tx1 - tx0) + 1u);
    for (uint32_t tx = tx0; tx <= tx1; ++tx) {
        auto tr = engine.render_tile(meta->doc_id, conf->generation_id, chosen_lod, tx);
        if (tr.status == TileStatus::Ok) {
            DecodedTile dt{};
            if (parse_tile_bytes(tr.payload, dt)) {
                tiles.push_back(std::move(dt));
            }
        }
    }

    engine.close_document(meta->doc_id);

    if (tiles.empty()) {
        summary.error = "No spectrogram tiles could be rendered for the requested range";
        return summary;
    }

    const Lut256 lut = make_palette(opts.palette);
    const double inv_db_span = 1.0 / std::max(1.0, opts.ceiling_db - opts.floor_db);
    const bool is_log_tile = (lod_info.freq_axis == FreqAxisMapping::Log && lod_info.freq_max_hz > lod_info.freq_min_hz);
    const bool is_mel_tile = (lod_info.freq_axis == FreqAxisMapping::Mel);
    const double tile_fmin = is_log_tile ? std::max(1.0, lod_info.freq_min_hz) : 0.0;
    const double tile_fmax = (is_log_tile || is_mel_tile) && lod_info.freq_max_hz > 0.0 ? lod_info.freq_max_hz : nyq;
    const double tile_log_span = is_log_tile ? std::log(tile_fmax / tile_fmin) : 1.0;
    const double tile_mel_max = is_mel_tile ? std::max(1e-6, hz_to_mel(tile_fmax)) : 1.0;

    // Precompute vertical bin mapping per output row
    std::vector<double> row_bin(out_h, -1.0);
    const uint32_t th = tiles[0].height;
    for (uint32_t py = 0; py < out_h; ++py) {
        const double v = 1.0 - (static_cast<double>(py) + 0.5) / static_cast<double>(out_h);
        const double hz = y_norm_to_hz(v, f_min, f_max, opts.freq_scale);
        if (is_log_tile) {
            if (hz >= tile_fmin * 0.98 && hz <= tile_fmax * 1.02) {
                const double norm = std::clamp(std::log(std::max(hz, tile_fmin) / tile_fmin) / tile_log_span, 0.0, 1.0);
                row_bin[py] = norm * static_cast<double>(th - 1);
            }
        } else if (is_mel_tile) {
            if (hz >= 0.0 && hz <= tile_fmax * 1.02) {
                const double norm = std::clamp(hz_to_mel(std::max(0.0, hz)) / tile_mel_max, 0.0, 1.0);
                row_bin[py] = norm * static_cast<double>(th - 1);
            }
        } else if (hz >= 0.0 && hz <= nyq) {
            row_bin[py] = std::clamp((hz / nyq) * static_cast<double>(th - 1), 0.0, static_cast<double>(th - 1));
        }
    }

    std::vector<uint8_t> rgb(static_cast<size_t>(out_w) * out_h * 3u, 0);
    for (uint32_t px = 0; px < out_w; ++px) {
        const double t = t_start + ((static_cast<double>(px) + 0.5) / static_cast<double>(out_w)) * (t_end - t_start);
        size_t tile_idx = tiles.size() - 1;
        for (size_t i = 0; i < tiles.size(); ++i) {
            if (t >= tiles[i].start_sec && t <= tiles[i].end_sec()) {
                tile_idx = i;
                break;
            }
        }
        const DecodedTile* tile = &tiles[tile_idx];
        const DecodedTile* next_tile = (tile_idx + 1 < tiles.size() && tiles[tile_idx + 1].height == tile->height &&
                                        tiles[tile_idx + 1].is_stereo == tile->is_stereo &&
                                        tiles[tile_idx + 1].width > 0)
            ? &tiles[tile_idx + 1]
            : nullptr;

        const double col_f = std::max(0.0, (t - tile->start_sec) / std::max(1e-9, tile->step_sec));
        const uint32_t x0 = std::min(tile->width - 1, static_cast<uint32_t>(std::floor(col_f)));
        const float fx = static_cast<float>(std::clamp(col_f - static_cast<double>(x0), 0.0, 1.0));
        const bool x1_from_next = (x0 + 1 >= tile->width) && (next_tile != nullptr);
        const DecodedTile* tile1 = x1_from_next ? next_tile : tile;
        const uint32_t x1 = x1_from_next ? 0u : std::min(tile->width - 1, x0 + 1);

        for (uint32_t py = 0; py < out_h; ++py) {
            const double bin_f = row_bin[py];
            float db = kDbMin;
            float pan = 0.0f;
            if (bin_f >= 0.0) {
                const uint32_t y0 = static_cast<uint32_t>(std::floor(bin_f));
                const uint32_t y1 = std::min(tile->height - 1, y0 + 1);
                const float fy = static_cast<float>(bin_f - static_cast<double>(y0));

                const float d00 = tile->db_at(x0, y0);
                const float d10 = tile1->db_at(x1, y0);
                const float d01 = tile->db_at(x0, y1);
                const float d11 = tile1->db_at(x1, y1);
                const float dx0 = d00 + (d10 - d00) * fx;
                const float dx1 = d01 + (d11 - d01) * fx;
                db = dx0 + (dx1 - dx0) * fy;

                if (tile->is_stereo) {
                    const float p00 = tile->pan_at(x0, y0);
                    const float p10 = tile1->pan_at(x1, y0);
                    const float p01 = tile->pan_at(x0, y1);
                    const float p11 = tile1->pan_at(x1, y1);
                    pan = (p00 + (p10 - p00) * fx) * (1.0f - fy) + (p01 + (p11 - p01) * fx) * fy;
                }
            }

            double norm = std::clamp((static_cast<double>(db) - opts.floor_db) * inv_db_span, 0.0, 1.0);
            if (opts.gamma != 1.0) norm = std::pow(norm, opts.gamma);

            const size_t dst = (static_cast<size_t>(py) * out_w + px) * 3u;
            if (tile->is_stereo) {
                // Cyan (Left) -> Gold (Center) -> Magenta (Right), modulated by tone-mapped intensity
                const float p = std::clamp(pan, -1.0f, 1.0f);
                float hr, hg, hb;
                if (p < 0.0f) {
                    const float a = -p;
                    hr = 251.0f * (1.0f - a) + 34.0f * a;
                    hg = 191.0f * (1.0f - a) + 211.0f * a;
                    hb = 36.0f * (1.0f - a) + 238.0f * a;
                } else {
                    const float a = p;
                    hr = 251.0f * (1.0f - a) + 236.0f * a;
                    hg = 191.0f * (1.0f - a) + 72.0f * a;
                    hb = 36.0f * (1.0f - a) + 153.0f * a;
                }
                const float lum = static_cast<float>(std::pow(norm, 0.85));
                rgb[dst + 0] = static_cast<uint8_t>(std::clamp(std::lround(4.0f + hr * lum), 0L, 255L));
                rgb[dst + 1] = static_cast<uint8_t>(std::clamp(std::lround(6.0f + hg * lum), 0L, 255L));
                rgb[dst + 2] = static_cast<uint8_t>(std::clamp(std::lround(12.0f + hb * lum), 0L, 255L));
            } else {
                const size_t li = static_cast<size_t>(std::clamp(std::lround(norm * 255.0), 0L, 255L));
                rgb[dst + 0] = lut[li][0];
                rgb[dst + 1] = lut[li][1];
                rgb[dst + 2] = lut[li][2];
            }
        }
    }

    uint64_t bytes_written = 0;
    std::string write_err;
    const std::filesystem::path out_p(
        reinterpret_cast<const char8_t*>(opts.output_png_path.data()),
        reinterpret_cast<const char8_t*>(opts.output_png_path.data() + opts.output_png_path.size()));
    if (!write_png_rgb24(out_p, out_w, out_h, rgb, bytes_written, write_err)) {
        summary.error = write_err;
        return summary;
    }

    const auto t1 = clock::now();
    summary.ok = true;
    summary.width = out_w;
    summary.height = out_h;
    summary.lod_used = chosen_lod;
    summary.window_size_used = lod_info.window_size;
    summary.tiles_rendered = static_cast<uint32_t>(tiles.size());
    summary.reassigned_2d_used = cfg.reassigned_2d;
    summary.backend = tonemap::dsp::compute_backend_info();
    summary.start_sec = t_start;
    summary.end_sec = t_end;
    summary.fmin_hz = f_min;
    summary.fmax_hz = f_max;
    summary.output_bytes = bytes_written;
    summary.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return summary;
}

}  // namespace tonemap::cli
