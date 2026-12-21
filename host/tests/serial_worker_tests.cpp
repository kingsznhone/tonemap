#include <catch2/catch_test_macros.hpp>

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
