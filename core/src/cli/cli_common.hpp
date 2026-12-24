#pragma once

#include "tonemap/types.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace tonemap::cli {

#ifdef _WIN32
std::string wide_to_utf8(const std::wstring& ws);
std::wstring utf8_to_wide(const std::string& s);
std::vector<std::string> get_utf8_args();
#endif

std::filesystem::path utf8_to_path(const std::string& utf8);
std::string path_to_utf8(const std::filesystem::path& p);

double round2(double v) noexcept;
double round3(double v) noexcept;

[[nodiscard]] bool parse_uint_flag(
    const char* flag_name,
    const std::string& raw,
    uint32_t& out,
    uint32_t min_val = 0u,
    uint32_t max_val = std::numeric_limits<uint32_t>::max());

[[nodiscard]] bool parse_float_flag(
    const char* flag_name,
    const std::string& raw,
    float& out);

[[nodiscard]] bool parse_double_flag(
    const char* flag_name,
    const std::string& raw,
    double& out);

const char* backend_kind_to_string(ComputeBackendKind kind) noexcept;
std::string clip_mask_to_label(uint8_t mask);

void print_usage();
bool has_audio_extension(const std::filesystem::path& p);
std::vector<std::string> expand_inputs(const std::vector<std::string>& raw_targets, bool recursive);
nlohmann::json build_meta_json(const AudioDocumentMeta& meta);
bool emit_text_output(const std::string& content, const std::string& output_path);

int cmd_info_or_analyze(bool do_analyze, const std::vector<std::string>& args);
int cmd_render(const std::vector<std::string>& args);

}  // namespace tonemap::cli
