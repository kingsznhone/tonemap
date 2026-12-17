#include "tonemap/engine.hpp"

namespace tonemap {

std::optional<AudioDocumentMeta> Engine::open_document(const std::string& utf8_path) {
    // TODO(Phase 1): Wire FFmpeg avformat_open_input + AudioDecoder + PCM chunk LRU cache.
    if (utf8_path.empty()) {
        return std::nullopt;
    }

    AudioDocumentMeta meta{};
    meta.doc_id = "doc-1";
    meta.file_path = utf8_path;
    meta.initial_generation_id = next_generation_id_;
    return meta;
}

uint32_t Engine::configure(const std::string& /*doc_id*/, const SpectrogramConfig& /*config*/) {
    // TODO(Phase 1): Cancel previous generation token and rebuild LOD schedule.
    return ++next_generation_id_;
}

std::optional<std::vector<uint8_t>> Engine::render_tile(
    const std::string& /*doc_id*/,
    uint32_t generation_id,
    uint32_t /*lod*/,
    uint32_t /*tile_x*/) {
    // TODO(Phase 1): Compute STFT columns via FFTW3/PocketFFT and serialize TMT1 tile.
    TileHeader header{};
    header.generation_id = generation_id;
    header.width = 0;
    header.height = 0;
    return serialize_tile(header, {});
}

void Engine::close_document(const std::string& /*doc_id*/) {
    // TODO(Phase 1): Release decoder handle and evict associated LRU cache entries.
}

}  // namespace tonemap
