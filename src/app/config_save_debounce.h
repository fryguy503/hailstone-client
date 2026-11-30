#pragma once

// hailstone.ini written a moment after the last change, not on every one (app/client_app_zone.cpp set_display_option,
// client_app_options.cpp set_option_value). An Options slider reports a change on every frame of a drag, and
// Config::save reads the file back, writes it through a synced temporary file and renames it: one such write a frame
// hitches the drag. The value applies at once; only the file waits. Kept apart from client_app_internal.h so it is
// testable. Hailstone's own.

#include <algorithm>
#include <chrono>
#include <optional>

namespace hailstone::app {

struct ConfigSaveDebounce {
    using Clock = std::chrono::steady_clock;
    // Quiet time after the last change before the file is written.
    static constexpr std::chrono::milliseconds kDelay{500};
    // A change that never stops (a slider held moving) is still written this long after the first one.
    static constexpr std::chrono::milliseconds kMaxWait{3000};

    // A change was made at `now`.
    void mark(Clock::time_point now) {
        if (!first_) first_ = now;
        due_ = std::min(now + kDelay, *first_ + kMaxWait);
    }
    // True (once) when the file should be written at `now`.
    bool take_due(Clock::time_point now) {
        if (!due_ || now < *due_) return false;
        clear();
        return true;
    }
    // True (once) when a change waits, whatever the time: for a write that must happen now (quit, another
    // character's settings).
    bool take_pending() {
        if (!due_) return false;
        clear();
        return true;
    }
    bool pending() const { return due_.has_value(); }
    void clear() {
        due_.reset();
        first_.reset();
    }

private:
    std::optional<Clock::time_point> due_, first_;
};

} // namespace hailstone::app
