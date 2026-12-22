// A loop's wake-up (core/loop_wake.h): kept from a notify before the wait, woken from another thread, and a passed
// deadline returns at once.
#include <doctest/doctest.h>

#include <chrono>
#include <thread>

#include "core/loop_wake.h"

using namespace hailstone;
using Clock = core::LoopWake::Clock;

TEST_CASE("Loop wake: a notify before the wait is kept, once") {
    core::LoopWake w;
    w.notify();
    w.notify();
    CHECK(w.wait_until(Clock::now() + std::chrono::hours(1))); // at once: it came before
    CHECK_FALSE(w.wait_until(Clock::now() - std::chrono::seconds(1))); // taken: a passed deadline returns at once
    CHECK(w.notifies() == 2);
}

TEST_CASE("Loop wake: another thread's notify ends the wait") {
    core::LoopWake w;
    std::thread t([&] { w.notify(); });
    // A notify that lands before the wait starts is kept, so this returns either way, long before the deadline.
    CHECK(w.wait_until(Clock::now() + std::chrono::hours(1)));
    t.join();
}

TEST_CASE("Loop wake: with nothing notified, a deadline already passed returns at once") {
    core::LoopWake w;
    CHECK_FALSE(w.wait_until(Clock::now() - std::chrono::milliseconds(1)));
    CHECK_FALSE(w.wait_until(Clock::now()));
}
