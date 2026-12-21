#include <catch2/catch_test_macros.hpp>

#include "../src/rpc_dispatcher.hpp"
#include "../src/serial_worker.hpp"

#include <chrono>
#include <future>
#include <thread>
#include <vector>

TEST_CASE("Scope worker keeps decoding off caller and drains completions on shutdown", "[host][scope]") {
    using namespace std::chrono_literals;
    std::promise<void> entered;
    std::promise<void> release;
    auto entered_future = entered.get_future();
    auto release_future = release.get_future();
    std::vector<int> order;
    std::thread::id worker_id;
    bool started = false;
    {
        tonemap::host::SerialWorker worker;
        worker.enqueue([&] {
            worker_id = std::this_thread::get_id();
            entered.set_value();
            release_future.wait();
            order.push_back(1);
        });
        // Enqueue returns even while the worker is blocked in a decode operation.
        worker.enqueue([&] { order.push_back(2); });
        started = entered_future.wait_for(5s) == std::future_status::ready;
        release.set_value();
    }
    REQUIRE(started);
    REQUIRE(worker_id != std::this_thread::get_id());
    REQUIRE(order == std::vector<int>{1, 2});
}

TEST_CASE("RpcDispatcher routes blocking engine RPCs off UI thread and keeps dialogs/hints on UI thread", "[host][rpc]") {
    using tonemap::host::RpcDispatcher;

    // Must run on UI thread (STA modal dialogs or O(1) atomic hints)
    REQUIRE(RpcDispatcher::requires_ui_thread(R"({"id":1,"method":"dialog.openAudio","params":{}})"));
    REQUIRE(RpcDispatcher::requires_ui_thread(R"({"id":2,"method":"export.png","params":{}})"));
    REQUIRE(RpcDispatcher::requires_ui_thread(R"({"method":"tile.setViewport","params":{}})"));
    REQUIRE(RpcDispatcher::requires_ui_thread(R"({"id":3,"method":"playback.setVolume","params":{"gain":0.8}})"));
    REQUIRE(RpcDispatcher::requires_ui_thread(R"({"id":4,"method":"playback.setChannelMode","params":{"channelMode":"mid"}})"));

    // Must be offloaded to background SerialWorker (never block WebView2 UI thread)
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":5,"method":"document.open","params":{"path":"a.flac"}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":6,"method":"document.close","params":{"docId":"doc_1"}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":7,"method":"spectrogram.configure","params":{}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":8,"method":"playback.play","params":{}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":9,"method":"playback.seek","params":{"timeSec":1.0}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":10,"method":"playback.setBandpass","params":{}})"));
    REQUIRE_FALSE(RpcDispatcher::requires_ui_thread(R"({"id":11,"method":"system.computeInfo","params":{}})"));
}
