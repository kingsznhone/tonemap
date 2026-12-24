#ifdef _WIN32

#include "embedded_assets.hpp"
#include "platform_host.hpp"
#include "rpc_dispatcher.hpp"
#include "serial_worker.hpp"
#include "../resources/resource.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl.h>

#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <wil/com.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <sstream>
#include <string>
#include <vector>

namespace tonemap::host {

namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::Make;

constexpr UINT kWmAppDispatch = WM_APP + 101;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaBorderColor = 34;
constexpr DWORD kDwmwaCaptionColor = 35;
constexpr DWORD kDwmwaTextColor = 36;

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring mime_type_for_extension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (ext == ".html" || ext == ".htm") return L"text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return L"application/javascript; charset=utf-8";
    if (ext == ".css") return L"text/css; charset=utf-8";
    if (ext == ".json") return L"application/json; charset=utf-8";
    if (ext == ".svg") return L"image/svg+xml";
    if (ext == ".png") return L"image/png";
    if (ext == ".webp") return L"image/webp";
    if (ext == ".ico") return L"image/x-icon";
    if (ext == ".wasm") return L"application/wasm";
    if (ext == ".woff2") return L"font/woff2";
    return L"application/octet-stream";
}

std::vector<std::string> show_open_audio_dialog(HWND owner, bool multiple) {
    std::vector<std::string> results;
    wil::com_ptr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
        return results;
    }

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    opts |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST;
    if (multiple) opts |= FOS_ALLOWMULTISELECT;
    dlg->SetOptions(opts);

    static const COMDLG_FILTERSPEC kFilters[] = {
        {L"Audio Files",
         L"*.flac;*.wav;*.mp3;*.m4a;*.m4b;*.aac;*.adts;*.opus;*.ogg;*.oga;"
         L"*.wv;*.ape;*.tak;*.tta;*.shn;*.mpc;*.dsf;*.dff;*.aiff;*.aif;*.aifc;"
         L"*.caf;*.w64;*.rf64;*.au;*.snd;*.alac;*.ac3;*.eac3;*.dts;*.thd;*.mlp;"
         L"*.mp2;*.m2a;*.wma;*.amr;*.oma;*.ra;*.mka"},
        {L"Video / Containers",
         L"*.mp4;*.mkv;*.mov;*.webm;*.avi;*.ts;*.m2ts;*.flv;*.vob;*.m4v;*.wmv"},
        {L"All Files", L"*.*"},
    };
    dlg->SetFileTypes(static_cast<UINT>(std::size(kFilters)), kFilters);
    dlg->SetTitle(L"Open Audio File — Tonemap");

    if (SUCCEEDED(dlg->Show(owner))) {
        wil::com_ptr<IShellItemArray> items;
        if (SUCCEEDED(dlg->GetResults(&items))) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i) {
                wil::com_ptr<IShellItem> item;
                if (SUCCEEDED(items->GetItemAt(i, &item))) {
                    wil::unique_cotaskmem_string path;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                        results.push_back(wide_to_utf8(path.get()));
                    }
                }
            }
        }
    }
    return results;
}

std::optional<std::string> show_save_png_dialog(HWND owner, const std::string& default_name) {
    wil::com_ptr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
        return std::nullopt;
    }

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);

    static const COMDLG_FILTERSPEC kFilters[] = {
        {L"PNG Image", L"*.png"},
    };
    dlg->SetFileTypes(1, kFilters);
    dlg->SetDefaultExtension(L"png");
    dlg->SetFileName(utf8_to_wide(default_name).c_str());
    dlg->SetTitle(L"Export Spectrogram PNG — Tonemap");

    if (SUCCEEDED(dlg->Show(owner))) {
        wil::com_ptr<IShellItem> item;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            wil::unique_cotaskmem_string path;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                return wide_to_utf8(path.get());
            }
        }
    }
    return std::nullopt;
}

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

