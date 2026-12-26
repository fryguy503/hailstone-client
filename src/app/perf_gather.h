#pragma once

// /debug_perf_gather (docs/dev-ui.md): a series of steps, each a change to the frame (Options' display
// settings, Direct3D 12 passes left out with /debug_gpu_skip's rhi::Frame::skip), each left to settle and then
// measured: the frame times, the GPU passes' times (the performance window's) and the graphics card's power, clock and
// load (platform/gpu_power.h). Every step starts from the settings the run began with, and those are put back at the
// end. On a GPU with tile memory nothing holds the frame rate meanwhile (PerfGather::unheld): at the display's rate
// every step takes as long as the last, and an Apple GPU lowers its clock to fit. Elsewhere it stays as the player has
// it: the power two steps take compares at one frame rate. The results go to the log and to
// <data>/debug/perf-gather-<renderer>-<time>.txt, each step's as soon as it is measured, so a run with each renderer in
// the same place can be compared row by row.
//
// PerfGather is the run's timing and its sums; the client applies the steps (ClientApp::update_perf_gather).

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "platform/gpu_power.h"
#include "render/gpu_timer.h"
#include "render/scene_options.h"
#include "render/zone_light_pass.h"

namespace hailstone::app {

// An option's value that turns over the run's own: off where it was on, and on where it was off. A negative value -n
// turns it over to n (kPerfGatherFlip: to 1; a choice of several, as Coarse Lamp Light's 2 x 2, to its own).
inline constexpr int kPerfGatherFlip = -1;
// The value a step's `value` gives an option whose run's own value is `own`.
inline int perf_gather_value(int value, int own) { return value < 0 ? (own ? 0 : -value) : value; }

struct PerfGatherStep {
    std::string name;
    std::vector<std::pair<std::string, int>> options; // ClientApp::set_display_option(name, value)
    std::uint32_t skip = 0;                          // rhi::kSkip* (the Direct3D 12 module alone)
    // Coarse Lamp Light's pass forced on or off (/debug_zone_light), or left to the lamp light in view.
    render::ZoneLightForce zone_light = render::ZoneLightForce::Auto;
    bool apply = false; // its options take effect with Options' Apply alone (the renderer made again)
    std::uint32_t tile_parts_off = 0; // render::tile_part's bits left out (/debug_tile_memory)
    PerfGatherStep(std::string n, std::vector<std::pair<std::string, int>> o = {}, std::uint32_t s = 0, bool a = false,
                   render::ZoneLightForce z = render::ZoneLightForce::Auto, std::uint32_t t = 0)
        : name(std::move(n)), options(std::move(o)), skip(s), zone_light(z), apply(a), tile_parts_off(t) {}
};

// The steps the run takes: the same option steps with either renderer, then, with a renderer module (`module`), each
// pass left out in turn and some together. On a GPU with tile memory (`tiles`, DeviceCaps::tile_memory) also its
// drawing without each of its parts, a small picture (what is left is not the pixels' cost), the ways to draw with
// one sample and the temporal upscalers, with the renderer's own (`own_upscaler`, its label; empty: none). The first
// and the last are the run's own settings: what differs between those two changed during the run, not by a step.
std::vector<PerfGatherStep> perf_gather_steps(bool module, bool tiles = false, const std::string& own_upscaler = {});

// Read after the change has settled. The renderer can have fallen back even after a successful Apply.
struct GatherGraphics {
    render::SceneOptions scene;
    std::uint32_t samples = 1;
    int active_upscaler = 0; // the Options window's active choice (0 includes FSR 1 at full size)
    std::uint32_t width = 0, height = 0, view_width = 0, view_height = 0;
    bool metal = false;
    bool volumetric_sky = false;
    int lighting = 0; // lighting_mode_ (classic, smooth classic or modern)
};

struct GatherCheck {
    std::string effective;
    std::string skipped; // no comparison for an unsupported, unchanged or failed setting
};
GatherCheck check_gather_step(const PerfGatherStep& step, const GatherGraphics& baseline, const GatherGraphics& current);

struct PerfGatherResult {
    std::string step;
    GatherCheck check;
    int frames = 0;
    double fps = 0.0, mean_ms = 0.0, p99_ms = 0.0;
    double gpu_ms = -1.0; // the GPU passes' sum a frame, over the frames read back (negative: none)
    double command_ms = -1.0; // elapsed scene command buffer on Metal, separate from sampled passes
    std::vector<std::pair<std::string, double>> passes; // each pass's mean, in the order first seen
    // What a frame waited for as it began (render::FrameWaits): long for the display, the frame rate is the display's.
    double gpu_wait_ms = 0.0, display_wait_ms = 0.0;
    platform::GpuPowerAverage power;
};

class PerfGather {
public:
    using Clock = std::chrono::steady_clock;
    struct Timing {
        Clock::duration settle = std::chrono::seconds(4);        // from a step's change to its measuring
        Clock::duration apply_settle = std::chrono::seconds(10); // after a change the renderer is made again for
        Clock::duration measure = std::chrono::seconds(6);
    };
    // What the client does now: Enter, put the run's settings back and make steps()[step()]'s change; Measure, take
    // (and throw away) the power read so far; EndStep, hand end_step the power read since Measure; Finish, put the
    // run's settings back and write report().
    enum class Event { None, Enter, Measure, EndStep, Finish };

