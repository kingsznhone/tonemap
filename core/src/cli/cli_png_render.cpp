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

struct ScopedComputePreference {
    ComputePreference prev_pref = ComputePreference::Auto;
    bool active = false;

    explicit ScopedComputePreference(ComputePreference next_pref)
        : prev_pref(tonemap::dsp::compute_preference()), active(next_pref != prev_pref) {
        if (active) {
            tonemap::dsp::set_compute_preference(next_pref);
        }
    }

    ~ScopedComputePreference() {
        if (active) {
            tonemap::dsp::set_compute_preference(prev_pref);
        }
    }

    ScopedComputePreference(const ScopedComputePreference&) = delete;
    ScopedComputePreference& operator=(const ScopedComputePreference&) = delete;
};

struct RgbColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

inline void blend_px(std::vector<uint8_t>& rgb, uint32_t w, uint32_t h, int x, int y, RgbColor c, float a) noexcept {
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= w || static_cast<uint32_t>(y) >= h || a <= 0.0f) return;
    const float alpha = std::clamp(a, 0.0f, 1.0f);
    const size_t idx = (static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 3u;
    rgb[idx + 0] = static_cast<uint8_t>(std::lround(rgb[idx + 0] * (1.0f - alpha) + c.r * alpha));
    rgb[idx + 1] = static_cast<uint8_t>(std::lround(rgb[idx + 1] * (1.0f - alpha) + c.g * alpha));
    rgb[idx + 2] = static_cast<uint8_t>(std::lround(rgb[idx + 2] * (1.0f - alpha) + c.b * alpha));
}

void draw_aa_segment(
    std::vector<uint8_t>& rgb,
    uint32_t w,
    uint32_t h,
    int clip_y0,
    int clip_y1,
    float x0,
    float y0,
    float x1,
    float y1,
    float half_width,
    RgbColor col,
    float alpha = 1.0f) {
    const float pad = half_width + 1.5f;
    const int min_x = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - pad)));
    const int max_x = std::min(static_cast<int>(w) - 1, static_cast<int>(std::ceil(std::max(x0, x1) + pad)));
    const int min_y = std::max(clip_y0, static_cast<int>(std::floor(std::min(y0, y1) - pad)));
    const int max_y = std::min(clip_y1, static_cast<int>(std::ceil(std::max(y0, y1) + pad)));
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len2 = dx * dx + dy * dy;
    for (int py = min_y; py <= max_y; ++py) {
        const float cy = static_cast<float>(py) + 0.5f;
        for (int px = min_x; px <= max_x; ++px) {
            const float cx = static_cast<float>(px) + 0.5f;
            float t = 0.0f;
            if (len2 > 1e-8f) {
                t = std::clamp(((cx - x0) * dx + (cy - y0) * dy) / len2, 0.0f, 1.0f);
            }
            const float ex = cx - (x0 + t * dx);
            const float ey = cy - (y0 + t * dy);
            const float dist = std::sqrt(ex * ex + ey * ey);
            const float cov = std::clamp(half_width + 0.65f - dist, 0.0f, 1.0f);
            if (cov > 0.0f) {
                blend_px(rgb, w, h, px, py, col, cov * alpha);
            }
        }
    }
}

void draw_aa_disc(
    std::vector<uint8_t>& rgb,
    uint32_t w,
    uint32_t h,
    int clip_y0,
    int clip_y1,
    float cx,
    float cy,
    float radius,
    RgbColor col,
    float alpha = 1.0f) {
    const int min_x = std::max(0, static_cast<int>(std::floor(cx - radius - 1.5f)));
    const int max_x = std::min(static_cast<int>(w) - 1, static_cast<int>(std::ceil(cx + radius + 1.5f)));
    const int min_y = std::max(clip_y0, static_cast<int>(std::floor(cy - radius - 1.5f)));
    const int max_y = std::min(clip_y1, static_cast<int>(std::ceil(cy + radius + 1.5f)));
    for (int py = min_y; py <= max_y; ++py) {
        const float dy = (static_cast<float>(py) + 0.5f) - cy;
        for (int px = min_x; px <= max_x; ++px) {
            const float dx = (static_cast<float>(px) + 0.5f) - cx;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float cov = std::clamp(radius + 0.6f - dist, 0.0f, 1.0f);
            if (cov > 0.0f) {
                blend_px(rgb, w, h, px, py, col, cov * alpha);
            }
        }
    }
}

inline double lanczos3_weight(double x) noexcept {
    const double ax = std::abs(x);
    if (ax < 1e-8) return 1.0;
    if (ax >= 3.0) return 0.0;
    constexpr double kPi = 3.14159265358979323846;
    const double px = kPi * ax;
    return (std::sin(px) / px) * (std::sin(px / 3.0) / (px / 3.0));
}

