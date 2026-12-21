#include "cli/cli_common.hpp"
#include "cli/cli_embedded_skill.hpp"
#include "tonemap/dsp.hpp"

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
#endif

namespace {

int cmd_open_gui(const std::vector<std::string>& args) {
#ifdef _WIN32
    wchar_t self_buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, self_buf, MAX_PATH);
    std::filesystem::path gui_path = L"tonemap-gui.exe";
    if (n > 0) {
        const auto dir = std::filesystem::path(self_buf).parent_path();
        const auto sibling = dir / L"tonemap-gui.exe";
        if (std::filesystem::is_regular_file(sibling)) {
            gui_path = sibling;
        }
    }

    std::wstring cmdline = L"\"" + gui_path.wstring() + L"\"";
    for (size_t i = 2; i < args.size(); ++i) {
        cmdline += L" \"" + tonemap::cli::utf8_to_wide(args[i]) + L"\"";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::cerr << "Error: failed to launch tonemap-gui.exe (Win32 error " << GetLastError() << ").\n";
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
#else
    (void)args;
    std::cerr << "Error: tonemap-gui desktop host is currently available on Windows.\n";
    return 1;
#endif
}

int cmd_skill(const std::vector<std::string>& args) {
    std::string output_path;
    for (size_t i = 2; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a == "-o" || a == "--output") {
            if (i + 1 >= args.size()) {
                std::cerr << "Error: option " << a << " requires a value.\n";
                return 2;
            }
            output_path = args[++i];
        } else if (a == "-h" || a == "--help") {
            tonemap::cli::print_usage();
            return 0;
        } else {
            std::cerr << "Error: unexpected argument '" << a << "'.\n"
                      << "Usage: tonemap skill [-o <path>]\n";
            return 2;
        }
    }

    const std::string content(tonemap::cli::embedded_skill_markdown());
    if (!tonemap::cli::emit_text_output(content, output_path)) {
        return 1;
    }
    return 0;
}

int cmd_version(const std::vector<std::string>& args) {
    bool json_mode = false;
    bool pretty_json = false;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--json") json_mode = true;
        else if (args[i] == "--pretty") { json_mode = true; pretty_json = true; }
    }
    if (json_mode) {
        const auto bi = tonemap::dsp::compute_backend_info();
        nlohmann::json j = {
            {"version", TONEMAP_VERSION_STRING},
            {"backend", {
                {"kind", tonemap::cli::backend_kind_to_string(bi.kind)},
                {"device", bi.device_name},
                {"apiVersion", bi.api_version},
            }},
        };
        std::cout << (pretty_json ? j.dump(2) : j.dump()) << "\n";
    } else {
        std::cout << "Tonemap " << TONEMAP_VERSION_STRING << "\n";
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    args = tonemap::cli::get_utf8_args();
    (void)argc;
    (void)argv;
#else
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
#endif

    if (args.size() < 2) {
        tonemap::cli::print_usage();
        return 0;
    }

    const std::string& cmd = args[1];
    if (cmd == "version" || cmd == "--version" || cmd == "-V") {
        return cmd_version(args);
    }
    if (cmd == "help" || cmd == "--help" || cmd == "-h") {
        tonemap::cli::print_usage();
        return 0;
    }
    if (cmd == "analyze") {
        return tonemap::cli::cmd_info_or_analyze(true, args);
    }
    if (cmd == "info") {
        return tonemap::cli::cmd_info_or_analyze(false, args);
    }
    if (cmd == "render") {
        return tonemap::cli::cmd_render(args);
    }
    if (cmd == "open") {
        return cmd_open_gui(args);
    }
    if (cmd == "skill") {
        return cmd_skill(args);
    }

    std::cerr << "Error: unknown command '" << cmd << "'.\n"
              << "Expected one of: analyze, info, render, open, skill, version, help.\n";
    return 2;
}