    void start(std::vector<PerfGatherStep> steps, Clock::time_point now, Timing timing, bool unheld = false);
    // With the usual times. (Not a default argument: Timing's own defaults are not known until the class is complete,
    // and GCC and Clang refuse them there.)
    void start(std::vector<PerfGatherStep> steps, Clock::time_point now) { start(std::move(steps), now, Timing{}); }
    bool active() const { return active_; }
    // While the run lasts and was started so: vertical sync, the frame cap and frame generation (which keeps vertical
    // sync on) are off, whatever the settings say. The settings themselves are not touched, so a run that a crash
    // cuts short leaves them as they were.
    bool unheld() const { return active_ && unheld_; }
    void stop() { active_ = false; }
    Event tick(Clock::time_point now);
    // While measuring: each frame's time, and each GPU frame read back (the performance window's sections).
    void add_frame(float frame_ms, bool foreground_play = true);
    void add_waits(float gpu_ms, float display_ms); // a frame's (render::FrameWaits)
    void add_gpu(std::span<const render::GpuSection> sections, float command_ms = 0.0f);
    // `undone`: the step's settings could not be applied, so what was measured is the run's own.
    void end_step(const platform::GpuPowerAverage& power, bool undone = false, GatherCheck check = {});

    const std::vector<PerfGatherStep>& steps() const { return steps_; }
    std::size_t step() const { return index_; }
    bool measuring() const { return phase_ == Phase::Measure; }
    const std::vector<PerfGatherResult>& results() const { return results_; }
    // The results as text: a header (`header` lines first), a table of every step against the first, then each
    // step's GPU passes.
    std::vector<std::string> report(std::span<const std::string> header) const;
    // The last step's part of it: its row, and its passes when there are any.
    std::vector<std::string> last_step() const;

private:
    enum class Phase { Pending, Settle, Measure, Ending };
    std::vector<PerfGatherStep> steps_;
    std::vector<PerfGatherResult> results_;
    Timing timing_;
    bool active_ = false;
    bool unheld_ = false;
    std::size_t index_ = 0;
    Phase phase_ = Phase::Pending;
    Clock::time_point since_{};
    bool after_apply_ = false; // this step's change (or the last one's being put back) needed Apply
    std::vector<float> frame_ms_;
    bool interrupted_ = false;
    std::vector<std::pair<std::string, double>> pass_sums_;
    int gpu_frames_ = 0;
    double command_sum_ = 0.0;
    int command_frames_ = 0;
    double gpu_wait_sum_ = 0.0, display_wait_sum_ = 0.0;
    int wait_frames_ = 0;
};

} // namespace hailstone::app
