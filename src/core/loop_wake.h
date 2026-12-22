#pragma once

// A loop's wake-up (Hailstone's own): the loop waits until another thread has something for it or a deadline passes.
// The network's threads (net/session.h, net/actor_mesh.h) notify it when they queue what the loop reads, so a loop
// that waits here answers a packet as soon as it is queued instead of at its next tick. A notify before the wait is
// kept: the next wait returns at once, so nothing queued between the loop's last read and its wait is slept through.
// Any thread may notify; one thread waits.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace hailstone::core {

class LoopWake {
public:
    using Clock = std::chrono::steady_clock;

    void notify();
    // Until notified (since the last wait returned) or `deadline`: true when notified. A deadline already passed
    // returns at once.
    bool wait_until(Clock::time_point deadline);
    // How many notifies have come (tests).
    std::uint64_t notifies() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool pending_ = false;
    std::uint64_t count_ = 0;
};

} // namespace hailstone::core
