#pragma once

// What a frame waited for as it began: the GPU, to finish the frame that last used its slot (the fence), and the
// display, to give an image to draw into. Which of the two is long tells a frame rate the GPU holds down from one
// vertical sync (or the window server) holds down. The performance window, /debug_perfdump and /debug_perf_gather
// read them.

#include <array>
#include <cstddef>
#include <cstdint>

namespace hailstone::render {

// Recorded on the scene thread and read with the same frame slot's GPU counters. Several readers can share
// a single depth snapshot, so keep their votes separate from the number of actual copies.
struct SceneSplits {
    enum Reason : std::size_t {
        Visibility, StationaryDepth, Clouds, LampLight, Projectors, Ring, Decal,
        Snapshot, Color, Water, Fire, Motes, Bolts, Particles, Skipped, Count
    };
    std::uint64_t frame = 0;
    std::uint32_t pixels = 0;
    std::array<bool, Count> reasons{};

    void mark(Reason reason) { reasons[reason] = true; }
};

// Metal reports the actual display time asynchronously. Zero denotes a dropped drawable.
struct PresentationTimes {
    std::uint64_t displayed = 0, dropped = 0;
    double last = 0.0, interval_ms = 0.0;

    void add(double seconds) {
        if (!(seconds > 0.0)) {
            ++dropped;
            return;
        }
        ++displayed;
        if (seconds <= last) return;
        if (last > 0.0) {
            const double delta = (seconds - last) * 1000.0;
            if (intervals_ < 60) ++intervals_;
            interval_ms += (delta - interval_ms) / static_cast<double>(intervals_);
        }
        last = seconds;
    }
private:
    unsigned intervals_ = 0;
};

struct FrameWaits {
    float gpu_ms = 0.0f, display_ms = 0.0f;           // the last frame's
    float gpu_mean_ms = 0.0f, display_mean_ms = 0.0f; // over about the last kFrames frames
    float shown_mean = 1.0f; // the share acquiring a drawable, independent of presentation callbacks
    std::uint64_t frames = 0;
    std::uint64_t no_drawable = 0; // interactive frames skipped before encoding
    PresentationTimes presentation;
    float command_ms = 0.0f; // Metal's last timed scene command buffer, including unsampled stages
    SceneSplits splits;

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
