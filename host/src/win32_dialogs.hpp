#pragma once

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tonemap::host {

/// Opens a native Win32 file picker for audio/media files and returns selected UTF-8 paths.
[[nodiscard]] std::vector<std::string> open_audio_file_dialog(HWND owner, bool multiple);

/// Opens a native Win32 Save As dialog for PNG export and returns the chosen UTF-8 path, if confirmed.
[[nodiscard]] std::optional<std::string> save_png_file_dialog(HWND owner, std::string_view default_name);

}  // namespace tonemap::host

#endif  // _WIN32
