#include "net/resync_ask.h"

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <ctime>
#endif

namespace hailstone::net {

ResyncAskTrigger::Clock::time_point resync_ask_clock_now() {
    using D = ResyncAskTrigger::Clock::duration;
#if defined(_WIN32)
    // GetTickCount64 counts sleep and hibernation (QueryUnbiasedInterruptTime is the one that leaves them out).
    return ResyncAskTrigger::Clock::time_point(std::chrono::duration_cast<D>(std::chrono::milliseconds(GetTickCount64())));
#else
    // Linux's steady_clock is CLOCK_MONOTONIC and macOS's CLOCK_UPTIME_RAW: neither moves while the machine is
    // suspended. CLOCK_BOOTTIME (Linux) and macOS's CLOCK_MONOTONIC do.
#if defined(__linux__)
    constexpr clockid_t kId = CLOCK_BOOTTIME;
#else
    constexpr clockid_t kId = CLOCK_MONOTONIC;
#endif
    timespec ts{};
    if (clock_gettime(kId, &ts) != 0) return ResyncAskTrigger::Clock::now();
    return ResyncAskTrigger::Clock::time_point(
        std::chrono::duration_cast<D>(std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec)));
#endif
}

const char* resync_ask_reason_name(std::uint32_t reason) {
    switch (reason) {
    case kResyncAskMinimized: return "window back from minimized";
    case kResyncAskStalled: return "frame stalled";
    case kResyncAskInconsistent: return "inconsistency found";
    default: return "unknown";
    }
}

void ResyncAskTrigger::window_minimized(bool minimized, Clock::time_point now) {
    if (minimized) {
        if (!minimized_since_) minimized_since_ = now;
        return;
    }
    if (!minimized_since_) return;
    const auto away = std::chrono::duration_cast<std::chrono::milliseconds>(now - *minimized_since_);
    minimized_since_.reset();
    restored_after_ = std::max(restored_after_, away);
}

std::uint32_t ResyncAskTrigger::frame(Clock::time_point now, bool eligible) {
    if (!eligible) {
        eligible_since_.reset();
        last_frame_.reset();
        restored_after_ = held_gap_ = std::chrono::milliseconds{0};
        return 0;
    }
    if (!eligible_since_) {
        eligible_since_ = now;
        last_frame_ = now;
        // A window that came back before the connection could ask: its zone-in sent everything since.
        restored_after_ = held_gap_ = std::chrono::milliseconds{0};
        return 0;
    }
    const auto previous = *last_frame_;
    last_frame_ = now;
    const auto gap = previous - *eligible_since_ >= kSettle
                         ? std::chrono::duration_cast<std::chrono::milliseconds>(now - previous)
                         : std::chrono::milliseconds{0};
    if (minimized_since_) {
        // Still minimized: a stall now (the machine slept) is asked about once the window is back, minimized first.
        held_gap_ = std::max(held_gap_, gap);
        return 0;
    }
    const auto minimized = restored_after_;
    const auto longest = std::max(gap, held_gap_);
    restored_after_ = held_gap_ = std::chrono::milliseconds{0};
    const auto reason = resync_ask_for(minimized, longest);
    if (reason) {
        last_minimized_ = minimized;
        last_gap_ = longest;
    }
    return reason;
}

} // namespace hailstone::net
