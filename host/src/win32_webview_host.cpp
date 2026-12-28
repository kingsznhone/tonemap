#ifdef _WIN32

#include "embedded_assets.hpp"
#include "platform_host.hpp"
#include "rpc_dispatcher.hpp"
#include "serial_worker.hpp"
#include "win32_dialogs.hpp"
#include "win32_uri_router.hpp"
#include "win32_utf8.hpp"
#include "../resources/resource.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>

#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <wil/com.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <unordered_map>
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

struct PendingWebRequest {
    wil::com_ptr<ICoreWebView2WebResourceRequestedEventArgs> args;
    wil::com_ptr<ICoreWebView2Deferral> deferral;
};

struct AppState : std::enable_shared_from_this<AppState> {
    HWND hwnd = nullptr;
    Engine* engine = nullptr;
    HostOptions options;
    std::unique_ptr<RpcDispatcher> dispatcher;

    wil::com_ptr<ICoreWebView2Environment> env;
    wil::com_ptr<ICoreWebView2Controller> controller;
    wil::com_ptr<ICoreWebView2> webview;
    std::optional<EventRegistrationToken> web_resource_token;
    std::optional<EventRegistrationToken> web_message_token;
    std::optional<EventRegistrationToken> title_changed_token;
    std::optional<EventRegistrationToken> new_window_token;
    std::optional<EventRegistrationToken> nav_completed_token;
    bool initial_files_dispatched = false;
    std::atomic<bool> shutting_down{false};

    // UI-thread-only STA COM request table; worker threads only hold uint64_t req_id.
    uint64_t next_web_req_id = 1;
    std::unordered_map<uint64_t, PendingWebRequest> pending_web_requests;

    std::mutex queue_mutex;
    std::queue<std::function<void()>> ui_tasks;
    std::unique_ptr<SerialWorker> scope_worker;
    std::unique_ptr<SerialWorker> wave_worker;
    std::unique_ptr<SerialWorker> rpc_worker;
    std::unique_ptr<SerialWorker> selection_worker;
    std::mutex selection_cancel_mutex;
    std::shared_ptr<std::atomic<bool>> active_selection_cancel;
    std::atomic<uint64_t> latest_scope_seq{0};
    std::atomic<uint64_t> latest_rta_full_seq{0};
    std::atomic<uint64_t> latest_rta_meter_seq{0};
    std::atomic<uint64_t> latest_wave_seq{0};

    ~AppState() {
        shutting_down.store(true, std::memory_order_release);
        stop_workers();
        shutdown_webview();
    }

    void stop_workers() {
        {
            std::lock_guard<std::mutex> lk(selection_cancel_mutex);
            if (active_selection_cancel) {
                active_selection_cancel->store(true, std::memory_order_release);
            }
        }
        // Finish jobs while the UI queue, Engine and WebView still exist.
        selection_worker.reset();
        rpc_worker.reset();
        wave_worker.reset();
        scope_worker.reset();
    }

    std::optional<uint64_t> defer_web_request(ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!args || !env || shutting_down.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        wil::com_ptr<ICoreWebView2Deferral> deferral;
        if (FAILED(args->GetDeferral(&deferral)) || !deferral) {
            return std::nullopt;
        }
        const uint64_t req_id = next_web_req_id++;
        pending_web_requests.emplace(req_id, PendingWebRequest{args, std::move(deferral)});
        return req_id;
    }

    std::optional<PendingWebRequest> take_pending_web_request(uint64_t req_id) {
        auto it = pending_web_requests.find(req_id);
        if (it == pending_web_requests.end()) {
            return std::nullopt;
        }
        PendingWebRequest pending = std::move(it->second);
        pending_web_requests.erase(it);
        return pending;
    }

    void complete_all_pending_web_requests() {
        auto pending = std::move(pending_web_requests);
        pending_web_requests.clear();
        for (auto& entry : pending) {
            if (entry.second.deferral) {
                entry.second.deferral->Complete();
            }
        }
    }

