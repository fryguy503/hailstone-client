// ClientApp: /debug_perf_gather (app/perf_gather.h), the steps it takes made on the client's settings and the
// Direct3D 12 module's skipped passes, measured, and put back at the end.

#include "app/client_app_internal.h"

#include <algorithm>
#include <chrono>
#include <format>

#include "core/file_writer.h"
#include "core/path_utf8.h"
#include "platform/paths.h"
#include "render/render_quality.h"

namespace hailstone::app::client_internal {

namespace {

// Options' Apply makes the renderer again for the quality choices (render/render_quality.h); the rest take effect at
// once, except for the sample count and upscaler.
bool needs_apply(std::string_view option) {
    return option == "msaa" || render::quality_limit(option) >= 0 || option == "upscaler";
}

// The settings entry an option keeps its value in (ClientApp::set_display_option).
std::string option_key(std::string_view option) { return "display." + std::string(option); }

} // namespace

void ClientApp::start_perf_gather(std::string_view args) {
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    while (!args.empty() && args.back() == ' ') args.remove_suffix(1);
    if (args == "stop") {
        if (!perf_gather_.active()) {
            if (conn_) conn_->ui_message("[debug_perf_gather] nothing is running");
            return;
        }
        perf_gather_.stop();
        finish_perf_gather();
        return;
    }
    if (perf_gather_.active()) {
        if (conn_) conn_->ui_message("[debug_perf_gather] already running (/debug_perf_gather stop)");
        return;
    }
    if (screen_ != Screen::InGame || !player_ready_ || !conn_) {
        if (conn_) conn_->ui_message("[debug_perf_gather] only in the world");
        return;
    }
    // Applying a step must not bring unrelated pending changes into every subsequent measurement.
    if (graphics_apply_now() != GraphicsApply::None || graphics_apply_requested_) {
        conn_->ui_message("[debug_perf_gather] apply or revert pending graphics changes first");
        return;
    }
    PerfGather::Timing timing;
    if (args == "quick") timing = {std::chrono::seconds(2), std::chrono::seconds(6), std::chrono::seconds(3)};
    else if (!args.empty()) {
        conn_->ui_message("[debug_perf_gather] /debug_perf_gather [quick|stop]");
        return;
    }
    auto* module = display_.portable();
    const auto& own = built_in_upscalers();
    auto steps = perf_gather_steps(module != nullptr, display_.tile_memory(), own.empty() ? "" : own.front().label);
    // The run's own settings: each step starts from them, and they are put back at the end.
    perf_gather_saved_.clear();
    for (const auto& step : steps)
        for (const auto& [name, value] : step.options) {
            const bool known = std::any_of(perf_gather_saved_.begin(), perf_gather_saved_.end(),
                                           [&](const auto& saved) { return saved.first == name; });
            if (known) continue;
            if (const auto now = display_option(name)) perf_gather_saved_.emplace_back(name, *now);
        }
    // And the entries themselves, exactly: an option's value read back is the Options window's choice (a shadow size
    // not among its four comes back as the nearest), and an option never set stays unset.
    perf_gather_saved_keys_.clear();
    for (const auto& [name, value] : perf_gather_saved_)
        perf_gather_saved_keys_.emplace_back(option_key(name), config_.get(option_key(name)));
    // Anti-aliasing is one choice over two entries (app/anti_aliasing_option.h).
    if (std::any_of(perf_gather_saved_.begin(), perf_gather_saved_.end(), [](const auto& s) { return s.first == "msaa"; }))
        perf_gather_saved_keys_.emplace_back("display.smaa", config_.get("display.smaa"));
    perf_gather_saved_skip_ = module ? module->gpu_skip() : 0;
    perf_gather_saved_zone_light_ = zone_light_force_;
    perf_gather_saved_tiles_ = tile_parts_off_;
    perf_gather_power_ = std::make_unique<platform::GpuPowerMonitor>();
    perf_gather_gpu_serial_ = display_.gpu_sections_serial();
    perf_gather_started_ = std::chrono::system_clock::now();
    const auto count = steps.size();
    std::chrono::duration<double> length{0};
    for (const auto& step : steps)
        length += (step.apply ? 2 * timing.apply_settle : timing.settle) + timing.measure;
    perf_gather_.start(std::move(steps), std::chrono::steady_clock::now(), timing, display_.tile_memory());
    if (perf_gather_.unheld()) {
        apply_vsync();
        apply_scene_options(); // frame generation
    }
    log::info("/debug_perf_gather: {} steps, about {:.0f} minutes", count, length.count() / 60.0);
    conn_->ui_message(std::format("[debug_perf_gather] {} steps, about {:.0f} minutes. Keep the camera still and the "
                                  "window in front; your settings are put back at the end.",
                                  count, std::max(1.0, length.count() / 60.0)));
}

void ClientApp::update_perf_gather(std::chrono::steady_clock::time_point now, float frame_ms) {
    // Out of the world (a zone change keeps it in), the run ends: what it measured is written, its changes put back.
    if (screen_ != Screen::InGame || !conn_) {
        perf_gather_.stop();
        finish_perf_gather();
        return;
    }
    auto* module = display_.portable();
    const auto& steps = perf_gather_.steps();
    // The step's passes left out every frame: Options' Apply makes the renderer again.
    if (module && perf_gather_.step() < steps.size()) module->set_gpu_skip(steps[perf_gather_.step()].skip);
    // And Coarse Lamp Light's pass as the step has it (/debug_zone_light), the run's own outside them.
    if (perf_gather_.step() < steps.size()) {
        const auto force = steps[perf_gather_.step()].zone_light;
        zone_light_force_ = force == render::ZoneLightForce::Auto ? perf_gather_saved_zone_light_ : force;
    }
    perf_gather_.add_frame(frame_ms, window_.focused() && !window_.minimized() && player_ready_ && !zone_settling());
    const render::FrameWaits waits = display_.frame_waits();
    perf_gather_.add_waits(waits.gpu_ms, waits.display_ms);
    if (display_.gpu_sections_serial() != perf_gather_gpu_serial_) {
        perf_gather_gpu_serial_ = display_.gpu_sections_serial();
        perf_gather_.add_gpu(display_.gpu_sections(), waits.command_ms);
    }
    const auto check_settings = [&]() -> GatherCheck {
        if (module) return {}; // a draw-list module owns the final settings
        const auto size = display_.scene_extent();
        const auto view = display_.active_scene_rect().extent;
        const GatherGraphics current{display_.scene_options(), display_.scene_samples(),
                                     display_option("active_upscaler").value_or(-1),
                                     size.width, size.height, view.width, view.height, choice_.name() == "metal",
                                     sky_renderer_ && volumetric_clouds_, static_cast<int>(lighting_mode_)};
        if (perf_gather_.step() == 0) perf_gather_baseline_ = current;
        return check_gather_step(steps[perf_gather_.step()], perf_gather_baseline_, current);
    };
    switch (perf_gather_.tick(now)) {
    case PerfGather::Event::Enter: {
        const std::size_t index = perf_gather_.step();
        const auto saved = [&](std::string_view name) -> std::optional<int> {
            for (const auto& [n, v] : perf_gather_saved_)
                if (n == name) return v;
            return std::nullopt;
        };
        bool apply = false;
        // The last step's change put back, then this one's made.
        if (index > 0)
            for (const auto& [name, value] : steps[index - 1].options)
                if (const auto v = saved(name)) {
                    set_display_option(name, *v);
                    apply = apply || needs_apply(name);
                }
        for (const auto& [name, value] : steps[index].options) {
            const auto v = saved(name);
            if (!v) continue; // an option this client does not have
            set_display_option(name, perf_gather_value(value, *v));
            apply = apply || needs_apply(name);
        }
        const std::uint32_t tiles = steps[index].tile_parts_off | perf_gather_saved_tiles_;
        if (tiles != tile_parts_off_) {
            tile_parts_off_ = tiles;
            apply_scene_options();
        }
        if (apply) set_display_option("apply_graphics", 1);
        log::info("/debug_perf_gather: step {} of {}: {}", index + 1, steps.size(), steps[index].name);
        if (conn_)
            conn_->ui_message(std::format("[debug_perf_gather] step {} of {}: {}", index + 1, steps.size(),
                                          steps[index].name));
        break;
    }
    case PerfGather::Event::Measure:
        perf_gather_check_ = check_settings();
        if (perf_gather_power_) perf_gather_power_->take(); // what was read while it settled
        break;
    case PerfGather::Event::EndStep: {
        const auto last = check_settings();
        if (last.effective != perf_gather_check_.effective || last.skipped != perf_gather_check_.skipped)
            perf_gather_check_.skipped = "INVALID (settings changed during measurement)";
        // An Apply that failed left the settings before it: the step measured those.
        perf_gather_.end_step(perf_gather_power_ ? perf_gather_power_->take() : platform::GpuPowerAverage{},
                              steps[perf_gather_.step()].apply && graphics_reverted_, std::move(perf_gather_check_));
        // Now, not at the end: a run that a crash cuts short is then not lost.
        for (const auto& line : perf_gather_.last_step()) log::info("perf_gather: {}", line);
        write_perf_gather();
        break;
    }
    case PerfGather::Event::Finish:
        finish_perf_gather();
        break;
    case PerfGather::Event::None:
        break;
    }
}

void ClientApp::restore_perf_gather_settings() {
    bool apply = false;
    // Each option as it was, through the Options window's own path (the lighting mode, the scene's switches), then its
    // settings entry exactly as it was, and the scene's options read from them again.
    for (const auto& [name, value] : perf_gather_saved_) {
        if (display_option(name) == value) continue;
        set_display_option(name, value);
        apply = apply || needs_apply(name);
    }
    for (const auto& [key, value] : perf_gather_saved_keys_) {
        if (config_.get(key) == value) continue;
        if (value) config_.set(key, *value);
        else config_.erase(key);
    }
    tile_parts_off_ = perf_gather_saved_tiles_;
    apply_vsync(); // the run is over: the player's own again
    apply_scene_options();
    save_config_soon();
    if (apply) set_display_option("apply_graphics", 1);
    if (auto* module = display_.portable()) module->set_gpu_skip(perf_gather_saved_skip_);
    zone_light_force_ = perf_gather_saved_zone_light_;
    perf_gather_saved_.clear();
    perf_gather_saved_keys_.clear();
}

std::pair<std::filesystem::path, std::vector<std::string>> ClientApp::write_perf_gather() {
    const auto renderer = choice_.name();
    const auto size = display_.swapchain_extent();
    std::vector<std::string> header{
        std::format("renderer {}, zone {}, {} spawns, {}x{}", renderer, zone_ ? zone_->name : std::string(),
                    conn_ ? conn_->world().spawns.size() : 0, size.width, size.height),
        std::format("present mode {}, frame cap {}", display_.present_mode().empty() ? "not known" : display_.present_mode(),
                    opts_.max_fps == kMaxFpsAuto ? std::string("auto") : std::to_string(opts_.max_fps)),
        std::format("power: {}", perf_gather_power_ ? perf_gather_power_->source() : std::string("not read")),
        std::format("{} of {} steps processed; each from the run's own settings, put back at the end",
                    perf_gather_.results().size(), perf_gather_.steps().size())};
    auto lines = perf_gather_.report(header);
    std::string text;
    for (const auto& line : lines) text += line + '\n';
    const auto file = platform::data_dir() / "debug" /
                      std::format("perf-gather-{}-{:%Y%m%d-%H%M%S}.txt", renderer,
                                  std::chrono::floor<std::chrono::seconds>(perf_gather_started_));
    core::file_writer().replace(file, std::move(text));
    return {file, std::move(lines)};
}

void ClientApp::finish_perf_gather() {
    const auto [file, lines] = write_perf_gather(); // first: its header has the present mode the run drew with
    restore_perf_gather_settings();
    for (const auto& line : lines) log::info("perf_gather: {}", line);
    perf_gather_power_.reset();
    if (conn_)
        conn_->ui_message(std::format("[debug_perf_gather] done: {} (also in the log). You can change the renderer "
                                      "or close the game now.",
                                      path_utf8(file)));
}

} // namespace hailstone::app::client_internal
