#pragma once

// Step 3e (docs/research/headless-boxes.md "Attaching"): what applying the attached box's stream costs the window's
// frame (BoxCopies::update, on the frame since step 3b), over the time one box is shown. The window logs it when the
// box is hidden; each frame's time is also the performance window's "box stream applied" section.

#include <algorithm>
#include <cstddef>

namespace hailstone::app {

struct BoxFrameCost {
    std::size_t frames = 0;   // frames that applied at least one message
    std::size_t idle = 0;     // frames that had none to apply
    std::size_t messages = 0; // the box's messages applied
    double busy_ms = 0.0;     // over the frames that applied one
    double total_ms = 0.0;    // over every frame, idle ones included (an idle frame's cost is a lock and a check)
    double max_ms = 0.0;

    void add(double ms, std::size_t applied) {
        if (applied > 0) {
            ++frames;
            busy_ms += ms;
        } else {
            ++idle;
        }
        messages += applied;
        total_ms += ms;
        max_ms = std::max(max_ms, ms);
    }
    double busy_average_ms() const { return frames ? busy_ms / static_cast<double>(frames) : 0.0; }
};

} // namespace hailstone::app
