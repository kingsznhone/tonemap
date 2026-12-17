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
inline constexpr std::array<char, 4> kTileMagic = {'T', 'M', 'T', '1'};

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
};

struct SpectrogramConfig {
    uint32_t stream_index = 0;
    ChannelMode channel_mode = ChannelMode::MonoMix;
    uint32_t channel_index = 0;
    uint32_t window_size = 2048;
    uint32_t zero_pad_factor = 1;
    WindowFunction window_fn = WindowFunction::Hann;
    float kaiser_beta = 8.6f;
    float overlap_ratio = 0.75f;
};

struct AudioDocumentMeta {
    std::string doc_id;
    std::string file_path;
    double duration_sec = 0.0;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t bit_depth = 0;
    uint64_t bitrate = 0;
    std::string codec;
    uint32_t initial_generation_id = 1;
};

struct TileHeader {
    uint32_t generation_id = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    double start_sec = 0.0;
    double step_sec = 0.0;
};

[[nodiscard]] inline uint16_t encode_db(float db) noexcept {
    const float norm = std::clamp((db - kDbMin) / kDbRange, 0.0f, 1.0f);
    return static_cast<uint16_t>(std::lround(norm * 65535.0f));
}

[[nodiscard]] inline float decode_db(uint16_t quantized) noexcept {
    return kDbMin + (static_cast<float>(quantized) / 65535.0f) * kDbRange;
}

/// Serializes TileHeader + uint16 row-major payload into explicit little-endian bytes
/// conforming to docs/protocol.md section 2.2.
[[nodiscard]] inline std::vector<uint8_t> serialize_tile(
    const TileHeader& header,
    const std::vector<uint16_t>& quantized_db) {
    std::vector<uint8_t> out;
    out.reserve(32 + quantized_db.size() * sizeof(uint16_t));

    auto append_u32 = [&out](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    };

    auto append_f64 = [&out](double v) {
        uint64_t bits = 0;
        static_assert(sizeof(double) == sizeof(uint64_t));
        std::memcpy(&bits, &v, sizeof(bits));
        for (int i = 0; i < 8; ++i) {
            out.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
        }
    };

    out.insert(out.end(), kTileMagic.begin(), kTileMagic.end());
    append_u32(header.generation_id);
    append_u32(header.width);
    append_u32(header.height);
    append_f64(header.start_sec);
    append_f64(header.step_sec);

    for (uint16_t q : quantized_db) {
        out.push_back(static_cast<uint8_t>(q & 0xFFu));
        out.push_back(static_cast<uint8_t>((q >> 8) & 0xFFu));
    }

    return out;
}

}  // namespace tonemap