    void shutdown_webview() {
        drain_ui_tasks();
        complete_all_pending_web_requests();
        if (webview) {
            if (web_resource_token) {
                webview->remove_WebResourceRequested(*web_resource_token);
                web_resource_token.reset();
            }
            if (web_message_token) {
                webview->remove_WebMessageReceived(*web_message_token);
                web_message_token.reset();
            }
            if (title_changed_token) {
                webview->remove_DocumentTitleChanged(*title_changed_token);
                title_changed_token.reset();
            }
            if (new_window_token) {
                webview->remove_NewWindowRequested(*new_window_token);
                new_window_token.reset();
            }
            if (nav_completed_token) {
                webview->remove_NavigationCompleted(*nav_completed_token);
                nav_completed_token.reset();
            }
        }
        if (controller) {
            controller->Close();
        }
        webview.reset();
        controller.reset();
        env.reset();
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

    void complete_binary_response(
        const std::vector<uint8_t>& payload,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!env || !args) return;
        wil::com_ptr<ICoreWebView2WebResourceResponse> resp;
        if (!payload.empty()) {
            wil::com_ptr<IStream> stream;
            stream.attach(SHCreateMemStream(payload.data(), static_cast<UINT>(payload.size())));
            if (stream) {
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
                    nullptr, 500, L"Internal Server Error", L"Access-Control-Allow-Origin: *", &resp);
            }
        } else {
            env->CreateWebResourceResponse(
                nullptr, 404, L"Not Found", L"Access-Control-Allow-Origin: *", &resp);
        }
        if (resp) args->put_Response(resp.get());
    }

    void enqueue_latest_binary_request(
        std::unique_ptr<SerialWorker> AppState::*worker_member,
        std::atomic<uint64_t> AppState::*seq_member,
        ICoreWebView2WebResourceRequestedEventArgs* args,
        std::function<std::vector<uint8_t>(Engine&)> compute_fn) {
        if (!env || !engine || shutting_down.load(std::memory_order_acquire)) return;
        const auto req_id = defer_web_request(args);
        if (!req_id.has_value()) return;
        auto& worker = this->*worker_member;
        if (!worker) worker = std::make_unique<SerialWorker>();
        const uint64_t seq = (this->*seq_member).fetch_add(1, std::memory_order_acq_rel) + 1u;
        std::weak_ptr<AppState> weak_self = shared_from_this();
        worker->enqueue(
            [weak_self, seq, seq_member, req_id = *req_id, compute_fn = std::move(compute_fn)]() {
                auto st = weak_self.lock();
                if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
                // Drop superseded timestamps immediately so rapid scrubbing never builds a backlog.
                std::vector<uint8_t> payload;
                if (seq == (st.get()->*seq_member).load(std::memory_order_acquire)) {
                    try {
                        payload = compute_fn(*st->engine);
                    } catch (...) {
                        // Still complete the deferred request on the UI thread.
                    }
                }
                st->post_ui([weak_self, req_id, payload = std::move(payload)]() {
                    auto s = weak_self.lock();
                    if (!s) return;
                    auto pending = s->take_pending_web_request(req_id);
                    if (!pending.has_value()) return;
                    if (pending->args) {
                        s->complete_binary_response(payload, pending->args.get());
                    }
                    if (pending->deferral) {
                        pending->deferral->Complete();
                    }
                });
            });
    }

    void handle_scope_request(
        const ParsedScopeUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        enqueue_latest_binary_request(&AppState::scope_worker, &AppState::latest_scope_seq, args, [parsed](Engine& eng) {
            return eng.sample_stereo_scope(
                parsed.doc_id,
                parsed.time_sec,
                16384u,
                parsed.bp_low_hz,
                parsed.bp_high_hz,
                parsed.bp_slope_db);
        });
    }

    void handle_rta_request(
        const ParsedRtaUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        auto seq_member = parsed.meter_only ? &AppState::latest_rta_meter_seq : &AppState::latest_rta_full_seq;
        enqueue_latest_binary_request(&AppState::scope_worker, seq_member, args, [parsed](Engine& eng) {
            return eng.sample_stereo_rta(parsed.doc_id, parsed.time_sec, parsed.meter_only);
        });
    }

    void handle_wave_request(
        const ParsedWaveUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        ChannelMode ch = ChannelMode::MonoMix;
        if (parsed.channel_mode == "left") ch = ChannelMode::Left;
        else if (parsed.channel_mode == "right") ch = ChannelMode::Right;
        else if (parsed.channel_mode == "mid") ch = ChannelMode::Mid;
        else if (parsed.channel_mode == "side") ch = ChannelMode::Side;
        else if (parsed.channel_mode == "stereo_pan") ch = ChannelMode::StereoPan;
        enqueue_latest_binary_request(&AppState::wave_worker, &AppState::latest_wave_seq, args, [parsed, ch](Engine& eng) {
            return eng.sample_waveform_range(
                parsed.doc_id,
                parsed.start_sec,
                parsed.end_sec,
                parsed.max_columns,
                ch);
        });
    }

    void handle_tile_request(
        const ParsedTileUri& parsed,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (shutting_down.load(std::memory_order_acquire) || !engine) return;
        const auto req_id = defer_web_request(args);
        if (!req_id.has_value()) return;

        std::weak_ptr<AppState> weak_self = shared_from_this();
        engine->render_tile_async(
            parsed.doc_id,
            parsed.generation_id,
            parsed.lod,
            parsed.tile_x,
            [weak_self, req_id = *req_id](TileResult result) mutable {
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

                self->post_ui([weak_self, req_id, status, stream = std::move(stream)]() mutable {
                    auto st = weak_self.lock();
                    if (!st) return;
                    auto pending = st->take_pending_web_request(req_id);
                    if (!pending.has_value()) return;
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
                                nullptr, 410, L"Gone", L"Access-Control-Allow-Origin: *", &resp);
                        } else {
                            st->env->CreateWebResourceResponse(
                                nullptr, 404, L"Not Found", L"Access-Control-Allow-Origin: *", &resp);
                        }
                        if (resp && pending->args) {
                            pending->args->put_Response(resp.get());
                        }
                    }
                    if (pending->deferral) {
                        pending->deferral->Complete();
                    }
                });
            });
    }

    void handle_app_asset_request(
        const std::string& uri,
        ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!env || !args) return;
        wil::com_ptr<ICoreWebView2WebResourceResponse> resp;
        auto build_response = [&](const uint8_t* bytes, size_t size, const std::filesystem::path& mime_path) {
            wil::com_ptr<IStream> stream;
            stream.attach(SHCreateMemStream(bytes, static_cast<UINT>(size)));
            if (!stream) return;
            const std::wstring headers =
                L"Content-Type: " + utf8_to_wide(mime_type_for_path(mime_path)) +
                L"\r\nAccess-Control-Allow-Origin: *\r\nCache-Control: no-cache";
            env->CreateWebResourceResponse(stream.get(), 200, L"OK", headers.c_str(), &resp);
        };

        if (const auto rel = parse_app_asset_rel_path(uri)) {
            // 1) Serve from disk when an external web_dist directory is configured (dev override).
            if (!options.web_dist_dir.empty()) {
                if (const auto target = resolve_app_asset_path(path_from_utf8(options.web_dist_dir), *rel)) {
                    std::ifstream ifs(*target, std::ios::binary | std::ios::ate);
                    if (ifs) {
                        const auto size = ifs.tellg();
                        if (size >= 0) {
                            ifs.seekg(0, std::ios::beg);
                            std::vector<uint8_t> buf(static_cast<size_t>(size));
                            if (size == 0 || ifs.read(reinterpret_cast<char*>(buf.data()), size)) {
                                build_response(buf.data(), buf.size(), *target);
                            }
                        }
                    }
                }
            }

            // 2) Fall back to embedded frontend bundle (single-EXE Portable & MSIX).
            if (!resp) {
                if (const auto asset = find_embedded_asset(*rel)) {
                    build_response(asset->data, asset->size, path_from_utf8(*rel));
                }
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

    void handle_web_resource_requested(ICoreWebView2WebResourceRequestedEventArgs* args) {
        wil::com_ptr<ICoreWebView2WebResourceRequest> req;
        if (FAILED(args->get_Request(&req)) || !req) return;
        wil::unique_cotaskmem_string uri_w;
        if (FAILED(req->get_Uri(&uri_w)) || !uri_w) return;

        const std::string uri = wide_to_utf8(uri_w.get());
        if (auto parsed = parse_tile_uri(uri)) {
            handle_tile_request(*parsed, args);
        } else if (auto rta = parse_rta_uri(uri)) {
            handle_rta_request(*rta, args);
        } else if (auto scope = parse_scope_uri(uri)) {
            handle_scope_request(*scope, args);
        } else if (auto wave = parse_wave_uri(uri)) {
            handle_wave_request(*wave, args);
        } else if (uri.starts_with("tonemap://app/")) {
            handle_app_asset_request(uri, args);
        }
    }

    void enqueue_rpc_job(
        std::unique_ptr<SerialWorker>& worker,
        std::shared_ptr<ParsedRequest> parsed_req,
        std::shared_ptr<std::atomic<bool>> cancel = nullptr) {
        if (!worker) {
            worker = std::make_unique<SerialWorker>();
        }
        std::weak_ptr<AppState> weak_self = shared_from_this();
        worker->enqueue(
            [weak_self, parsed_req = std::move(parsed_req), cancel = std::move(cancel)]() {
                auto worker_st = weak_self.lock();
                if (!worker_st ||
                    worker_st->shutting_down.load(std::memory_order_acquire) ||
                    !worker_st->dispatcher) {
                    return;
                }
                if (auto reply = worker_st->dispatcher->handle_request(*parsed_req, cancel.get())) {
                    worker_st->post_ui([weak_self, reply = std::move(*reply)]() {
                        if (auto ui = weak_self.lock()) {
                            ui->post_json_to_web(reply);
                        }
                    });
                }
            });
    }

    void dispatch_rpc_message(const std::string& msg) {
        auto routed = RpcDispatcher::parse_and_route(msg);
        if (routed.target == RouteTarget::UiThread) {
            if (auto reply = dispatcher->handle_request(routed.request)) {
                post_json_to_web(*reply);
            }
            return;
        }

        auto parsed_req = std::make_shared<ParsedRequest>(std::move(routed.request));
        if (routed.target == RouteTarget::SelectionWorker) {
            // Isolate selection.analyze on a dedicated preemptible worker so long-video
            // scans never block playback.play / pause / seek / bandpass on rpc_worker.
            auto cancel = std::make_shared<std::atomic<bool>>(false);
            {
                std::lock_guard<std::mutex> lk(selection_cancel_mutex);
                if (active_selection_cancel) {
                    active_selection_cancel->store(true, std::memory_order_release);
                }
                active_selection_cancel = cancel;
            }
            enqueue_rpc_job(selection_worker, std::move(parsed_req), std::move(cancel));
            return;
        }

        enqueue_rpc_job(rpc_worker, std::move(parsed_req));
    }

    void handle_web_message_received(ICoreWebView2WebMessageReceivedEventArgs* args) {
        if (!dispatcher) return;

        // 1. Check AdditionalObjects for dropped OS files (WebView2 native file path bridge).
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
                        post_json_to_web(RpcDispatcher::make_file_dropped_event(dropped));
                        return;
                    }
                }
            }
        }

        // 2. Standard JSON-RPC message (parsed once via parse_and_route).
        wil::unique_cotaskmem_string raw_json;
        if (FAILED(args->get_WebMessageAsJson(&raw_json)) || !raw_json) {
            return;
        }
        dispatch_rpc_message(wide_to_utf8(raw_json.get()));
    }

    HRESULT attach_webview_controller(ICoreWebView2Controller* ctrl) {
        controller = ctrl;
        if (FAILED(ctrl->get_CoreWebView2(&webview)) || !webview) {
            PostQuitMessage(1);
            return E_FAIL;
        }

        if (auto ctrl2 = controller.try_query<ICoreWebView2Controller2>()) {
            COREWEBVIEW2_COLOR bg{255, 11, 13, 18};
            ctrl2->put_DefaultBackgroundColor(bg);
        }

        wil::com_ptr<ICoreWebView2Settings> settings;
        if (SUCCEEDED(webview->get_Settings(&settings)) && settings) {
            settings->put_IsWebMessageEnabled(TRUE);
            settings->put_AreDefaultScriptDialogsEnabled(TRUE);
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            settings->put_IsZoomControlEnabled(FALSE);
            settings->put_AreDevToolsEnabled(options.dev_url.empty() ? FALSE : TRUE);
            // Disable Edge browser hotkeys (Ctrl+R reload, F5, Ctrl+F/G/J/P/U, Alt+Left/Right) and
            // horizontal swipe navigation so Tonemap behaves as a pure native desktop app.
            // Keep IsPinchZoomEnabled at its default (TRUE) so WebView2 delivers Precision Touchpad
            // pinch events (`wheel` with `ctrlKey: true`) to the spectrogram/waveform canvas; browser
            // page zoom outside the canvas is blocked by global `window` `wheel` + `touch-action` in CSS/JS.
            if (auto settings3 = settings.try_query<ICoreWebView2Settings3>()) {
                settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
            }
            if (auto settings6 = settings.try_query<ICoreWebView2Settings6>()) {
                settings6->put_IsSwipeNavigationEnabled(FALSE);
            }
        }

        resize_webview();
        webview->AddWebResourceRequestedFilter(L"tonemap://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

        std::weak_ptr<AppState> weak_self = shared_from_this();

        EventRegistrationToken req_token{};
        if (SUCCEEDED(webview->add_WebResourceRequested(
                Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                    [weak_self](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                        auto s = weak_self.lock();
                        if (s && !s->shutting_down.load(std::memory_order_acquire)) {
                            s->handle_web_resource_requested(args);
                        }
                        return S_OK;
                    }).Get(),
                &req_token))) {
            web_resource_token = req_token;
        }

        EventRegistrationToken msg_token{};
        if (SUCCEEDED(webview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                    [weak_self](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                        auto s = weak_self.lock();
                        if (s && !s->shutting_down.load(std::memory_order_acquire)) {
                            s->handle_web_message_received(args);
                        }
                        return S_OK;
                    }).Get(),
                &msg_token))) {
            web_message_token = msg_token;
        }

        EventRegistrationToken title_token{};
        if (SUCCEEDED(webview->add_DocumentTitleChanged(
                Callback<ICoreWebView2DocumentTitleChangedEventHandler>(
                    [weak_self](ICoreWebView2* sender, IUnknown*) -> HRESULT {
                        auto s = weak_self.lock();
                        if (!s || s->shutting_down.load(std::memory_order_acquire) || !s->hwnd) {
                            return S_OK;
                        }
                        wil::unique_cotaskmem_string doc_title;
                        if (SUCCEEDED(sender->get_DocumentTitle(&doc_title)) &&
                            doc_title && doc_title.get()[0] != L'\0') {
                            SetWindowTextW(s->hwnd, doc_title.get());
                        }
                        return S_OK;
                    }).Get(),
                &title_token))) {
            title_changed_token = title_token;
        }

        EventRegistrationToken new_win_token{};
        if (SUCCEEDED(webview->add_NewWindowRequested(
                Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                    [weak_self](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                        auto s = weak_self.lock();
                        if (!s || s->shutting_down.load(std::memory_order_acquire)) {
                            return S_OK;
                        }
                        wil::unique_cotaskmem_string uri;
                        if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                            const std::wstring wuri(uri.get());
                            if (wuri.rfind(L"https://", 0) == 0 || wuri.rfind(L"http://", 0) == 0) {
                                args->put_Handled(TRUE);
                                ShellExecuteW(s->hwnd, L"open", wuri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                            }
                        }
                        return S_OK;
                    }).Get(),
                &new_win_token))) {
            new_window_token = new_win_token;
        }

        EventRegistrationToken nav_token{};
        if (SUCCEEDED(webview->add_NavigationCompleted(
                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                    [weak_self](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                        auto s = weak_self.lock();
                        if (!s || s->shutting_down.load(std::memory_order_acquire)) {
                            return S_OK;
                        }
                        if (!s->initial_files_dispatched && !s->options.initial_files.empty()) {
                            s->initial_files_dispatched = true;
                            s->post_json_to_web(
                                RpcDispatcher::make_file_dropped_event(s->options.initial_files));
                        }
                        return S_OK;
                    }).Get(),
                &nav_token))) {
            nav_completed_token = nav_token;
        }

        const std::wstring entry_url = !options.dev_url.empty()
            ? utf8_to_wide(options.dev_url)
            : L"tonemap://app/index.html";
        webview->Navigate(entry_url.c_str());
        return S_OK;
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
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (state) {
                state->hwnd = nullptr;
            }
            return DefWindowProcW(hwnd, msg, wparam, lparam);
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

