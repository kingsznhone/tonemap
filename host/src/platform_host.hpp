#pragma once

#include "tonemap/engine.hpp"

#include <string>
#include <vector>

namespace tonemap::host {

struct HostOptions {
    std::string title = "Tonemap — Audio Spectrogram Analyzer";
    int width = 1560;   // Logical DIPs at 96 DPI (auto-scaled for HiDPI monitors)
    int height = 940;   // Logical DIPs at 96 DPI (auto-scaled for HiDPI monitors)
    std::string dev_url;      // Non-empty -> load Vite dev server (e.g. http://localhost:5173)
    std::string web_dist_dir; // Directory containing built web/dist assets for tonemap://app/
    std::vector<std::string> initial_files;
};

/// Launches the platform-native WebView window and runs its message loop until exit.
int run_native_host(Engine& engine, const HostOptions& options);

}  // namespace tonemap::host
