// platform/pumped_work.h: slow work on a helper thread while the calling thread pumps; Window::pump_events.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_scancode.h>

#include "core/worker_pool.h"
#include "platform/pumped_work.h"
#include "platform/window.h"

using hailstone::platform::kPumpInterval;
using hailstone::platform::run_pumping;
using hailstone::platform::Window;
using hailstone::platform::WindowDesc;
using hailstone::platform::WindowSurface;

namespace {
constexpr int kPumpsWanted = 4;
constexpr auto kPumpProbeEvery = std::chrono::milliseconds(1);
constexpr auto kWaitFailsafe = std::chrono::seconds(5);
constexpr std::uint8_t kDikW = 0x11; // SDL_SCANCODE_W's DirectInput scan code
} // namespace

TEST_CASE("pumped work: the pump runs on the calling thread until the work is done") {
    static_assert(kPumpInterval == std::chrono::milliseconds(50));
    const auto calling_thread = std::this_thread::get_id();
    std::mutex mutex;
    std::condition_variable changed;
    int pumps = 0;
    int result = 0;
    bool timed_out = false;
    std::thread::id pump_thread;
    std::thread::id work_thread;
    run_pumping(
        [&] {
            work_thread = std::this_thread::get_id();
            std::unique_lock lock(mutex);
            timed_out = !changed.wait_for(lock, kWaitFailsafe, [&] { return pumps >= kPumpsWanted; });
            result = 42;
        },
        [&] {
            pump_thread = std::this_thread::get_id();
            {
                std::lock_guard lock(mutex);
                ++pumps;
            }
            changed.notify_all();
        },
        kPumpProbeEvery);
    CHECK_FALSE(timed_out);
    CHECK(pumps >= kPumpsWanted);
    CHECK(result == 42);
    CHECK(pump_thread == calling_thread);
    CHECK(work_thread != calling_thread);
}

TEST_CASE("pumped work: an exception in the work comes back as the same type and message") {
    CHECK_THROWS_WITH_AS(run_pumping([] { throw std::runtime_error("boom"); }, [] {}), "boom", std::runtime_error);
    hailstone::core::WorkerPool pool(1);
    auto task = pool.run([] { throw std::runtime_error("worker boom"); });
    CHECK_THROWS_WITH_AS(run_pumping([&] { task.wait(); }, [] {}), "worker boom", std::runtime_error);
}

TEST_CASE("pumped work: short work is pumped at least once") {
    int pumps = 0;
    int result = 0;
    run_pumping([&] { result = 7; }, [&] { ++pumps; });
    CHECK(pumps >= 1);
    CHECK(result == 7);
}

TEST_CASE("Find my cursor: filtered shortcuts stay out of the UI and game until release") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    WindowDesc desc{.hidden = true, .surface = WindowSurface::Native};
    Window window(desc);
    REQUIRE(window.poll_events());
    int keys = 0, texts = 0;
    window.set_event_listener([&](const SDL_Event& e) {
        if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) ++keys;
        if (e.type == SDL_EVENT_TEXT_INPUT) ++texts;
    });
    window.set_key_filter([](std::uint8_t code) { return code == kDikW; });
    window.push_key(SDL_SCANCODE_W, true);
    window.push_text("w");
    REQUIRE(window.poll_events());
    CHECK(keys == 0);
    CHECK(texts == 0);
    CHECK(window.input().key_events.empty());
    CHECK_FALSE(window.input().key_down[kDikW]);
    window.set_key_filter({});
    window.push_key(SDL_SCANCODE_A, true);
    window.push_text("a");
    window.push_key(SDL_SCANCODE_A, false);
    window.push_key(SDL_SCANCODE_W, false);
    REQUIRE(window.poll_events());
    CHECK(window.input().key_events.size() == 2);
    CHECK(keys == 2);
    CHECK(texts == 1);
    window.push_key(SDL_SCANCODE_W, true);
    window.push_key(SDL_SCANCODE_W, false);
    REQUIRE(window.poll_events());
    CHECK(window.input().key_pressed[kDikW]);
    CHECK(window.input().key_released[kDikW]);
}

TEST_CASE("pumped work: events pushed while pumping are read by the next poll_events") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    WindowDesc desc{.hidden = true, .surface = WindowSurface::Native};
    Window window(desc);
    window.set_hold_close_requests(true);
    CHECK(window.poll_events());
    bool pushed = false;
    run_pumping(
        [] {},
        [&] {
            if (!pushed) {
                pushed = true;
                window.push_key(SDL_SCANCODE_W, true);
                window.push_key(SDL_SCANCODE_W, false);
                window.push_close_request();
            }
            window.pump_events();
        });
    CHECK(window.poll_events());
    const auto& input = window.input();
    REQUIRE(input.key_events.size() == 2);
    CHECK(input.key_events[0].code == kDikW);
    CHECK(input.key_events[0].down);
    CHECK_FALSE(input.key_events[0].repeat);
    CHECK(input.key_events[1].code == kDikW);
    CHECK_FALSE(input.key_events[1].down);
    CHECK(input.key_pressed[kDikW]);
    CHECK(input.key_released[kDikW]);
    CHECK_FALSE(input.key_down[kDikW]);
    CHECK(window.take_close_request());
    CHECK_FALSE(window.take_close_request());

    window.set_hold_close_requests(false);
    run_pumping(
        [] {},
        [&] {
            window.push_close_request();
            window.pump_events();
        });
    CHECK_FALSE(window.poll_events());
}
