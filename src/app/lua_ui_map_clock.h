#pragma once

#include <chrono>
#include <utility>

namespace hailstone::app {

// The clock the maps pace their looks at the spawns by (lua_ui_map.cpp kMapLook). A test's scope puts its own in
// place: `now` is what the test sets, and each read moves it on by `step` (0: it stands still).
class ScopedMapClockForTest {
public:
    using Clock = std::chrono::steady_clock;

    explicit ScopedMapClockForTest(Clock::duration step_value = {})
        : step(step_value), previous_(std::exchange(current_, this)) {}
    ~ScopedMapClockForTest() { current_ = previous_; }
    ScopedMapClockForTest(const ScopedMapClockForTest&) = delete;
    ScopedMapClockForTest& operator=(const ScopedMapClockForTest&) = delete;

    static Clock::time_point read() {
        if (!current_) return Clock::now();
        return current_->now += current_->step;
    }

    Clock::time_point now = Clock::now();
    Clock::duration step;

private:
    inline static thread_local ScopedMapClockForTest* current_ = nullptr;
    ScopedMapClockForTest* previous_;
};

} // namespace hailstone::app
