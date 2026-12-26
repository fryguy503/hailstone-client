#pragma once

// What a frame waited for as it began: the GPU, to finish the frame that last used its slot (the fence), and the
// display, to give an image to draw into. Which of the two is long tells a frame rate the GPU holds down from one
// vertical sync (or the window server) holds down. The performance window, /debug_perfdump and /debug_perf_gather
// read them.

#include <cstdint>

namespace hailstone::render {

struct FrameWaits {
    float gpu_ms = 0.0f, display_ms = 0.0f;           // the last frame's
    float gpu_mean_ms = 0.0f, display_mean_ms = 0.0f; // over about the last kFrames frames
    float shown_mean = 1.0f; // the share of them the display gets: fewer on Metal without vertical sync (fetch_ahead.h)
    std::uint64_t frames = 0;

    static constexpr std::uint64_t kFrames = 128;
    void add(float gpu, float display, bool shown = true) {
        gpu_ms = gpu;
        display_ms = display;
        ++frames;
        // A plain mean until there are kFrames of them, then a running one.
        const float share = 1.0f / static_cast<float>(frames < kFrames ? frames : kFrames);
        gpu_mean_ms += (gpu - gpu_mean_ms) * share;
        display_mean_ms += (display - display_mean_ms) * share;
        shown_mean += ((shown ? 1.0f : 0.0f) - shown_mean) * share;
    }
};

} // namespace hailstone::render