std::optional<ParsedScopeUri> parse_scope_uri(const std::string& uri) {
    constexpr std::string_view kPrefix = "tonemap://scope/";
    if (uri.rfind(kPrefix, 0) != 0) return std::nullopt;
    std::string rest = uri.substr(kPrefix.size());
    std::string query;
    const size_t qpos = rest.find('?');
    if (qpos != std::string::npos) {
        query = rest.substr(qpos + 1);
        rest.resize(qpos);
    }
    const size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size()) return std::nullopt;
    try {
        ParsedScopeUri out;
        out.doc_id = rest.substr(0, slash);
        out.time_sec = std::stod(rest.substr(slash + 1)) * 0.001;
        if (!query.empty()) {
            size_t pos = 0;
            while (pos < query.size()) {
                size_t amp = query.find('&', pos);
                if (amp == std::string::npos) amp = query.size();
                const std::string_view part(query.data() + pos, amp - pos);
                const size_t eq = part.find('=');
                if (eq != std::string_view::npos && eq + 1 < part.size()) {
                    const std::string_view key = part.substr(0, eq);
                    const std::string val(part.substr(eq + 1));
                    if (key == "lo") out.bp_low_hz = std::stod(val);
                    else if (key == "hi") out.bp_high_hz = std::stod(val);
                    else if (key == "slope") out.bp_slope_db = static_cast<uint32_t>(std::stoul(val));
                }
                pos = amp + 1;
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<ParsedRtaUri> parse_rta_uri(const std::string& uri) {
    constexpr std::string_view kPrefix = "tonemap://rta/";
    if (uri.rfind(kPrefix, 0) != 0) return std::nullopt;
    std::string rest = uri.substr(kPrefix.size());
    bool meter_only = false;
    const size_t qpos = rest.find('?');
    if (qpos != std::string::npos) {
        const std::string query = rest.substr(qpos + 1);
        meter_only = (query.find("meterOnly=1") != std::string::npos);
        rest.resize(qpos);
    }
    const size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= rest.size()) return std::nullopt;
    try {
        ParsedRtaUri out;
        out.doc_id = rest.substr(0, slash);
        out.time_sec = std::stod(rest.substr(slash + 1)) * 0.001;
        out.meter_only = meter_only;
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

struct ParsedTileUri {
    std::string doc_id;
    uint32_t generation_id = 0;
    uint32_t lod = 0;
    uint32_t tile_x = 0;
};

std::optional<ParsedTileUri> parse_tile_uri(const std::string& uri) {
    constexpr std::string_view kPrefix = "tonemap://tile/";
    if (uri.rfind(kPrefix, 0) != 0) {
        return std::nullopt;
    }

    std::string rest = uri.substr(kPrefix.size());
    const size_t qpos = rest.find('?');
    if (qpos != std::string::npos) {
        rest.resize(qpos);
    }

    std::vector<std::string> parts;
    std::stringstream ss(rest);
    std::string item;
    while (std::getline(ss, item, '/')) {
        if (!item.empty()) parts.push_back(item);
    }
    if (parts.size() != 4) {
        return std::nullopt;
    }

    try {
        ParsedTileUri out{};
        out.doc_id = parts[0];
        out.generation_id = static_cast<uint32_t>(std::stoul(parts[1]));
        out.lod = static_cast<uint32_t>(std::stoul(parts[2]));
        out.tile_x = static_cast<uint32_t>(std::stoul(parts[3]));
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

struct AppState : std::enable_shared_from_this<AppState> {
    HWND hwnd = nullptr;
    Engine* engine = nullptr;
    HostOptions options;
    std::unique_ptr<RpcDispatcher> dispatcher;

    wil::com_ptr<ICoreWebView2Environment> env;
    wil::com_ptr<ICoreWebView2Controller> controller;
    wil::com_ptr<ICoreWebView2> webview;
    bool initial_files_dispatched = false;
    std::atomic<bool> shutting_down{false};

    std::mutex queue_mutex;
    std::queue<std::function<void()>> ui_tasks;
    std::unique_ptr<SerialWorker> scope_worker;
    std::unique_ptr<SerialWorker> rpc_worker;
    std::unique_ptr<SerialWorker> selection_worker;
    std::mutex selection_cancel_mutex;
    std::shared_ptr<std::atomic<bool>> active_selection_cancel;
    std::atomic<uint64_t> latest_scope_seq{0};
    std::atomic<uint64_t> latest_rta_full_seq{0};
    std::atomic<uint64_t> latest_rta_meter_seq{0};

    ~AppState() {
        shutting_down.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(selection_cancel_mutex);
            if (active_selection_cancel) {
                active_selection_cancel->store(true, std::memory_order_release);
            }
        }
        // Finish jobs while the UI queue, Engine and WebView still exist.
        selection_worker.reset();
        rpc_worker.reset();
        scope_worker.reset();
        drain_ui_tasks();
    }

    void post_ui(std::function<void()> fn) {
        if (shutting_down.load(std::memory_order_acquire)) return;
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            ui_tasks.push(std::move(fn));
        }
        if (hwnd != nullptr) {
            PostMessageW(hwnd, kWmAppDispatch, 0, 0);
        }
    }

    void drain_ui_tasks() {
        std::queue<std::function<void()>> local;
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            std::swap(local, ui_tasks);
        }
        while (!local.empty()) {
            auto fn = std::move(local.front());
            local.pop();
            if (fn) fn();
        }
    }

    void post_json_to_web(const std::string& json_utf8) {
        if (!webview) return;
        const std::wstring wide = utf8_to_wide(json_utf8);
        webview->PostWebMessageAsJson(wide.c_str());
    }

    void resize_webview() {
        if (!controller || !hwnd) return;
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        controller->put_Bounds(bounds);
    }

    void handle_scope_request(
        const ParsedScopeUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!env || !engine || shutting_down.load(std::memory_order_acquire)) return;
        wil::com_ptr<ICoreWebView2Deferral> deferral;
        if (FAILED(args->GetDeferral(&deferral))) return;
        wil::com_ptr<ICoreWebView2WebResourceRequestedEventArgs> request = args;
        if (!scope_worker) scope_worker = std::make_unique<SerialWorker>();
        const uint64_t seq = latest_scope_seq.fetch_add(1, std::memory_order_acq_rel) + 1u;
        std::weak_ptr<AppState> weak_self = shared_from_this();
        scope_worker->enqueue([weak_self, seq, parsed, request = std::move(request), deferral = std::move(deferral)]() mutable {
            auto st = weak_self.lock();
            if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
            // Drop superseded scope timestamps immediately without decoding stale PCM.
            std::vector<uint8_t> payload;
            if (seq == st->latest_scope_seq.load(std::memory_order_acquire)) {
                try {
                    payload = st->engine->sample_stereo_scope(
                        parsed.doc_id,
                        parsed.time_sec,
                        16384u,
                        parsed.bp_low_hz,
                        parsed.bp_high_hz,
                        parsed.bp_slope_db);
                } catch (...) {
                    // Still complete the deferred request on the UI thread.
                }
            }
            st->post_ui([weak_self, payload = std::move(payload), request = std::move(request),
                         deferral = std::move(deferral)]() {
                if (auto s = weak_self.lock()) {
                    s->complete_scope_request(payload, request.get());
                }
                deferral->Complete();
            });
        });
    }

    void handle_rta_request(
        const ParsedRtaUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!env || !engine || shutting_down.load(std::memory_order_acquire)) return;
        wil::com_ptr<ICoreWebView2Deferral> deferral;
        if (FAILED(args->GetDeferral(&deferral))) return;
        wil::com_ptr<ICoreWebView2WebResourceRequestedEventArgs> request = args;
        if (!scope_worker) scope_worker = std::make_unique<SerialWorker>();
        auto& seq_counter = parsed.meter_only ? latest_rta_meter_seq : latest_rta_full_seq;
        const uint64_t seq = seq_counter.fetch_add(1, std::memory_order_acq_rel) + 1u;
        std::weak_ptr<AppState> weak_self = shared_from_this();
        scope_worker->enqueue([weak_self, seq, parsed, request = std::move(request), deferral = std::move(deferral)]() mutable {
            auto st = weak_self.lock();
            if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
            auto& cur_counter = parsed.meter_only ? st->latest_rta_meter_seq : st->latest_rta_full_seq;
            // Drop superseded RTA/meter timestamps immediately so rapid scrubbing never builds a backlog.
            std::vector<uint8_t> payload;
            if (seq == cur_counter.load(std::memory_order_acquire)) {
                try {
                    payload = st->engine->sample_stereo_rta(parsed.doc_id, parsed.time_sec, parsed.meter_only);
                } catch (...) {
                    // Still complete the deferred request on the UI thread.
                }
            }
            st->post_ui([weak_self, payload = std::move(payload), request = std::move(request),
                         deferral = std::move(deferral)]() {
                if (auto s = weak_self.lock()) {
                    s->complete_scope_request(payload, request.get());
                }
                deferral->Complete();
            });
        });
    }

    void complete_scope_request(
        const std::vector<uint8_t>& payload,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!env) return;
        wil::com_ptr<ICoreWebView2WebResourceResponse> resp;
        if (!payload.empty()) {
            wil::com_ptr<IStream> stream;
            stream.attach(SHCreateMemStream(payload.data(), static_cast<UINT>(payload.size())));
            env->CreateWebResourceResponse(
                stream.get(),
                200,
                L"OK",
                L"Content-Type: application/octet-stream\r\n"
                L"Access-Control-Allow-Origin: *\r\n"
                L"Cache-Control: no-store",
                &resp);
        } else {
            env->CreateWebResourceResponse(
                nullptr, 404, L"Not Found", L"Access-Control-Allow-Origin: *", &resp);
        }
        if (resp) args->put_Response(resp.get());
    }

    void handle_tile_request(
        const ParsedTileUri& parsed,
        wil::com_ptr<ICoreWebView2WebResourceRequestedEventArgs> args) {
        if (shutting_down.load(std::memory_order_acquire) || !engine) return;
        wil::com_ptr<ICoreWebView2Deferral> deferral;
        if (FAILED(args->GetDeferral(&deferral))) {
            return;
        }

        std::weak_ptr<AppState> weak_self = shared_from_this();
        engine->render_tile_async(
            parsed.doc_id,
            parsed.generation_id,
            parsed.lod,
            parsed.tile_x,
            [weak_self, args = std::move(args), deferral = std::move(deferral)](TileResult result) mutable {
                auto self = weak_self.lock();
                if (!self || self->shutting_down.load(std::memory_order_acquire)) {
                    return;
                }
                // Allocate & copy tile stream on the worker thread so large 8-16 MB payloads
                // never stall the Win32 HWND message loop with synchronous memcpy.
                wil::com_ptr<IStream> stream;
                const TileStatus status = result.status;
                if (status == TileStatus::Ok && !result.payload.empty()) {
                    stream.attach(SHCreateMemStream(
                        result.payload.data(),
                        static_cast<UINT>(result.payload.size())));
                }
                result.payload.clear();
                result.payload.shrink_to_fit();

                self->post_ui([weak_self, args = std::move(args), deferral = std::move(deferral), status, stream = std::move(stream)]() mutable {
                    auto st = weak_self.lock();
                    if (!st) return;
                    if (st->env) {
                        wil::com_ptr<ICoreWebView2WebResourceResponse> resp;
                        if (status == TileStatus::Ok && stream) {
                            st->env->CreateWebResourceResponse(
                                stream.get(),
                                200,
                                L"OK",
                                L"Content-Type: application/octet-stream\r\n"
                                L"Access-Control-Allow-Origin: *\r\n"
                                L"Cache-Control: no-store",
                                &resp);
                        } else if (status == TileStatus::StaleGeneration || status == TileStatus::Cancelled) {
                            st->env->CreateWebResourceResponse(
                                nullptr,
                                410,
                                L"Gone",
                                L"Access-Control-Allow-Origin: *",
                                &resp);
                        } else {
                            st->env->CreateWebResourceResponse(
                                nullptr,
                                404,
                                L"Not Found",
                                L"Access-Control-Allow-Origin: *",
                                &resp);
                        }
                        if (resp) {
                            args->put_Response(resp.get());
                        }
                    }
                    deferral->Complete();
                });
            });
    }

    void handle_app_asset_request(
        const std::string& uri,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        constexpr std::string_view kPrefix = "tonemap://app/";
        std::string rel = uri.size() > kPrefix.size() ? uri.substr(kPrefix.size()) : "index.html";
        const size_t qpos = rel.find('?');
        if (qpos != std::string::npos) rel.resize(qpos);
        const size_t hpos = rel.find('#');
        if (hpos != std::string::npos) rel.resize(hpos);
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        if (rel.empty()) rel = "index.html";

        wil::com_ptr<ICoreWebView2WebResourceResponse> resp;
        auto build_response = [&](const uint8_t* bytes, size_t size, const std::filesystem::path& mime_path) {
            wil::com_ptr<IStream> stream;
            stream.attach(SHCreateMemStream(bytes, static_cast<UINT>(size)));
            const std::wstring headers =
                L"Content-Type: " + mime_type_for_extension(mime_path) +
                L"\r\nAccess-Control-Allow-Origin: *\r\nCache-Control: no-cache";
            env->CreateWebResourceResponse(stream.get(), 200, L"OK", headers.c_str(), &resp);
        };

        // 1) Serve from disk when an external web_dist directory is configured (dev override).
        if (!options.web_dist_dir.empty()) {
            std::error_code ec;
            const std::filesystem::path root = std::filesystem::weakly_canonical(
                std::filesystem::path(
                    reinterpret_cast<const char8_t*>(options.web_dist_dir.data()),
                    reinterpret_cast<const char8_t*>(options.web_dist_dir.data() + options.web_dist_dir.size())),
                ec);
            const std::filesystem::path target = std::filesystem::weakly_canonical(
                root / std::filesystem::path(
                           reinterpret_cast<const char8_t*>(rel.data()),
                           reinterpret_cast<const char8_t*>(rel.data() + rel.size())),
                ec);

            const bool within_root = !ec && target.wstring().rfind(root.wstring(), 0) == 0;
            if (within_root && std::filesystem::is_regular_file(target, ec)) {
                std::ifstream ifs(target, std::ios::binary | std::ios::ate);
                if (ifs) {
                    const auto size = ifs.tellg();
                    ifs.seekg(0, std::ios::beg);
                    std::vector<uint8_t> buf(static_cast<size_t>(size));
                    if (size > 0) {
                        ifs.read(reinterpret_cast<char*>(buf.data()), size);
                    }
                    build_response(buf.data(), buf.size(), target);
                }
            }
        }

        // 2) Fall back to embedded frontend bundle (single-EXE Portable & MSIX).
        if (!resp) {
            if (const auto asset = find_embedded_asset(rel)) {
                build_response(asset->data, asset->size, std::filesystem::path(rel));
            }
        }

        if (!resp) {
            env->CreateWebResourceResponse(
                nullptr, 404, L"Not Found", L"Access-Control-Allow-Origin: *", &resp);
        }
        if (resp) {
            args->put_Response(resp.get());
        }
    }
};

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
            const UINT dpi = GetDpiForWindow(hwnd);
            const float scale = (dpi > 0 ? static_cast<float>(dpi) : 96.0f) / 96.0f;
            mmi->ptMinTrackSize.x = static_cast<LONG>(740.0f * scale);
            mmi->ptMinTrackSize.y = static_cast<LONG>(540.0f * scale);
            return 0;
        }
        case WM_ERASEBKGND:
            if (state && state->controller) return 1;
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        case WM_SIZE:
            if (state) state->resize_webview();
            return 0;
        case WM_SETFOCUS:
            if (state && state->controller) {
                state->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            }
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wparam) != WA_INACTIVE && state && state->controller) {
                state->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            }
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        case WM_EXITSIZEMOVE:
            if (state && state->controller) {
                state->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            }
            return 0;
        case WM_SYSCOMMAND:
            // Suppress bare Alt key system-menu activation so pressing Alt on the canvas
            // never traps keyboard/pointer focus until the next mouse click.
            if ((wparam & 0xFFF0) == SC_KEYMENU) {
                return 0;
            }
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        case kWmAppDispatch:
            if (state) state->drain_ui_tasks();
            return 0;
        case WM_DROPFILES: {
            if (state) {
                HDROP hdrop = reinterpret_cast<HDROP>(wparam);
                const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
                std::vector<std::string> paths;
                paths.reserve(count);
                for (UINT i = 0; i < count; ++i) {
                    const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring wpath(len + 1, L'\0');
                        DragQueryFileW(hdrop, i, wpath.data(), len + 1);
                        wpath.resize(len);
                        paths.push_back(wide_to_utf8(wpath));
                    }
                }
                DragFinish(hdrop);
                if (!paths.empty()) {
                    state->post_json_to_web(RpcDispatcher::make_file_dropped_event(paths));
                }
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

std::wstring get_webview_user_data_dir() {
    wil::unique_cotaskmem_string local_app_data;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local_app_data)) &&
        local_app_data) {
        base = std::filesystem::path(local_app_data.get());
    } else {
        base = std::filesystem::temp_directory_path();
    }
    return (base / L"Tonemap" / L"WebView2").wstring();
}

}  // namespace

