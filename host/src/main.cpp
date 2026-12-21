#include "embedded_assets.hpp"
#include "platform_host.hpp"
#include "tonemap/engine.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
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

namespace {

std::string find_web_dist_dir(const std::filesystem::path& exe_dir) {
    const std::vector<std::filesystem::path> candidates = {
        exe_dir / "web_dist",
        exe_dir / "web" / "dist",
        exe_dir.parent_path() / "web" / "dist",
        exe_dir.parent_path().parent_path() / "web" / "dist",
        exe_dir.parent_path().parent_path().parent_path() / "web" / "dist",
        std::filesystem::current_path() / "web" / "dist",
    };
    for (const auto& c : candidates) {
        if (std::filesystem::is_regular_file(c / "index.html")) {
            const auto u8 = std::filesystem::weakly_canonical(c).u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
    }
    return {};
}

#ifdef _WIN32
std::vector<std::string> get_utf8_args() {
    std::vector<std::string> out;
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w) return out;
    for (int i = 0; i < argc; ++i) {
        const std::wstring ws(argv_w[i]);
        const int needed = WideCharToMultiByte(
            CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(std::max(0, needed)), '\0');
        if (needed > 0) {
            WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), s.data(), needed, nullptr, nullptr);
        }
        out.push_back(std::move(s));
    }
    LocalFree(argv_w);
    return out;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    args = get_utf8_args();
    (void)argc;
    (void)argv;
#else
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
#endif

    tonemap::host::HostOptions opts{};
    std::filesystem::path exe_dir = std::filesystem::current_path();
    if (!args.empty()) {
        std::error_code ec;
        auto p = std::filesystem::weakly_canonical(
            std::filesystem::path(
                reinterpret_cast<const char8_t*>(args[0].data()),
                reinterpret_cast<const char8_t*>(args[0].data() + args[0].size())),
            ec);
        if (!ec && p.has_parent_path()) {
            exe_dir = p.parent_path();
        }
    }

    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dev") {
            opts.dev_url = "http://localhost:5173";
        } else if (args[i] == "--url" && i + 1 < args.size()) {
            opts.dev_url = args[++i];
        } else if (args[i] == "--web-dir" && i + 1 < args.size()) {
            opts.web_dist_dir = args[++i];
        } else if (!args[i].empty() && args[i][0] != '-') {
            opts.initial_files.push_back(args[i]);
        }
    }

    if (opts.web_dist_dir.empty()) {
        if (tonemap::host::has_embedded_assets()) {
            // In single-EXE / MSIX builds, prefer embedded assets unless a local `web_dist/`
            // sits directly beside the executable (convenient for dev hot-reload).
            const auto adjacent = exe_dir / "web_dist";
            if (std::filesystem::is_regular_file(adjacent / "index.html")) {
                const auto u8 = std::filesystem::weakly_canonical(adjacent).u8string();
                opts.web_dist_dir = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
        } else {
            opts.web_dist_dir = find_web_dist_dir(exe_dir);
        }
    }

    if (opts.dev_url.empty() && opts.web_dist_dir.empty() && !tonemap::host::has_embedded_assets()) {
        std::cerr << "Tonemap: could not locate web/dist/index.html. "
                  << "Run `npm run build` in web/ or pass --dev / --web-dir.\n";
    }

    tonemap::Engine engine;
    engine.prewarm_compute_backend();
    return tonemap::host::run_native_host(engine, opts);
}
