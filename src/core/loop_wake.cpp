#include "core/loop_wake.h"

namespace hailstone::core {

void LoopWake::notify() {
    {
        std::lock_guard lock(mutex_);
        pending_ = true;
        ++count_;
    }
    cv_.notify_one();
}

bool LoopWake::wait_until(Clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    cv_.wait_until(lock, deadline, [this] { return pending_; });
    const bool woken = pending_;
    pending_ = false;
    return woken;
}

std::uint64_t LoopWake::notifies() const {
    std::lock_guard lock(mutex_);
    return count_;
}

} // namespace hailstone::core