int run_native_host(Engine& engine, const HostOptions& options) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        return 1;
    }

    auto state = std::make_shared<AppState>();
    state->engine = &engine;
    state->options = options;

    const wchar_t* kClassName = L"TonemapMainWindowClass";
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HICON icon_big = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON icon_small = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = icon_big;
    wc.hIconSm = icon_small;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(11, 13, 18));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    // Compute DPI-aware physical window size (options.width/height are logical 96-DPI DIPs)
    // and center cleanly inside the primary monitor's taskbar-aware work area.
    const POINT pt_zero{0, 0};
    HMONITOR hmon = MonitorFromPoint(pt_zero, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT work{0, 0, 1920, 1080};
    if (GetMonitorInfoW(hmon, &mi)) {
        work = mi.rcWork;
    }
    const UINT sys_dpi = GetDpiForSystem();
    const float dpi_scale = (sys_dpi > 0 ? static_cast<float>(sys_dpi) : 96.0f) / 96.0f;
    const int work_w = work.right - work.left;
    const int work_h = work.bottom - work.top;
    const int scaled_w = static_cast<int>(std::lround(static_cast<float>(options.width) * dpi_scale));
    const int scaled_h = static_cast<int>(std::lround(static_cast<float>(options.height) * dpi_scale));
    const int win_w = std::min(scaled_w, static_cast<int>(work_w * 0.90));
    const int win_h = std::min(scaled_h, static_cast<int>(work_h * 0.90));
    const int win_x = work.left + std::max(0, (work_w - win_w) / 2);
    const int win_y = work.top + std::max(0, (work_h - win_h) / 2);

    const std::wstring wtitle = utf8_to_wide(options.title);
    state->hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kClassName,
        wtitle.c_str(),
        WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
        win_x, win_y,
        win_w, win_h,
        nullptr, nullptr, wc.hInstance, state.get());

    if (!state->hwnd) {
        CoUninitialize();
        return 1;
    }

    if (icon_big) SendMessageW(state->hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
    if (icon_small) SendMessageW(state->hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small));

    BOOL dark_mode = TRUE;
    DwmSetWindowAttribute(state->hwnd, kDwmwaUseImmersiveDarkMode, &dark_mode, sizeof(dark_mode));
    // Blend Windows 11 native titlebar seamlessly into the #11151e top toolbar
    COLORREF caption_color = RGB(17, 21, 30);
    COLORREF text_color = RGB(230, 234, 242);
    COLORREF border_color = RGB(34, 41, 56);
    DwmSetWindowAttribute(state->hwnd, kDwmwaCaptionColor, &caption_color, sizeof(caption_color));
    DwmSetWindowAttribute(state->hwnd, kDwmwaTextColor, &text_color, sizeof(text_color));
    DwmSetWindowAttribute(state->hwnd, kDwmwaBorderColor, &border_color, sizeof(border_color));

    PlatformDialogs dialogs{};
    dialogs.open_audio_dialog = [hwnd = state->hwnd](bool multiple) {
        return show_open_audio_dialog(hwnd, multiple);
    };
    dialogs.save_png_dialog = [hwnd = state->hwnd](const std::string& default_name) {
        return show_save_png_dialog(hwnd, default_name);
    };
    state->dispatcher = std::make_unique<RpcDispatcher>(engine, std::move(dialogs));

    // Wire asynchronous engine events -> WebView UI thread using weak_ptr lifetime guard
    std::weak_ptr<AppState> weak_state = state;
    EngineCallbacks cbs{};
    cbs.on_progress = [weak_state](const std::string& doc_id, double ratio) {
        auto st = weak_state.lock();
        if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
        auto payload = RpcDispatcher::make_progress_event(doc_id, ratio);
        st->post_ui([weak_state, payload = std::move(payload)]() {
            if (auto s = weak_state.lock()) s->post_json_to_web(payload);
        });
    };
    cbs.on_metrics = [weak_state](const AudioMetrics& m) {
        auto st = weak_state.lock();
        if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
        auto payload = RpcDispatcher::make_metrics_event(m);
        st->post_ui([weak_state, payload = std::move(payload)]() {
            if (auto s = weak_state.lock()) s->post_json_to_web(payload);
        });
    };
    cbs.on_playback_sync = [weak_state](const PlaybackClockAnchor& a) {
        auto st = weak_state.lock();
        if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
        auto payload = RpcDispatcher::make_playback_sync_event(a);
        st->post_ui([weak_state, payload = std::move(payload)]() {
            if (auto s = weak_state.lock()) s->post_json_to_web(payload);
        });
    };
    engine.set_callbacks(std::move(cbs));

    // Configure WebView2 custom scheme "tonemap://" and consistent sRGB color profile
    // (prevents Windows 11 HDR/ACM scRGB shadow washout so live display matches exported PNGs 1:1)
    auto env_options = Make<CoreWebView2EnvironmentOptions>();
    env_options->put_AdditionalBrowserArguments(L"--force-color-profile=srgb");
    auto scheme_reg = Make<CoreWebView2CustomSchemeRegistration>(L"tonemap");
    scheme_reg->put_TreatAsSecure(TRUE);
    scheme_reg->put_HasAuthorityComponent(TRUE);
    const WCHAR* allowed_origins[] = {L"*"};
    scheme_reg->SetAllowedOrigins(1, allowed_origins);
    ICoreWebView2CustomSchemeRegistration* registrations[] = {scheme_reg.Get()};
    env_options->SetCustomSchemeRegistrations(1, registrations);

    const std::wstring user_data_dir = get_webview_user_data_dir();
    AppState* raw_state = state.get();

    hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_dir.c_str(),
        env_options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [raw_state](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) {
                    MessageBoxW(
                        raw_state->hwnd,
                        L"Failed to initialize Microsoft Edge WebView2 Runtime.",
                        L"Tonemap Error",
                        MB_OK | MB_ICONERROR);
                    PostQuitMessage(1);
                    return result;
                }
                raw_state->env = env;

                return env->CreateCoreWebView2Controller(
                    raw_state->hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [raw_state](HRESULT ctrl_res, ICoreWebView2Controller* ctrl) -> HRESULT {
                            if (FAILED(ctrl_res) || !ctrl) {
                                PostQuitMessage(1);
                                return ctrl_res;
                            }
                            raw_state->controller = ctrl;
                            ctrl->get_CoreWebView2(&raw_state->webview);

                            if (auto ctrl2 = raw_state->controller.try_query<ICoreWebView2Controller2>()) {
                                COREWEBVIEW2_COLOR bg{255, 11, 13, 18};
                                ctrl2->put_DefaultBackgroundColor(bg);
                            }

                            wil::com_ptr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(raw_state->webview->get_Settings(&settings)) && settings) {
                                settings->put_IsWebMessageEnabled(TRUE);
                                settings->put_AreDefaultScriptDialogsEnabled(TRUE);
                                settings->put_AreDefaultContextMenusEnabled(FALSE);
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_IsZoomControlEnabled(FALSE);
                                settings->put_AreDevToolsEnabled(raw_state->options.dev_url.empty() ? FALSE : TRUE);
                                // Disable Edge browser hotkeys (Ctrl+R reload, F5, Ctrl+F/G/J/P/U, Alt+Left/Right)
                                // so Tonemap behaves as a pure native desktop app.
                                if (auto settings3 = settings.try_query<ICoreWebView2Settings3>()) {
                                    settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
                                }
                            }

                            raw_state->resize_webview();

                            // Intercept all tonemap:// custom scheme requests
                            raw_state->webview->AddWebResourceRequestedFilter(
                                L"tonemap://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

                            EventRegistrationToken req_token{};
                            raw_state->webview->add_WebResourceRequested(
                                Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                    [raw_state](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                        wil::com_ptr<ICoreWebView2WebResourceRequest> req;
                                        if (FAILED(args->get_Request(&req)) || !req) return S_OK;
                                        wil::unique_cotaskmem_string uri_w;
                                        if (FAILED(req->get_Uri(&uri_w)) || !uri_w) return S_OK;

                                        const std::string uri = wide_to_utf8(uri_w.get());
                                        if (auto parsed = parse_tile_uri(uri)) {
                                            raw_state->handle_tile_request(*parsed, args);
                                        } else if (auto rta = parse_rta_uri(uri)) {
                                            raw_state->handle_rta_request(*rta, args);
                                        } else if (auto scope = parse_scope_uri(uri)) {
                                            raw_state->handle_scope_request(*scope, args);
                                        } else if (uri.rfind("tonemap://app/", 0) == 0) {
                                            raw_state->handle_app_asset_request(uri, args);
                                        }
                                        return S_OK;
                                    }).Get(),
                                &req_token);

                            // Handle JSON-RPC + drag-and-drop AdditionalObjects from frontend
                            EventRegistrationToken msg_token{};
                            raw_state->webview->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [raw_state](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        // 1. Check AdditionalObjects for dropped OS files (WebView2 native file path bridge)
                                        if (auto args2 = wil::try_com_query<ICoreWebView2WebMessageReceivedEventArgs2>(args)) {
                                            wil::com_ptr<ICoreWebView2ObjectCollectionView> objects;
                                            if (SUCCEEDED(args2->get_AdditionalObjects(&objects)) && objects) {
                                                UINT32 count = 0;
                                                objects->get_Count(&count);
                                                if (count > 0) {
                                                    std::vector<std::string> dropped;
                                                    for (UINT32 i = 0; i < count; ++i) {
                                                        wil::com_ptr<IUnknown> unk;
                                                        if (SUCCEEDED(objects->GetValueAtIndex(i, &unk)) && unk) {
                                                            if (auto file = unk.try_query<ICoreWebView2File>()) {
                                                                wil::unique_cotaskmem_string fpath;
                                                                if (SUCCEEDED(file->get_Path(&fpath)) && fpath) {
                                                                    dropped.push_back(wide_to_utf8(fpath.get()));
                                                                }
                                                            }
                                                        }
                                                    }
                                                    if (!dropped.empty()) {
                                                        raw_state->post_json_to_web(
                                                            RpcDispatcher::make_file_dropped_event(dropped));
                                                        return S_OK;
                                                    }
                                                }
                                            }
                                        }

                                        // 2. Standard JSON-RPC message:
                                        //    - Native dialogs & O(1) lock-free hints run immediately on the UI thread.
                                        //    - Blocking/heavy engine RPCs (open, close, configure, play/seek, computeInfo)
                                        //      run in FIFO order on rpc_worker so the WebView2 UI thread never stalls.
                                        wil::unique_cotaskmem_string raw_json;
                                        if (FAILED(args->get_WebMessageAsJson(&raw_json)) || !raw_json) {
                                            return S_OK;
                                        }
                                        const std::string msg = wide_to_utf8(raw_json.get());
                                        if (RpcDispatcher::requires_ui_thread(msg)) {
                                            if (auto reply = raw_state->dispatcher->handle_message(msg)) {
                                                raw_state->post_json_to_web(*reply);
                                            }
                                        } else if (RpcDispatcher::is_selection_analyze(msg)) {
                                            // Isolate selection.analyze on a dedicated preemptible worker so long-video
                                            // scans never block playback.play / pause / seek / bandpass on rpc_worker!
                                            if (!raw_state->selection_worker) {
                                                raw_state->selection_worker = std::make_unique<SerialWorker>();
                                            }
                                            auto cancel = std::make_shared<std::atomic<bool>>(false);
                                            {
                                                std::lock_guard<std::mutex> lk(raw_state->selection_cancel_mutex);
                                                if (raw_state->active_selection_cancel) {
                                                    raw_state->active_selection_cancel->store(true, std::memory_order_release);
                                                }
                                                raw_state->active_selection_cancel = cancel;
                                            }
                                            std::weak_ptr<AppState> weak_self = raw_state->shared_from_this();
                                            raw_state->selection_worker->enqueue([weak_self, msg, cancel]() {
                                                auto st = weak_self.lock();
                                                if (!st || st->shutting_down.load(std::memory_order_acquire) || !st->dispatcher) {
                                                    return;
                                                }
                                                if (auto reply = st->dispatcher->handle_message(msg, cancel.get())) {
                                                    st->post_ui([weak_self, reply = std::move(*reply)]() {
                                                        if (auto s = weak_self.lock()) {
                                                            s->post_json_to_web(reply);
                                                        }
                                                    });
                                                }
                                            });
                                        } else {
                                            if (!raw_state->rpc_worker) {
                                                raw_state->rpc_worker = std::make_unique<SerialWorker>();
                                            }
                                            std::weak_ptr<AppState> weak_self = raw_state->shared_from_this();
                                            raw_state->rpc_worker->enqueue([weak_self, msg]() {
                                                auto st = weak_self.lock();
                                                if (!st || st->shutting_down.load(std::memory_order_acquire) || !st->dispatcher) {
                                                    return;
                                                }
                                                if (auto reply = st->dispatcher->handle_message(msg)) {
                                                    st->post_ui([weak_self, reply = std::move(*reply)]() {
                                                        if (auto s = weak_self.lock()) {
                                                            s->post_json_to_web(reply);
                                                        }
                                                    });
                                                }
                                            });
                                        }
                                        return S_OK;
                                    }).Get(),
                                &msg_token);

                            // Sync document.title changes -> native OS window title (e.g. "光芒.flac — Tonemap")
                            EventRegistrationToken title_token{};
                            raw_state->webview->add_DocumentTitleChanged(
                                Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
                                    [raw_state](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                                        wil::unique_cotaskmem_string doc_title;
                                        if (SUCCEEDED(sender->get_DocumentTitle(&doc_title)) && doc_title && doc_title.get()[0] != L'\0') {
                                            SetWindowTextW(raw_state->hwnd, doc_title.get());
                                        }
                                        return S_OK;
                                    }).Get(),
                                &title_token);

                            // Open external https/http links (target="_blank") in the default OS browser
                            EventRegistrationToken new_win_token{};
                            raw_state->webview->add_NewWindowRequested(
                                Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                    [raw_state](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                        wil::unique_cotaskmem_string uri;
                                        if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                                            const std::wstring wuri(uri.get());
                                            if (wuri.rfind(L"https://", 0) == 0 || wuri.rfind(L"http://", 0) == 0) {
                                                args->put_Handled(TRUE);
                                                ShellExecuteW(raw_state->hwnd, L"open", wuri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                                            }
                                        }
                                        return S_OK;
                                    }).Get(),
                                &new_win_token);

                            // Dispatch CLI initial files once WebView finishes initial navigation
                            EventRegistrationToken nav_token{};
                            raw_state->webview->add_NavigationCompleted(
                                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                    [raw_state](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                                        if (!raw_state->initial_files_dispatched && !raw_state->options.initial_files.empty()) {
                                            raw_state->initial_files_dispatched = true;
                                            raw_state->post_json_to_web(
                                                RpcDispatcher::make_file_dropped_event(raw_state->options.initial_files));
                                        }
                                        return S_OK;
                                    }).Get(),
                                &nav_token);

                            const std::wstring entry_url = !raw_state->options.dev_url.empty()
                                ? utf8_to_wide(raw_state->options.dev_url)
                                : L"tonemap://app/index.html";
                            raw_state->webview->Navigate(entry_url.c_str());
                            return S_OK;
                        }).Get());
            }).Get());

    if (FAILED(hr)) {
        CoUninitialize();
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    state->shutting_down.store(true, std::memory_order_release);
    engine.set_callbacks({});
    // Drain/stop host RPC, selection & scope workers before Engine::shutdown() so no background RPC
    // calls into Engine after shutdown begins.
    {
        std::lock_guard<std::mutex> lk(state->selection_cancel_mutex);
        if (state->active_selection_cancel) {
            state->active_selection_cancel->store(true, std::memory_order_release);
        }
    }
    state->selection_worker.reset();
    state->rpc_worker.reset();
    state->scope_worker.reset();
    // Stop and join all Engine worker/metrics/prewarm threads BEFORE releasing COM/WebView2 state.
    engine.shutdown();
    state->drain_ui_tasks();
    state.reset();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

}  // namespace tonemap::host

#endif  // _WIN32
