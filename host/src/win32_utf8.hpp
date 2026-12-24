#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace tonemap::host {

/// Constructs a `std::filesystem::path` from a UTF-8 encoded string without locale dependence.
[[nodiscard]] inline std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::filesystem::path(
        reinterpret_cast<const char8_t*>(utf8.data()),
        reinterpret_cast<const char8_t*>(utf8.data() + utf8.size()));
}

/// Converts a `std::filesystem::path` to a UTF-8 encoded `std::string`.
[[nodiscard]] inline std::string utf8_from_path(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

#ifdef _WIN32

/// Converts a UTF-8 string view to a UTF-16 `std::wstring` via Win32 `MultiByteToWideChar`.
[[nodiscard]] inline std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

/// Converts a UTF-16 string view to a UTF-8 `std::string` via Win32 `WideCharToMultiByte`.
[[nodiscard]] inline std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

/// Returns the current process command-line arguments decoded as UTF-8 strings.
[[nodiscard]] inline std::vector<std::string> get_utf8_args() {
    std::vector<std::string> out;
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w) return out;
    if (argc > 0) {
        out.reserve(static_cast<size_t>(argc));
    }
    for (int i = 0; i < argc; ++i) {
        out.push_back(argv_w[i] ? wide_to_utf8(argv_w[i]) : std::string{});
    }
    LocalFree(argv_w);
    return out;
}

#endif  // _WIN32

}  // namespace tonemap::host