RenderSummary render_waveform_png(
    Engine& engine,
    const AudioDocumentMeta& meta,
    const RenderOptions& opts,
    std::chrono::steady_clock::time_point t0) {
    RenderSummary summary{};
    summary.waveform_mode = true;

    const double dur = std::max(1e-4, meta.duration_sec);
    const double t_start = std::clamp(opts.start_sec, 0.0, dur);
    const double t_end = (opts.end_sec > t_start) ? std::min(dur, opts.end_sec) : dur;
    const uint32_t out_w = std::clamp(opts.width, 128u, 4096u);
    const uint32_t out_h = std::clamp(opts.height, 64u, 2160u);

    const uint32_t req_cols = std::clamp(out_w * 2u, 64u, 16384u);
    const auto raw = engine.sample_waveform_range(meta.doc_id, t_start, t_end, req_cols, opts.channel_mode);
    engine.close_document(meta.doc_id);

    if (raw.size() < 36u || raw[0] != 'T' || raw[1] != 'M' || raw[2] != 'W' || raw[3] != '1') {
        summary.error = "Failed to sample waveform data for the requested range";
        return summary;
    }

    const uint8_t mode = raw[4];
    const uint8_t lanes = raw[5];
    const uint8_t flags = raw[6];
    uint32_t count = 0u;
    uint32_t sr = 0u;
    double act_start = 0.0;
    double act_end = 0.0;
    float max_abs_peak = 0.0f;
    std::memcpy(&count, raw.data() + 8, 4);
    std::memcpy(&sr, raw.data() + 12, 4);
    std::memcpy(&act_start, raw.data() + 16, 8);
    std::memcpy(&act_end, raw.data() + 24, 8);
    std::memcpy(&max_abs_peak, raw.data() + 32, 4);

    if (lanes == 0u || count == 0u) {
        summary.error = "Waveform payload is empty";
        return summary;
    }
    const bool is_raw = (mode == 1u);
    const bool is_float = (flags & kWaveFlagFloatPcm) != 0u;
    const bool has_clip = (flags & kWaveFlagHasClip) != 0u;
    const float clip_thresh = is_float ? 1.0f : 0.9999f;
    const size_t floats_per_lane = is_raw ? static_cast<size_t>(count) : (static_cast<size_t>(count) * 3u);
    const size_t expected_bytes = 36u + static_cast<size_t>(lanes) * floats_per_lane * sizeof(float);
    if (raw.size() < expected_bytes) {
        summary.error = "Truncated waveform payload";
        return summary;
    }

    double amp_max = opts.wave_amp_max;
    if (!std::isfinite(amp_max) || amp_max <= 0.0) {
        amp_max = (is_float && max_abs_peak > 1.0f)
            ? std::max(1.05, static_cast<double>(max_abs_peak) * 1.08)
            : 1.05;
    }
    amp_max = std::clamp(amp_max, 0.001, 16.0);

    // Studio dark background matching GUI waveform view (#0b0e14)
    std::vector<uint8_t> rgb(static_cast<size_t>(out_w) * out_h * 3u);
    for (size_t i = 0; i < static_cast<size_t>(out_w) * out_h; ++i) {
        rgb[i * 3 + 0] = 11u;
        rgb[i * 3 + 1] = 14u;
        rgb[i * 3 + 2] = 20u;
    }

    const int gap = (lanes >= 2u) ? 4 : 0;
    const int lane_h = std::max(16, (static_cast<int>(out_h) - gap) / static_cast<int>(lanes));
    const double view_span = std::max(1e-9, t_end - t_start);
    const double data_span = std::max(1e-9, act_end - act_start);

    struct LaneStyle {
        RgbColor peak_fill;
        RgbColor peak_stroke;
        RgbColor rms_fill;
        RgbColor raw_line;
        RgbColor dot_fill;
    };
    auto style_for_lane = [&](uint8_t lane_idx) -> LaneStyle {
        if (lanes == 1u && opts.channel_mode == ChannelMode::Right) {
            return {{112, 42, 86}, {244, 114, 182}, {228, 92, 166}, {244, 114, 182}, {251, 207, 232}};
        }
        if (lanes == 1u && opts.channel_mode == ChannelMode::Mid) {
            return {{22, 92, 74}, {52, 211, 153}, {40, 178, 130}, {52, 211, 153}, {167, 243, 208}};
        }
        if (lanes == 1u && opts.channel_mode == ChannelMode::Side) {
            return {{116, 78, 18}, {251, 191, 36}, {224, 162, 28}, {251, 191, 36}, {254, 240, 138}};
        }
        if (lane_idx == 1u) {
            return {{112, 42, 86}, {244, 114, 182}, {228, 92, 166}, {244, 114, 182}, {251, 207, 232}};
        }
        return {{24, 86, 122}, {56, 189, 248}, {41, 182, 246}, {56, 189, 248}, {186, 230, 253}};
    };

    const RgbColor col_clip_hard{239, 68, 68};     // #ef4444
    const RgbColor col_clip_float{249, 115, 22};   // #f97316
    const RgbColor col_grid{24, 30, 42};
    const RgbColor col_zero{36, 44, 60};
    const RgbColor col_div{28, 35, 48};

    // Draw subtle lane divider
    if (lanes >= 2u) {
        const int div_y0 = lane_h;
        for (int y = div_y0; y < std::min<int>(static_cast<int>(out_h), div_y0 + gap); ++y) {
            for (uint32_t x = 0; x < out_w; ++x) {
                blend_px(rgb, out_w, out_h, static_cast<int>(x), y, col_div, (y == div_y0 + 1) ? 0.9f : 0.35f);
            }
        }
    }

    const float* base_ptr = reinterpret_cast<const float*>(raw.data() + 36u);

    for (uint8_t li = 0; li < lanes; ++li) {
        const int y_top = static_cast<int>(li) * (lane_h + gap);
        const int y_bot = std::min<int>(static_cast<int>(out_h) - 1, y_top + lane_h - 1);
        const float mid_y = static_cast<float>(y_top) + 0.5f * static_cast<float>(y_bot - y_top);
        const float half_h = std::max(4.0f, 0.5f * static_cast<float>(y_bot - y_top) - 3.0f);
        auto amp_to_y = [&](double a) noexcept -> float {
            return mid_y - static_cast<float>(a / amp_max) * half_h;
        };

        // Faint over-0dBFS red headroom shading & dashed ±1.0 (0 dBFS) alert rails
        const float y_pos1 = amp_to_y(1.0);
        const float y_neg1 = amp_to_y(-1.0);
        if (amp_max > 1.0) {
            const int hi_end = std::clamp(static_cast<int>(std::floor(y_pos1)), y_top, y_bot);
            const int lo_beg = std::clamp(static_cast<int>(std::ceil(y_neg1)), y_top, y_bot);
            for (int y = y_top; y <= hi_end; ++y) {
                for (uint32_t x = 0; x < out_w; ++x) blend_px(rgb, out_w, out_h, static_cast<int>(x), y, col_clip_hard, 0.08f);
            }
            for (int y = lo_beg; y <= y_bot; ++y) {
                for (uint32_t x = 0; x < out_w; ++x) blend_px(rgb, out_w, out_h, static_cast<int>(x), y, col_clip_hard, 0.08f);
            }
        }
        // ±0.5 guide lines & 0 centerline
        const int y_zero = std::clamp(static_cast<int>(std::lround(mid_y)), y_top, y_bot);
        const int y_p05 = static_cast<int>(std::lround(amp_to_y(0.5)));
        const int y_n05 = static_cast<int>(std::lround(amp_to_y(-0.5)));
        for (uint32_t x = 0; x < out_w; ++x) {
            blend_px(rgb, out_w, out_h, static_cast<int>(x), y_zero, col_zero, 0.85f);
            if (y_p05 >= y_top && y_p05 <= y_bot) blend_px(rgb, out_w, out_h, static_cast<int>(x), y_p05, col_grid, 0.65f);
            if (y_n05 >= y_top && y_n05 <= y_bot) blend_px(rgb, out_w, out_h, static_cast<int>(x), y_n05, col_grid, 0.65f);
        }

        const LaneStyle st = style_for_lane(li);
        const float* lane_ptr = base_ptr + static_cast<size_t>(li) * floats_per_lane;

        if (!is_raw) {
            // Envelope mode: Peak ribbon + adaptive RMS core + antialiased outer contour + clip highlights
            std::vector<float> col_min_y(out_w, mid_y);
            std::vector<float> col_max_y(out_w, mid_y);
            const double samples_per_px = (view_span * static_cast<double>(sr)) / static_cast<double>(out_w);
            const float rms_alpha = static_cast<float>(std::clamp((samples_per_px - 6.0) / 24.0, 0.0, 1.0));

            for (uint32_t px = 0; px < out_w; ++px) {
                const double t0_px = t_start + (static_cast<double>(px) / static_cast<double>(out_w)) * view_span;
                const double t1_px = t_start + (static_cast<double>(px + 1u) / static_cast<double>(out_w)) * view_span;
                const double f0 = ((t0_px - act_start) / data_span) * static_cast<double>(count);
                const double f1 = ((t1_px - act_start) / data_span) * static_cast<double>(count);
                const int b0 = std::clamp(static_cast<int>(std::floor(f0)), 0, static_cast<int>(count) - 1);
                const int b1 = std::clamp(static_cast<int>(std::floor(f1)), b0, static_cast<int>(count) - 1);

                float mn = 1e9f;
                float mx = -1e9f;
                double rms_sq = 0.0;
                int n_b = 0;
                for (int b = b0; b <= b1; ++b) {
                    const float b_mn = lane_ptr[static_cast<size_t>(b) * 3u + 0u];
                    const float b_mx = lane_ptr[static_cast<size_t>(b) * 3u + 1u];
                    const float b_rm = lane_ptr[static_cast<size_t>(b) * 3u + 2u];
                    if (b_mn < mn) mn = b_mn;
                    if (b_mx > mx) mx = b_mx;
                    rms_sq += static_cast<double>(b_rm) * static_cast<double>(b_rm);
                    ++n_b;
                }
                const float rms = (n_b > 0) ? static_cast<float>(std::sqrt(rms_sq / static_cast<double>(n_b))) : 0.0f;

                const float y_hi = std::clamp(amp_to_y(mx), static_cast<float>(y_top), static_cast<float>(y_bot));
                const float y_lo = std::clamp(amp_to_y(mn), static_cast<float>(y_top), static_cast<float>(y_bot));
                col_max_y[px] = y_hi;
                col_min_y[px] = y_lo;

                const int iy0 = std::clamp(static_cast<int>(std::floor(y_hi)), y_top, y_bot);
                const int iy1 = std::clamp(static_cast<int>(std::ceil(y_lo)), y_top, y_bot);
                for (int y = iy0; y <= iy1; ++y) {
                    blend_px(rgb, out_w, out_h, static_cast<int>(px), y, st.peak_fill, 0.92f);
                }

                if (rms_alpha > 0.02f && rms > 1e-5f) {
                    const float r_hi = std::clamp(amp_to_y(rms), y_hi, y_lo);
                    const float r_lo = std::clamp(amp_to_y(-rms), y_hi, y_lo);
                    const int ir0 = std::clamp(static_cast<int>(std::floor(r_hi)), y_top, y_bot);
                    const int ir1 = std::clamp(static_cast<int>(std::ceil(r_lo)), y_top, y_bot);
                    for (int y = ir0; y <= ir1; ++y) {
                        blend_px(rgb, out_w, out_h, static_cast<int>(px), y, st.rms_fill, 0.88f * rms_alpha);
                    }
                }

                // Optional clipping highlight bars at clipped peaks
                if (opts.wave_clip_markers) {
                    const bool over_pos = (mx >= clip_thresh);
                    const bool over_neg = (mn <= -clip_thresh);
                    const RgbColor clip_col = (is_float && std::max(mx, -mn) > 1.0001f) ? col_clip_float : col_clip_hard;
                    if (over_pos) {
                        const int cy0 = std::clamp(static_cast<int>(std::floor(y_hi)), y_top, y_bot);
                        const int cy1 = std::clamp(static_cast<int>(std::ceil(std::max(y_hi + 2.0f, y_pos1))), y_top, y_bot);
                        for (int y = cy0; y <= cy1; ++y) {
                            blend_px(rgb, out_w, out_h, static_cast<int>(px), y, clip_col, 0.92f);
                        }
                    }
                    if (over_neg) {
                        const int cy0 = std::clamp(static_cast<int>(std::floor(std::min(y_lo - 2.0f, y_neg1))), y_top, y_bot);
                        const int cy1 = std::clamp(static_cast<int>(std::ceil(y_lo)), y_top, y_bot);
                        for (int y = cy0; y <= cy1; ++y) {
                            blend_px(rgb, out_w, out_h, static_cast<int>(px), y, clip_col, 0.92f);
                        }
                    }
                }
            }

            // Crisp antialiased upper/lower envelope contours
            for (uint32_t px = 0; px + 1u < out_w; ++px) {
                draw_aa_segment(
                    rgb, out_w, out_h, y_top, y_bot,
                    static_cast<float>(px) + 0.5f, col_max_y[px],
                    static_cast<float>(px + 1u) + 0.5f, col_max_y[px + 1u],
                    0.55f, st.peak_stroke, 0.85f);
                draw_aa_segment(
                    rgb, out_w, out_h, y_top, y_bot,
                    static_cast<float>(px) + 0.5f, col_min_y[px],
                    static_cast<float>(px + 1u) + 0.5f, col_min_y[px + 1u],
                    0.55f, st.peak_stroke, 0.85f);
            }
        } else {
            // Deep-zoom Raw PCM mode: 4x Lanczos-3 analog reconstruction curve + sample polyline + clip dots
            const double sample_dt = (sr > 0u) ? (1.0 / static_cast<double>(sr)) : (data_span / std::max(1u, count - 1u));
            const double px_per_sample = (sample_dt / view_span) * static_cast<double>(out_w);
            auto sample_x = [&](double idx) noexcept -> float {
                const double t = act_start + idx * sample_dt;
                return static_cast<float>(((t - t_start) / view_span) * static_cast<double>(out_w));
            };

            if (px_per_sample >= 3.0 && count >= 4u) {
                // Draw smooth 4x Lanczos-3 interpolated curve (mirrors GUI deep-zoom inter-sample curve)
                constexpr int kSub = 4;
                float prev_x = sample_x(0.0);
                float prev_y = amp_to_y(lane_ptr[0]);
                for (uint32_t i = 0; i + 1u < count; ++i) {
                    const float x_i = sample_x(static_cast<double>(i));
                    const float x_n = sample_x(static_cast<double>(i + 1u));
                    if (x_n < -4.0f || x_i > static_cast<float>(out_w) + 4.0f) continue;
                    for (int s = 1; s <= kSub; ++s) {
                        const double f = static_cast<double>(i) + static_cast<double>(s) / static_cast<double>(kSub);
                        double acc = 0.0;
                        double wsum = 0.0;
                        const int k0 = std::max(0, static_cast<int>(i) - 2);
                        const int k1 = std::min(static_cast<int>(count) - 1, static_cast<int>(i) + 3);
                        for (int k = k0; k <= k1; ++k) {
                            const double w = lanczos3_weight(f - static_cast<double>(k));
                            acc += w * static_cast<double>(lane_ptr[k]);
                            wsum += w;
                        }
                        const double val = (std::abs(wsum) > 1e-8) ? (acc / wsum) : static_cast<double>(lane_ptr[i]);
                        const float nx = sample_x(f);
                        const float ny = amp_to_y(val);
                        draw_aa_segment(rgb, out_w, out_h, y_top, y_bot, prev_x, prev_y, nx, ny, 0.95f, st.raw_line, 0.95f);
                        prev_x = nx;
                        prev_y = ny;
                    }
                }
            } else {
                // Direct raw sample polyline
                for (uint32_t i = 0; i + 1u < count; ++i) {
                    const float x0 = sample_x(static_cast<double>(i));
                    const float x1 = sample_x(static_cast<double>(i + 1u));
                    if (x1 < -2.0f || x0 > static_cast<float>(out_w) + 2.0f) continue;
                    draw_aa_segment(
                        rgb, out_w, out_h, y_top, y_bot,
                        x0, amp_to_y(lane_ptr[i]), x1, amp_to_y(lane_ptr[i + 1u]),
                        0.85f, st.raw_line, 0.95f);
                }
            }

            // Sample dots when spacing >= 4.5 px (crimson / orange highlight on clipped flat-top samples)
            if (px_per_sample >= 4.5) {
                const float dot_r = static_cast<float>(std::clamp(px_per_sample * 0.22, 2.2, 3.6));
                for (uint32_t i = 0; i < count; ++i) {
                    const float sx = sample_x(static_cast<double>(i));
                    if (sx < -4.0f || sx > static_cast<float>(out_w) + 4.0f) continue;
                    const float v = lane_ptr[i];
                    const float av = std::abs(v);
                    const bool is_clipped = opts.wave_clip_markers && (av >= clip_thresh);
                    const RgbColor dc = is_clipped
                        ? ((is_float && av > 1.0001f) ? col_clip_float : col_clip_hard)
                        : st.dot_fill;
                    draw_aa_disc(rgb, out_w, out_h, y_top, y_bot, sx, amp_to_y(v), is_clipped ? (dot_r + 0.6f) : dot_r, dc, 1.0f);
                }
            }
        }

        // Foreground dashed ±1.0 (0 dBFS) alert rails on top
        const int iy_p1 = static_cast<int>(std::lround(y_pos1));
        const int iy_n1 = static_cast<int>(std::lround(y_neg1));
        for (uint32_t x = 0; x < out_w; ++x) {
            if ((x % 8u) < 5u) {
                if (iy_p1 >= y_top && iy_p1 <= y_bot) blend_px(rgb, out_w, out_h, static_cast<int>(x), iy_p1, col_clip_hard, 0.65f);
                if (iy_n1 >= y_top && iy_n1 <= y_bot) blend_px(rgb, out_w, out_h, static_cast<int>(x), iy_n1, col_clip_hard, 0.65f);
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

    const auto t1 = std::chrono::steady_clock::now();
    summary.ok = true;
    summary.wave_raw_mode = is_raw;
    summary.wave_lanes = lanes;
    summary.wave_count = count;
    summary.wave_peak_linear = static_cast<double>(max_abs_peak);
    summary.wave_has_clip = has_clip;
    summary.wave_amp_max = amp_max;
    summary.width = out_w;
    summary.height = out_h;
    summary.backend = tonemap::dsp::compute_backend_info();
    summary.start_sec = t_start;
    summary.end_sec = t_end;
    summary.output_bytes = bytes_written;
    summary.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return summary;
}

inline double lin_to_dbfs(double v) noexcept {
    return 20.0 * std::log10(std::max(v, 1e-8));
}

inline RgbColor phase_corr_color(float r) noexcept {
    const float c = std::clamp(r, -1.0f, 1.0f);
    if (c < 0.0f) {
        const float u = c + 1.0f;  // 0 at -1 (crimson), 1 at 0 (amber)
        return {
            static_cast<uint8_t>(std::lround(239.0f * (1.0f - u) + 245.0f * u)),
            static_cast<uint8_t>(std::lround(68.0f * (1.0f - u) + 158.0f * u)),
            static_cast<uint8_t>(std::lround(68.0f * (1.0f - u) + 11.0f * u)),
        };
    }
    const float u = c;  // 0 at 0 (amber), 1 at +1 (emerald/cyan)
    return {
        static_cast<uint8_t>(std::lround(245.0f * (1.0f - u) + 34.0f * u)),
        static_cast<uint8_t>(std::lround(158.0f * (1.0f - u) + 211.0f * u)),
        static_cast<uint8_t>(std::lround(11.0f * (1.0f - u) + 190.0f * u)),
    };
}

RenderSummary render_slice_png(
    Engine& engine,
    const AudioDocumentMeta& meta,
    const RenderOptions& opts,
    std::chrono::steady_clock::time_point t0) {
    RenderSummary summary{};
    summary.slice_mode = true;

    const double dur = std::max(1e-4, meta.duration_sec);
    const double nyq = std::max(1000.0, static_cast<double>(meta.sample_rate) * 0.5);
    const FreqScale scale = opts.has_explicit_scale ? opts.freq_scale : FreqScale::Log;
    const double min_allowed_f = (scale == FreqScale::Log) ? 20.0 : 0.0;
    const double f_min = std::clamp(opts.fmin_hz > 0.0 ? opts.fmin_hz : min_allowed_f, min_allowed_f, nyq - 10.0);
    const double f_max = (opts.fmax_hz > f_min) ? std::min(nyq, opts.fmax_hz) : nyq;
    const double tilt = std::clamp(opts.slice_tilt_db_per_oct, 0.0, 7.5);
    const uint32_t out_w = std::clamp(opts.width, 128u, 4096u);
    const uint32_t out_h = std::clamp(opts.height, 64u, 2160u);

    // Mode resolution:
    // - `--time <sec>`: single instantaneous RTA snapshot (includes live meters + per-bin φ phase strip)
    // - `--start` without `--end`: single instantaneous RTA snapshot at `--start`
    // - `--start` + `--end` (or neither): power-averaged 2D spectrum cross-section over range/full track
    const bool use_snapshot = opts.has_time || (opts.has_start && !opts.has_end);
    const double snap_t = std::clamp(opts.has_time ? opts.time_sec : opts.start_sec, 0.0, dur);
    const double sel_t0 = std::clamp(opts.start_sec, 0.0, dur);
    const double sel_t1 = (opts.end_sec > sel_t0) ? std::min(dur, opts.end_sec) : dur;

    std::vector<float> mid_db;
    std::vector<float> side_db;
    std::vector<float> left_db;
    std::vector<float> right_db;
    std::vector<float> corr_bins;
    double spec_nyq = nyq;
    bool is_stereo = false;

    if (use_snapshot) {
        const auto raw = engine.sample_stereo_rta(meta.doc_id, snap_t, false);
        engine.close_document(meta.doc_id);
        if (raw.size() < 56u || raw[0] != 'T' || raw[1] != 'M' || raw[2] != 'R' || raw[3] != '1') {
            summary.error = "Failed to sample 2D spectrum slice at requested timestamp";
            return summary;
        }
        uint32_t flags = 0u;
        uint32_t bins = 0u;
        float nyq_f = 0.0f;
        float pk_l = 0.0f, pk_r = 0.0f, rm_l = 0.0f, rm_r = 0.0f;
        float pk_m = 0.0f, rm_m = 0.0f, corr = 0.0f, bal = 0.0f;
        float pk_s = 0.0f, rm_s = 0.0f;
        std::memcpy(&flags, raw.data() + 4, 4);
        std::memcpy(&bins, raw.data() + 8, 4);
        std::memcpy(&nyq_f, raw.data() + 12, 4);
        std::memcpy(&pk_l, raw.data() + 16, 4);
        std::memcpy(&pk_r, raw.data() + 20, 4);
        std::memcpy(&rm_l, raw.data() + 24, 4);
        std::memcpy(&rm_r, raw.data() + 28, 4);
        std::memcpy(&pk_m, raw.data() + 32, 4);
        std::memcpy(&rm_m, raw.data() + 36, 4);
        std::memcpy(&corr, raw.data() + 40, 4);
        std::memcpy(&bal, raw.data() + 44, 4);
        std::memcpy(&pk_s, raw.data() + 48, 4);
        std::memcpy(&rm_s, raw.data() + 52, 4);

        is_stereo = (flags & kRtaFlagStereo) != 0u;
        const bool has_spec = (flags & kRtaFlagHasSpectrum) != 0u;
        const bool has_corr = (flags & kRtaFlagHasCorr) != 0u;
        if (!has_spec || bins < 2u) {
            summary.error = "2D spectrum snapshot returned no frequency bins";
            return summary;
        }
        if (nyq_f > 100.0f) spec_nyq = static_cast<double>(nyq_f);

        const size_t curve_bytes = static_cast<size_t>(bins) * 2u;
        const size_t expected = 56u + (is_stereo ? 4u : 1u) * curve_bytes + (has_corr ? static_cast<size_t>(bins) : 0u);
        if (raw.size() < expected) {
            summary.error = "Truncated TMR1 spectrum payload";
            return summary;
        }

        auto read_curve = [&](size_t byte_off) {
            std::vector<float> dst(bins);
            for (uint32_t k = 0; k < bins; ++k) {
                const uint16_t lo = raw[byte_off + k * 2u];
                const uint16_t hi = raw[byte_off + k * 2u + 1u];
                dst[k] = decode_db(static_cast<uint16_t>(lo | (hi << 8)));
            }
            return dst;
        };
        mid_db = read_curve(56u);
        if (is_stereo) {
            side_db = read_curve(56u + curve_bytes);
            left_db = read_curve(56u + curve_bytes * 2u);
            right_db = read_curve(56u + curve_bytes * 3u);
            if (has_corr) {
                const size_t c_off = 56u + curve_bytes * 4u;
                corr_bins.resize(bins);
                for (uint32_t k = 0; k < bins; ++k) {
                    corr_bins[k] = static_cast<float>(raw[c_off + k]) / 127.5f - 1.0f;
                }
            }
        }

        summary.slice_is_snapshot = true;
        summary.slice_time_sec = snap_t;
        summary.slice_has_meters = true;
        summary.slice_peak_l_dbfs = lin_to_dbfs(pk_l);
        summary.slice_peak_r_dbfs = lin_to_dbfs(pk_r);
        summary.slice_rms_l_dbfs = lin_to_dbfs(rm_l);
        summary.slice_rms_r_dbfs = lin_to_dbfs(rm_r);
        summary.slice_peak_m_dbfs = lin_to_dbfs(pk_m);
        summary.slice_rms_m_dbfs = lin_to_dbfs(rm_m);
        summary.slice_peak_s_dbfs = lin_to_dbfs(pk_s);
        summary.slice_rms_s_dbfs = lin_to_dbfs(rm_s);
        summary.slice_correlation = static_cast<double>(corr);
        summary.slice_balance = static_cast<double>(bal);
        summary.start_sec = snap_t;
        summary.end_sec = snap_t;
    } else {
        auto sm = engine.analyze_selection(meta.doc_id, sel_t0, sel_t1);
        engine.close_document(meta.doc_id);
        if (!sm.has_value() || sm->avg_spectrum_db.size() < 2u) {
            summary.error = "Failed to compute averaged 2D spectrum slice for the requested range";
            return summary;
        }
        is_stereo = (sm->channels >= 2u && sm->side_spectrum_db.size() == sm->avg_spectrum_db.size());
        if (sm->nyquist_hz > 100.0) spec_nyq = sm->nyquist_hz;
        mid_db = std::move(sm->avg_spectrum_db);
        if (is_stereo) {
            side_db = std::move(sm->side_spectrum_db);
            left_db = std::move(sm->left_spectrum_db);
            right_db = std::move(sm->right_spectrum_db);
        }
        summary.slice_is_snapshot = false;
        summary.slice_correlation = sm->phase_correlation;
        summary.start_sec = sm->start_sec;
        summary.end_sec = sm->end_sec;
    }

    const size_t bins = mid_db.size();
    const double hz_per_bin = spec_nyq / static_cast<double>(bins - 1u);

    // Choose primary & optional secondary curves according to --channel
    const std::vector<float>* primary = &mid_db;
    const std::vector<float>* secondary = nullptr;
    RgbColor pri_col{56, 189, 248};     // #38bdf8 cyan
    RgbColor pri_fill{24, 96, 138};
    RgbColor sec_col{251, 191, 36};     // #fbbf24 amber (Side)
    if (is_stereo) {
        switch (opts.channel_mode) {
            case ChannelMode::StereoPan:
                primary = &left_db;
                secondary = &right_db;
                pri_col = {56, 189, 248};
                pri_fill = {24, 96, 138};
                sec_col = {244, 114, 182};  // #f472b6 magenta (Right)
                break;
            case ChannelMode::Left:
                primary = &left_db;
                break;
            case ChannelMode::Right:
                primary = &right_db;
                pri_col = {244, 114, 182};
                pri_fill = {112, 42, 86};
                break;
            case ChannelMode::Mid:
                primary = &mid_db;
                pri_col = {52, 211, 153};
                pri_fill = {22, 92, 74};
                break;
            case ChannelMode::Side:
                primary = &side_db;
                pri_col = {251, 191, 36};
                pri_fill = {116, 78, 18};
                break;
            case ChannelMode::MonoMix:
            default:
                primary = &mid_db;
                secondary = &side_db;
                break;
        }
    }

    // Studio dark background (#0b0e14)
    std::vector<uint8_t> rgb(static_cast<size_t>(out_w) * out_h * 3u);
    for (size_t i = 0; i < static_cast<size_t>(out_w) * out_h; ++i) {
        rgb[i * 3 + 0] = 11u;
        rgb[i * 3 + 1] = 14u;
        rgb[i * 3 + 2] = 20u;
    }

    const bool draw_corr_strip = !corr_bins.empty();
    const int strip_h = draw_corr_strip ? 10 : 0;
    const int strip_gap = draw_corr_strip ? 3 : 0;
    const int plot_top = 4;
    const int plot_bot = std::max(plot_top + 16, static_cast<int>(out_h) - 1 - strip_h - strip_gap);
    const double db_span = std::max(1.0, opts.ceiling_db - opts.floor_db);

    auto x_to_hz = [&](double px) noexcept -> double {
        const double u = std::clamp((px + 0.5) / static_cast<double>(out_w), 0.0, 1.0);
        return y_norm_to_hz(u, f_min, f_max, scale);
    };
    auto hz_to_x = [&](double hz) noexcept -> float {
        double u = 0.0;
        if (scale == FreqScale::Log) {
            const double lo = std::max(20.0, f_min);
            const double hi = std::max(lo + 1.0, f_max);
            u = std::log(std::clamp(hz, lo, hi) / lo) / std::log(hi / lo);
        } else if (scale == FreqScale::Mel) {
            const double m0 = hz_to_mel(f_min);
            const double m1 = hz_to_mel(f_max);
            u = (hz_to_mel(std::clamp(hz, f_min, f_max)) - m0) / std::max(1e-6, m1 - m0);
        } else {
            u = (std::clamp(hz, f_min, f_max) - f_min) / std::max(1e-6, f_max - f_min);
        }
        return static_cast<float>(u * static_cast<double>(out_w - 1u));
    };
    auto db_to_y = [&](double db) noexcept -> float {
        const double norm = std::clamp((db - opts.floor_db) / db_span, 0.0, 1.0);
        return static_cast<float>(plot_bot) - static_cast<float>(norm) * static_cast<float>(plot_bot - plot_top);
    };
    auto apply_tilt = [&](double db, double hz) noexcept -> double {
        if (tilt <= 0.0 || hz <= 0.0) return db;
        return db + tilt * std::log2(std::max(hz, 1.0) / 1000.0);
    };

    // Draw subtle dB horizontal grid lines (every 12 dB) & frequency vertical grid lines
    const RgbColor col_grid{24, 31, 44};
    const RgbColor col_grid_major{34, 44, 62};
    for (int db_line = 0; db_line >= -144; db_line -= 12) {
        if (db_line < opts.floor_db || db_line > opts.ceiling_db) continue;
        const int py = std::clamp(static_cast<int>(std::lround(db_to_y(db_line))), plot_top, plot_bot);
        const bool is_major = (db_line == 0 || db_line == -24 || db_line == -48 || db_line == -72);
        for (uint32_t x = 0; x < out_w; ++x) {
            blend_px(rgb, out_w, out_h, static_cast<int>(x), py, is_major ? col_grid_major : col_grid, 0.75f);
        }
    }
    constexpr double kFreqGrid[] = {20, 30, 50, 100, 200, 300, 500, 1000, 2000, 3000, 5000, 10000, 20000, 40000, 80000};
    for (double fg : kFreqGrid) {
        if (fg <= f_min * 1.01 || fg >= f_max * 0.99) continue;
        const int px = std::clamp(static_cast<int>(std::lround(hz_to_x(fg))), 0, static_cast<int>(out_w) - 1);
        const bool is_decade = (fg == 100 || fg == 1000 || fg == 10000);
        for (int y = plot_top; y <= plot_bot; ++y) {
            blend_px(rgb, out_w, out_h, px, y, is_decade ? col_grid_major : col_grid, is_decade ? 0.85f : 0.55f);
        }
    }

    // Sample curves into per-pixel columns (peak-hold across sub-pixel bin spans, linear interp on sparse low-freq bins)
    auto sample_curve_cols = [&](const std::vector<float>& spec) {
        std::vector<double> col_db(out_w, opts.floor_db);
        for (uint32_t px = 0; px < out_w; ++px) {
            const double hz0 = x_to_hz(static_cast<double>(px) - 0.5);
            const double hz1 = x_to_hz(static_cast<double>(px) + 0.5);
            const double hz_mid = x_to_hz(static_cast<double>(px));
            const double b0_f = std::clamp(hz0 / hz_per_bin, 0.0, static_cast<double>(bins - 1u));
            const double b1_f = std::clamp(hz1 / hz_per_bin, b0_f, static_cast<double>(bins - 1u));
            double val_db = opts.floor_db;
            if (b1_f - b0_f <= 1.2) {
                const double bm = std::clamp(hz_mid / hz_per_bin, 0.0, static_cast<double>(bins - 1u));
                const size_t k0 = static_cast<size_t>(std::floor(bm));
                const size_t k1 = std::min(bins - 1u, k0 + 1u);
                const double frac = bm - static_cast<double>(k0);
                val_db = static_cast<double>(spec[k0]) * (1.0 - frac) + static_cast<double>(spec[k1]) * frac;
            } else {
                const size_t k0 = static_cast<size_t>(std::floor(b0_f));
                const size_t k1 = std::min(bins - 1u, static_cast<size_t>(std::ceil(b1_f)));
                float mx = kDbMin;
                for (size_t k = k0; k <= k1; ++k) {
                    if (spec[k] > mx) mx = spec[k];
                }
                val_db = static_cast<double>(mx);
            }
            col_db[px] = apply_tilt(val_db, hz_mid);
        }
        return col_db;
    };

    const auto pri_cols = sample_curve_cols(*primary);

    // Optional ±3 dB target corridor when --tilt > 0 (anchored to 100 Hz..8 kHz median level)
    if (tilt > 0.0) {
        std::vector<double> midband_vals;
        midband_vals.reserve(out_w);
        for (uint32_t px = 0; px < out_w; ++px) {
            const double hz = x_to_hz(static_cast<double>(px));
            if (hz >= 100.0 && hz <= 8000.0 && pri_cols[px] > opts.floor_db + 3.0) {
                midband_vals.push_back(pri_cols[px]);
            }
        }
        if (!midband_vals.empty()) {
            std::nth_element(midband_vals.begin(), midband_vals.begin() + midband_vals.size() / 2u, midband_vals.end());
            const double ref_db = midband_vals[midband_vals.size() / 2u];
            const int y_hi = std::clamp(static_cast<int>(std::lround(db_to_y(ref_db + 3.0))), plot_top, plot_bot);
            const int y_lo = std::clamp(static_cast<int>(std::lround(db_to_y(ref_db - 3.0))), plot_top, plot_bot);
            const int y_mid = std::clamp(static_cast<int>(std::lround(db_to_y(ref_db))), plot_top, plot_bot);
            const RgbColor col_corridor{52, 211, 153};
            for (int y = y_hi; y <= y_lo; ++y) {
                for (uint32_t x = 0; x < out_w; ++x) {
                    blend_px(rgb, out_w, out_h, static_cast<int>(x), y, col_corridor, 0.08f);
                }
            }
            for (uint32_t x = 0; x < out_w; ++x) {
                if ((x % 10u) < 5u) {
                    blend_px(rgb, out_w, out_h, static_cast<int>(x), y_mid, col_corridor, 0.35f);
                }
            }
        }
    }

    // Translucent area fill under primary curve
    std::vector<float> pri_y(out_w);
    for (uint32_t px = 0; px < out_w; ++px) {
        pri_y[px] = db_to_y(pri_cols[px]);
        const int y0 = std::clamp(static_cast<int>(std::ceil(pri_y[px])), plot_top, plot_bot);
        for (int y = y0; y <= plot_bot; ++y) {
            const float fade = 1.0f - static_cast<float>(y - y0) / static_cast<float>(std::max(1, plot_bot - y0 + 1));
            blend_px(rgb, out_w, out_h, static_cast<int>(px), y, pri_fill, 0.14f + 0.34f * fade);
        }
    }

    // Secondary curve (Side or Right)
    if (secondary != nullptr) {
        const auto sec_cols = sample_curve_cols(*secondary);
        std::vector<float> sec_y(out_w);
        for (uint32_t px = 0; px < out_w; ++px) sec_y[px] = db_to_y(sec_cols[px]);
        for (uint32_t px = 0; px + 1u < out_w; ++px) {
            draw_aa_segment(
                rgb, out_w, out_h, plot_top, plot_bot,
                static_cast<float>(px) + 0.5f, sec_y[px],
                static_cast<float>(px + 1u) + 0.5f, sec_y[px + 1u],
                0.85f, sec_col, 0.85f);
        }
    }

    // Primary curve stroke on top
    for (uint32_t px = 0; px + 1u < out_w; ++px) {
        draw_aa_segment(
            rgb, out_w, out_h, plot_top, plot_bot,
            static_cast<float>(px) + 0.5f, pri_y[px],
            static_cast<float>(px + 1u) + 0.5f, pri_y[px + 1u],
            1.15f, pri_col, 0.98f);
    }

    // Detect Top 1-5 well-separated spectral peaks (>= 0.25 oct apart) and pin Top 3 on the plot
    std::vector<SlicePeak> cand_peaks;
    for (size_t k = 1u; k + 1u < bins; ++k) {
        const double hz = static_cast<double>(k) * hz_per_bin;
        if (hz < f_min || hz > f_max) continue;
        const float v = (*primary)[k];
        if (v >= (*primary)[k - 1u] && v >= (*primary)[k + 1u] && static_cast<double>(v) > opts.floor_db + 6.0) {
            cand_peaks.push_back({hz, static_cast<double>(v)});
        }
    }
    std::sort(cand_peaks.begin(), cand_peaks.end(), [](const SlicePeak& a, const SlicePeak& b) {
        return a.db > b.db;
    });
    std::vector<SlicePeak> top_peaks;
    for (const auto& pk : cand_peaks) {
        bool too_close = false;
        for (const auto& kept : top_peaks) {
            const double ratio = std::max(pk.hz, kept.hz) / std::max(1.0, std::min(pk.hz, kept.hz));
            if (ratio < 1.19) {  // ~0.25 octave minimum separation
                too_close = true;
                break;
            }
        }
        if (!too_close) {
            top_peaks.push_back(pk);
            if (top_peaks.size() >= 5u) break;
        }
    }
    const RgbColor col_pin{251, 191, 36};
    for (size_t i = 0; i < std::min<size_t>(3u, top_peaks.size()); ++i) {
        const float px = hz_to_x(top_peaks[i].hz);
        const float py = db_to_y(apply_tilt(top_peaks[i].db, top_peaks[i].hz));
        draw_aa_disc(rgb, out_w, out_h, plot_top, plot_bot, px, py, 3.6f, col_pin, 0.95f);
        draw_aa_disc(rgb, out_w, out_h, plot_top, plot_bot, px, py, 1.8f, {255, 255, 255}, 0.95f);
    }

    // Bottom per-frequency Phase Correlation Strip (φ)
    if (draw_corr_strip) {
        const int sy0 = plot_bot + strip_gap;
        const int sy1 = std::min<int>(static_cast<int>(out_h) - 1, sy0 + strip_h - 1);
        for (uint32_t px = 0; px < out_w; ++px) {
            const double hz0 = x_to_hz(static_cast<double>(px) - 0.5);
            const double hz1 = x_to_hz(static_cast<double>(px) + 0.5);
            const size_t k0 = static_cast<size_t>(std::clamp(std::floor(hz0 / hz_per_bin), 0.0, static_cast<double>(bins - 1u)));
            const size_t k1 = static_cast<size_t>(std::clamp(std::ceil(hz1 / hz_per_bin), static_cast<double>(k0), static_cast<double>(bins - 1u)));
            float worst_r = 1.0f;
            float sum_r = 0.0f;
            size_t cnt = 0u;
            for (size_t k = k0; k <= k1; ++k) {
                if (corr_bins[k] < worst_r) worst_r = corr_bins[k];
                sum_r += corr_bins[k];
                ++cnt;
            }
            const float avg_r = (cnt > 0u) ? (sum_r / static_cast<float>(cnt)) : 0.0f;
            const float r_disp = (worst_r < -0.15f) ? worst_r : avg_r;
            const RgbColor cc = phase_corr_color(r_disp);
            for (int y = sy0; y <= sy1; ++y) {
                blend_px(rgb, out_w, out_h, static_cast<int>(px), y, cc, 0.92f);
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

    const auto t1 = std::chrono::steady_clock::now();
    summary.ok = true;
    summary.slice_tilt_db_per_oct = tilt;
    summary.slice_scale = scale;
    summary.slice_is_stereo = is_stereo;
    summary.slice_peaks = std::move(top_peaks);
    summary.width = out_w;
    summary.height = out_h;
    summary.fmin_hz = f_min;
    summary.fmax_hz = f_max;
    summary.output_bytes = bytes_written;
    summary.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return summary;
}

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

    uint32_t active_stream = resolve_default_stream_index(*meta);
    if (opts.has_stream) {
        auto switched = engine.select_stream(meta->doc_id, opts.stream_index, &err);
        if (!switched.has_value()) {
            engine.close_document(meta->doc_id);
            summary.error = err.empty() ? "Failed to select requested audio stream" : err;
            return summary;
        }
        meta = std::move(switched);
        active_stream = opts.stream_index;
    }

    if (opts.waveform_mode) {
        auto r = render_waveform_png(engine, *meta, opts, t0);
        r.stream_index_used = active_stream;
        return r;
    }
    if (opts.slice_mode) {
        auto r = render_slice_png(engine, *meta, opts, t0);
        r.stream_index_used = active_stream;
        return r;
    }

    const ComputePreference eff_pref = opts.force_cpu ? ComputePreference::Cpu : opts.backend_pref;
    ScopedComputePreference backend_guard(eff_pref);

    SpectrogramConfig cfg{};
    cfg.stream_index = active_stream;
    cfg.channel_mode = opts.channel_mode;
    cfg.transform_mode = opts.transform_mode;
    cfg.window_size = opts.window_size > 0 ? opts.window_size : default_stft_window_size(meta->sample_rate);
    cfg.zero_pad_factor = opts.zero_pad_factor;
    cfg.adaptive_window = opts.adaptive_window;
    cfg.adaptive_bias = opts.adaptive_bias;
    cfg.reassigned_2d = opts.reassigned_2d;
    cfg.window_fn = opts.window_fn;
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
    summary.stream_index_used = active_stream;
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