HWND create_main_window(AppState& state) {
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
    const int scaled_w = static_cast<int>(std::lround(static_cast<float>(state.options.width) * dpi_scale));
    const int scaled_h = static_cast<int>(std::lround(static_cast<float>(state.options.height) * dpi_scale));
    const int win_w = std::min(scaled_w, static_cast<int>(work_w * 0.90));
    const int win_h = std::min(scaled_h, static_cast<int>(work_h * 0.90));
    const int win_x = work.left + std::max(0, (work_w - win_w) / 2);
    const int win_y = work.top + std::max(0, (work_h - win_h) / 2);

    const std::wstring wtitle = utf8_to_wide(state.options.title);
    HWND hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        kClassName,
        wtitle.c_str(),
        WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
        win_x, win_y,
        win_w, win_h,
        nullptr, nullptr, wc.hInstance, &state);
    if (!hwnd) {
        return nullptr;
    }

    if (icon_big) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
    if (icon_small) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small));

    BOOL dark_mode = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark_mode, sizeof(dark_mode));
    // Blend Windows 11 native titlebar seamlessly into the #11151e top toolbar.
    COLORREF caption_color = RGB(17, 21, 30);
    COLORREF text_color = RGB(230, 234, 242);
    COLORREF border_color = RGB(34, 41, 56);
    DwmSetWindowAttribute(hwnd, kDwmwaCaptionColor, &caption_color, sizeof(caption_color));
    DwmSetWindowAttribute(hwnd, kDwmwaTextColor, &text_color, sizeof(text_color));
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &border_color, sizeof(border_color));
    return hwnd;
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
    state->hwnd = create_main_window(*state);
    if (!state->hwnd) {
        CoUninitialize();
        return 1;
    }

    PlatformDialogs dialogs{};
    dialogs.open_audio_dialog = [hwnd = state->hwnd](bool multiple) {
        return open_audio_file_dialog(hwnd, multiple);
    };
    dialogs.save_png_dialog = [hwnd = state->hwnd](const std::string& default_name) {
        return save_png_file_dialog(hwnd, default_name);
    };
    state->dispatcher = std::make_unique<RpcDispatcher>(engine, std::move(dialogs));

    // Wire asynchronous engine events -> WebView UI thread using weak_ptr lifetime guard.
    std::weak_ptr<AppState> weak_state = state;
    auto post_engine_event = [weak_state](auto&& make_payload) {
        auto st = weak_state.lock();
        if (!st || st->shutting_down.load(std::memory_order_acquire)) return;
        auto payload = make_payload();
        st->post_ui([weak_state, payload = std::move(payload)]() {
            if (auto s = weak_state.lock()) s->post_json_to_web(payload);
        });
    };
    EngineCallbacks cbs{};
    cbs.on_progress = [post_engine_event](const std::string& doc_id, double ratio) {
        post_engine_event([&]() { return RpcDispatcher::make_progress_event(doc_id, ratio); });
    };
    cbs.on_metrics = [post_engine_event](const AudioMetrics& m) {
        post_engine_event([&]() { return RpcDispatcher::make_metrics_event(m); });
    };
    cbs.on_playback_sync = [post_engine_event](const PlaybackClockAnchor& a) {
        post_engine_event([&]() { return RpcDispatcher::make_playback_sync_event(a); });
    };
    engine.set_callbacks(std::move(cbs));

    // Configure WebView2 custom scheme "tonemap://" and consistent sRGB color profile
    // (prevents Windows 11 HDR/ACM scRGB shadow washout so live display matches exported PNGs 1:1).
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

    hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_dir.c_str(),
        env_options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [weak_state](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                auto env_st = weak_state.lock();
                if (!env_st || env_st->shutting_down.load(std::memory_order_acquire)) {
                    return S_OK;
                }
                if (FAILED(result) || !env) {
                    MessageBoxW(
                        env_st->hwnd,
                        L"Failed to initialize Microsoft Edge WebView2 Runtime.",
                        L"Tonemap Error",
                        MB_OK | MB_ICONERROR);
                    PostQuitMessage(1);
                    return result;
                }
                if (!env_st->hwnd) {
                    return S_OK;
                }
                env_st->env = env;

                return env->CreateCoreWebView2Controller(
                    env_st->hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [weak_state](HRESULT ctrl_res, ICoreWebView2Controller* ctrl) -> HRESULT {
                            auto st = weak_state.lock();
                            if (!st || st->shutting_down.load(std::memory_order_acquire)) {
                                if (ctrl) ctrl->Close();
                                return S_OK;
                            }
                            if (FAILED(ctrl_res) || !ctrl) {
                                PostQuitMessage(1);
                                return ctrl_res;
                            }
                            return st->attach_webview_controller(ctrl);
                        }).Get());
            }).Get());

    if (FAILED(hr)) {
        state->shutting_down.store(true, std::memory_order_release);
        engine.set_callbacks({});
        if (state->hwnd) {
            DestroyWindow(state->hwnd);
        }
        state->shutdown_webview();
        state.reset();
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
    state->stop_workers();
    // Stop and join all Engine worker/metrics/prewarm threads BEFORE releasing COM/WebView2 state.
    engine.shutdown();
    // Drain queued UI callbacks, complete remaining STA deferrals, unregister WebView2 events,
    // and close the controller on the UI STA thread before releasing AppState.
    state->shutdown_webview();
    if (state->hwnd) {
        SetWindowLongPtrW(state->hwnd, GWLP_USERDATA, 0);
    }
    state.reset();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

}  // namespace tonemap::host

#endif  // _WIN32
