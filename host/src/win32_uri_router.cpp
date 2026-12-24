#include "win32_uri_router.hpp"
#include "win32_utf8.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <system_error>
#include <vector>

namespace tonemap::host {

namespace {

int hex_digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool parse_u32(std::string_view sv, uint32_t& out) {
    if (sv.empty()) return false;
    uint32_t value = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return false;
    }
    out = value;
    return true;
}

bool parse_finite_double(std::string_view sv, double& out) {
    if (sv.empty()) return false;
    double value = 0.0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || !std::isfinite(value)) {
        return false;
    }
    out = value;
    return true;
}

std::string_view strip_query_and_fragment(std::string_view input) {
    if (const size_t hash_pos = input.find('#'); hash_pos != std::string_view::npos) {
        input = input.substr(0, hash_pos);
    }
    if (const size_t qpos = input.find('?'); qpos != std::string_view::npos) {
        input = input.substr(0, qpos);
    }
    return input;
}

void split_path_and_query(std::string_view input, std::string_view& path_out, std::string_view& query_out) {
    if (const size_t hash_pos = input.find('#'); hash_pos != std::string_view::npos) {
        input = input.substr(0, hash_pos);
    }
    if (const size_t qpos = input.find('?'); qpos != std::string_view::npos) {
        path_out = input.substr(0, qpos);
        query_out = input.substr(qpos + 1);
    } else {
        path_out = input;
        query_out = {};
    }
}

}  // namespace

std::string url_decode_component(std::string_view encoded) {
    std::string out;
    out.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size()) {
            const int hi = hex_digit_value(encoded[i + 1]);
            const int lo = hex_digit_value(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(encoded[i]);
    }
    return out;
}

std::optional<ParsedTileUri> parse_tile_uri(std::string_view uri) {
    constexpr std::string_view kPrefix = "tonemap://tile/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }

    const std::string_view rest = strip_query_and_fragment(uri.substr(kPrefix.size()));

    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos <= rest.size()) {
        size_t slash = rest.find('/', pos);
        if (slash == std::string_view::npos) slash = rest.size();
        const std::string_view part = rest.substr(pos, slash - pos);
        if (!part.empty()) {
            parts.push_back(part);
        }
        if (slash == rest.size()) break;
        pos = slash + 1;
    }
    if (parts.size() != 4) {
        return std::nullopt;
    }

    ParsedTileUri out{};
    out.doc_id = url_decode_component(parts[0]);
    if (out.doc_id.empty() ||
        !parse_u32(parts[1], out.generation_id) ||
        !parse_u32(parts[2], out.lod) ||
        !parse_u32(parts[3], out.tile_x)) {
        return std::nullopt;
    }
    return out;
}

std::optional<ParsedScopeUri> parse_scope_uri(std::string_view uri) {
    constexpr std::string_view kPrefix = "tonemap://scope/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }

    std::string_view rest;
    std::string_view query;
    split_path_and_query(uri.substr(kPrefix.size()), rest, query);

    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= rest.size()) {
        return std::nullopt;
    }

    ParsedScopeUri out{};
    out.doc_id = url_decode_component(rest.substr(0, slash));
    double time_ms = 0.0;
    if (out.doc_id.empty() || !parse_finite_double(rest.substr(slash + 1), time_ms)) {
        return std::nullopt;
    }
    out.time_sec = time_ms * 0.001;

    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string_view::npos) amp = query.size();
        const std::string_view part = query.substr(pos, amp - pos);
        const size_t eq = part.find('=');
        if (eq != std::string_view::npos && eq + 1 < part.size()) {
            const std::string_view key = part.substr(0, eq);
            const std::string_view val = part.substr(eq + 1);
            if (key == "lo") {
                if (!parse_finite_double(val, out.bp_low_hz)) return std::nullopt;
            } else if (key == "hi") {
                if (!parse_finite_double(val, out.bp_high_hz)) return std::nullopt;
            } else if (key == "slope") {
                if (!parse_u32(val, out.bp_slope_db)) return std::nullopt;
            }
        }
        if (amp == query.size()) break;
        pos = amp + 1;
    }

    if (!std::isfinite(out.time_sec) || !std::isfinite(out.bp_low_hz) || !std::isfinite(out.bp_high_hz)) {
        return std::nullopt;
    }
    return out;
}

