// ClientApp: the main loop, and run_client.

#include "app/client_app_internal.h"
#include "app/overlay_warning.h"
#include "platform/message_box.h"
#include "platform/process.h"
#include "app/ui_visibility.h"
#include "app/frame_bench.h"
#include "app/frame_pace.h"
#include "app/hud_refresh.h"
#include "platform/precise_sleep.h"
#include "render/device_recovery.h"
#include "render/sun_shadow_need.h"
#include "core/build_info.h"
#include "core/file_writer.h"
#include "core/frame_sections.h"
#include "core/profile.h"
#include "core/ui_revision.h"
#include "ui/cursor_locator.h"
#include "ui/lua/window_replay.h"
#include "core/wipe.h"
#include "render/culling.h"
#include "game/visual_surface_patch.h"
#include "game/keymap.h"
#include "game/zone_exits.h"
#include "ui/refresh_schedule.h"

namespace hailstone::app {

namespace client_internal {

namespace {
// How long --bench waits for its /camp desktop (30 s for a player, at once for a GM) before it quits regardless.
constexpr double kBenchCampSeconds = 60.0;

struct UiBenchSample {
    bool repaint = false;
    bool reused = false;
    bool unchanged = false;              // a routine refresh skipped: nothing it would draw changed
    std::size_t kept = 0, live = 0;      // Lua windows kept and drawn on a repaint (LuaUi::paint_stats)
    double lua_ms = 0.0, record_ms = 0.0;
    std::size_t lua_bytes = 0;
    std::optional<float> gpu_ms;
    HudPaintReason reason = HudPaintReason::FreeRunning;
};

struct UiBenchTotals {
    int paints = 0, reuses = 0, unchanged = 0;
    std::size_t kept = 0, live = 0;
    double lua_ms = 0.0, record_ms = 0.0, lua_bytes = 0.0;
    double gpu_ms = 0.0;
    int gpu_samples = 0;
    std::array<int, static_cast<std::size_t>(HudPaintReason::Count)> reasons{};

