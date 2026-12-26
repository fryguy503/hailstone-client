#include "app/perf_gather.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>

#include "app/frame_bench.h"
#include "render/rhi.h"
#include "render/scene_options.h"
#include "render/temporal.h"

namespace hailstone::app {

std::vector<PerfGatherStep> perf_gather_steps(bool module, bool tiles, const std::string& own_upscaler) {
    using namespace render::rhi;
    std::vector<PerfGatherStep> steps{
        {"baseline", {}, 0, false},
        // Options that take effect at once (ClientApp::set_display_option, apply_scene_options).
        {"Character Lamp Light: turned over", {{"actor_lamps", kPerfGatherFlip}}, 0, false},
        {"Depth Pre-pass: turned over", {{"depth_prepass", kPerfGatherFlip}}, 0, false},
        {"Ambient occlusion: off", {{"ao", 0}}, 0, false},
        {"Sun shadows: off", {{"shadows", 0}}, 0, false},
        {"Lamp shadows: none", {{"light_shadows", 0}}, 0, false},
        {"Coarse Lamp Light: turned over (off, 2 x 2)", {{"zone_light", -2}}, 0, false},
        // Its pass whatever the lamp light in view (/debug_zone_light), at 2 x 2: whether it would pay here.
        {"Coarse Lamp Light: pass forced on (2 x 2)", {{"zone_light", 2}}, 0, false, render::ZoneLightForce::On},
        {"Coarse Lamp Light: pass forced off", {}, 0, false, render::ZoneLightForce::Off},
        {"Classic lighting", {{"lighting", 0}}, 0, false},
    };
    if (tiles) {
        // Right after the baseline: the run may be cut short.
        using render::ZoneLightForce;
        std::vector<PerfGatherStep> parts{
            {"tile memory: every part off", {}, 0, false, ZoneLightForce::Auto, render::tile_part::kAll}};
        for (const auto& [name, part] : render::tile_part::kNames)
            parts.push_back({std::format("tile memory: {} off", name), {}, 0, false, ZoneLightForce::Auto, part});
        // With the upscaler off the scale is not read (ClientApp::apply_scene_options): FSR 1, which needs no restart.
        parts.push_back({"Render scale: 50 % (FSR 1)", {{"upscaler", 1}, {"render_scale", 50}}, 0, false});
        steps.insert(steps.begin() + 1, std::make_move_iterator(parts.begin()), std::make_move_iterator(parts.end()));
    }
    if (module) {
        // Each pass left out in turn (/debug_gpu_skip), then some together.
        const std::pair<const char*, std::uint32_t> skips[] = {
            {"skip actors", kSkipActors},
            {"skip actor_shadows", kSkipActorShadows},
            {"skip actor_mirror", kSkipActorMirror},
            {"skip sky", kSkipSky},
            {"skip clouds", kSkipClouds},
            {"skip zone", kSkipZone},
            {"skip objects", kSkipObjects},
            {"skip flora", kSkipFlora},
            {"skip particles", kSkipParticles},
            {"skip shadows", kSkipShadows},
            {"skip reflection", kSkipReflection},
            {"skip actors and sky", kSkipActors | kSkipSky},
            {"skip actors, sky, zone, flora and clouds", kSkipActors | kSkipSky | kSkipZone | kSkipFlora | kSkipClouds},
        };
        for (const auto& [name, skip] : skips) steps.push_back({name, {}, skip, false});
    }
    // Options' Apply makes the renderer again for these, and again to put them back: last, as they take longest.
    if (tiles) {
        // The choices of app/anti_aliasing_option.h, and GPU culling on the CPU (render/render_quality.h).
        steps.push_back({"Anti-aliasing: SMAA", {{"msaa", 3}}, 0, true});
        steps.push_back({"Anti-aliasing: SMAA, Depth Pre-pass off", {{"msaa", 3}, {"depth_prepass", 0}}, 0, true});
        steps.push_back({"Anti-aliasing: SMAA, GPU culling CPU", {{"msaa", 3}, {"gpu_culling", 1}}, 0, true});
        steps.push_back({"Anti-aliasing: off", {{"msaa", 0}}, 0, true});
        const auto upscaled = [&](const std::string& label, int choice, int percent) {
            steps.push_back({std::format("Upscaler: {}, render scale {} %", label, percent),
                             {{"upscaler", choice}, {"render_scale", percent}}, 0, true});
        };
        upscaled("AMD FSR 3.1", 3, 67);
        if (!own_upscaler.empty())
            for (const int percent : {100, 67, 50}) upscaled(own_upscaler, render::kFirstProviderChoice, percent);
    }
    steps.push_back({"Local lighting and soft shadows: off", {{"world_light", 1}}, 0, true});
    steps.push_back({"Cloud shadows and shafts: off", {{"light_shafts", 1}}, 0, true});
    steps.push_back({"Material and foliage detail: off", {{"surface_detail", 1}}, 0, true});
    steps.push_back({"baseline, again", {}, 0, false});
    return steps;
}

void PerfGather::start(std::vector<PerfGatherStep> steps, Clock::time_point now, Timing timing, bool unheld) {
    steps_ = std::move(steps);
    results_.clear();
    timing_ = timing;
    active_ = !steps_.empty();
    unheld_ = unheld;
    index_ = 0;
    phase_ = Phase::Pending;
    since_ = now;
    after_apply_ = false;
}

PerfGather::Event PerfGather::tick(Clock::time_point now) {
    if (!active_) return Event::None;
    switch (phase_) {
    case Phase::Pending:
        if (index_ >= steps_.size()) {
            active_ = false;
            return Event::Finish;
        }
        // Apply is needed to make this step's change, or to put the last one's back.
        after_apply_ = steps_[index_].apply || (index_ > 0 && steps_[index_ - 1].apply);
        phase_ = Phase::Settle;
        since_ = now;
        return Event::Enter;
    case Phase::Settle:
        if (now - since_ < (after_apply_ ? timing_.apply_settle : timing_.settle)) return Event::None;
        phase_ = Phase::Measure;
        since_ = now;
        frame_ms_.clear();
        pass_sums_.clear();
        gpu_frames_ = 0;
        gpu_wait_sum_ = display_wait_sum_ = 0.0;
        wait_frames_ = 0;
        return Event::Measure;
    case Phase::Measure:
        if (now - since_ < timing_.measure) return Event::None;
        phase_ = Phase::Ending;
        return Event::EndStep;
    case Phase::Ending:
        return Event::None; // waiting for end_step
    }
    return Event::None;
}

void PerfGather::add_frame(float frame_ms) {
    if (phase_ == Phase::Measure && frame_ms > 0.0f && std::isfinite(frame_ms)) frame_ms_.push_back(frame_ms);
}

void PerfGather::add_waits(float gpu_ms, float display_ms) {
    if (phase_ != Phase::Measure || !std::isfinite(gpu_ms) || !std::isfinite(display_ms)) return;
    ++wait_frames_;
    gpu_wait_sum_ += gpu_ms;
    display_wait_sum_ += display_ms;
}

void PerfGather::add_gpu(std::span<const render::GpuSection> sections) {
    if (phase_ != Phase::Measure || sections.empty()) return;
    ++gpu_frames_;
    for (const auto& s : sections) {
        const std::string_view name = s.name ? s.name : "";
        auto it = std::find_if(pass_sums_.begin(), pass_sums_.end(), [&](const auto& p) { return p.first == name; });
        if (it == pass_sums_.end()) it = pass_sums_.insert(pass_sums_.end(), {std::string(name), 0.0});
        it->second += s.ms;
    }
}

void PerfGather::end_step(const platform::GpuPowerAverage& power, bool undone) {
    if (phase_ != Phase::Ending || index_ >= steps_.size()) return;
    PerfGatherResult r;
    r.step = steps_[index_].name;
    if (undone) r.step += " (NOT APPLIED: it does not work here)";
    const BenchStats stats = bench_stats(frame_ms_);
    r.frames = stats.frames;
    r.mean_ms = stats.mean_ms;
    r.p99_ms = stats.p99_ms;
    r.fps = stats.mean_ms > 0.0 ? 1000.0 / stats.mean_ms : 0.0;
    if (gpu_frames_ > 0) {
        r.gpu_ms = 0.0;
        for (const auto& [name, sum] : pass_sums_) {
            r.passes.emplace_back(name, sum / gpu_frames_);
            r.gpu_ms += sum / gpu_frames_;
        }
    }
    if (wait_frames_ > 0) {
        r.gpu_wait_ms = gpu_wait_sum_ / wait_frames_;
        r.display_wait_ms = display_wait_sum_ / wait_frames_;
    }
    r.power = power;
    results_.push_back(std::move(r));
    ++index_;
    phase_ = Phase::Pending;
}

namespace {

std::string row(const PerfGatherResult& r, double base_watts) {
    const auto value = [](double v, const char* format_unit) {
        return v < 0.0 ? std::string("-") : std::vformat(format_unit, std::make_format_args(v));
    };
    const auto& p = r.power;
    const std::string range = p.board_min < 0.0 ? std::string()
                                                 : std::format(" ({:.0f}-{:.0f})", p.board_min, p.board_max);
    const std::string delta = base_watts < 0.0 || p.mean.board_watts < 0.0
                                  ? std::string("-")
                                  : std::format("{:+.0f}", p.mean.board_watts - base_watts);
    return std::format("{} | {:.1f} | {:.2f} / {:.2f} | {} | {}{} | {} | {} | {} | {} | {:.2f} / {:.2f}", r.step, r.fps,
                       r.mean_ms, r.p99_ms, value(r.gpu_ms, "{:.2f}"), value(p.mean.board_watts, "{:.0f}"), range,
                       delta, value(p.mean.chip_watts, "{:.0f}"), value(p.mean.clock_mhz, "{:.0f}"),
                       value(p.mean.load_percent, "{:.0f}"), r.gpu_wait_ms, r.display_wait_ms);
}

// Empty: no GPU frame was read back.
std::string passes_line(const PerfGatherResult& r) {
    if (r.passes.empty()) return {};
    std::string line = "passes, " + r.step + ":";
    for (const auto& [name, ms] : r.passes)
        if (ms >= 0.005) line += std::format(" {} {:.2f};", name, ms);
    return line;
}

} // namespace

std::vector<std::string> PerfGather::report(std::span<const std::string> header) const {
    std::vector<std::string> lines(header.begin(), header.end());
    if (unheld_)
        lines.push_back("vertical sync, the frame cap and frame generation off for the run: compare the steps by frame "
                        "ms (a frame begins on the GPU before the last one ends, so GPU ms can be more)");
    lines.push_back("step | fps | frame ms mean / p99 | GPU ms | board W (min-max) | vs first | chip W | clock MHz | "
                    "load % | waits ms GPU / display");
    for (const auto& r : results_) lines.push_back(row(r, results_.front().power.mean.board_watts));
    for (const auto& r : results_)
        if (auto line = passes_line(r); !line.empty()) lines.push_back(std::move(line));
    return lines;
}

std::vector<std::string> PerfGather::last_step() const {
    if (results_.empty()) return {};
    std::vector<std::string> lines{row(results_.back(), results_.front().power.mean.board_watts)};
    if (auto line = passes_line(results_.back()); !line.empty()) lines.push_back(std::move(line));
    return lines;
}

} // namespace hailstone::app
