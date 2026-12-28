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

#ifdef _WIN32
std::wstring get_self_exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        if (buf.size() >= 32768u) {
            return {};
        }
        buf.resize(buf.size() * 2u);
    }
}

std::wstring quote_windows_arg(const std::wstring& arg) {
    // Standard Win32 CommandLineToArgvW quoting rules:
    // - Quote empty arguments or arguments containing whitespace / double quotes.
    // - Double backslashes immediately preceding a double quote or the closing quote.
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2u, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2u + 1u, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}
#endif

int cmd_open_gui(const std::vector<std::string>& args) {
#ifdef _WIN32
    const std::wstring self_path = get_self_exe_path();
    std::filesystem::path gui_path = L"tonemap-gui.exe";
    if (!self_path.empty()) {
        const auto dir = std::filesystem::path(self_path).parent_path();
        const auto sibling = dir / L"tonemap-gui.exe";
        std::error_code ec;
        if (std::filesystem::is_regular_file(sibling, ec) && !ec) {
            gui_path = sibling;
        }
    }

    std::wstring cmdline = quote_windows_arg(gui_path.wstring());
    for (size_t i = 2; i < args.size(); ++i) {
        cmdline.push_back(L' ');
        cmdline += quote_windows_arg(tonemap::cli::utf8_to_wide(args[i]));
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
        const auto& a = args[i];
        if (a == "--json") {
            json_mode = true;
        } else if (a == "--pretty") {
            json_mode = true;
            pretty_json = true;
        } else if (a == "-h" || a == "--help") {
            tonemap::cli::print_usage();
            return 0;
        } else {
            std::cerr << "Error: unknown argument '" << a << "' for version.\n"
                      << "Usage: tonemap version [--json|--pretty]\n";
            return 2;
        }
    }
    if (json_mode) {
        const auto bi = tonemap::dsp::compute_backend_info();
        nlohmann::json avail = nlohmann::json::array();
        for (const auto& b : tonemap::dsp::available_compute_backends()) {
            avail.push_back({
                {"kind", tonemap::cli::backend_kind_to_string(b.kind)},
                {"device", b.device_name},
                {"apiVersion", b.api_version},
            });
        }
        nlohmann::json j = {
            {"version", TONEMAP_VERSION_STRING},
            {"backend", {
                {"kind", tonemap::cli::backend_kind_to_string(bi.kind)},
                {"device", bi.device_name},
                {"apiVersion", bi.api_version},
            }},
            {"availableBackends", std::move(avail)},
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
