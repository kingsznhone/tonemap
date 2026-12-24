#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace tonemap::host {

struct ParsedTileUri {
    std::string doc_id;
    uint32_t generation_id = 0;
    uint32_t lod = 0;
    uint32_t tile_x = 0;
};

struct ParsedScopeUri {
    std::string doc_id;
    double time_sec = 0.0;
    double bp_low_hz = 0.0;
    double bp_high_hz = 0.0;
    uint32_t bp_slope_db = 24;
};

struct ParsedRtaUri {
    std::string doc_id;
    double time_sec = 0.0;
    bool meter_only = false;
};

struct ParsedWaveUri {
    std::string doc_id;
    double start_sec = 0.0;
    double end_sec = 0.0;
    uint32_t max_columns = 1600;
    std::string channel_mode;
};

/// Percent-decodes a URI path component (e.g. `%20` -> space), preserving literal `+` characters.
[[nodiscard]] std::string url_decode_component(std::string_view encoded);

/// Parses `tonemap://tile/<docId>/<generationId>/<lod>/<tileX>`.
[[nodiscard]] std::optional<ParsedTileUri> parse_tile_uri(std::string_view uri);

/// Parses `tonemap://scope/<docId>/<timeMs>[?lo=...&hi=...&slope=...]`.
[[nodiscard]] std::optional<ParsedScopeUri> parse_scope_uri(std::string_view uri);

/// Parses `tonemap://rta/<docId>/<timeMs>[?meterOnly=1]`.
[[nodiscard]] std::optional<ParsedRtaUri> parse_rta_uri(std::string_view uri);

/// Parses `tonemap://wave/<docId>?t0=<sec>&t1=<sec>&cols=<u32>&ch=<mode>`.
[[nodiscard]] std::optional<ParsedWaveUri> parse_wave_uri(std::string_view uri);

/// Extracts and percent-decodes the normalized relative asset path from `tonemap://app/...`.
[[nodiscard]] std::optional<std::string> parse_app_asset_rel_path(std::string_view uri);

/// Resolves a relative app asset path within `web_dist_root`, enforcing canonical containment
/// via `std::filesystem::path::lexically_relative` and verifying the target is a regular file.
[[nodiscard]] std::optional<std::filesystem::path> resolve_app_asset_path(
    const std::filesystem::path& web_dist_root,
    std::string_view rel_path);

/// Returns the HTTP `Content-Type` header value for a static asset path based on its extension.
[[nodiscard]] std::string_view mime_type_for_path(const std::filesystem::path& path);

}  // namespace tonemap::host
