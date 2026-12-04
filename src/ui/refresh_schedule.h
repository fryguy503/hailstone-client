#pragma once

#include <chrono>

namespace hailstone::ui {

// The screen-space UI uses its own wall-clock deadline. An urgent repaint can
// happen at any time, including between two regularly scheduled paints.
class RefreshSchedule {
public:
    using Clock = std::chrono::steady_clock;
    bool due(Clock::time_point now, int fps, bool urgent) const {
        return urgent || fps != fps_ || fps <= 0 || now >= next_;
    }

    void painted(Clock::time_point now, int fps) {
        if (fps <= 0) {
            reset();
            return;
        }
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / fps));
        // Keep the fractional interval across normal frame boundaries. An
        // early refresh or a hitch starts a fresh period instead of catching up.
        next_ = fps == fps_ && now >= next_ && now - next_ < period ? next_ + period : now + period;
        fps_ = fps;
    }

    void reset() { fps_ = 0; }

private:
    Clock::time_point next_{};
    int fps_ = 0;
};

} // namespace hailstone::ui