    void add(const UiBenchSample& frame) {
        paints += frame.repaint;
        if (frame.repaint) ++reasons[static_cast<std::size_t>(frame.reason)];
        reuses += frame.reused;
        unchanged += frame.unchanged;
        kept += frame.kept;
        live += frame.live;
        lua_ms += frame.lua_ms;
        record_ms += frame.record_ms;
        lua_bytes += static_cast<double>(frame.lua_bytes);
        if (frame.gpu_ms) {
            gpu_ms += *frame.gpu_ms;
            ++gpu_samples;
        }
    }
};

struct BenchGpuPass {
    const char* name;
    double ms = 0.0;
    int samples = 0;
};

void add_bench_gpu_passes(std::vector<BenchGpuPass>& totals, std::span<const render::GpuSection> frame) {
    for (const auto& section : frame) {
        auto pass = std::ranges::find(totals, section.name, &BenchGpuPass::name);
        if (pass == totals.end()) {
            totals.push_back({section.name, section.ms, 1});
        } else {
            pass->ms += section.ms;
            ++pass->samples;
        }
    }
}
} // namespace

int ClientApp::run() {
    if (quit_) return 0; // the asset-folder picker was quit: nothing else was set up
    core::profile::Steps start_steps;
    start_steps.next("start add-ons");
    // Check after Vulkan has loaded its layers, before the first frame or any frame timers.
    const auto overlays = loaded_overlays(platform::loaded_dll);
    if (!overlays.empty()) {
        log::info("Overlay or capture components loaded: {}", overlays);
        if (warn_about_overlays(opts_, display_.gpu_profile().vendor_id, overlays, config_.get_string(kDismissedOverlays))
            && platform::show_overlay_warning(window_.sdl_window(), overlays)) {
            config_.set(kDismissedOverlays, overlays);
            config_.save(config_path_);
        }
    }
    login_view_.version = build_version();
    login_view_.display_version = display_version();
    start_updater();
    start_addons();
    start_steps.end();
    auto last = Clock::now();
    auto start = last;
    auto last_real = last; // --soak's frame_ms: loop to loop on the real clock, not the game tick
    DrawCadence cadence;
    // Each Metal window has its own log. Count submissions separately from the game's update ticks.
    const bool metal = choice_.name() == "metal";
    FramePace logged_pace;
    int logged_background = 0;
    bool logged_focus = false, logged_minimized = false;
    auto pace_since = Clock::time_point{};
    unsigned pace_updates = 0, pace_draws = 0;
    auto frame_deadline = last; // the frame cap's schedule (next_frame_deadline)
    // The game clock (core/step_clock.h): the rules run at 60 steps a second; game.fixed_step false steps once a
    // drawn frame instead, as the original's code is written (docs/mechanics.md "Frame rate").
    step_clock_.set_fixed(config_.get_bool("game.fixed_step", true));
    {
        // The frame's worker threads were made before the window for the early login scene preparation.
        // The scene's draws recorded on them (render/scene_recorder.h): display.parallel_record, 0 for inline.
        parallel_record_ = config_.get_bool("display.parallel_record", true);
        particle_offscreen_hold_ = config_.get_bool("display.particle_offscreen_hold", true);
        if (!display_.portable()) {
            scene_recorder_ = display_.make_resource<render::SceneRecorder>();
            shadow_recorder_ = display_.make_resource<render::SceneRecorder>(false);
            sun_shadows_ = display_.make_resource<render::SunShadows>();
        }
    }
    // --bench (app/frame_bench.h): frames timed in the settled zone, one log line, then the client leaves as a
    // closed window does (/camp desktop), so the server holds no link-dead character for the next run's login.
    FrameBench bench(opts_.bench_frames, opts_.bench_settle);
    PresentInterval bench_present;
    SoakMeter soak;
    std::optional<double> bench_left_at; // when the bench asked to leave
    UiBenchSample bench_ui_frame;
    UiBenchTotals bench_ui;
    BenchCrowd crowd;
    std::uint64_t bench_gpu_serial = 0;
    std::vector<render::GpuSection> bench_gpu_frame;
    std::vector<BenchGpuPass> bench_gpu_passes;
    ui::RefreshSchedule hud_schedule;
    ui::CursorLocator cursor;
    bool refresh_unsubmitted = false;
    // The cached HUD's last repaint, and why (hud_replay_allowed); the player's pose as last seen (Motion revision).
    auto last_hud_paint = Clock::time_point{};
    HudPaintReason previous_paint = HudPaintReason::FreeRunning;
    std::optional<std::pair<glm::vec3, float>> player_pose;
    bool recovering = false;
    bool profile_environment_sent = false;
    // A work-first frame's wait (work_before_wait): done once, before display_.frame, or where the frame leaves
    // before it. Left out, those frames would run back to back on the grid.
    bool wait_pending = false;
    const auto finish_wait = [&] {
        if (!wait_pending) return;
        wait_pending = false;
        platform::precise_sleep_until(frame_deadline);
        perf_ui_.mark(FramePhase::Sleep);
    };
    // Use the same physical chord at login and in play. At each press the window already knows which
    // modifiers preceded it, including modifiers released again before the next frame.
    window_.set_key_filter([this](std::uint8_t code) {
        const auto& input = window_.input();
        if (!accessibility_.find_cursor || !ui_.visible() || (!input.focused && !input_script_) ||
            window_.input_blocked() || mouse_look_.active ||
            (actions_ui_ && (actions_ui_->key_capture().first >= 0 || actions_ui_->hotbar_binding_capture() ||
                             actions_ui_->diagnostic_capture_active()))) return false;
        const auto& down = input.key_down;
        const game::KeyCombo key{code, down[0x2a] || down[0x36], down[0x1d] || down[0x9d], down[0x38] || down[0xb8]};
        using Action = ui::CursorHotkey::Action;
        const auto action = cursor_hotkey_.press(key.to_int(), accessibility_.cursor_hotkey, ImGui::GetIO().WantTextInput);
        if (action == Action::Assign) set_option_value("cursor_hotkey", key.to_int());
        if (action == Action::Assign || action == Action::Consume)
            core::ui_revision::bump(core::ui_revision::Source::Ui);
        if (action == Action::Pulse) cursor_pulse_ = true;
        return action != Action::Pass;
    });
    // Rebinding reads the physical scan codes from the window. Take those presses before ImGui or a box
    // can act on them, but still deliver releases for keys they already held.
    ui_.set_key_takers([this](int key, bool down) {
        diagnostic_keys_.set_blocked(actions_ui_ && actions_ui_->diagnostic_capture_active());
        const auto code = static_cast<std::uint32_t>(key);
        if (down && diagnostic_keys_.press(code, false)) return true;
        if (!down) diagnostic_keys_.release(code);
        return showing_box() && box_input_.take_key(key, down);
    }, [this](std::uint32_t c) {
        diagnostic_keys_.set_blocked(actions_ui_ && actions_ui_->diagnostic_capture_active());
        return diagnostic_keys_.active() || (showing_box() && box_input_.take_text(c));
    });
    for (int frame = 0; !quit_ && window_.poll_events(); ++frame) try {
        if (!window_.input().focused) diagnostic_keys_.release_all();
        if (!core::profile::connected()) {
            profile_environment_sent = false;
        } else if (!profile_environment_sent) {
            core::profile::message(core::profile::Severity::Info,
                                   tracy_environment(build_version(), display_.gpu_description(),
                                                     display_.validation(), overlays));
            profile_environment_sent = true;
        }
        wait_pending = false;
        if (opts_.frames && frame >= opts_.frames) break;
        if (opts_.loss_frame > 0 && frame == opts_.loss_frame - 1) display_.simulate_device_lost();
        // A lost GPU device: made again, with everything drawn with it, between
        // frames (docs/research/device-loss.md).
        if (display_.device_lost()) {
            stop_login_cover(LoginCoverEnd::DeviceLost);
            recovering = true;
            perf_ui_.reset_gpu_history();
            recover_device();
            recovering = false;
            if (quit_) break;
        }
        if (display_.portable() && ui_textures_) ui_textures_->collect();
        retired_ui_textures_.reset(); // the last frame, which may have drawn it, is submitted (waits for the GPU)
        perf_ui_.begin_frame();
        tell_play_section();
        update_character_file_room(); // each frame, by the screen: a load that fails or a lost link sets it back too
        // The frame cap (display.max_fps, --max-fps), and display.background_fps while another window has the focus:
        // below 30 there, the loop runs on at 30 a second and draws only some frames, or none (app/frame_pace.h). A
        // minimised window runs at 30 a second whatever the settings say: nothing can be drawn.
        // Auto: just under the refresh rate of the display the window is on now (auto_frame_cap). None while a
        // /debug_perf_gather is not to be held (PerfGather::unheld).
        const int max_fps =
            perf_gather_.unheld()
                ? 0
                : effective_max_fps(opts_.max_fps, opts_.max_fps == kMaxFpsAuto ? window_.refresh_rate() : 0.0f);
        // A login/loading screen keeps an unlimited cap at kLightScreenCap so it does not spin; that includes the
        // settle after zone-in, where screen_ is already InGame but the loading overlay is still drawn.
        const bool settling = zone_settling();
        const bool light_screen = is_light_screen(screen_ == Screen::InGame, settling);
        const int background = window_background_rate(settling);
        // The login cover's black picture (app/login_cover.h) paces as a focused window: a window without focus draws
        // no background frames.
        const bool focused = window_.focused() || login_cover_.cover_alpha(login_cover_now()) > 0.0f;
        const bool minimized = window_.minimized();
        const FramePace pace = frame_pace(max_fps, background, focused, light_screen, minimized);
        if (metal) {
            if (light_screen) {
                pace_since = {};
            } else {
                const bool changed = pace_since == Clock::time_point{} || logged_pace != pace ||
                                     logged_background != background || logged_focus != focused ||
                                     logged_minimized != minimized;
                const std::chrono::duration<double> elapsed = last_real - pace_since;
                if (changed || elapsed >= std::chrono::seconds(30)) {
                    if (changed) {
                        logged_pace = pace;
                        logged_background = background;
                        logged_focus = focused;
                        logged_minimized = minimized;
                        log::info("Metal window: {}, background setting {}, update cap {}, draw cap {} (0 unlimited, -1 paused)",
                                  minimized ? "minimized" : focused ? "focused" : "background", background, pace.cap,
                                  pace.draw_fps == 0 ? pace.cap : pace.draw_fps);
                    } else {
                        log::info("Metal window: {:.1f} updates/s, {:.1f} submissions/s over {:.1f} s",
                                  pace_updates / elapsed.count(), pace_draws / elapsed.count(), elapsed.count());
                    }
                    pace_since = last_real;
                    pace_updates = pace_draws = 0;
                }
                ++pace_updates;
            }
        }
        perf_ui_.set_held_cap((!focused || minimized) && pace.cap != max_fps ? pace.cap : 0);
        // The frame's deadline (the cap's grid, next_frame_deadline), to the microsecond on every system
        // (platform/precise_sleep.h). Under a cap in play the frame's work runs first and the wait comes before
        // display_.frame (finish_wait), so the frame presents on its deadline; elsewhere the wait comes here,
        // as before. display.wait_first 1 keeps that order in play too, to compare the two in one session.
        const bool wait_first = config_.get_bool("display.wait_first", false);
        const bool work_first = work_before_wait(pace.cap, wait_first, focused, light_screen, minimized);
        if (pace.cap > 0) {
            frame_deadline = next_frame_deadline(frame_deadline, Clock::now(),
                                                 std::chrono::microseconds(1000000 / pace.cap));
            if (!work_first) platform::precise_sleep_until(frame_deadline);
        }
        wait_pending = work_first;
        perf_ui_.mark(FramePhase::Sleep);
        if (!opts_.screenshot.empty() && opts_.frames && frame == opts_.frames - 1) display_.request_screenshot(opts_.screenshot);
        screenshot_this_frame_ = false;
        if (window_.input().key_pressed[0xb7] && !(actions_ui_ && actions_ui_->diagnostic_capture_active()) &&
            print_screen_takes_screenshot()) take_screenshot();
        change_asset_folder_at_login();
        if (window_.take_close_request() || launcher_quit_) window_close_request(std::exchange(launcher_quit_, false));
        // A close request held through a loading screen reaches the window procedure once a screen pumps messages.
        if (close_pending_ && screen_ != Screen::Loading) {
            close_pending_ = false;
            window_close_request(close_automated_);
        }
        // A close request's camp that a zone change ended: camped again once the next zone shows (a deliberate
        // difference: the original's EnterZone ends it and stays open, app/close_camp.h).
        if (!conn_) close_camp_.reset();
        else if (close_camp_.update(conn_->state(), screen_ == Screen::InGame && player_ready_,
                                    camp_prompt_.open(), conn_->zone_change_pending())) {
            log::info("window close request: a zone change ended its camp; camping again in this zone");
            window_close_request(close_camp_.automated());
        }
        if (quit_) break;
        auto now = Clock::now();
        const float frame_ms = std::chrono::duration<float, std::milli>(now - last_real).count(); // --soak
        last_real = now;
        // The game's clock stays even: a work-first frame ticks at its deadline; the real now stays for everything else
        // (frame_ms, the config's save, the perf gather, the display's present times). frame_tick keeps dt positive.
        const auto tick = frame_tick(work_first, frame_deadline, now, last);
        float dt = std::min(std::chrono::duration<float>(tick - last).count(), 0.1f);
        last = tick;
        if (config_save_.take_due(now)) config_.save(config_path_); // the Options window's changes, once they stop
        if (perf_gather_.active()) update_perf_gather(now, frame_ms);
        double t = std::chrono::duration<double>(tick - start).count();
        if (opts_.soak) {
            const bool ready = screen_ == Screen::InGame && player_ready_ && conn_ && !zone_settling();
            if (const auto sample = soak.add(ready, t, frame_ms, !window_.focused() || window_.minimized(),
                                             bench_ui_frame.reason == HudPaintReason::Cursor)) {
                const auto& world = conn_->world();
                // A separate prefix keeps a long session out of the fixed-scene nightly history.
                const auto line = bench_line(world.zone_short_name, sample->stats, bench_memory(display_.heap_use()));
                log::info("soak: elapsed_s={:.3f} visits={} pack={} spawns={} background_frames={} cursor_frames={} {}",
                          sample->elapsed, sample->visits, ui_name_, world.spawns.size(), sample->background_frames,
                          sample->cursor_frames, std::string_view(line).substr(std::string_view("bench: ").size()));
            }
        }
        const auto before_bench = bench.times().size();
        const auto presented = display_.last_present();
        const auto present_ms = bench_present.update(presented.count, presented.at); // the last frame, to the display
        const bool finished_bench = !bench_left_at &&
            bench.add(screen_ == Screen::InGame && player_ready_ && !zone_settling(), t, present_ms);
        const auto bench_count = bench.times().size();
        if (bench_count < before_bench) {
            bench_ui = {};
            crowd = {};
            bench_gpu_passes.clear();
        }
        if (bench_count > before_bench) {
            if (conn_) crowd.spawns += conn_->world().spawns.size();
            if (actor_renderer_) {
                crowd.instances += actor_renderer_->stats().instances;
                crowd.draws += actor_renderer_->stats().draws;
                crowd.hidden += actor_renderer_->stats().hidden;
                crowd.hidden_draws += actor_renderer_->stats().hidden_draws;
                crowd.hidden_tested += actor_renderer_->stats().hidden_tested;
            }
            bench_ui.add(bench_ui_frame);
            add_bench_gpu_passes(bench_gpu_passes, bench_gpu_frame);
        }
        bench_ui_frame = {};
        bench_gpu_frame.clear();
        if (finished_bench) {
            const std::string zone = conn_ ? conn_->world().zone_short_name : std::string();
            log::info("{}", bench_line(zone, bench_stats(bench.times()), bench_memory(display_.heap_use())));
            const double count = static_cast<double>(bench_count);
            log::info("{}", crowd.line(bench_count));
            log::info("bench-ui: fps_cap={} repaint_frames={} reused_frames={} lua_mean_ms={:.5f} "
                      "record_mean_ms={:.5f} lua_mean_bytes={:.2f} gpu_ui_mean_ms={:.5f} gpu_samples={}",
                      ui_refresh_fps_, bench_ui.paints, bench_ui.reuses, bench_ui.lua_ms / count,
                      bench_ui.record_ms / count, bench_ui.lua_bytes / count,
                      bench_ui.gpu_ms / std::max(1, bench_ui.gpu_samples), bench_ui.gpu_samples);
            for (const auto& pass : bench_gpu_passes)
                log::info("bench-gpu: mean_ms={:.5f} samples={} pass={}", pass.ms / pass.samples, pass.samples, pass.name);
            const auto& reasons = bench_ui.reasons;
            log::info("bench-hud: free_running={} deadline={} cache={} window={} cursor={} input={} game_request={} "
                      "quiet_input={} key_input={} unchanged={} lua_windows_kept={} lua_windows_drawn={} "
                      "skip_unchanged={}",
                      reasons[0], reasons[1], reasons[2], reasons[3], reasons[4], reasons[5], reasons[6], reasons[7],
                      reasons[8],
                      bench_ui.unchanged, bench_ui.kept, bench_ui.live, hud_skip_unchanged_ ? 1 : 0);
            log_memory("bench", true);
            bench_left_at = t;
            window_close_request(true);
        }
        if (bench_left_at && screen_ != Screen::InGame && !quit_) {
            // Out of the game without camp_finished: EQEmu camps a GM at once by dropping the session (link death),
            // or the camp went to character select. tools/perf_track.py takes this line as the camp's end.
            log::info("--bench: out of the game after /camp desktop: quitting");
            quit_ = true;
        }
        if (bench_left_at && t - *bench_left_at > kBenchCampSeconds) {
            log::warn("--bench: still in game {} s after /camp desktop; quitting", kBenchCampSeconds);
            break;
        }
        frame_steps_ = step_clock_.advance(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(tick - start_time_).count()));
        if (conn_) {
            // The steps on the connection's clock, for its timers that run once a frame (memorizing, the ticks).
            std::optional<std::vector<std::int64_t>> steps;
            if (step_clock_.fixed()) {
                const std::int64_t conn_now = net::GameConnection::now_ms();
                const auto real_ms = std::chrono::duration_cast<std::chrono::milliseconds>(tick - start_time_).count();
                steps.emplace();
                for (const auto& st : frame_steps_)
                    steps->push_back(conn_now - std::max<std::int64_t>(0, real_ms - static_cast<std::int64_t>(st.ms)));
            }
            conn_->set_game_steps(std::move(steps));
        }

        // Before the update's laps: it times itself as its own section ("box stream applied", step 3e).
        update_box_shown(); // (before update_connection: an attached box's copy goes into conn_ here)
        // The Update phase's sections, for the hitch log: a zone's load runs in update_connection, a new race's
        // model is built in the spawns' smoothing (CreatePlayerActor's model choice).
        core::frame_sections::Lap update_lap("update login, updater, add-ons");
        update_box_launch();
        update_box_child();
        update_mq_import();
        update_updater();
        update_addons();
        refresh_ui_packs();
        // Without a connection, a deferred selection can be applied now. Connected clients wait until
        // update_connection has applied the zone-in's asset rules, before the required-addon gate can hold it.
        if (!conn_ && pending_ui_pack_) {
            const auto next = std::exchange(pending_ui_pack_, std::nullopt);
            use_ui_pack(*next, std::exchange(ui_reload_pending_, false));
        }
        update_login();
        follow_ui_pack_screen();
        update_lap.mark("update login, updater, add-ons", "update connection");
        update_connection();
        if (display_.device_lost()) { // a partial scene must not reach the game or UI
            finish_wait();
            continue;
        }
        update_lap.mark("update connection", "browser, window");
        close_orphan_tabs();
        if (browser_)
            browser_->poll(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count()));
        // The module uploads immediately. Replace browser handles before Lua snapshots them.
        if (display_.portable() && web_textures_) {
            if (browser_) web_textures_->record(*browser_);
            else web_textures_->collect();
        }
        update_window_title();
        // ProcessMouseInput @0x5f9e30: without MouseRightHanded (0xddf744) the buttons trade places (from the next
        // events on).
        window_.set_swap_mouse_buttons(conn_ && !conn_->client_option(game::ClientOption::MouseRightHanded));
        update_lap.mark("browser, window", "automation");
        if (actions_ui_) {
            const bool ready = screen_ == Screen::InGame && player_ready_ && !zone_settling() &&
                               conn_ && !conn_->waiting_for_port();
            actions_ui_->update_hotbar_paging(window_.input(), ready ? conn_.get() : nullptr);
        }
        if (automation_) automation_->frame(showing_box());
        update_pings();
        if (conn_ && screen_ == Screen::InGame && player_ready_ &&
            (conn_->state() == net::ConnectionState::InZone || conn_->state() == net::ConnectionState::Camping))
            show_zone_client_messages(true);
        update_lap.mark("automation", "world objects update");
        if (conn_ && screen_ == Screen::InGame && player_ready_) update_local_animation();
        if (conn_ && world_objects_ && screen_ == Screen::InGame && player_ready_) {
            world_objects_->update(*conn_, collision_ ? &*collision_ : nullptr, &hidden_objects_);
            // A door that came or moved (a portal stone's base is one) is floor for ground_npcs.
            if (world_objects_->floor_generation() != grounded_doors_) {
                grounded_doors_ = world_objects_->floor_generation();
                conn_->reground();
            }
            update_missiles();
            update_flora_cover();
        }
        update_lap.mark("world objects update", "gamepad, UI new frame");
        // Presentation hiding is local to play. Loading and pregame screens remain usable, and returning to
        // character selection/login starts with the interface visible again.
        if (screen_ != Screen::InGame && screen_ != Screen::Loading) ui_hidden_ = false;
        if (camp_prompt_.open() && (!conn_ || screen_ != Screen::InGame || conn_->state() != net::ConnectionState::InZone ||
                                    conn_->zone_change_pending() || conn_->player_status().dead || conn_->link_death()))
            camp_prompt_.dismiss();
        ui_.set_visible(ui_shown(ui_hidden_, screen_ == Screen::InGame, zone_settling(),
                                 camp_prompt_.open() || (ui_hidden_ && automation_ && automation_->plugin_consent().has_value())));
        // The gamepad before the UI frame: its mode decides what ImGui gets from it (docs/gamepad.md).
        update_gamepad(dt);
        // Scripted input (including a virtual pad) also drives a window in the background.
        const bool cursor_overlay = accessibility_.find_cursor && ui_.visible() && !window_.input_blocked() &&
                                    (window_.input().focused || input_script_);
        ui_.set_cursor_overlay(cursor_overlay);
        if (!cursor_overlay) cursor_hotkey_.request_capture(0);
        // /safelock: the windows get no mouse while the interface is locked (__ProcessMouseEvents).
        // Behind the loading screen (zone_settle_) neither do they, except to answer a native plugin question: the
        // loading screen is then a window over the others (ui::loading_overlay), which takes their presses.
        ui_.set_mouse_locked(ui_mouse_locked(conn_ && screen_ == Screen::InGame, conn_ && conn_->interface_locked(),
                                             zone_settling(), automation_ && automation_->plugin_consent().has_value()));
        if (actions_ui_ && (screen_ != Screen::InGame || !player_ready_ || zone_settling())) {
            actions_ui_->discard_hotbar_bindings();
            actions_ui_->cancel_diagnostic_capture();
        }
        if (actions_ui_ && !ui_.visible()) actions_ui_->cancel_diagnostic_capture();
        HudFrameSample hud_sample; // this frame, for "HUD refresh" and /debug_hudstats (hud_meter_)
        HudCacheInputs cache_in;
        cache_in.refresh_fps = ui_refresh_fps_;
        cache_in.ui_visible = ui_.visible();
        cache_in.in_game = screen_ == Screen::InGame && player_ready_;
        cache_in.settling = zone_settling();
        // The capture must be renewed by its window every frame, even with a capped HUD refresh rate.
        cache_in.modal = camp_prompt_.open() || ui_host_.client_confirm ||
                         (automation_ && automation_->plugin_consent().has_value()) ||
                         cursor_hotkey_.capture_status() != 0 || (actions_ui_ && actions_ui_->diagnostic_capture_active());
        cache_in.cache_supported = display_.hud_cache_supported();
        const bool cached_hud = hud_cache_used(cache_in);
        bool draw_hud = true;
        // The real-clock instant of this frame's HUD decisions (paint_need, plugin requests, refresh_done, the replay
        // check): the later of the game tick (the deadline on a work-first frame) and the real now, so a timer due by
        // the present is painted in this frame.
        const auto paint_at = std::max(tick, Clock::now());
        HudPaintReason frame_reason = HudPaintReason::FreeRunning;
        ui::detail::InputReads input_reads; // a key's or world click's repaint: what it reached (set_paint_cache)
        if (cached_hud) {
            std::uint32_t width = 0, height = 0;
            window_.framebuffer_size(width, height);
            const auto size = display_.swapchain_made_for();
            const auto& pad = window_.input().pad;
            const bool pad_changed = std::ranges::any_of(pad.pressed, std::identity{}) ||
                                     std::ranges::any_of(pad.released, std::identity{});
            const bool dragging = ui_host_.cursor_button || ui_host_.cursor_spell || conn_->inventory().cursor() ||
                std::ranges::any_of(conn_->cursor_coins(), [](std::uint32_t amount) { return amount != 0; });
            HudPaintInputs paint_in;
            paint_in.cache_valid = display_.hud_cache_valid();
            paint_in.refresh_unsubmitted = refresh_unsubmitted;
            paint_in.refresh_pending = display_.hud_cache_refresh_pending();
            paint_in.framebuffer_width = width;
            paint_in.framebuffer_height = height;
            paint_in.swapchain_width = size.width;
            paint_in.swapchain_height = size.height;
            paint_in.dragging = dragging;
            paint_in.close_top_window = ui_host_.close_top_window;
            paint_in.replay_stale = lua_ui_ && lua_ui_->replay_stale();
            HudPaintReason reason = hud_paint_reason(paint_in);
            // The input last: input_refresh looks for the hovered window, which the other reasons make moot.
            if (reason == HudPaintReason::Deadline) {
                const auto input = ui_.input_refresh(mouse_look_.active, &input_reads);
                paint_in.input = pad_changed || input != ui::detail::InputRefresh::None;
                paint_in.quiet_input = !pad_changed && input == ui::detail::InputRefresh::Quiet;
                paint_in.key_input = !pad_changed && input == ui::detail::InputRefresh::Keys;
                reason = hud_paint_reason(paint_in);
            }
            draw_hud = hud_schedule.due(tick, ui_refresh_fps_, reason != HudPaintReason::Deadline);
            // A routine refresh that would show nothing new is skipped, while skipping is on
            // (ui.skip_unchanged_refreshes): its deadline passes as if painted.
            if (draw_hud && reason == HudPaintReason::Deadline && lua_ui_ && !hud_skip_unchanged_) {
                hud_sample.routine = true;
                hud_sample.cause = HudRoutineCause::NotSkipping;
            } else if (draw_hud && reason == HudPaintReason::Deadline && lua_ui_) {
                std::pair<std::string_view, ui::lua::PaintChange> why{{}, ui::lua::PaintChange::None};
                const auto need = lua_ui_->paint_need(paint_at, &why);
                const bool requested = core::ui_revision::refresh_due(paint_at);
                const bool follow_up = hud_follow_up_due(previous_paint);
                const bool add_on = automation_ && automation_->draws_every_refresh();
                const bool caret = ui_.text_field_active();
                hud_sample.routine = true;
                if (!hud_routine_paints(true,
                                        need != ui::lua::LuaUi::PaintNeed::None || requested || follow_up || add_on || caret,
                                        tick - last_hud_paint)) {
                    draw_hud = false;
                    hud_schedule.painted(tick, ui_refresh_fps_);
                    bench_ui_frame.unchanged = true;
                    hud_sample.cause = HudRoutineCause::Skipped;
                } else {
                    // What woke it, by its first window and the input that changed (/debug_hudstats).
                    if (need == ui::lua::LuaUi::PaintNeed::LuaWindows && !why.first.empty()) {
                        hud_wakes_.paint(now);
                        hud_wakes_.add(std::format("{} ({})", why.first, ui::lua::paint_change_name(why.second)), false, now);
                    }
                    hud_sample.cause = need == ui::lua::LuaUi::PaintNeed::OtherWindows ? HudRoutineCause::OtherWindows
                                     : need != ui::lua::LuaUi::PaintNeed::None         ? HudRoutineCause::LuaWindows
                                     : requested                                        ? HudRoutineCause::PluginRequest
                                     : follow_up                                        ? HudRoutineCause::FollowUp
                                     : add_on                                           ? HudRoutineCause::AddOnCallback
                                     : caret                                            ? HudRoutineCause::TextField
                                                                                        : HudRoutineCause::Idle;
                }
            }
            bench_ui_frame.reason = reason;
            frame_reason = reason;
        } else {
            hud_schedule.reset();
            display_.invalidate_hud_cache();
        }
        if (draw_hud) ui_.new_frame();
        update_lap.mark("gamepad, UI new frame", "player update");
        // The boats move first: the player is carried by, and collides with, a boat where it is drawn this frame.
        if (conn_) {
            // The other spawns' and the vehicles' physics runs once per step of the game clock (core/step_clock.h).
            std::optional<std::vector<float>> steps;
            if (step_clock_.fixed()) {
                steps.emplace();
                for (const auto& st : frame_steps_) steps->push_back(static_cast<float>(st.elapsed_ms));
            }
            const auto completed_time = frame_steps_.empty() ? std::optional<std::uint32_t>{}
                : std::optional<std::uint32_t>{static_cast<std::uint32_t>(frame_steps_.back().ms + 1)};
            conn_->set_physics_steps(std::move(steps), completed_time);
            conn_->smooth_vehicles(dt);
        }
        if (screen_ == Screen::InGame && player_ready_) update_player(dt);
        const bool looking = screen_ == Screen::InGame && player_ready_ && mouse_look_.active;
        cursor.update(cursor_overlay && !looking, std::exchange(cursor_pulse_, false), now);
        if (const game::Spawn* me = conn_ && screen_ == Screen::InGame ? conn_->world().player() : nullptr) {
            // The player's own movement and turns, for the HUD windows that show a location or a direction.
            const std::pair<glm::vec3, float> pose{me->position, me->heading};
            if (pose != player_pose) {
                core::ui_revision::bump(core::ui_revision::Source::Motion);
                core::ui_revision::bump(core::ui_revision::Source::SpawnMotion); // (where the others stand from it)
            }
            player_pose = pose;
        }
        update_lap.mark("player update", "spawn smoothing");
        if (conn_) {
            // Moving spawns follow the floor between server updates.
            game::WorldState::FloorFn floor;
            if (collision_)
                floor = [this](const glm::vec3& p) { return collision_->floor_below(p, 4.0f); };
            // CreatePlayerActor once a spawn's actor can be made (the zone is in): whether its model is the
            // Human fallback, and whether it has a tunic point (InitAnimationTracks' +0x34) for the height fix-up.
            game::WorldState::ActorModelFn actor_model;
            poll_debug_anipack();
            poll_debug_animtrace();
            if ((actor_renderer_ || portable_actors_) && screen_ == Screen::InGame) {
                if (actor_renderer_) actor_renderer_->poll_models(conn_->world().height_tables);
                else portable_actors_->poll_models(conn_->world().height_tables);
                const float clip = game::actor_clip_distance(actor_clip_plane_, view_.far_plane);
                actor_model = [this, clip](const game::Spawn& s) -> std::optional<game::WorldState::ActorModel> {
                    const auto& pos = s.display_valid ? s.display_position : s.position;
                    const auto urgency = render::ActorModelQueue::priority(conn_->world(), s.id, market_hidden_.contains(s.id),
                                                                           glm::distance(pos, camera_.position), clip);
                    auto choice = actor_renderer_ ? actor_renderer_->request_model(s, urgency)
                                                  : portable_actors_->request_model(s, urgency);
                    if (!choice) return std::nullopt; // make_actors retries without changing race or heights
                    return game::WorldState::ActorModel{
                        choice->model && choice->model->find_bone("TUNIC_POINT_TRACK") >= 0, choice->human_fallback};
                };
            }
            game::WorldState::RegionFn region;
            if (zone_ && !zone_->regions.empty())
                region = [this](const glm::vec3& p) {
                    return static_cast<std::uint8_t>(zone_->regions.lookup(p).flags & 0xff);
                };
            // Another spawn an update puts on a boat's deck rides it (game/boats.h).
            // Only once the player is in this zone: while it loads, vehicles_ can still be the last zone's.
            game::WorldState::VehicleFn vehicle_under;
            if (!vehicles_.empty() && screen_ == Screen::InGame && player_ready_)
                vehicle_under = [this](const glm::vec3& p) {
                    ZoneMoveWorld decks(nullptr, nullptr, nullptr);
                    decks.set_vehicles(&vehicles_);
                    return decks.vehicle_under(p);
                };
            // ground_npcs measures against the doors too (Plane of Knowledge's portal stones stand on a door's base),
            // as the player's floor test does; the landing check above keeps the zone's floor alone.
            game::WorldState::FloorFn ground_floor;
            if (collision_) ground_floor = [this](const glm::vec3& p) { return grounding_floor(p); };
            // The other spawns' ladder contact (remote_collision_type), built with the player's passable-ladder rule
            // (ZoneMoveWorld::apply_remote_rules; not the doors the player's /nav passes) and in the contact-probe mode, with a
            // door buffer of each thread's own: smooth steps the spawns on the worker threads. Only spawns within the actor
            // clip are probed (WorldState::remote_probe_range): farther ones are not drawn.
            game::WorldState::RemoteCollisionFn remote_collision;
            std::optional<ZoneMoveWorld> remote_world;
            if (collision_ && screen_ == Screen::InGame) {
                remote_world.emplace(&*collision_, world_objects_.get(), zone_ ? &zone_->regions : nullptr);
                remote_world->apply_remote_rules(conn_->server_rules());
                remote_world->set_contact_probe_per_thread();
                remote_collision = [&remote_world](const game::Spawn& spawn, const glm::vec3& from,
                                                   const glm::vec3& to) {
                    return remote_collision_type(spawn, from, to, *remote_world);
                };
                conn_->set_remote_probe_range(game::actor_clip_distance(actor_clip_plane_, view_.far_plane));
            }
            // ground_floor is grounding_floor: it probes the same zone mesh the landing check uses, so a landed
            // spawn's drop is known to be 0 and WorldState::smooth can skip its second collision query.
            conn_->smooth(dt, floor, actor_model, region, vehicle_under, ground_floor, remote_collision, true);
            trace_spawn(dt);
        }
        update_lap.mark("spawn smoothing", "in-game UI state");
        // Game requests and player stats must be serviced at scene cadence, even when their window is cached. A request
        // draws every window live, on a frame that was going to paint anyway too (a routine refresh would keep them).
        AbilityView ability;
        if (ui_.visible() && screen_ == Screen::InGame && conn_ && update_in_game_ui(ability)) {
            if (!draw_hud) ui_.new_frame();
            draw_hud = true;
            bench_ui_frame.reason = HudPaintReason::GameRequest;
            frame_reason = HudPaintReason::GameRequest;
        }
        update_lap.mark("in-game UI state");
        // Ctrl+Shift+D: the developer windows (info panel, spawn list, "Lua UI") on or off.
        if (draw_hud && !(actions_ui_ && (actions_ui_->hotbar_binding_capture() || actions_ui_->diagnostic_capture_active())) &&
            ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_D)) {
            game_view_.dev_windows = !game_view_.dev_windows;
            if (lua_ui_) lua_ui_->set_show_control(game_view_.dev_windows);
        }
        perf_ui_.mark(FramePhase::Update);
        core::frame_sections::Lap lap("item preview sync");
        sync_item_preview();
        lap.mark("item preview sync", "draw_ui");
        loading_under_question_ = automation_ && automation_->plugin_consent().has_value();
        // A plugin's timed request is met by this paint: cleared before any callback runs, so what a callback asks
        // for its next draw is kept (core/ui_revision.h refresh_done).
        if (draw_hud) core::ui_revision::refresh_done(paint_at);
        // Whether the interface this frame shows was painted with the login scene behind it: a cached one keeps its own.
        if (draw_hud) login_scene_in_ui_ = screen_ == Screen::Login && login_scene_shown_ && ui_.visible();
        if (draw_hud && ui_.visible()) draw_ui(perf_ui_.real_fps(), ability);
        lap.mark("draw_ui", "hs host update");
        // UiHost's state (its connection, the session) every frame, whether or not a Lua UI draws: the stock
        // windows' state, /notify's actions and the scripts' Window reads use it with no UI (a pack that failed to
        // load or is being reloaded; a client that draws nothing).
        update_ui_host();
        lap.mark("hs host update");
        if (lua_ui_) {
            static constexpr const char* kLuaFrame = "Lua UI frame"; // one address for all (names match by it)
            lap.begin("hs plugin windows sync");
            sync_plugin_windows();
            lap.mark("hs plugin windows sync", "hs api begin_frame");
            ui_api_->begin_frame(draw_hud);
            lap.mark("hs api begin_frame", kLuaFrame);
            const auto lua_start = opts_.bench_frames ? Clock::now() : Clock::time_point{};
            const std::size_t lua_bytes = lua_ui_->allocated_bytes();
            // The cached HUD's Lua windows: what each reads is recorded, and a routine refresh keeps those whose
            // inputs did not change (ui/lua/window_replay.h).
            namespace paint = ui::lua::paint;
            const paint::Classes reached = frame_reason != HudPaintReason::KeyInput ? 0
                : static_cast<paint::Classes>((input_reads.keys ? paint::kKeys : 0) |
                                              (input_reads.left ? paint::kMouseLeft : 0) |
                                              (input_reads.right ? paint::kMouseRight : 0));
            lua_ui_->set_paint_cache(cached_hud, hud_replay_allowed(frame_reason, previous_paint), reached);
            lua_ui_->frame(draw_hud && ui_.visible(), paint_at);
            if (draw_hud) ui_host_.close_top_window = false; // (a press no window took this frame)
            lap.mark(kLuaFrame);
            const auto allocated = lua_ui_->allocated_bytes() - lua_bytes;
            core::frame_sections::add_bytes(kLuaFrame, allocated);
            if (opts_.bench_frames) {
                bench_ui_frame.lua_ms = std::chrono::duration<double, std::milli>(Clock::now() - lua_start).count();
                bench_ui_frame.lua_bytes = allocated;
            }
        }
        cursor_hotkey_.finish_frame();
        lap.begin("market confirmation, loading overlay");
        if (draw_hud && ui_.visible() && screen_ == Screen::InGame && conn_) market_ui_.draw_confirmation_fallback(*conn_);
        if (draw_hud)
            // a page that has the keys, or a shown box's field (app/box_remote_input.h)
            window_.set_text_input((std::exchange(web_text_input_, false) || box_input_.keyboard()) && ui_.visible());
        settle_frame_.ui = true; // UI maintenance ran; loading/settling presentations are always visible
        if (draw_hud && screen_ == Screen::InGame && zone_settling() && !loading_under_question_)
            ui::loading_overlay(loading_view_);
        // Its own rows: the scripts' and plugins' windows (and theirs inside it, "Script ..." and "Plugin ...").
        lap.mark("market confirmation, loading overlay", "plugins and scripts imgui");
        if (draw_hud && automation_ && ui_.visible() && !showing_box()) automation_->imgui(game_view_.dev_windows);
        if (draw_hud && ui_.visible() && pings_.player) draw_ping_controls();
        lap.mark("plugins and scripts imgui", "client questions, input script");
        if (draw_hud && ui_.visible()) addon_policy_window();
        if (draw_hud && camp_prompt_.open() && conn_ && !ui_host_.client_confirm && !zone_settling()) {
            const bool enabled = config_.get_bool("game.temporary_item_warning", true);
            bool choice = enabled;
            const auto answer = camp_prompt_.draw(conn_->inventory(), ui_textures_.get(), choice,
                                                  conn_->bank_live() ? nullptr : &conn_->bank_seen(), conn_->bank_view_revision());
            if (enabled != choice) set_option_value("temporary_item_warning", choice);
            if (answer) {
                conn_->confirm_camp(answer->kind);
                if (answer->window_close && conn_->state() == net::ConnectionState::Camping) close_camp_.camped();
            }
        }
        // A permanent action asked under an interface Hailstone does not ship: the client's own question, drawn
        // whether or not the interface draws ConfirmationDialogBox (UiHost::client_confirm).
        if (draw_hud) draw_client_confirm(ui_host_);
        // The server plugins' question waits: the loading screen (draw_ui's, or the settling's) is a window beneath
        // it, drawn after every other window and with the question raised again above it (ui::loading_overlay).
        if (draw_hud && loading_under_question_ && ((screen_ == Screen::InGame && zone_settling()) ||
                                        (screen_ == Screen::Loading && loading_view_.waiting))) {
            ui::loading_overlay(loading_view_, false);
            ui::lua::raise_guarded_windows();
        }
        // The select clock runs on through character creation (input scripts drive both screens).
        if (screen_ != Screen::Characters && screen_ != Screen::Create) select_shown_.reset();
        else if (!select_shown_) select_shown_ = Clock::now();
        if (input_script_)
            input_script_->frame(screen_ == Screen::InGame && player_ready_ && !zone_settling()
                                     ? std::chrono::duration<double>(Clock::now() - zone_entered_).count()
                                     : -1.0,
                                 select_shown_ ? std::chrono::duration<double>(Clock::now() - *select_shown_).count()
                                               : -1.0,
                                 link_death_since_
                                     ? std::chrono::duration<double>(Clock::now() - *link_death_since_).count()
                                     : -1.0);
        lap.mark("client questions, input script", "perf window");
        {
            PerfInputs perf;
            if (zone_renderer_) perf.zone = &zone_renderer_->stats();
            if (actor_renderer_) perf.actors = &actor_renderer_->stats();
            if (world_objects_ && world_objects_->renderer()) perf.objects = &world_objects_->renderer()->stats();
            if (grass_ && portable_flora_) perf.grass = &portable_flora_->stats();
            else if (grass_ && flora_renderer_) perf.grass = &flora_renderer_->stats();
            perf.conn = conn_.get();
            perf.gpu = &display_;
            perf.shared_files = game_.shared_file_cache().get();
            if (conn_) {
                const auto& w = conn_->world();
                perf.zone_name = w.zone_long_name.empty() ? w.zone_short_name : w.zone_long_name;
                perf.spawns = w.spawns.size();
            }
            perf.camera = camera_.position;
            perf.display = glm::vec2(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
            perf.hud = &hud_meter_;
            perf.lua_ui = lua_ui_.get();
            perf.ui_refresh_fps = ui_refresh_fps_;
            perf.hud_cached = cached_hud;
            if (draw_hud && ui_.visible()) perf_ui_.draw(perf);
            if (core::profile::sampling() && perf.actors) {
                core::profile::plot("characters", static_cast<float>(perf.actors->instances + perf.actors->unposed));
                core::profile::plot("characters posed", static_cast<float>(perf.actors->instances));
                core::profile::plot("character draws", static_cast<float>(perf.actors->draws));
            }
            lap.mark("perf window");
        }
        perf_ui_.mark(FramePhase::Ui);

        lap.begin("sky clock");
        if (conn_) {
            const auto& tod = conn_->time_of_day();
            if (tod && (!sky_time_seen_ || tod->hour != sky_time_seen_->hour || tod->minute != sky_time_seen_->minute ||
                        tod->day != sky_time_seen_->day || tod->month != sky_time_seen_->month)) {
                sky_clock_.set(tod->hour, tod->minute, t, tod->day, tod->month);
                if (!sky_time_seen_) log::info("game time {}:{:02}, sky hour {:.2f}", tod->hour, tod->minute, sky_clock_.hour(t));
                sky_time_seen_ = tod;
            }
        }
        lap.mark("sky clock", "pre-game");
        bool in_world = screen_ == Screen::InGame && player_ready_;
        // Character select and creation: the scene with the model player (app/client_app_pregame.cpp).
        update_pre_game(dt);
        if (display_.device_lost()) {
            finish_wait();
            ui_.end_frame_without_render();
            continue;
        }
        if (redraw_screen_picture_) {
            if (draw_hud) {
                update_screen_picture();
                draw_screen_picture_behind();
            } else {
                redraw_screen_picture_ = false;
            }
        }
        const bool pre_game = pre_game_scene();
        if (stream_options_.enabled || stream_window_.is_open()) update_stream_output(in_world, pre_game, minimized);
        lap.mark("pre-game", "sky hour, environment");
        const float world_hour = pre_game ? pre_game_hour_ : sky_clock_.hour(t);
        float sky_hour = world_hour;
        if (in_world) {
            update_zone_environment();
            if (environment_overrides_applied_)
                if (const auto hour = environment_overrides_applied_->lighting_hour()) sky_hour = static_cast<float>(*hour);
        }
        // /debug_timeday: the light and sky at a set hour, for testing; the game's clock goes on.
        if (debug_sky_hour_) sky_hour = *debug_sky_hour_;
        sky_hour_ = sky_clock_.valid() ? world_hour : -1.0f;
        moon_phase_ = opts_.moon_phase >= 0.0f ? opts_.moon_phase : sky_clock_.moon_phase(t);
        {
            float blood = opts_.blood_moon >= 0.0f ? opts_.blood_moon : sky_clock_.blood_moon(t);
            // The blood moon's coming, said once (it is the modern lighting's own, as is its look).
            if (blood >= 0.5f && blood_moon_ < 0.5f && conn_ && lighting_mode_ == render::LightingMode::Modern)
                conn_->show_chat("The moon turns the color of blood.");
            blood_moon_ = blood;
        }
        lap.mark("sky hour, environment", "weather");
        // Run weather before the mixer even when no frame will be drawn. The destination can send its initial
        // weather before scenery loads, so wait until the game is ready to consume it.
        const bool outdoor = time_type_ == 1 || time_type_ == 2 || time_type_ == 5;
        weather_flash_ = false;
        weather_look_.cloth = {static_cast<float>(flag_sway_) / 100.0f, static_cast<float>(flag_sway_speed_) / 100.0f,
                               static_cast<float>(banner_sway_) / 100.0f,
                               static_cast<float>(banner_sway_speed_) / 100.0f};
        if (in_world && conn_) {
            update_zone_post_effects(t);
            for (const auto& w : conn_->take_weather()) weather_.handle_message(w.kind, w.intensity);
            update_zone_environment_emitters();
            if (auto file = conn_->take_zone_mp3(); file && audio_) audio_->play_zone_mp3(std::move(*file));
            auto random = [this] { return std::uniform_int_distribution<std::int32_t>(0, 0x7fff)(weather_random_); };
            const std::uint16_t zone_id = conn_->zone_id();
            auto weather_step = [&](double at) {
                weather_.update(at, outdoor, random, zone_id, &scene_fog_);
                weather_flash_ = weather_flash_ || weather_.lightning();
                if (std::int32_t sound = weather_.thunder(); sound && audio_)
                    audio_->play_group_2d(sound, audio::SoundGroup::Thunder);
                if (std::uint32_t message = weather_.message()) conn_->show_eqstr(message);
            };
            if (step_clock_.fixed())
                for (const auto& st : frame_steps_) weather_step(static_cast<double>(st.ms) / 1000.0);
            else
                weather_step(t);
            // Storms, snow, wetness and puddles age at the update rate, even while nothing is drawn.
            weather_look_.update(weather_, dt, zone_id);
            weather_look_.flash *= game::screen_effect_scale(accessibility_.screen_effects);
        } else {
            weather_look_.run_cloth(dt); // the world behind the login and character screens
        }
        lap.mark("weather", "audio");
        if (audio_) {
            auto now_ms = static_cast<std::uint32_t>(t * 1000.0) + 1;
            if (in_world && conn_) {
                update_listener();
                audio_->set_hour(static_cast<int>(world_hour));
                sound_events_->update(*conn_, motion_, now_ms);
                if (spell_particles_) sound_events_->set_placed_loops(spell_particles_->flying_sounds());
                motion_.jumped = motion_.land_sound = false;
                motion_.water_sounds.clear();
                motion_.fall_damage.reset();
            }
            update_music();
            audio_->set_focused(window_.focused());
            audio_->update(now_ms);
        }
        lap.mark("audio", "fire lights");
        if (zone_particles_ && (in_world || pre_game)) {
            fire_lights_dirty_ |= zone_particles_->update(dt, camera_.position);
            if (fire_lights_dirty_ && zone_ && (zone_renderer_ || portable_zone_)) {
                // Coalesce every change in this frame. Regenerate the suffix so a second flame sharing a
                // lamp keeps it when its neighbor stops. Authored lights and their indices never change.
                const auto meshes = assets::placement_fires(*zone_);
                zone_fires_.clear();
                for (const auto& fire : assets::merge_fires(meshes, zone_particles_->fires()))
                    render::add_fire_sources(fire, zone_fires_);
                const auto lamps = zone_particles_->light_sources(meshes);
                const auto first = assets::refresh_fire_lights(*zone_, authored_lights_, lamps);
                if (first && portable_zone_) {
                    // A module's light grid and lamp shadows (render/lamp_shadow_plan.h) follow the lights as Vulkan's
                    // do; the characters' and the objects' grids follow them each frame (set_zone_lights).
                    point_shadows_.refresh_lamps(zone_->lights, *first);
                    lamp_plan_.lights_changed();
                    portable_zone_->refresh_lights(*zone_);
                }
                if (first && zone_renderer_) {
                    point_shadows_.refresh_lamps(zone_->lights, *first);
                    if (!render::build_for_device(display_, "fire lights",
                                                  [&] { zone_renderer_->refresh_light_grid(*zone_); })) {
                        finish_wait();
                        continue;
                    }
                }
                fire_lights_dirty_ = false;
            }
        }
        lap.mark("fire lights", "particles");
        if (night_life_) night_life_->prepare();
        if (switch_particles_ && in_world && conn_) {
            if (hidden_objects_.empty()) {
                switch_particles_->reconcile(conn_->doors());
            } else { // (/debug_hide: a hidden particle switch's cloud goes too)
                std::vector<game::Door> shown;
                for (const auto& d : conn_->doors())
                    if (!hidden_objects_.hidden(d)) shown.push_back(d);
                switch_particles_->reconcile(shown);
            }
            switch_particles_->update(dt, camera_.position);
        }
        if (spell_particles_ && in_world && conn_) {
            update_guide();
            spell_particles_->prepare();
        }
        lap.mark("particles", "actor emitters");
        if (actor_emitters_ && (actor_renderer_ || portable_actors_) && ((in_world && conn_) || pre_game)) {
            // The reader is set when the zone's library changes, not every frame; it reads in the texture loader's job.
            if (emitter_reader_library_ != actor_library_) {
                emitter_reader_library_ = actor_library_;
                auto library = actor_library_;
                actor_emitters_->set_texture_reader([library](const std::string& name) {
                    return library ? library->read_file(name) : std::nullopt;
                }, true);
            }
            actor_emitters_->prepare();
            if (actor_glows_) actor_glows_->prepare();
        }
        lap.mark("actor emitters", "fog, view");
        float brightness = (in_world || pre_game) && outdoor_light_ ? render::outdoor_brightness(sky_hour) : 1.0f;
        std::optional<game::SceneFogFrame> fog_frame;
        if (in_world || pre_game) {
            fog_frame = scene_fog_frame(sky_hour, t);
            view_ = fog_frame->view;
            // The isometric camera stands back from the player: the fog and the far plane are measured from the
            // player (game::iso_view), so as much of the zone shows round them as in the other cameras.
            if (iso()) view_ = game::iso_view(view_, iso_focus_distance_);
        }
        lap.mark("fog, view", "scene light, haze");
        const auto frame_light = [&] {
            game::SceneLightInput light;
            light.time_type = time_type_;
            light.hour = sky_hour;
            if (zone_) light.global_ambient = zone_->global_ambient;
            if (fog_frame) {
                light.player_light = fog_frame->light_level;
                light.ambient_colour = fog_frame->ambient;
                light.special_colour = fog_frame->special_ambient;
                light.vision_lift = fog_frame->vision_lift;
            }
            return game::compute_scene_light(light);
        };
        // What the renderers draw with: the original's view, or in the modern mode the longer one with its haze
        // (mouse picking keeps the original's yon).
        const bool modern = lighting_mode_ == render::LightingMode::Modern;
        render::ModernView modern_view{view_, 0.0f};
        // The modern haze, eased between places and weathers (render/atmosphere.h): its reach, length and colour.
        render::HazeTarget haze;
        float haze_scale = 1.0f; // display.ambient_light's share of the haze's colour (render::haze_ambient_scale)
        if (modern) {
            const bool extend = !fog_frame || fog_frame->sky;
            const render::Daylight sun = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
            haze_scale = render::haze_ambient_scale(sun.to_sun.z, outdoor, static_cast<float>(ambient_light_) / 100.0f);
            haze = haze_blend_.update(render::haze_target(view_, view_distance_, extend, outdoor,
                                                          (sky_renderer_ || portable_sky_) && extend, sun.to_sun,
                                                          weather_look_.storm, weather_look_.snowing,
                                                          zone_ && render::horizon_open_below(zone_->name)),
                                      dt);
            modern_view = render::modern_view(view_, view_distance_, haze.extend);
        }
        lap.mark("scene light, haze", "view area, previews");
        const game::ViewDistance& lit = modern_view.view;
        const SceneFrame scene_frame{now, t, dt, sky_hour, brightness, haze_scale, in_world, pre_game, outdoor, modern,
                                     !fog_frame || fog_frame->sky, lit, haze, frame_light()};
        if (scale_edit_.due()) apply_scene_options();
        update_view_area();
        for (auto& slot : previews_)
            if (slot.view) slot.view->prepare(dt);
        lap.mark("view area, previews");
        // A frame not drawn (the background frame rate, or a minimised window) runs as one the GPU had no image for.
        const bool screenshot_frame = !opts_.screenshot.empty() && opts_.frames && frame == opts_.frames - 1;
        const bool in_game = screen_ == Screen::InGame && player_ready_;
        const auto prepare = [&] {
            perf_ui_.mark(FramePhase::Wait);
            if (cadence.acquired(tick)) display_.reset_history();
            refresh_unsubmitted = false;
            if (opts_.bench_frames && display_.gpu_sections_serial() != bench_gpu_serial) {
                bench_gpu_serial = display_.gpu_sections_serial();
                // GPU timestamps arrive after the frame slot's fence, a few frames behind CPU samples.
                const auto sections = display_.gpu_sections();
                bench_gpu_frame.assign(sections.begin(), sections.end());
                for (const auto& section : sections)
                    if (std::string_view(section.name) == "UI") bench_ui_frame.gpu_ms = section.ms;
            }
            const auto presented_area = display_.active_scene_rect();
            const auto surface_size = display_.swapchain_extent();
            view_area_ = render::window_view(logical_window_, {surface_size.width, surface_size.height},
                                             presented_area.offset.x, presented_area.offset.y, {presented_area.extent.width, presented_area.extent.height});
            ui_.start_live_overlays(cached_hud);
            lap.restart();
        };
        const auto scene = [&](render::FrameTarget& target) {
            if (stream_session_.epoch()) record_stream_output(target, tick);
            if (target.draws) draw_portable(scene_frame, target, lap);
            else record_scene(scene_frame, *target.recording, lap);
        };
        const auto overlay = [&](render::FrameTarget& target) {
            lap.begin("ImGui render");
            draw_nameplate_personal(ui_host_, personal_fade_, draw_hud, in_game && ui_.visible(), paint_at);
            if (cursor_overlay) {
                // A remote popup hides the input position from the display's own windows.
                const auto& in = window_.input();
                const auto pos = box_input_.mouse() ? ImVec2(in.mouse_x, in.mouse_y) : ui::CursorLocator::position();
                cursor.draw(*ui_.foreground_draw_list(), pos, accessibility_, ui_.scale(), now);
            }
            const auto ui_record_start = opts_.bench_frames ? Clock::now() : Clock::time_point{};
            if (target.draws) target.hud = ui_.render(*target.draws, cached_hud);
            else ui_.render(*target.recording, cached_hud);
            if (draw_hud && lua_ui_ && ui_.visible()) {
                lua_ui_->after_render();
                const auto stats = lua_ui_->paint_stats();
                bench_ui_frame.kept = stats.kept;
                bench_ui_frame.live = stats.live;
                hud_sample.lua_drawn = stats.live;
                hud_sample.lua_kept = stats.kept;
                hud_windows_.paint(now);
                for (const auto& w : lua_ui_->other_windows()) {
                    ++(w.kept ? hud_sample.other_kept : hud_sample.other_drawn);
                    if (const ImGuiWindow* window = ImGui::FindWindowByID(w.id)) {
                        std::string_view name(window->Name);
                        if (const auto id = name.find("##"); id != 0 && id != std::string_view::npos) name = name.substr(0, id);
                        hud_windows_.add(name, w.kept, now);
                    }
                }
            }
            hud_sample.painted = draw_hud && ui_.visible();
            hud_sample.reused = cached_hud && !draw_hud && display_.hud_cache_valid();
            hud_sample.reason = frame_reason;
            hud_meter_.add(hud_sample, now);
            if (draw_hud) {
                last_hud_paint = tick;
                previous_paint = cached_hud ? frame_reason : HudPaintReason::FreeRunning;
            }
            if (cached_hud && draw_hud && display_.hud_cache_valid()) hud_schedule.painted(tick, ui_refresh_fps_);
            if (opts_.bench_frames) {
                bench_ui_frame.repaint = draw_hud && ui_.visible();
                bench_ui_frame.reused = cached_hud && !draw_hud && display_.hud_cache_valid();
                bench_ui_frame.record_ms =
                    std::chrono::duration<double, std::milli>(Clock::now() - ui_record_start).count();
            }
            lap.mark("ImGui render");
            perf_ui_.mark(FramePhase::Record);
        };
        // The sun's shadow map (render/sun_shadow_need.h): in the open and over water the modern lighting draws into
        // it; in a zone without a sun or water nothing does, and nothing reads it. It is let go there behind the
        // loading screen of the zone that brought it, and made again before the first frame of a zone that needs it.
        // Made at once when a change in mid play needs it; never let go then: the wait would show. While a zone loads
        // its own time type is not known yet (no renderer), so the map is held as it was, as at the login.
        if (zone_renderer_) {
            const bool needed = render::sun_shadow_map_needed(lighting_mode_ == render::LightingMode::Modern,
                                                              /*zone_known=*/true, outdoor,
                                                              zone_renderer_->has_water());
            if (needed || screen_ == Screen::Loading || zone_settling()) display_.need_sun_shadow_map(needed);
        } else if (portable_zone_ && display_.portable()) {
            // A renderer module's the same way, and its copy of the opaque colour where there is no water to read it
            // (rhi::Effects::let_go, as VkContext::set_water_copy): given with the frame's effects.
            module_let_go_ = render::module_let_go(module_let_go_, lighting_mode_ == render::LightingMode::Modern,
                                                   outdoor, portable_zone_->has_water(),
                                                   screen_ == Screen::Loading || zone_settling());
        }
        perf_ui_.mark(FramePhase::Prepare);
        // The work-first frame's wait: the image is acquired inside display_.frame, after it (no image held asleep).
        finish_wait();
        std::optional<render::FrameOutcome> outcome;
        try {
            if (metal)
                display_.set_interactive_pacing(in_game && !light_screen && !opts_.bench_frames && !opts_.frames &&
                                                !opts_.soak && !perf_gather_.active());
            const auto gpu_before = perf_ui_.open() ? display_.gpu_sections_serial() : 0;
            const auto first_frame = metal && perf_ui_.open() ? display_.frames_begun() + 1 : 0;
            outcome = display_.frame(cadence.due(pace, tick) || screenshot_frame,
                                     perf_ui_.open() || opts_.bench_frames > 0 || perf_gather_.active(), prepare,
                                     scene, overlay);
            if (first_frame)
                perf_ui_.begin_metal_sample(first_frame, metal_profile(display_, world_epoch_, focused, pace.cap, pace.draw_fps));
            if (perf_ui_.open() && display_.gpu_sections_serial() != gpu_before) {
                const auto waits = display_.frame_waits();
                perf_ui_.record_gpu(display_.gpu_sections(), waits.command_ms, waits.splits);
            }
        } catch (...) {
            retire_world_geometry();
            throw;
        }
        if (!outcome) {
            perf_ui_.mark(FramePhase::Wait);
            if (display_.portable() && in_world && conn_) conn_->take_level_effect_cues();
            refresh_unsubmitted |= cached_hud && draw_hud;
            if (automation_) automation_->world_unavailable();
            ui_.end_frame_without_render();
            weather_.discard_particle_steps(); // the next rendered frame only spawns its own drops
            if (actor_renderer_ && (in_world || pre_game)) actor_renderer_->skip_spawn_frame(dt);
            // Age effects and consume cues even without a new render pose.
            update_scene_particles(dt, in_world, pre_game, camera_.position);
            continue;
        }
        if (display_.portable()) weather_.discard_particle_steps();
        if (metal && outcome->submitted) ++pace_draws;
        if (in_game && automation_ && !display_.portable()) automation_->world_finish(outcome->submitted, outcome->presented);
        if (outcome->presented && screen_ == Screen::Login) {
            if (login_cover_.presented(login_cover_now())) {
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - process_start()).count();
                log::info("login screen: black screen after {} ms", elapsed);
            }
            if (!login_first_frame_logged_ && !login_cover_.holding()) {
                login_first_frame_logged_ = true;
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - process_start()).count();
                log::info("login screen: first frame presented after {} ms (character scene: {})", elapsed,
                          login_scene_complete(login_scene_in_ui_, login_scene_shown_) ? "yes" : "no");
            }
        }
        perf_ui_.set_outcome(*outcome);
        perf_ui_.mark(FramePhase::Present);
        settle_frame_.scene = in_game && (!display_.portable() || outcome->presented);
        update_zone_settle();
        // Again: what no longer fits goes in the loading screen's last frame, not in the first of play.
        update_character_file_room();
    } catch (const render::DeviceLost& error) {
        // Failures during the rebuild, including exhaustion of the retry limit, must propagate.
        if (recovering) throw;
        finish_wait();
        display_.note_device_lost(error.what());
        retire_world_geometry();
    }
    // A /debug_perf_gather still running: its changes put back before the settings are saved for the last time.
    if (perf_gather_.active()) {
        perf_gather_.stop();
        finish_perf_gather();
    }
    if (ui_api_) ui_api_->save_layout();
    flush_config();
    show_zone_client_messages(false);
    save_chat_history(true);
    if (!opts_.window_size_given) {
        // The game window's place for the next start (window_desc); not a --window-size run's.
        remember_window_geometry();
        config_.set_bool("ui.perf_window", perf_ui_.open());
        config_.set_bool("ui.perf_log_hitches", perf_ui_.log_hitches());
        config_.save(config_path_);
    }
    retire_world_geometry();
    if (automation_) automation_->shutdown();
    if (conn_) conn_->disconnect();
    end_box_child();
    display_.wait_idle();
    audio_.reset();
    core::file_writer().flush(); // the last saves are on the disk before the window goes
    return 0;
}