std::optional<ParsedRtaUri> parse_rta_uri(std::string_view uri) {
    constexpr std::string_view kPrefix = "tonemap://rta/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }

    std::string_view rest;
    std::string_view query;
    split_path_and_query(uri.substr(kPrefix.size()), rest, query);

    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= rest.size()) {
        return std::nullopt;
    }

    ParsedRtaUri out{};
    out.doc_id = url_decode_component(rest.substr(0, slash));
    double time_ms = 0.0;
    if (out.doc_id.empty() || !parse_finite_double(rest.substr(slash + 1), time_ms)) {
        return std::nullopt;
    }
    out.time_sec = time_ms * 0.001;
    if (!std::isfinite(out.time_sec)) {
        return std::nullopt;
    }

    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string_view::npos) amp = query.size();
        const std::string_view part = query.substr(pos, amp - pos);
        if (part == "meterOnly=1") {
            out.meter_only = true;
            break;
        }
        if (amp == query.size()) break;
        pos = amp + 1;
    }
    return out;
}

std::optional<ParsedWaveUri> parse_wave_uri(std::string_view uri) {
    constexpr std::string_view kPrefix = "tonemap://wave/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }

    std::string_view rest;
    std::string_view query;
    split_path_and_query(uri.substr(kPrefix.size()), rest, query);
    while (!rest.empty() && rest.back() == '/') {
        rest.remove_suffix(1);
    }
    if (rest.empty()) {
        return std::nullopt;
    }

    ParsedWaveUri out{};
    out.doc_id = url_decode_component(rest);
    if (out.doc_id.empty()) {
        return std::nullopt;
    }

    bool has_t0 = false;
    bool has_t1 = false;
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string_view::npos) amp = query.size();
        const std::string_view part = query.substr(pos, amp - pos);
        const size_t eq = part.find('=');
        if (eq != std::string_view::npos && eq + 1 < part.size()) {
            const std::string_view key = part.substr(0, eq);
            const std::string_view val = part.substr(eq + 1);
            if (key == "t0") {
                if (!parse_finite_double(val, out.start_sec)) return std::nullopt;
                has_t0 = true;
            } else if (key == "t1") {
                if (!parse_finite_double(val, out.end_sec)) return std::nullopt;
                has_t1 = true;
            } else if (key == "cols") {
                if (!parse_u32(val, out.max_columns)) return std::nullopt;
            } else if (key == "ch") {
                out.channel_mode = url_decode_component(val);
            }
        }
        if (amp == query.size()) break;
        pos = amp + 1;
    }
    if (!has_t0 || !has_t1) {
        return std::nullopt;
    }
    return out;
}

std::optional<std::string> parse_app_asset_rel_path(std::string_view uri) {
    constexpr std::string_view kPrefix = "tonemap://app/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }

    const std::string_view raw = strip_query_and_fragment(uri.substr(kPrefix.size()));

    std::string rel = url_decode_component(raw);
    if (rel.find('\0') != std::string::npos) {
        return std::nullopt;
    }
    while (!rel.empty() && rel.front() == '/') {
        rel.erase(rel.begin());
    }
    if (rel.empty()) {
        rel = "index.html";
    }
    return rel;
}

std::optional<std::filesystem::path> resolve_app_asset_path(
    const std::filesystem::path& web_dist_root,
    std::string_view rel_path) {
    if (web_dist_root.empty() || rel_path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    std::error_code ec_root;
    const std::filesystem::path root = std::filesystem::weakly_canonical(web_dist_root, ec_root);
    if (ec_root || root.empty()) {
        return std::nullopt;
    }

    std::string_view clean_rel = rel_path;
    while (!clean_rel.empty() && clean_rel.front() == '/') {
        clean_rel.remove_prefix(1);
    }
    if (clean_rel.empty()) {
        clean_rel = "index.html";
    }

    const std::filesystem::path rel_fs = path_from_utf8(clean_rel);
    if (rel_fs.is_absolute() || rel_fs.has_root_name() || rel_fs.has_root_directory()) {
        return std::nullopt;
    }

    std::error_code ec_target;
    const std::filesystem::path target = std::filesystem::weakly_canonical(root / rel_fs, ec_target);
    if (ec_target || target.empty()) {
        return std::nullopt;
    }

    const std::filesystem::path relative = target.lexically_relative(root);
    const bool within_root = !relative.empty() &&
                             !relative.is_absolute() &&
                             relative != "." &&
                             *relative.begin() != "..";
    if (!within_root) {
        return std::nullopt;
    }

    std::error_code ec_file;
    if (!std::filesystem::is_regular_file(target, ec_file) || ec_file) {
        return std::nullopt;
    }
    return target;
}

std::string_view mime_type_for_path(const std::filesystem::path& path) {
    std::string ext = utf8_from_path(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".png") return "image/png";
    if (ext == ".webp") return "image/webp";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".wasm") return "application/wasm";
    if (ext == ".woff2") return "font/woff2";
    return "application/octet-stream";
}

}  // namespace tonemap::host
