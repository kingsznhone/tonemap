#include "embedded_assets.hpp"
#include "platform_host.hpp"
#include "tonemap/engine.hpp"
#include "win32_utf8.hpp"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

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
            return tonemap::host::utf8_from_path(std::filesystem::weakly_canonical(c));
        }
    }
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    args = tonemap::host::get_utf8_args();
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
        auto p = std::filesystem::weakly_canonical(tonemap::host::path_from_utf8(args[0]), ec);
        if (!ec && p.has_parent_path()) {
            exe_dir = p.parent_path();
        }
    }

    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dev") {
            opts.dev_url = "http://localhost:5173";
        } else if (args[i] == "--url") {
            if (i + 1 >= args.size()) {
                std::cerr << "Tonemap: option --url requires a value.\n";
                return 2;
            }
            opts.dev_url = args[++i];
        } else if (args[i] == "--web-dir") {
            if (i + 1 >= args.size()) {
                std::cerr << "Tonemap: option --web-dir requires a value.\n";
                return 2;
            }
            opts.web_dist_dir = args[++i];
        } else if (!args[i].empty() && args[i][0] != '-') {
            opts.initial_files.push_back(args[i]);
        } else if (!args[i].empty()) {
            std::cerr << "Tonemap: ignoring unknown option '" << args[i] << "'.\n";
        }
    }

    if (opts.web_dist_dir.empty()) {
        if (tonemap::host::has_embedded_assets()) {
            // In single-EXE / MSIX builds, prefer embedded assets unless a local `web_dist/`
            // sits directly beside the executable (convenient for dev hot-reload).
            const auto adjacent = exe_dir / "web_dist";
            if (std::filesystem::is_regular_file(adjacent / "index.html")) {
                opts.web_dist_dir = tonemap::host::utf8_from_path(std::filesystem::weakly_canonical(adjacent));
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
