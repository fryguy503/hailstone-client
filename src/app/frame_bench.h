#pragma once

// --bench N (docs/ci.md "Nightly performance"): once the scene is ready (the client: in the zone, its settle over;
// the zone viewer: from its first frame) and has stayed ready for a settle time, N frames are timed from one present
// to the next (PresentInterval) and summed up in one log line that tools/perf_track.py reads:
//
//   bench: label=<zone> frames=N mean_ms=... p50_ms=... p95_ms=... p99_ms=... max_ms=... hitches=...
//          resident_mib=... commit_mib=... gpu_mib=...
//
// on a single line, the memory fields only where the system reports them. Then the program quits. A scene that stops
// being ready (another zone-in) starts the settle and the frames over.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <span>
#include "core/frame_sections.h"
#include "render/device_status.h"

namespace hailstone::app {

struct BenchStats {
    int frames = 0;
    double mean_ms = 0.0, p50_ms = 0.0, p95_ms = 0.0, p99_ms = 0.0, max_ms = 0.0;
    int hitches = 0; // app::HitchBaseline's hitches among the timed frames, in their order
};

// The frame times' summary; percentiles by nearest rank (the smallest time at least that share of frames is at or
// under). All zero for no frames.
BenchStats bench_stats(const std::vector<float>& frame_ms);

struct BenchCrowd {
    std::uint64_t spawns = 0, instances = 0, draws = 0;
    // The characters and draws left out behind the zone, and the frames that tested for them (render/depth_tiles.h).
    std::uint64_t hidden = 0, hidden_draws = 0, hidden_tested = 0;
    std::string line(std::size_t frames) const;
};

struct BenchMemory {
    std::optional<std::uint64_t> resident, commit; // bytes (platform::resident_memory, private_commit_memory)
    std::optional<std::uint64_t> gpu;              // bytes the allocator holds in device-local heaps
};

// The process's memory now, and the device-local bytes in the renderer's heaps.
BenchMemory bench_memory(std::span<const render::HeapUse> heaps);

// The log line above, without a newline. `label` has its spaces and '=' replaced by '_', so the line stays
// key=value pairs.
std::string bench_line(std::string_view label, const BenchStats& stats, const BenchMemory& memory);

// Opt-in rolling measurements. Only settled game frames count. Time spent zoning and the first
// frame on return stay out of the distributions. An interval can span several visits and zones.
struct SoakMinute {
    BenchStats stats;
    int background_frames = 0, cursor_frames = 0, visits = 0;
    double elapsed = 0.0;
};

class SoakMeter {
public:
    std::optional<SoakMinute> add(bool ready, double now, float ms, bool background, bool cursor);

private:
    std::optional<double> started_, interval_;
    std::vector<float> times_;
    int background_ = 0, cursor_ = 0, visits_ = 0;
    bool playing_ = false;
};

// --bench's frame time: from one present to the next (render::VkContext::last_present), what reaches the display. A
// frame cap's sleep and a wait for a swapchain image or inside the present land in the frame they held back; timed
// at the top of the loop, after the cap's sleep, a capped bench timed the cap instead.
class PresentInterval {
public:
    // Once a frame: the real frames presented so far and when the last present returned. The time between the last
    // two presents when exactly one came since the last call; nullopt when none came (a frame not drawn or not
    // presented), or when the count jumped or went back (a new device): the next present starts over.
    std::optional<float> update(std::uint64_t count, std::chrono::steady_clock::time_point at);

private:
    std::optional<std::uint64_t> count_;
    std::chrono::steady_clock::time_point at_{};
};

// The main thread's frame sections (core/frame_sections.h) over --bench's timed frames: one log line per section,
// largest mean first, "bench-section: mean_ms=... name=..." (a section missing in a frame counts 0 there).
class BenchSections {
public:
    void add(std::span<const core::frame_sections::Entry> sections);
    std::vector<std::string> lines() const;

private:
    struct Total {
        std::string name;
        double ms = 0.0;
    };
    std::vector<Total> totals_;
    int frames_ = 0;
};

class FrameBench {
public:
    // `frames` > 0 to time; `settle_seconds` the scene must have been ready before the first timed frame.
    FrameBench(int frames, double settle_seconds) : wanted_(frames), settle_(settle_seconds) {}

    // Each frame: whether the scene is ready, the time now (seconds, any steady origin), and the last frame's time
    // (PresentInterval; nullopt: no new frame to time, the frame counts for nothing). True once `frames` frames are
    // timed (and from then on).
    bool add(bool ready, double now_seconds, std::optional<float> frame_ms);
    bool done() const { return wanted_ > 0 && static_cast<int>(times_.size()) >= wanted_; }
    const std::vector<float>& times() const { return times_; }

private:
    int wanted_;
    double settle_;
    std::optional<double> ready_since_;
    std::vector<float> times_;
};

} // namespace hailstone::app
