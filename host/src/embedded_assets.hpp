#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tonemap::host {

struct EmbeddedAsset {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

/// Returns true when the frontend bundle (`web/dist`) was compiled into this binary.
bool has_embedded_assets();

/// Looks up an embedded frontend asset by normalized relative path (e.g. "index.html", "assets/index-xxx.js").
std::optional<EmbeddedAsset> find_embedded_asset(std::string_view rel_path);

}  // namespace tonemap::host
