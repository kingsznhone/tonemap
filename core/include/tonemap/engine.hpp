#pragma once

#include "tonemap/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tonemap {

class Engine {
public:
    Engine() = default;
    ~Engine() = default;

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    /// Opens an audio file via FFmpeg and initializes metadata + LOD pyramid plan.
    [[nodiscard]] std::optional<AudioDocumentMeta> open_document(const std::string& utf8_path);

    /// Updates FFT parameters, increments generation_id, and cancels obsolete tile jobs.
    [[nodiscard]] uint32_t configure(const std::string& doc_id, const SpectrogramConfig& config);

    /// Computes or fetches a serialized TMT1 binary tile for the given coordinates.
    [[nodiscard]] std::optional<std::vector<uint8_t>> render_tile(
        const std::string& doc_id,
        uint32_t generation_id,
        uint32_t lod,
        uint32_t tile_x);

    void close_document(const std::string& doc_id);

private:
    uint32_t next_generation_id_ = 1;
};

}  // namespace tonemap
