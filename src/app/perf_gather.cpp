#include "app/perf_gather.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>

#include "app/frame_bench.h"
#include "app/anti_aliasing_option.h"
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
        // A temporal upscaler disables SMAA even at full size. Changing to spatial from it needs Apply.
        steps.push_back({"Render scale: 50 % (FSR 1)", {{"upscaler", 1}, {"render_scale", 50}, {"msaa", 0}}, 0, true});
        const auto spatial = [&](std::string label, int aa, std::string extra = {}, int value = 0) {
            steps.push_back({std::move(label), {{"msaa", aa}, {"upscaler", 0}, {"render_scale", 100}}, 0, true});
            if (!extra.empty()) steps.back().options.emplace_back(std::move(extra), value);
        };
        spatial("Anti-aliasing: SMAA", kSmaaChoice);
        spatial("Anti-aliasing: SMAA, Depth Pre-pass off", kSmaaChoice, "depth_prepass", 0);
        spatial("Anti-aliasing: SMAA, GPU culling CPU", kSmaaChoice, "gpu_culling", 1);
        spatial("Anti-aliasing: off", 0);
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

GatherCheck check_gather_step(const PerfGatherStep& step, const GatherGraphics& baseline, const GatherGraphics& current) {
    const auto aa = [](const GatherGraphics& g) {
        return anti_aliasing_choice(static_cast<int>(g.samples),
                                    render::smaa_running(g.scene.smaa, g.samples, g.scene.upscaler));
    };
    const auto scale = [](const GatherGraphics& g) { return static_cast<int>(std::lround(g.scene.render_scale * 100)); };
    const auto& scene = current.scene;
    const auto& base = baseline.scene;
    GatherCheck check;
    const auto mode = current.active_upscaler == 0 ? std::string_view("native")
                    : current.metal && current.active_upscaler == render::kFirstProviderChoice ? std::string_view("metalfx")
                    : current.active_upscaler == render::kFastUpscaleChoice ? render::kUpscalerFast
                    : render::upscaler_name(scene.upscaler);
    check.effective = std::format("{} {}% {}x{}, {}x MSAA, SMAA {}", mode, scale(current), current.width,
                                  current.height, current.samples, aa(current) == kSmaaChoice ? "on" : "off");
    if (step.tile_parts_off) {
        using namespace render::tile_part;
        const auto added = step.tile_parts_off & ~base.tile_parts_off;
        if (!added) check.skipped = "UNCHANGED (already disabled)";
        else if ((scene.tile_parts_off & added) != added) check.skipped = "NOT APPLIED (tile switches)";
        else if (current.samples == 1 && (added & ~(kEarlyResolve | kCutoutPrepass)) == 0)
            check.skipped = "INACTIVE (requires MSAA)";
        else if (added == kClouds && (!scene.modern_lighting || !current.volumetric_sky))
            check.skipped = "INACTIVE (no volumetric sky)";
        else if (added == kLayeredCubes && (!scene.modern_lighting || !scene.light_shadows))
            check.skipped = "INACTIVE (no lamp shadows)";
        else if ((added == kNearCutouts || added == kCutoutPrepass) && (!scene.modern_lighting || !scene.depth_prepass))
            check.skipped = "INACTIVE (no depth pre-pass)";
        return check;
    }
    // The coarse pass's force switch can override the cost heuristic, never the device capability.
    if (current.metal && (step.zone_light != render::ZoneLightForce::Auto ||
                          std::ranges::any_of(step.options, [](const auto& o) { return o.first == "zone_light"; }))) {
        check.skipped = "UNSUPPORTED (no coarse lamp pass on Metal)";
        return check;
    }
    if (step.options.empty()) return check; // baseline or a pass override
    bool changed = false;
    for (const auto& option : step.options) {
        const auto& name = option.first;
        const int value = option.second;
        const auto compare = [&](int before, int after) {
            if (after != perf_gather_value(value, before)) check.skipped = "NOT APPLIED (" + name + ")";
            changed = changed || before != after;
        };
        if (name == "upscaler") compare(baseline.active_upscaler, current.active_upscaler);
        else if (name == "msaa") compare(aa(baseline), aa(current));
        else if (name == "render_scale") {
            compare(scale(baseline), scale(current));
            const auto matches = [value](std::uint32_t size, std::uint32_t view) {
                return view && std::abs(static_cast<double>(size) - static_cast<double>(view) * value / 100.0) <= 1.0;
            };
            if (!matches(current.width, current.view_width) || !matches(current.height, current.view_height))
                check.skipped = "NOT APPLIED (scene dimensions)";
        } else if (name == "depth_prepass") compare(base.depth_prepass, scene.depth_prepass);
        else if (name == "ao") compare(base.ambient_occlusion, scene.ambient_occlusion);
        else if (name == "actor_lamps") compare(render::actor_lamp_choice(base.actor_lamps),
                                                render::actor_lamp_choice(scene.actor_lamps));
        else if (name == "shadows") compare(base.shadow_size > 0, scene.shadow_size > 0);
        else if (name == "light_shadows") compare(base.light_shadows > 0, scene.light_shadows > 0);
        else if (name == "lighting") compare(baseline.lighting, current.lighting);
        else if (name == "world_light") compare(1 + base.quality.world_light, 1 + scene.quality.world_light);
        else if (name == "light_shafts") compare(1 + base.quality.atmosphere, 1 + scene.quality.atmosphere);
        else if (name == "surface_detail") compare(1 + base.quality.materials, 1 + scene.quality.materials);
        else if (name == "gpu_culling") compare(1 + static_cast<int>(base.quality.culling),
                                                1 + static_cast<int>(scene.quality.culling));
        else if (name == "zone_light") compare(render::zone_light_choice(base.zone_light),
                                               render::zone_light_choice(scene.zone_light));
        else check.skipped = "UNVERIFIED (" + name + ")";
        if (!check.skipped.empty()) return check;
    }
    if (!changed && step.zone_light == render::ZoneLightForce::Auto)
        check.skipped = "UNCHANGED (same as baseline)";
    return check;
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
        interrupted_ = false;
        pass_sums_.clear();
        gpu_frames_ = 0;
        command_sum_ = 0.0;
        command_frames_ = 0;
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

void PerfGather::add_frame(float frame_ms, bool foreground_play) {
    if (phase_ != Phase::Measure) return;
    if (!foreground_play) interrupted_ = true;
    if (frame_ms > 0.0f && std::isfinite(frame_ms)) frame_ms_.push_back(frame_ms);
}

void PerfGather::add_waits(float gpu_ms, float display_ms) {
    if (phase_ != Phase::Measure || !std::isfinite(gpu_ms) || !std::isfinite(display_ms)) return;
    ++wait_frames_;
    gpu_wait_sum_ += gpu_ms;
    display_wait_sum_ += display_ms;
}

void PerfGather::add_gpu(std::span<const render::GpuSection> sections, float command_ms) {
    if (phase_ != Phase::Measure) return;
    if (command_ms > 0.0f && std::isfinite(command_ms)) {
        command_sum_ += command_ms;
        ++command_frames_;
        // With no encoder timestamps Metal supplies the whole command buffer as its only row.
        if (sections.size() == 1 && sections.front().name && std::string_view(sections.front().name) == "Metal frame")
            return;
    }
    if (sections.empty()) return;
    ++gpu_frames_;
    for (const auto& s : sections) {
        const std::string_view name = s.name ? s.name : "";
        auto it = std::find_if(pass_sums_.begin(), pass_sums_.end(), [&](const auto& p) { return p.first == name; });
        if (it == pass_sums_.end()) it = pass_sums_.insert(pass_sums_.end(), {std::string(name), 0.0});
        it->second += s.ms;
    }
}

void PerfGather::end_step(const platform::GpuPowerAverage& power, bool undone, GatherCheck check) {
    if (phase_ != Phase::Ending || index_ >= steps_.size()) return;
    PerfGatherResult r;
    r.step = steps_[index_].name;
    if (undone) check.skipped = "NOT APPLIED (graphics reverted)";
    if (interrupted_ && check.skipped.empty()) check.skipped = "INVALID (background or loading during measurement)";
    r.check = std::move(check);
    if (!r.check.skipped.empty()) {
        results_.push_back(std::move(r));
        ++index_;
        phase_ = Phase::Pending;
        return;
    }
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
    if (command_frames_ > 0) r.command_ms = command_sum_ / command_frames_;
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
    const std::string settings = r.check.effective.empty() ? "" : " | " + r.check.effective;
    if (!r.check.skipped.empty()) return r.step + " | " + r.check.skipped + settings;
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
                       value(p.mean.load_percent, "{:.0f}"), r.gpu_wait_ms, r.display_wait_ms)
           + " | " + value(r.command_ms, "{:.2f}") + settings;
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
                    "load % | waits ms GPU / display | command ms | effective scene");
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