void ClientApp::set_pick_camera(int width, int height, const glm::mat4& plain_proj, const game::IsoReveal& reveal) {
    auto fov = game::camera_fov(camera_.view_fov_units(), width, height);
    pick_camera_.position = camera_.position;
    pick_camera_.forward = camera_.forward();
    pick_camera_.right = camera_.right();
    pick_camera_.up = glm::cross(pick_camera_.right, pick_camera_.forward);
    pick_camera_.half_width = view_area_.w * 0.5f;
    pick_camera_.half_height = view_area_.h * 0.5f;
    pick_camera_.half_fov = fov.h * 0.5f;
    pick_camera_.fov_ratio = fov.v != 0.0f ? fov.h / fov.v : 1.0f;
    pick_camera_.yon = view_.far_plane;
    pick_camera_valid_ = view_area_.w > 0.0f && view_area_.h > 0.0f;
    pick_camera_epoch_ = world_epoch_;
    if (pick_camera_valid_) target_view_projection_ = plain_proj * camera_.view();
    else target_view_projection_.reset();
    target_iso_reveal_ = reveal;
}

void ClientApp::poll_debug_animtrace() {
    if (!debug_animtrace_) return;
    DebugAnimTrace& t = *debug_animtrace_;
    // Out of the zone (zoning, camped, disconnected) there is nothing to trace: stopped, not left logging until it
    // times out.
    const DrawnActors* actors = drawn_actors();
    if (!conn_ || !actors || screen_ != Screen::InGame) {
        log::info("[debug_animtrace] {}: stopped on leaving the zone after {} lines", t.who, t.lines);
        if (conn_) conn_->ui_message("[debug_animtrace] Stopped: left the zone.");
        debug_animtrace_.reset();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const std::string line = actors->trace_animation(t.id);
    const double ms = std::chrono::duration<double, std::milli>(now - t.last).count();
    log::info("[debug_animtrace] {} +{:.1f} ms: {}", t.who, ms, line.empty() ? "not drawn" : line);
    ++t.lines;
    t.last = now;
    if (now < t.until) return;
    conn_->ui_message(std::format("[debug_animtrace] Done: {} lines in the log (logs/hailstone*.log, "
                                      "\"[debug_animtrace]\").", t.lines));
    debug_animtrace_.reset();
}

void ClientApp::poll_debug_anipack() {
    if (const auto reloaded = assets::finish_animation_pack_reload()) {
        if (anipack_reload_quiet_)
            log::info("animation pack: {} models read again, {} clips", reloaded->models, reloaded->clips);
        else if (conn_)
            conn_->ui_message(std::format("[debug_anipack] Animation packs read again: {} models, {} clips; each "
                                          "animation changes as it next starts.", reloaded->models, reloaded->clips));
        anipack_reload_quiet_ = false;
    }
    // The Options window's animation pack: read again once no reload is running (a running one read the old list).
    if (anipack_reload_wanted_ && assets::start_animation_pack_reload()) {
        anipack_reload_wanted_ = false;
        anipack_reload_quiet_ = true;
    }
    if (debug_anipack_list_ &&
        debug_anipack_list_->reading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        DebugAnipackListing listing = std::move(*debug_anipack_list_);
        debug_anipack_list_.reset();
        const auto files = listing.reading.get();
        if (!conn_) return;
        const std::string what = listing.filter.empty() ? "" : std::format(" containing \"{}\"", listing.filter);
        if (files.empty())
            conn_->ui_message(std::format("[debug_anipack_list] No pack has a file for {} (or its donor).", listing.code));
        for (const auto& f : files) {
            conn_->ui_message(std::format("[debug_anipack_list] {}: {} animations{}", path_utf8(f.file), f.names.size(),
                                          what));
            // Several to a line: a file holds a couple of hundred.
            std::string line;
            for (const auto& n : f.names) {
                if (!line.empty() && line.size() + n.size() > 120) {
                    conn_->ui_message("  " + line);
                    line.clear();
                }
                line += (line.empty() ? "" : ", ") + n;
            }
            if (!line.empty()) conn_->ui_message("  " + line);
        }
    }
    if (!debug_anipack_read_ || debug_anipack_read_->reading.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    DebugAnipackRead read = std::move(*debug_anipack_read_);
    debug_anipack_read_.reset();
    auto lookup = read.reading.get();
    if (!conn_) return;
    const bool same_model = actor_renderer_ && actor_renderer_->spawn_model(read.id) == read.model;
    auto& found = lookup.found;
    if (!found) {
        if (lookup.files == 0)
            return conn_->ui_message(std::format("[debug_anipack_play] No pack has a file for {} (or its donor).",
                                                 read.model->code));
        if (lookup.near.empty())
            return conn_->ui_message(std::format("[debug_anipack_play] No animation named {} in {}'s pack files.",
                                                 read.name, read.model->code));
        std::string names;
        for (const auto& n : lookup.near) names += (names.empty() ? "" : ", ") + n;
        return conn_->ui_message(std::format("[debug_anipack_play] No animation named {}; did you mean: {}", read.name,
                                             names));
    }
    if (!same_model) return conn_->ui_message("[debug_anipack_play] Your model changed while it was read; ask again.");
    const float seconds = found->clip.duration_seconds();
    actor_renderer_->set_debug_clip(read.id, std::make_shared<const assets::AnimationClip>(std::move(found->clip)),
                                    read.model);
    conn_->ui_message(std::format("[debug_anipack_play] {} plays {} from {} ({:.2f} s), looping; /debug_anipack_play "
                                  "off ends it.", read.model->code, found->name, path_utf8(found->file.filename()),
                                  seconds));
}

void ClientApp::retire_world_geometry() {
    blank_stream_output();
    if (automation_) automation_->world_placement_cancel();
    world_anchors_.clear();
    clear_chat_bubbles();
    world_scene_ = {};
    if (++world_epoch_ == 0) ++world_epoch_;
    if (automation_) automation_->world_unavailable();
    if (++world_collision_revision_ == 0) ++world_collision_revision_;
    world_floor_generation_ = world_objects_ ? world_objects_->visual_generation() : 0;
    world_animation_time_ = animated_objects_ ? animated_objects_->visual_time() : 0;
}

bool ClientApp::world_geometry_scene_current() const {
    if (!conn_ || !zone_ || !collision_ || !world_visual_collision_ || !world_objects_ ||
        (conn_->state() != net::ConnectionState::InZone && conn_->state() != net::ConnectionState::Camping))
        return false;
    return world_scene_.matches(conn_.get(), world_epoch_, conn_->zone_id(), conn_->zone_instance(),
                                conn_->world().zone_short_name);
}

int ClientApp::world_geometry_floor(float x, float y, float z, float& height) const {
    if (!world_geometry_scene_current()) return HAILSTONE_WORLD_DEFERRED;
    const glm::vec3 at{x, y, z};
    const auto floor = world_geometry_surface_floor(*world_visual_collision_, animated_objects_ ? &*animated_objects_ : nullptr,
        [this](const glm::vec3& query) { return world_objects_->visual_surface_below(query); }, at);
    if (!floor) return HAILSTONE_WORLD_MISSING;
    height = *floor;
    return HAILSTONE_WORLD_RESOLVED;
}

int ClientApp::world_geometry_anchor(std::uint32_t id, HailstoneWorldAnchor& anchor) {
    if (!world_geometry_scene_current() || !actor_renderer_) return HAILSTONE_WORLD_DEFERRED;
    if (const auto cached = world_anchors_.find(id); cached != world_anchors_.end()) {
        anchor = cached->second;
        return HAILSTONE_WORLD_RESOLVED;
    }
    glm::mat4 transform;
    if (!actor_renderer_->current_render_transform(id, display_.frames_begun(), transform))
        return actor_renderer_->pending_render_transform(id, display_.frames_begun()) ? HAILSTONE_WORLD_DEFERRED
                                                                               : HAILSTONE_WORLD_MISSING;
    const glm::vec3 origin(transform[3]);
    const auto heading = drawn_world_heading(transform);
    if (!std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !heading)
        return HAILSTONE_WORLD_DEFERRED;
    HailstoneWorldAnchor value{};
    value.size = sizeof(value);
    value.spawn_id = id;
    value.flags = HAILSTONE_WORLD_DRAWN_POSE;
    value.position[0] = origin.x;
    value.position[1] = origin.y;
    value.position[2] = origin.z;
    value.heading = *heading;
    float floor = 0.0f;
    if (world_geometry_floor(origin.x, origin.y, origin.z, floor) == HAILSTONE_WORLD_RESOLVED) {
        float height = 0.0f;
        if (conn_)
            if (const auto spawn = conn_->world().spawns.find(id); spawn != conn_->world().spawns.end())
                height = spawn->second.heights.avatar_height;
        if (const auto cached = cached_world_anchor_floor(origin.z, floor, height)) {
            value.floor_z = *cached;
            value.flags |= HAILSTONE_WORLD_CACHED_FLOOR;
        }
    }
    world_anchors_.emplace(id, value);
    anchor = value;
    return HAILSTONE_WORLD_RESOLVED;
}

bool ClientApp::record_world_geometry(const glm::mat4& view_projection) {
    world_anchors_.clear();
    world_recorded_.clear();
    world_decals_recorded_.clear();
    if (!automation_ || !automation_->world_wanted()) return false; // no plugin draws in the world: no frame is built
    if (!world_geometry_scene_current() || !world_geometry_renderer_ || !display_.frames_begun()) {
        automation_->world_unavailable();
        return false;
    }
    const auto generation = world_objects_ ? world_objects_->visual_generation() : 0;
    const auto animation_time = animated_objects_ && !animated_objects_->empty() ? animated_objects_->visual_time() : 0;
    if (generation != world_floor_generation_ || animation_time != world_animation_time_) {
        world_floor_generation_ = generation;
        world_animation_time_ = animation_time;
        if (++world_collision_revision_ == 0) ++world_collision_revision_;
    }
    HailstoneWorldFrame context{};
    context.size = sizeof(context);
    context.capabilities = HAILSTONE_WORLD_GEOMETRY | HAILSTONE_WORLD_PRESENT_RECEIPTS;
    if (world_decal_renderer_) context.capabilities |= HAILSTONE_WORLD_DECALS;
    context.frame = display_.frames_begun();
    context.epoch = world_epoch_;
    context.collision_revision = world_collision_revision_;
    context.now_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
    context.maximum_batches = game::kWorldGeometryMaxBatches;
    context.maximum_vertices = game::kWorldGeometryMaxVertices;
    context.remaining_queries = plugin::WorldGeometryHost::kMaximumQueries;
    context.camera_position[0] = camera_.position.x;
    context.camera_position[1] = camera_.position.y;
    context.camera_position[2] = camera_.position.z;
    context.viewport[0] = view_area_.x;
    context.viewport[1] = view_area_.y;
    context.viewport[2] = view_area_.w;
    context.viewport[3] = view_area_.h;
    std::copy_n(&view_projection[0][0], 16, context.view_projection);
    plugin::WorldQueries queries;
    if (world_visual_collision_ && world_objects_) {
        context.capabilities |= HAILSTONE_WORLD_TERRAIN | HAILSTONE_WORLD_SURFACE_PATCH;
        queries.floor = [this](float x, float y, float z, float& floor) {
            return world_geometry_floor(x, y, z, floor);
        };
        queries.surface_patch = [this](const HailstoneWorldSurfacePatch& input,HailstoneWorldSurfacePatchResult& output,
                                       std::uint32_t& work) {
            if(!world_geometry_scene_current())return HAILSTONE_WORLD_PATCH_DEFERRED;
            game::VisualSurfacePatch query;
            for(std::size_t n=0;n<3;++n)query.vertices[n]={input.vertices[n*3],input.vertices[n*3+1],input.vertices[n*3+2]};
            query.maximum_rise=input.maximum_rise;query.tolerance=input.tolerance;
            const auto result=game::certify_visual_surface_patch(query,
                [this](const glm::vec2& low,const glm::vec2& high,const game::VisualTriangleVisitor& visit,std::uint32_t& budget) {
                    if(!world_visual_collision_->visual_surfaces(low,high,visit,budget))return false;
                    if(!world_objects_->visual_surfaces(low,high,visit,budget))return false;
                    return !animated_objects_||animated_objects_->visual_surfaces(low,high,visit,budget);
                },[this](const glm::vec3& at)->std::optional<float> {
                    float height=0;
                    return world_geometry_floor(at.x,at.y,at.z,height)==HAILSTONE_WORLD_RESOLVED?
                        std::optional<float>(height):std::nullopt;
                },work);
            if(result.status==game::VisualSurfacePatchStatus::Deferred)return HAILSTONE_WORLD_PATCH_DEFERRED;
            output.flags=result.height_known?HAILSTONE_WORLD_PATCH_HEIGHT_KNOWN:0;
            if(result.source_face_known){
                output.flags|=HAILSTONE_WORLD_PATCH_SOURCE_FACE;
                for(std::size_t n=0;n<3;++n){
                    output.source_face[n*3]=result.source_face[n].x;
                    output.source_face[n*3+1]=result.source_face[n].y;
                    output.source_face[n*3+2]=result.source_face[n].z;
                }
            }
            if(result.region_count){
                output.flags|=HAILSTONE_WORLD_PATCH_REGION;
                output.region_count=result.region_count;
                for(std::size_t n=0;n<result.region_count;++n){
                    output.region_xy[n*2]=result.region[n].x;output.region_xy[n*2+1]=result.region[n].y;
                }
            }
            output.witness[0]=result.witness.x;output.witness[1]=result.witness.y;output.witness[2]=result.witness.z;
            if(result.status==game::VisualSurfacePatchStatus::Planar)return HAILSTONE_WORLD_PATCH_PLANAR;
            return result.status==game::VisualSurfacePatchStatus::Mismatch?HAILSTONE_WORLD_PATCH_MISMATCH:HAILSTONE_WORLD_PATCH_MISSING;
        };
    }
    if (actor_renderer_) {
        context.capabilities |= HAILSTONE_WORLD_DRAWN_ANCHORS;
        queries.anchor = [this](std::uint32_t id, HailstoneWorldAnchor& anchor) {
            return world_geometry_anchor(id, anchor);
        };
    }
    automation_->world_frame(context, std::move(queries));
    world_record_frame_ = context.frame;
    return !automation_->world_batches().empty();
}

void ClientApp::record_world_geometry_batches(const render::FrameInfo& frame, const glm::mat4& view_projection) {
    // In a recording lane: only the renderer and the batches the plugins left (they run no code until rec.flush ends).
    const auto& batches = automation_->world_batches();
    for (std::size_t index = 0; index < batches.size(); ++index) {
        const auto result = world_geometry_renderer_->record(frame, view_projection, batches[index].view());
        if (result.id == batches[index].id && result.frame == world_record_frame_ &&
            result.status == render::WorldGeometryRecordStatus::Recorded)
            world_recorded_.emplace_back(index, result.recorded_vertices);
    }
}

void ClientApp::record_spline_lines(const render::FrameInfo& frame, const glm::mat4& view_projection) {
    std::vector<game::WorldGeometryVertex> vertices;
    vertices.reserve(conn_->spline_lines().size() * 2);
    for (const auto& line : conn_->spline_lines()) {
        const auto channel = [&](unsigned shift) { return static_cast<float>((line.argb >> shift) & 0xffu) / 255.0f; };
        const std::array color{channel(16), channel(8), channel(0), channel(24)};
        for (const auto& point : {line.from, line.to}) vertices.push_back({{point.x, point.y, point.z}, color});
    }
    world_geometry_renderer_->record(frame, view_projection, {{0, 0, 0}, game::WorldGeometryPrimitive::Lines, vertices});
}

void ClientApp::report_world_geometry() {
    // Back on the client's thread after rec.flush: what each batch recorded, to its plugin.
    if (automation_) {
        for (const auto& [index, vertices] : world_recorded_) automation_->world_recorded(index, vertices);
        for (const auto index : world_decals_recorded_) automation_->world_decal_recorded(index);
    }
    world_recorded_.clear();
    world_decals_recorded_.clear();
}

const DrawnActors* ClientApp::drawn_actors() const {
    // Made again only when the renderer is another (a zone's load), so a view taken earlier in the frame stays good.
    if (actor_renderer_) {
        if (!vulkan_drawn_ || vulkan_drawn_->renderer() != actor_renderer_.get()) vulkan_drawn_.emplace(*actor_renderer_);
        return &*vulkan_drawn_;
    }
    if (portable_actors_) {
        if (!portable_drawn_ || portable_drawn_->renderer() != portable_actors_.get())
            portable_drawn_.emplace(*portable_actors_);
        return &*portable_drawn_;
    }
    return nullptr;
}

void ClientApp::update_scene_particles(float dt, bool in_game, bool pre_game, const glm::vec3& eye) {
    update_particle_set(in_game); // Hailstone: the particle set that follows the player's grouping
    if (actor_emitters_ && (actor_renderer_ || portable_actors_) && ((in_game && conn_) || pre_game)) {
        const auto& world = pre_game ? *pre_game_world_ : conn_->world();
        // Either renderer's actors as drawn this frame: Vulkan's, or Direct3D 12's (app/drawn_actors.h).
        const DrawnActors* actors = drawn_actors();
        // Widen model bounds to keep particles in view beyond the actor. Missiles and objects always emit.
        constexpr float kEmitterViewMargin = 30.0f;
        const bool hold = particle_offscreen_hold_ && emitter_view_proj_.has_value();
        const render::Frustum frustum = render::frustum_from(hold ? *emitter_view_proj_ : glm::mat4(1.0f));
        const bool classic_reach = lighting_mode_ != render::LightingMode::Modern;
        const glm::vec3 ahead = camera_.forward();
        auto in_view = [&](std::uint32_t id) {
            glm::vec3 center;
            float radius = 0.0f;
            if (!hold || !actors->bounds(id, center, radius)) return true;
            radius += kEmitterViewMargin;
            if (!render::box_in_frustum(frustum, render::sphere_box(center, radius))) return false;
            return !classic_reach || glm::dot(center - eye, ahead) - radius <= 500.0f;
        };
        collect_effect_actors(world, *actors, in_view, actor_emitter_list_, actor_glow_list_);
        const auto fade = camera_fade_state_.view();
        if (fade.state) {
            for (auto& actor : actor_emitter_list_) actor.fade = fade.get(actor.id);
            for (auto& actor : actor_glow_list_) actor.fade = fade.get(actor.id);
        }

        const WorldObjects* objects = in_game ? world_objects_.get() : nullptr;
        if (objects) {
            for (const auto& m : objects->missile_actors()) actor_emitter_list_.push_back({m.id, m.emitters});
            for (const auto& o : objects->object_actors()) actor_emitter_list_.push_back({o.id, o.emitters});
        }
        ActorEmitters::BoneWorld bones = [actors, objects](std::uint32_t id, int bone, glm::mat4& w) {
            if (id & WorldObjects::kMissileActorBit) return objects && bone == 0 && objects->missile_transform(id, w);
            if (id & WorldObjects::kObjectActorBit) return objects && bone == 0 && objects->object_transform(id, w);
            return actors->bone(id, bone, w);
        };
        if (in_game && conn_) {
            update_level_effects(*conn_);
            update_breath(*conn_, dt);
        }
        actor_emitters_->update(dt, actor_emitter_list_, bones, eye,
                                [actors](std::uint32_t id, std::string_view code, float& time) {
                                    return actors->playing(id, code, time);
                                });
        actor_emitters_->simulate_async(dt, bones);
        if (actor_glows_) {
            actor_glows_->set_view(camera_.view());
            actor_glows_->update(dt, actor_glow_list_, bones,
                                 [actors](std::uint32_t id, const assets::AnimationClip*& clip, float& time,
                                          bool& loop, float& scale, std::optional<assets::SequenceBlend>& from) {
                                     return actors->clip(id, clip, time, loop, scale, from);
                                 });
            actor_glows_->request_textures();
        }
    }

    // /debug_m2_spell_play's landings whose cast time is up: queued as the server's OP_Action would queue them.
    if (in_game && conn_ && !debug_spell_landings_.empty()) {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(debug_spell_landings_, [&](const DebugSpellLanding& l) {
            if (l.at > now) return false;
            conn_->play_spell_stage_locally(true, l.caster, l.target, l.spell);
            return true;
        });
    }
    if (spell_particles_ && in_game && conn_) {
        spell_particles_->set_portable_actors(portable_actors_.get());
        apply_missile_particle_cues();
        auto cues = conn_->take_spell_effect_cues();
        note_recent_spells(cues);
        auto effect_packets = conn_->take_effect_packets();
        if (!spell_effects_) { // /showspelleffects off: let removals still stop what is shown.
            cues.clear();
            std::erase_if(effect_packets, [](const net::EffectPacketCue& e) {
                return e.kind == net::EffectPacketCue::Kind::Add || e.kind == net::EffectPacketCue::Kind::AddNimbus;
            });
        }
        const double bolt_now = bolt_clock();
        if (spell_bolts_ && lighting_mode_ == render::LightingMode::Modern)
            spell_bolts_->take_cues(*conn_, cues, bolt_now);
        if (display_.scene_options().quality.world_fx && lighting_mode_ == render::LightingMode::Modern) {
            const auto& world = conn_->world();
            for (const auto& cue : cues) {
                if (cue.stage != 2 || !cue.target) continue;
                const auto it = world.spawns.find(cue.target);
                if (it == world.spawns.end()) continue;
                const auto& actor = it->second;
                auto point = actor.display_valid ? actor.display_position : actor.position;
                point.z -= actor.heights.avatar_height;
                if (glm::distance(point, camera_.position) < 65.0f)
                    world_detail_.impact(point, actor.size * 0.25f, static_cast<float>(cue.delay));
            }
        }
        spell_particles_->set_guide_line(guide_.line(), guide_.direction_only());
        spell_particles_->set_paths_visible(ui_.visible());
        spell_particles_->set_find_trail_style(find_trail_style_);
        spell_particles_->set_view(camera_.view());
        spell_particles_->set_spell_fill(spell_crowd_limit_, conn_->world().player_id);
        spell_particles_->update(*conn_, cues, effect_packets, actor_renderer_.get(), dt);
        spell_particles_->request_textures();
        if (spell_bolts_)
            spell_bolts_->update(*conn_, bolt_now, [this](std::uint32_t serial) -> std::optional<glm::vec3> {
                for (const auto& m : missiles_.missiles())
                    if (m.serial == serial && !m.done) return m.has_actor ? m.actor_position : m.position;
                return std::nullopt;
            });
        // An extension's missile looks fly on the projectiles, in place of their own drawing (game/effect_hooks.h).
        if (spell_bolts_)
            spell_bolts_->hide(spell_particles_->update_projectiles(*conn_, spell_bolts_->projectiles(), bolt_now, dt));
    }
}

void ClientApp::note_recent_spells(std::span<const net::SpellEffectCue> cues) {
    for (const net::SpellEffectCue& c : cues) {
        if (c.spell == 0) continue;
        const std::uint32_t caster = c.stage == 2 ? c.source : c.caster;
        const auto it = conn_->world().spawns.find(caster);
        std::erase_if(recent_spells_, [&](const RecentSpell& r) { return r.spell == c.spell; });
        recent_spells_.insert(recent_spells_.begin(),
                              {c.spell, it != conn_->world().spawns.end() ? it->second.name : std::string()});
        if (recent_spells_.size() > kRecentSpells) recent_spells_.pop_back();
    }
}

void ClientApp::update_level_effects(net::GameConnection& conn) {
    // OP_LevelAppearance's effects (net/rename_packets.h): each cue starts the actor file's emitter on the spawn's
    // spell point (ActorEmitters::start_effect). A cue for a spawn not drawn, a slot its model lacks or an effect
    // not in the file starts nothing.
    const auto cues = conn.take_level_effect_cues();
    if (!actor_emitters_ || !(actor_renderer_ || portable_actors_) || !spell_particles_) return;
    // Direct3D 12 (no actor_renderer_): SpellParticles reads the points from the portable actors it is given.
    const render::ActorRenderer* actors = actor_renderer_.get();
    SpellParticles* points = spell_particles_.get();
    if (!actors) points->set_portable_actors(portable_actors_.get());
    // Set again only when what they reach is made again (a zone's load), not every frame.
    const void* drawn_by = actors ? static_cast<const void*>(actors) : portable_actors_.get();
    if (level_effects_wired_ != std::tuple{actor_emitters_.get(), drawn_by, points}) {
        level_effects_wired_ = {actor_emitters_.get(), drawn_by, points};
        actor_emitters_->set_point_world([actors, points](std::uint32_t id, int point, glm::mat4& world) {
            const auto m = actors ? points->spell_point_world(*actors, id, point) : points->spell_point_world(id, point);
            if (m) world = *m;
            return m.has_value();
        });
        actor_emitters_->set_breath_mouth([actors, points](std::uint32_t id, glm::mat4& world) {
            const auto m = points->breath_mouth_world(actors, id);
            if (m) world = *m;
            return m.has_value();
        });
        actor_emitters_->set_floor([this](const glm::vec3& p) -> std::optional<float> {
            return collision_ ? collision_->floor_below(p, 0.0f) : std::nullopt;
        });
    }
    for (const auto& cue : cues) {
        const auto spawn = conn.world().spawns.find(cue.spawn_id);
        if (spawn != conn.world().spawns.end())
            actor_emitters_->start_effect({cue.spawn_id, cue.effect_id, cue.slot, cue.flag, spawn->second.particle_radius});
    }
    actor_emitters_->prune_effects([&conn](std::uint32_t id) { return conn.world().spawns.contains(id); });
}

bool ClientApp::start_actor_guide(std::uint32_t id, std::function<bool()> action) {
    if (!conn_) return false;
    const auto revision = guide_.revision();
    auto eligible = actor_guide_eligibility([this] { return conn_.get(); }, *conn_, id, std::move(action));
    if (!eligible || !eligible() || guide_.revision() != revision) return false;
    const auto& actor = conn_->world().spawns.at(id);
    conn_->stop_find_path(false);
    guide_.start(id, game::display_name(actor.name), std::move(eligible), GuidePath::Mode::Actor);
    guide_zone_ = conn_->world().zone_short_name;
    return true;
}

void ClientApp::update_breath(net::GameConnection& conn, float dt) {
    // Cold while snow falls (the look's falling share mostly snow) or lies on the ground, and in the cold zones in any
    // weather (game::cold_zone); the puffs need the actor file's mist, and update_level_effects has set the spell
    // points they hang from.
    const auto& look = weather_look_;
    const bool snowy = (look.precipitation > 0.002f && look.snowing >= 0.5f) || look.snow >= 0.5f;
    const bool cold = breath_ && actor_emitters_ && actor_emitters_->has_breath() &&
                      (snowy || game::cold_zone(conn.zone_info() ? conn.zone_info()->zone_short_name
                                                                 : game::zone_short_name(conn.zone_id())));
    breathers_.clear();
    if (cold) {
        // In first person the player's own body is not drawn, and its breath would be at the camera.
        const std::uint32_t hidden = hidden_spawn();
        for (const auto& [id, s] : conn.world().spawns) {
            if (id == hidden || !game::breathing_now(s.body_type, s.is_corpse, s.stand_state)) continue;
            const glm::vec3 at = s.display_valid ? s.display_position : s.position;
            breathers_.push_back({id, at, glm::distance(at, camera_.position)});
        }
    }
    for (const auto& breath : breathing_.step(dt, cold, breathers_)) {
        const auto mouth = actor_emitters_->point_position(breath.id, ActorEmitters::kBreathPoint);
        if (!mouth) continue; // not drawn, or a model without a mouth point
        // No breath under water.
        if (zone_ && !zone_->regions.empty() && zone_->regions.in_world(*mouth) &&
            assets::is_water_type(zone_->regions.lookup(*mouth).flags & 0xff))
            continue;
        actor_emitters_->start_breath(breath.id, breath.strength);
    }
}

void ClientApp::update_guide() {
    // The Find guide is replanned over the local mesh as the player and destination move.
    if (!guide_.active() || !conn_) return;
    if (conn_->world().zone_short_name != guide_zone_) {
        guide_.stop();
        return;
    }
    const auto revision = guide_.revision();
    const auto* connection = conn_.get();
    const bool actor = guide_.mode() == GuidePath::Mode::Actor;
    const auto eligible = guide_.eligible();
    if (revision != guide_.revision()) return; // an eligibility hook replaced the guide
    std::optional<glm::vec3> goal;
    if (eligible && conn_.get() == connection) {
        if (actor) {
            const auto& spawns = conn_->world().spawns;
            auto target = spawns.find(guide_.spawn());
            if (target != spawns.end())
                goal = target->second.display_valid ? target->second.display_position : target->second.position;
        } else goal = guide_spawn_position(*conn_, guide_.spawn());
    }
    if (revision != guide_.revision()) return; // an eligibility hook replaced the guide
    if (conn_.get() != connection) {
        guide_.stop();
        return;
    }
    const double now = std::chrono::duration<double>(Clock::now() - start_time_).count();
    const std::string name = guide_.name();
    auto u = guide_.update(feet_, goal, now, [this](const glm::vec3& from, const glm::vec3& to) {
        return nav_ ? nav_->plan_between(from, to) : std::nullopt;
    });
    // Hailstone's own lines (the original has no guide path).
    if (u.arrived) conn_->ui_message("You have reached " + name + ".");
    else if (u.gone && !actor) conn_->ui_message(name + " is no longer here.");
    else if (u.no_way) conn_->ui_message("There is no way to " + name + " from here.");
    else if (u.waiting_mesh) conn_->ui_message("The path to " + name + " will show once this zone's map is ready.");
}


} // namespace client_internal

int run_client(ClientOptions& options, std::optional<platform::ScopedFileLock> running_claim) {
    resolve_login_launch(options.login_launch, options.auto_user, options.auto_password, options.account, false);
    int code = 0;
    client_internal::ClientApp::UpdateExit update;
    {
        // Without --game-dir or EQ_GAME_DIR the asset folder comes from hailstone.ini or the picker
        // (choose_asset_folder). On the heap: a Windows crash dump holds the threads' stacks, and the client's
        // members (the login fields, the session key) must not be in it.
        std::unique_ptr<client_internal::ClientApp> app;
        core::profile::Steps start_steps;
        start_steps.next("client start");
        try {
            app = std::make_unique<client_internal::ClientApp>(options);
        } catch (const render::RendererStartError& e) {
            // Another renderer's device did not start (its window is gone again): Vulkan, and the login screen says so.
            log::warn("{}; using {}", e.what(), render::kDefaultRenderer);
            options.renderer_notice = render::renderer_notice(e.name);
            options.renderer = render::kDefaultRenderer;
            app = std::make_unique<client_internal::ClientApp>(options);
        }
        start_steps.end();
        core::wipe(options.auto_password);
        core::wipe(options.login_launch.ticket);
        code = app->run();
        update = app->update_exit();
    }
    // The client is gone (its window, the browser helper, the plugins): a downloaded update goes in now, unless
    // another Hailstone runs from the folder (install_staged_update checks, with this process's claim let go).
    running_claim.reset();
    if (update.install) finish_update_at_exit(update.restart);
    return code;
}

} // namespace hailstone::app
