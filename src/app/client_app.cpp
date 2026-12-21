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
#include "render/device_build.h"
#include "core/build_info.h"
#include "core/file_writer.h"
#include "core/frame_sections.h"
#include "core/ui_revision.h"
#include "ui/lua/window_replay.h"
#include "core/wipe.h"
#include "render/culling.h"
#include "render/debug_labels.h"
#include "render/vk_util.h"
#include "game/visual_surface_patch.h"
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
    // Check after Vulkan has loaded its layers, before the first frame or any frame timers.
    const auto overlays = loaded_overlays(platform::loaded_dll);
    if (!overlays.empty()) {
        log::info("Overlay or capture components loaded: {}", overlays);
        if (warn_about_overlays(opts_, vk_.gpu_profile().vendor_id, overlays, config_.get_string(kDismissedOverlays))
            && platform::show_overlay_warning(window_.sdl_window(), overlays)) {
            config_.set(kDismissedOverlays, overlays);
            config_.save(config_path_);
        }
    }
    login_view_.version = build_version();
    login_view_.display_version = display_version();
    start_updater();
    start_addons();
    auto last = Clock::now();
    auto start = last;
    DrawCadence cadence;
    auto frame_deadline = last; // the frame cap's schedule (next_frame_deadline)
    // The game clock (core/step_clock.h): the rules run at 60 steps a second; game.fixed_step false steps once a
    // drawn frame instead, as the original's code is written (docs/mechanics.md "Frame rate").
    step_clock_.set_fixed(config_.get_bool("game.fixed_step", true));
    {
        // The frame's worker threads: display.worker_threads, -1 (the default) for core::default_worker_count, 0 for
        // none (every loop on the main thread, as before they came).
        const int wanted = config_.get_int("display.worker_threads", -1);
        const unsigned count = wanted < 0 ? core::default_worker_count() : static_cast<unsigned>(std::min(wanted, 16));
        workers_ = std::make_unique<core::WorkerPool>(count);
        core::set_workers(workers_.get());
        log::info("worker threads: {}", count);
        // The scene's draws recorded on them (render/scene_recorder.h): display.parallel_record, 0 for inline.
        parallel_record_ = config_.get_bool("display.parallel_record", true);
        particle_offscreen_hold_ = config_.get_bool("display.particle_offscreen_hold", true);
        scene_recorder_ = std::make_unique<render::SceneRecorder>(vk_);
        shadow_recorder_ = std::make_unique<render::SceneRecorder>(vk_, false);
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
    bool refresh_unsubmitted = false;
    // The cached HUD's last repaint, and why (hud_replay_allowed); the player's pose as last seen (Motion revision).
    auto last_hud_paint = Clock::time_point{};
    HudPaintReason previous_paint = HudPaintReason::FreeRunning;
    std::optional<std::pair<glm::vec3, float>> player_pose;
    bool recovering = false;
    for (int frame = 0; !quit_ && window_.poll_events(); ++frame) try {
        if (opts_.frames && frame >= opts_.frames) break;
        // A lost GPU device (render::VkContext::device_lost): made again, with everything drawn with it, between
        // frames (docs/research/device-loss.md).
        if (vk_.device_lost()) {
            recovering = true;
            recover_device();
            recovering = false;
            if (quit_) break;
        }
        retired_ui_textures_.reset(); // the last frame, which may have drawn it, is submitted (waits for the GPU)
        perf_ui_.begin_frame();
        // The frame cap (display.max_fps, --max-fps), and display.background_fps while another window has the focus:
        // below 30 there, the loop runs on at 30 a second and draws only some frames, or none (app/frame_pace.h). A
        // minimised window runs at 30 a second whatever the settings say: nothing can be drawn.
        // Auto: just under the refresh rate of the display the window is on now (auto_frame_cap).
        const int max_fps =
            effective_max_fps(opts_.max_fps, opts_.max_fps == kMaxFpsAuto ? window_.refresh_rate() : 0.0f);
        // A login/loading screen keeps an unlimited cap at kLightScreenCap so it does not spin; that includes the
        // settle after zone-in, where screen_ is already InGame but the loading overlay is still drawn.
        const bool light_screen = is_light_screen(screen_ == Screen::InGame, zone_settling());
        const FramePace pace =
            frame_pace(max_fps, background_fps_, window_.focused(), light_screen, window_.minimized());
        // To the microsecond on every system (platform/precise_sleep.h), timed from the last deadline (next_frame_deadline).
        if (pace.cap > 0) {
            frame_deadline = next_frame_deadline(frame_deadline, Clock::now(),
                                                 std::chrono::microseconds(1000000 / pace.cap));
            platform::precise_sleep_until(frame_deadline);
        }
        perf_ui_.mark(FramePhase::Sleep);
        if (!opts_.screenshot.empty() && opts_.frames && frame == opts_.frames - 1) vk_.request_screenshot(opts_.screenshot);
        screenshot_this_frame_ = false;
        if (window_.input().key_pressed[0xb7] && print_screen_takes_screenshot()) take_screenshot();
        change_asset_folder_at_login();
        if (window_.take_close_request()) window_close_request();
        // A close request held through a loading screen reaches the window procedure once a screen pumps messages.
        if (close_pending_ && screen_ != Screen::Loading) {
            close_pending_ = false;
            window_close_request();
        }
        // A close request's camp that a zone change ended: camped again once the next zone shows (a deliberate
        // difference: the original's EnterZone ends it and stays open, app/close_camp.h).
        if (!conn_) close_camp_.reset();
        else if (close_camp_.update(conn_->state(), screen_ == Screen::InGame && player_ready_)) {
            log::info("window close request: a zone change ended its camp; camping again in this zone");
            window_close_request();
        }
        if (quit_) break;
        auto now = Clock::now();
        const float frame_ms = std::chrono::duration<float, std::milli>(now - last).count(); // --soak: loop to loop
        float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;
        if (config_save_.take_due(now)) config_.save(config_path_); // the Options window's changes, once they stop
        double t = std::chrono::duration<double>(now - start).count();
        if (opts_.soak) {
            const bool ready = screen_ == Screen::InGame && player_ready_ && conn_ && !zone_settling();
            if (const auto sample = soak.add(ready, t, frame_ms, !window_.focused() || window_.minimized(),
                                             bench_ui_frame.reason == HudPaintReason::Cursor)) {
                const auto& world = conn_->world();
                // A separate prefix keeps a long session out of the fixed-scene nightly history.
                const auto line = bench_line(world.zone_short_name, sample->stats, bench_memory(vk_));
                log::info("soak: elapsed_s={:.3f} visits={} pack={} spawns={} background_frames={} cursor_frames={} {}",
                          sample->elapsed, sample->visits, ui_name_, world.spawns.size(), sample->background_frames,
                          sample->cursor_frames, std::string_view(line).substr(std::string_view("bench: ").size()));
            }
        }
        const auto before_bench = bench.times().size();
        const auto presented = vk_.last_present();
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
            }
            bench_ui.add(bench_ui_frame);
            add_bench_gpu_passes(bench_gpu_passes, bench_gpu_frame);
        }
        bench_ui_frame = {};
        bench_gpu_frame.clear();
        if (finished_bench) {
            const std::string zone = conn_ ? conn_->world().zone_short_name : std::string();
            log::info("{}", bench_line(zone, bench_stats(bench.times()), bench_memory(vk_)));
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
            window_close_request();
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
            std::chrono::duration_cast<std::chrono::microseconds>(now - start_time_).count()));
        if (conn_) {
            // The steps on the connection's clock, for its timers that run once a frame (memorizing, the ticks).
            std::optional<std::vector<std::int64_t>> steps;
            if (step_clock_.fixed()) {
                const std::int64_t conn_now = net::GameConnection::now_ms();
                const auto real_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time_).count();
                steps.emplace();
                for (const auto& st : frame_steps_)
                    steps->push_back(conn_now - std::max<std::int64_t>(0, real_ms - static_cast<std::int64_t>(st.ms)));
            }
            conn_->set_game_steps(std::move(steps));
        }

        // The Update phase's sections, for the hitch log: a zone's load runs in update_connection, a new race's
        // model is built in the spawns' smoothing (CreatePlayerActor's model choice).
        core::frame_sections::Lap update_lap;
        update_box_launch();
        update_box_child();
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
        update_lap.mark("update login, updater, add-ons");
        update_connection();
        if (vk_.device_lost()) continue; // a partial scene must not reach the game or UI
        update_lap.mark("update connection");
        close_orphan_tabs();
        if (browser_)
            browser_->poll(static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count()));
        update_window_title();
        // ProcessMouseInput @0x5f9e30: without MouseRightHanded (0xddf744) the buttons trade places (from the next
        // events on).
        window_.set_swap_mouse_buttons(conn_ && !conn_->client_option(game::ClientOption::MouseRightHanded));
        update_lap.mark("browser, window");
        if (actions_ui_) {
            const bool ready = screen_ == Screen::InGame && player_ready_ && !zone_settling() &&
                               conn_ && !conn_->waiting_for_port();
            actions_ui_->update_hotbar_paging(window_.input(), ready ? conn_.get() : nullptr);
        }
        if (automation_) automation_->frame();
        if (conn_ && screen_ == Screen::InGame && player_ready_ &&
            (conn_->state() == net::ConnectionState::InZone || conn_->state() == net::ConnectionState::Camping))
            show_zone_client_messages(true);
        update_lap.mark("automation");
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
        update_lap.mark("world objects update");
        // Presentation hiding is local to play. Loading and pregame screens remain usable, and returning to
        // character selection/login starts with the interface visible again.
        if (screen_ != Screen::InGame && screen_ != Screen::Loading) ui_hidden_ = false;
        ui_.set_visible(ui_shown(ui_hidden_, screen_ == Screen::InGame, zone_settling(),
                                 ui_hidden_ && automation_ && automation_->plugin_consent().has_value()));
        // The gamepad before the UI frame: its mode decides what ImGui gets from it (docs/gamepad.md).
        update_gamepad(dt);
        // /safelock: the windows get no mouse while the interface is locked (__ProcessMouseEvents).
        // Behind the loading screen (zone_settle_) neither do they, except to answer a native plugin question: the
        // loading screen is then a window over the others (ui::loading_overlay), which takes their presses.
        ui_.set_mouse_locked(ui_mouse_locked(conn_ && screen_ == Screen::InGame, conn_ && conn_->interface_locked(),
                                             zone_settling(), automation_ && automation_->plugin_consent().has_value()));
        if (actions_ui_ && (screen_ != Screen::InGame || !player_ready_ || zone_settling()))
            actions_ui_->discard_hotbar_bindings();
        HudFrameSample hud_sample; // this frame, for "HUD refresh" and /debug_hudstats (hud_meter_)
        HudCacheInputs cache_in;
        cache_in.refresh_fps = ui_refresh_fps_;
        cache_in.ui_visible = ui_.visible();
        cache_in.in_game = screen_ == Screen::InGame && player_ready_;
        cache_in.settling = zone_settling();
        cache_in.modal = ui_host_.client_confirm || (automation_ && automation_->plugin_consent().has_value());
        cache_in.cache_supported = vk_.hud_cache_supported();
        const bool cached_hud = hud_cache_used(cache_in);
        bool draw_hud = true;
        HudPaintReason frame_reason = HudPaintReason::FreeRunning;
        ui::detail::InputReads input_reads; // a key's or world click's repaint: what it reached (set_paint_cache)
        if (cached_hud) {
            std::uint32_t width = 0, height = 0;
            window_.framebuffer_size(width, height);
            const auto size = vk_.swapchain_made_for();
            const auto& pad = window_.input().pad;
            const bool pad_changed = std::ranges::any_of(pad.pressed, std::identity{}) ||
                                     std::ranges::any_of(pad.released, std::identity{});
            const bool dragging = ui_host_.cursor_button || ui_host_.cursor_spell || conn_->inventory().cursor() ||
                std::ranges::any_of(conn_->cursor_coins(), [](std::uint32_t amount) { return amount != 0; });
            HudPaintInputs paint_in;
            paint_in.cache_valid = vk_.hud_cache_valid();
            paint_in.refresh_unsubmitted = refresh_unsubmitted;
            paint_in.refresh_pending = vk_.hud_cache_refresh_pending();
            paint_in.framebuffer_width = width;
            paint_in.framebuffer_height = height;
            paint_in.swapchain_width = size.width;
            paint_in.swapchain_height = size.height;
            paint_in.dragging = dragging;
            paint_in.close_top_window = ui_host_.close_top_window;
            paint_in.replay_stale = lua_ui_ && lua_ui_->replay_stale();
            HudPaintReason reason = hud_paint_reason(paint_in);
            // The input last: needs_refresh looks for the hovered window, which the other reasons make moot.
            if (reason == HudPaintReason::Deadline) {
                const auto input = ui_.input_refresh(mouse_look_.active, &input_reads);
                paint_in.input = pad_changed || input != ui::detail::InputRefresh::None;
                paint_in.quiet_input = !pad_changed && input == ui::detail::InputRefresh::Quiet;
                paint_in.key_input = !pad_changed && input == ui::detail::InputRefresh::Keys;
                reason = hud_paint_reason(paint_in);
            }
            draw_hud = hud_schedule.due(now, ui_refresh_fps_, reason != HudPaintReason::Deadline);
            // A routine refresh that would show nothing new is skipped, while skipping is on
            // (ui.skip_unchanged_refreshes): its deadline passes as if painted.
            if (draw_hud && reason == HudPaintReason::Deadline && lua_ui_ && !hud_skip_unchanged_) {
                hud_sample.routine = true;
                hud_sample.cause = HudRoutineCause::NotSkipping;
            } else if (draw_hud && reason == HudPaintReason::Deadline && lua_ui_) {
                std::pair<std::string_view, ui::lua::PaintChange> why{{}, ui::lua::PaintChange::None};
                const auto need = lua_ui_->paint_need(now, &why);
                const bool requested = core::ui_revision::refresh_due(now);
                const bool follow_up = hud_follow_up_due(previous_paint);
                const bool add_on = automation_ && automation_->draws_every_refresh();
                const bool caret = ui_.text_field_active();
                hud_sample.routine = true;
                if (!hud_routine_paints(true,
                                        need != ui::lua::LuaUi::PaintNeed::None || requested || follow_up || add_on || caret,
                                        now - last_hud_paint)) {
                    draw_hud = false;
                    hud_schedule.painted(now, ui_refresh_fps_);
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
            vk_.invalidate_hud_cache();
        }
        if (draw_hud) ui_.new_frame();
        update_lap.mark("gamepad, UI new frame");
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
        if (const game::Spawn* me = conn_ && screen_ == Screen::InGame ? conn_->world().player() : nullptr) {
            // The player's own movement and turns, for the HUD windows that show a location or a direction.
            const std::pair<glm::vec3, float> pose{me->position, me->heading};
            if (pose != player_pose) {
                core::ui_revision::bump(core::ui_revision::Source::Motion);
                core::ui_revision::bump(core::ui_revision::Source::SpawnMotion); // (where the others stand from it)
            }
            player_pose = pose;
        }
        update_lap.mark("player update");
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
            if (actor_renderer_ && screen_ == Screen::InGame) {
                actor_renderer_->poll_models(conn_->world().height_tables);
                const float clip = game::actor_clip_distance(actor_clip_plane_, view_.far_plane);
                actor_model = [this, clip](const game::Spawn& s) -> std::optional<game::WorldState::ActorModel> {
                    const auto& pos = s.display_valid ? s.display_position : s.position;
                    const auto urgency = render::ActorModelQueue::priority(conn_->world(), s.id, market_hidden_.contains(s.id),
                                                                           glm::distance(pos, camera_.position), clip);
                    auto choice = actor_renderer_->request_model(s, urgency);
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
        update_lap.mark("spawn smoothing");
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
        if (draw_hud && !(actions_ui_ && actions_ui_->hotbar_binding_capture()) &&
            ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_D)) {
            game_view_.dev_windows = !game_view_.dev_windows;
            if (lua_ui_) lua_ui_->set_show_control(game_view_.dev_windows);
        }
        perf_ui_.mark(FramePhase::Update);
        core::frame_sections::Lap lap;
        sync_item_preview();
        lap.mark("item preview sync");
        loading_under_question_ = automation_ && automation_->plugin_consent().has_value();
        // A plugin's timed request is met by this paint: cleared before any callback runs, so what a callback asks
        // for its next draw is kept (core/ui_revision.h refresh_done).
        if (draw_hud) core::ui_revision::refresh_done(now);
        if (draw_hud && ui_.visible()) draw_ui(perf_ui_.real_fps(), ability);
        lap.mark("draw_ui");
        // UiHost's state (its connection, the session) every frame, whether or not a Lua UI draws: the stock
        // windows' state, /notify's actions and the scripts' Window reads use it with no UI (a pack that failed to
        // load or is being reloaded; a client that draws nothing).
        update_ui_host();
        lap.mark("hs host update");
        if (lua_ui_) {
            sync_plugin_windows();
            lap.mark("hs plugin windows sync");
            ui_api_->begin_frame(draw_hud);
            lap.mark("hs api begin_frame");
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
            lua_ui_->frame(draw_hud && ui_.visible());
            if (draw_hud) ui_host_.close_top_window = false; // (a press no window took this frame)
            static constexpr const char* kLuaFrame = "Lua UI frame"; // one address for both (names match by it)
            lap.mark(kLuaFrame);
            const auto allocated = lua_ui_->allocated_bytes() - lua_bytes;
            core::frame_sections::add_bytes(kLuaFrame, allocated);
            if (opts_.bench_frames) {
                bench_ui_frame.lua_ms = std::chrono::duration<double, std::milli>(Clock::now() - lua_start).count();
                bench_ui_frame.lua_bytes = allocated;
            }
        }
        if (draw_hud && ui_.visible() && screen_ == Screen::InGame && conn_) market_ui_.draw_confirmation_fallback(*conn_);
        if (draw_hud)
            window_.set_text_input(std::exchange(web_text_input_, false) && ui_.visible()); // a page that has the keys
        settle_frame_.ui = true; // UI maintenance ran; loading/settling presentations are always visible
        if (draw_hud && screen_ == Screen::InGame && zone_settling() && !loading_under_question_)
            ui::loading_overlay(loading_view_);
        // Its own rows: the scripts' and plugins' windows (and theirs inside it, "Script ..." and "Plugin ...").
        lap.mark("market confirmation, loading overlay");
        if (draw_hud && automation_ && ui_.visible()) automation_->imgui(game_view_.dev_windows);
        lap.mark("plugins and scripts imgui");
        if (draw_hud && ui_.visible()) addon_policy_window();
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
        lap.mark("client questions, input script");
        {
            PerfInputs perf;
            if (zone_renderer_) perf.zone = &zone_renderer_->stats();
            if (actor_renderer_) perf.actors = &actor_renderer_->stats();
            if (world_objects_) perf.objects = &world_objects_->renderer()->stats();
            perf.conn = conn_.get();
            perf.gpu = &vk_;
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
            lap.mark("perf window");
        }
        perf_ui_.mark(FramePhase::Ui);

        if (conn_) {
            const auto& tod = conn_->time_of_day();
            if (tod && (!sky_time_seen_ || tod->hour != sky_time_seen_->hour || tod->minute != sky_time_seen_->minute ||
                        tod->day != sky_time_seen_->day || tod->month != sky_time_seen_->month)) {
                sky_clock_.set(tod->hour, tod->minute, t, tod->day, tod->month);
                if (!sky_time_seen_) log::info("game time {}:{:02}, sky hour {:.2f}", tod->hour, tod->minute, sky_clock_.hour(t));
                sky_time_seen_ = tod;
            }
        }
        bool in_world = screen_ == Screen::InGame && player_ready_;
        // Character select and creation: clz with the model player at noon (app/client_app_pregame.cpp).
        update_pre_game(dt);
        if (vk_.device_lost()) {
            ui_.end_frame_without_render();
            continue;
        }
        const bool pre_game = pre_game_scene();
        const float world_hour = pre_game ? 12.0f : sky_clock_.hour(t);
        float sky_hour = world_hour;
        if (in_world) {
            update_zone_environment();
            if (environment_overrides_applied_)
                if (const auto hour = environment_overrides_applied_->lighting_hour()) sky_hour = static_cast<float>(*hour);
        }
        sky_hour_ = sky_clock_.valid() ? world_hour : -1.0f;
        moon_phase_ = opts_.moon_phase >= 0.0f ? opts_.moon_phase : sky_clock_.moon_phase(t);
        {
            float blood = opts_.blood_moon >= 0.0f ? opts_.blood_moon : sky_clock_.blood_moon(t);
            // The blood moon's coming, said once (it is the modern lighting's own, as is its look).
            if (blood >= 0.5f && blood_moon_ < 0.5f && conn_ && lighting_mode_ == render::LightingMode::Modern)
                conn_->show_chat("The moon turns the color of blood.");
            blood_moon_ = blood;
        }
        // Run weather before the mixer even when no frame will be drawn. The destination can send its initial
        // weather before scenery loads, so wait until the game is ready to consume it.
        const bool outdoor = time_type_ == 1 || time_type_ == 2 || time_type_ == 5;
        weather_flash_ = false;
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
        }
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
        if (zone_particles_ && (in_world || pre_game)) {
            fire_lights_dirty_ |= zone_particles_->update(dt, camera_.position);
            if (fire_lights_dirty_ && zone_ && zone_renderer_) {
                // Coalesce every change in this frame. Regenerate the suffix so a second flame sharing a
                // lamp keeps it when its neighbor stops. Authored lights and their indices never change.
                const auto meshes = assets::placement_fires(*zone_);
                zone_fires_.clear();
                for (const auto& fire : assets::merge_fires(meshes, zone_particles_->fires()))
                    render::add_fire_sources(fire, zone_fires_);
                const auto lamps = zone_particles_->light_sources(meshes);
                if (auto first = assets::refresh_fire_lights(*zone_, authored_lights_, lamps)) {
                    point_shadows_.refresh_lamps(zone_->lights, *first);
                    if (!render::build_for_device(vk_, "fire lights", [&] { zone_renderer_->refresh_light_grid(*zone_); }))
                        continue;
                }
                fire_lights_dirty_ = false;
            }
        }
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
        if (spell_particles_ && in_world && conn_) spell_particles_->prepare();
        if (actor_emitters_ && actor_renderer_ && ((in_world && conn_) || pre_game)) {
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
        float brightness = (in_world || pre_game) && outdoor_light_ ? render::outdoor_brightness(sky_hour) : 1.0f;
        std::optional<game::SceneFogFrame> fog_frame;
        if (in_world || pre_game) {
            fog_frame = scene_fog_frame(sky_hour, t);
            view_ = fog_frame->view;
            // The isometric camera stands back from the player: the fog and the far plane are measured from the
            // player (game::iso_view), so as much of the zone shows round them as in the other cameras.
            if (iso()) view_ = game::iso_view(view_, iso_focus_distance_);
        }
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
                                                          sky_renderer_ != nullptr && extend, sun.to_sun,
                                                          weather_look_.storm, weather_look_.snowing,
                                                          zone_ && render::horizon_open_below(zone_->name)),
                                      dt);
            modern_view = render::modern_view(view_, view_distance_, haze.extend);
        }
        const game::ViewDistance& lit = modern_view.view;
        glm::vec4 horizon_haze(0.0f); // the sky's blend into the haze (render::SkyFrame)
        std::optional<render::ZoneFogView> zone_fog; // the fog past the zone's edge this frame (render/zone_fog.h)
        perf_ui_.mark(FramePhase::Prepare);
        if (scale_edit_.due()) apply_scene_options();
        update_view_area();
        for (auto& slot : previews_)
            if (slot.view) slot.view->prepare(dt);
        // A frame not drawn (the background frame rate, or a minimised window) runs as one the GPU had no image for.
        const bool screenshot_frame = !opts_.screenshot.empty() && opts_.frames && frame == opts_.frames - 1;
        vk_.set_gpu_timing(perf_ui_.open() || opts_.bench_frames > 0);
        auto f = cadence.due(pace, now) || screenshot_frame ? vk_.begin_frame_commands() : std::nullopt;
        perf_ui_.mark(FramePhase::Wait);
        if (!f) {
            refresh_unsubmitted |= cached_hud && draw_hud;
            if (automation_) automation_->world_unavailable();
            ui_.end_frame_without_render();
            weather_.discard_particle_steps(); // the next rendered frame only spawns its own drops
            if (actor_renderer_ && (in_world || pre_game)) actor_renderer_->skip_spawn_frame(dt);
            // Age effects and consume cues even without a new render pose.
            update_scene_particles(dt, in_world, pre_game, camera_.position);
            continue;
        }
        if (cadence.acquired(now)) vk_.reset_history();
        refresh_unsubmitted = false;
        if (opts_.bench_frames && vk_.gpu_sections_serial() != bench_gpu_serial) {
            bench_gpu_serial = vk_.gpu_sections_serial();
            // GPU timestamps arrive after the frame slot's fence, a few frames behind CPU samples.
            const auto sections = vk_.gpu_sections();
            bench_gpu_frame.assign(sections.begin(), sections.end());
            for (const auto& section : sections)
                if (std::string_view(section.name) == "UI") bench_ui_frame.gpu_ms = section.ms;
        }
        const auto presented_area = vk_.active_scene_rect();
        const auto surface_size = vk_.swapchain_extent();
        view_area_ = render::window_view(logical_window_, {surface_size.width, surface_size.height},
                                         presented_area.offset.x, presented_area.offset.y, {presented_area.extent.width, presented_area.extent.height});
        ui_.start_live_overlays(cached_hud);
        lap = core::frame_sections::Lap();
        const bool in_game = screen_ == Screen::InGame && player_ready_;
        if (!in_game && automation_) automation_->world_unavailable();
        const bool scene = in_game || pre_game; // the world drawn: the zone, or character select's clz
        // OP_CameraEffect's shake (game/camera_shake.h) for the image being drawn: the original adds it to the camera
        // it renders with (@0x796dd0), never to the game camera. It is taken off again before picking.
        const glm::vec3 unshaken_camera = camera_.position;
        // Hailstone's Screen Effects (game/accessibility.h) scales the shake and the lightning's flash.
        const int screen_effects = accessibility_.screen_effects;
        if (in_game && conn_)
            camera_.position = game::scaled_shake(
                camera_.position,
                conn_->camera_shake().offset(camera_.position, static_cast<std::uint32_t>(net::GameConnection::now_ms())),
                screen_effects);
        if (in_game) update_precipitation(dt, sky_hour);
        const int width = static_cast<int>(f->extent.width), height = static_cast<int>(f->extent.height);
        const glm::mat4 plain_proj = camera_.projection(width, height, lit.far_plane);
        const glm::mat4 plain_vp = plain_proj * camera_.view();
        const game::IsoReveal reveal = scene ? iso_reveal() : game::IsoReveal{};
        // The modern lighting's water with the camera in it (render::set_underwater), lit by the open sky's daylight.
        const bool under_water = in_game && modern && assets::is_water_type(camera_region_);
        if (under_water) haze_blend_.reset(); // out of the water the haze is there at once
        glm::vec3 water_color(0.0f);
        if (under_water) {
            render::Daylight above = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_);
            render::apply_storm(above, weather_look_.storm);
            water_color = render::underwater_color(above);
        }
        if (scene) {
            // The lighting, and the sun's shadow cascades, come before the scene.
            {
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
                game::SceneLight scene_light = game::compute_scene_light(light);
                // Less fill light (display.ambient_light; Hailstone's own, the modern lighting only): the special
                // ambient (the zone's global ambient and the vision floor's grey), here so the zone, which takes it
                // from set_scene_light, and the characters (scene_lighting) lose it alike.
                if (modern && ambient_light_ < 100)
                    scene_light.special_ambient *= static_cast<float>(ambient_light_) / 100.0f;
                if (zone_renderer_) {
                    zone_renderer_->set_scene_light(scene_light);
                    zone_renderer_->stream_textures(*f, camera_.position);
                    zone_renderer_->set_classic_smooth(lighting_mode_ == render::LightingMode::SmoothClassic);
                }
                // The zone objects that play their own animation, drawn where the zone's animation clock has them now.
                if (zone_renderer_) {
                    const auto animation_time=zone_animation_ms(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_time_).count()));
                    zone_renderer_->set_animation_time(animation_time);
                    if (zone_renderer_->set_shadow_time(t)) shadow_cache_.invalidate();
                    if(animated_objects_)animated_objects_->set_visual_time(animation_time);
                }
                render::Daylight sky;
                if (modern) {
                    sky = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_,
                                           static_cast<float>(ambient_light_) / 100.0f,
                                           static_cast<float>(baked_lamp_light_) / 100.0f);
                    render::apply_storm(sky, weather_look_.storm);
                    sky.sky += glm::vec3(weather_look_.flash * 1.5f);
                }
                const bool shadows = modern && vk_.shadows_enabled() && zone_renderer_ && sky.light != glm::vec3(0.0f);
                const bool light_shadows = modern && zone_ && zone_renderer_ && vk_.point_shadow_slots() > 0;
                // Animate first. Particle attachments can read their current bones on demand even when the
                // resulting light list leaves an offscreen actor out of the GPU poses.
                render::UploadBatch actor_upload(vk_);
                if (actor_renderer_) {
                    // The actor clip uses the original Yon even with the modern lighting's longer view.
                    actor_renderer_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, view_.far_plane));
                    update_market_hidden(in_game);
                    actor_renderer_->set_hidden_spawns(&market_hidden_);
                    actor_renderer_->set_shadow_reach(camera_.position, game::shadow_clip_distance(shadow_clip_plane_));
                    actor_renderer_->set_camera_view(camera_.view());
                    std::optional<render::ActorRenderer::SpawnPreview> housing_preview;
                    if (!pre_game && conn_ && conn_->placement().active()) {
                        const auto& placement = conn_->placement();
                        if (const auto id = placement.npc_spawn_id())
                            housing_preview = render::ActorRenderer::SpawnPreview{
                                *id, game::placed_world_position(placement.ghost()), placement.ghost().heading};
                    }
                    actor_renderer_->animate_spawns(actor_upload, camera_.position, pre_game ? *pre_game_world_ : conn_->world(),
                                                    pre_game ? pre_game_hidden_id() : hidden_spawn(), dt,
                                                    housing_preview ? &*housing_preview : nullptr);
                    lap.mark("actors animate_spawns");
                }
                // Use this frame's door and ground-object transforms for both illumination and drawing.
                if (world_objects_) world_objects_->prepare(*f, &plain_vp);
                lap.mark("objects prepare");

                emitter_view_proj_ = plain_vp;
                // The emitters see the game camera: the shake is only in the image.
                update_scene_particles(dt, in_game, pre_game, unshaken_camera);
                lap.mark("attached particles step");
                render::ObjectRenderer* objects = world_objects_ ? world_objects_->renderer() : nullptr;
                moving_fires_.clear();
                if (modern && objects) objects->prepared_fires(moving_fires_);

                // Modern or classic (/lighting, display.lighting): the same scene light for every renderer.
                render::DynamicShadowLights moving_lights;
                render::SceneLighting lighting = scene_lighting(scene_light, sky, &moving_lights);
                std::vector<std::uint32_t> point_builds;
                if (light_shadows) {
                    render::sync_point_shadows(point_shadows_, vk_);
                    point_shadows_.set_dynamic(moving_lights, camera_.position);
                    point_builds = point_shadows_.update(zone_->lights, camera_.position, dt, sky);
                }
                if (actor_renderer_) {
                    const auto reach = light_shadows && !shadows ? point_shadows_.caster_reach(zone_->lights)
                                                                 : render::PointShadowReach{};
                    actor_renderer_->set_pose_view(plain_vp, shadows, reach);
                    actor_renderer_->pose_spawns(*f, actor_upload, /*defer_lighting=*/true);
                    lap.mark("actors prepare_spawns");
                }
                // The isometric camera's cut through what stands in front of the player (game/iso_occlusion.h).
                lighting.reveal_origin = reveal.origin;
                lighting.reveal_axis = reveal.axis;
                lighting.reveal_shape = reveal.shape;
                lighting.reveal_roof = reveal.roof;
                if (shadows) {
                    // The isometric camera's cascades start a little short of the player, not at the lens.
                    render::ShadowCamera shadow_view = camera_.shadow_camera(width, height);
                    shadow_view.jitter_ndc = vk_.projection_jitter();
                    float shadow_distance = render::kShadowDistance;
                    if (iso()) {
                        shadow_view.near_plane = game::iso_shadow_near(iso_focus_distance_, shadow_view.near_plane);
                        shadow_distance += iso_focus_distance_;
                    }
                    shadow_cache_.set_enabled(vk_.scene_options().shadow_keep);
                    auto cascades = render::fit_shadow_cascades(
                        shadow_view, glm::vec3(lighting.to_light), std::min(shadow_distance, lit.far_plane),
                        render::kShadowCasterReach, vk_.shadow_size(), shadow_cache_.padding());
                    // The far cascades every few frames (render/shadows.h ShadowCascadeCache).
                    shadow_cascades_drawn_ = shadow_cache_.plan(
                        cascades, glm::vec3(lighting.to_light), vk_.shadow_size(),
                        render::cover_contents(zone_renderer_->id(), vk_.shadow_generation(), 0));
                    render::set_shadows(lighting, cascades, vk_.shadow_size(), camera_.position, camera_.forward());
                    vk_.set_shadow_scissors(cascades.scissor);
                } else {
                    shadow_cache_.invalidate();
                    shadow_cascades_drawn_ = 0;
                }
                // Under the rain or snow, the zone seen from above: what is covered stays dry (render/cover_map.h).
                const bool covering = modern && outdoor && vk_.shadows_enabled() && zone_renderer_ &&
                                      weather_look_.needs_cover(weather_.precipitation());
                // The water surfaces seen from above: what lies under them (render/cover_map.h, the caustics and the
                // shafts under water).
                const bool watering = modern && vk_.shadows_enabled() && zone_renderer_ && zone_renderer_->has_water();
                if (covering || watering) {
                    cover_ = render::fit_cover_map(camera_.position, vk_.shadow_size());
                    render::set_cover(lighting, cover_, covering, watering);
                }
                {
                    // The light of the place the player stands in, for the characters (and in the modern mode the
                    // doors) round them, in either mode; before the game, of the place the model stands in.
                    glm::vec3 probe_at = camera_.position;
                    if (in_game) probe_at = feet_ + glm::vec3(0.0f, 0.0f, floor_offset_ + 3.0f);
                    else if (pre_game)
                        if (auto it = pre_game_world_->spawns.find(kModelPlayerId); it != pre_game_world_->spawns.end())
                            probe_at = it->second.position + glm::vec3(0.0f, 0.0f, 3.0f);
                    lighting.probe = probe_blend_.update(ambient_probe_.sample(probe_at), dt);
                }
                if (modern) {
                    lighting.wind = render::wind_at(t, weather_look_.storm);
                    // A storm closes the distance in; under water, the water does.
                    if (under_water)
                        render::set_underwater(lighting, camera_.position, water_color);
                    else
                        render::set_haze_linear(lighting, camera_.position, haze.length,
                                                render::lightning_haze(haze.color * haze_scale, weather_look_.flash,
                                                                       weather_look_.storm));
                    render::set_screen(lighting, camera_.ao_view(width, height, lit.far_plane).near_plane, lit.far_plane,
                                       f->extent.width, f->extent.height, t);
                    render::set_weather(lighting, weather_look_);
                    const auto& quality = vk_.scene_options().quality;
                    world_detail_.update(lighting, ambient_probe_, camera_.position, quality, outdoor, dt);
                    if (quality.world_fx && in_game) {
                        world_detail_.track(0, feet_, 6.0f);
                        for (const auto& [id, s] : conn_->world().spawns) {
                            const auto p = s.display_valid ? s.display_position : s.position;
                            if (id == conn_->world().player_id || s.is_corpse || id == conn_->standing_on() ||
                                glm::distance(p, camera_.position) > 65.0f) continue;
                            world_detail_.track(id, p - glm::vec3(0, 0, s.heights.avatar_height), s.size);
                        }
                        world_detail_.write_marks(lighting);
                    }
                    // A zone floating in the sky keeps its painted sky below the horizon (render::horizon_open_below).
                    if (!(zone_ && render::horizon_open_below(zone_->name)))
                        horizon_haze = glm::vec4(glm::vec3(lighting.haze_color), 1.0f);
                    // The fog past the zone's edge: outdoors, in the open air, in the haze's colour and sun glow.
                    if (edge_fog_ && outdoor && !under_water) {
                        const glm::mat4 v = camera_.view();
                        render::ZoneFogView fog;
                        fog.camera = camera_.position;
                        fog.right = glm::vec3(v[0][0], v[1][0], v[2][0]);
                        fog.up = glm::vec3(v[0][1], v[1][1], v[2][1]);
                        fog.forward = -glm::vec3(v[0][2], v[1][2], v[2][2]);
                        fog.color = glm::vec3(lighting.haze_color);
                        fog.glow = glm::vec3(lighting.light) * (lighting.haze.w * 0.25f);
                        fog.to_sun = glm::vec3(lighting.to_light);
                        fog.time = static_cast<float>(t);
                        fog.camera_past = zone_fog_field_.distance_at(glm::vec2(camera_.position));
                        zone_fog = fog;
                    }
                }
                // The flames: the zone's, then the doors' and objects' as they stand (the modern lighting's own).
                if (zone_renderer_) zone_renderer_->set_hide_flames(modern);
                if (objects) objects->set_hide_flames(modern);
                frame_fire_list_ = {};
                if (modern) {
                    // The zone's list as it is, copied only when the doors and objects add theirs.
                    const auto& zone_list = environment_particle_density_ > 0.0f ? zone_fires_ : zone_mesh_fires_;
                    frame_fire_list_ = zone_list;
                    if (!moving_fires_.empty()) {
                        frame_fires_.assign(zone_list.begin(), zone_list.end());
                        for (const auto& fire : moving_fires_) render::add_fire_sources(fire, frame_fires_);
                        frame_fire_list_ = frame_fires_;
                    }
                }
                if (light_shadows)
                    render::apply_point_shadows(point_shadows_, vk_, zone_->lights, camera_.position,
                                                actor_renderer_.get(), lighting, objects,
                                                zone_renderer_->shadow_texture_ms());
                lap.mark("plan point shadows");
                settle_frame_.shadow_builds = point_builds.size();
                if (zone_renderer_) {
                    zone_renderer_->update_ray_light(*f, lighting);
                    zone_renderer_->set_lighting(lighting);
                    zone_renderer_->share_light_grid(*f);
                    zone_renderer_->set_depth_prepass(vk_.scene_options().depth_prepass);
                    zone_renderer_->set_lod_scale(static_cast<float>(tree_detail_) / 100.0f);
                    zone_renderer_->set_relief(relief_);
                }
                // The zone's exits for the map and its zone finder (UiHost::zone_exits), once its zone points are in.
                if (in_game && zone_ && conn_ && ui_host_.zone_exits_zone == 0 && conn_->zone_id() != 0 &&
                    !conn_->zone_points().empty()) {
                    std::vector<game::ZonePointTarget> points;
                    for (const auto& p : conn_->zone_points()) points.push_back({p.number, p.zone_id, p.x, p.y, p.z});
                    const auto zid = static_cast<std::uint32_t>(conn_->zone_id());
                    ui_host_.zone_exits.clear();
                    if (zone_renderer_ && zone_renderer_->horizon_build())
                        exit_skyline_ = std::make_unique<render::HorizonSkyline>(zone_renderer_->horizon_build()->skyline);
                    for (const auto& g :
                         game::collect_zone_exits(zone_->regions, zone_->bounds_min, zone_->bounds_max, points, zid)) {
                        if (exit_skyline_)
                            render::horizon_destination(*exit_skyline_, glm::vec2((g.lo + g.hi) * 0.5f),
                                                        game::zone_short_name(g.zone_id));
                        UiHost::ZoneExit e;
                        e.zone_id = g.zone_id;
                        for (int i = 0; i < 3; ++i) {
                            e.lo[i] = g.lo[i];
                            e.hi[i] = g.hi[i];
                        }
                        for (const auto& c : g.cells) e.cells.push_back({c.lo.x, c.lo.y, c.lo.z, c.hi.x, c.hi.y, c.hi.z});
                        ui_host_.zone_exits.push_back(std::move(e));
                    }
                    ui_host_.zone_exits_zone = zid;
                }
                frame_lighting_ = lighting;
                if (actor_renderer_) {
                    actor_renderer_->set_lighting(lighting);
                    actor_renderer_->set_time(t);
                    actor_renderer_->upload_lighting(*f);
                }
                if (world_objects_) {
                    world_objects_->set_lighting(lighting);
                    world_objects_->set_time(t); // the zone renderer's clock: flames on doors flicker in step
                }
                // Each map only when what it shows has changed: its view, the zone, the doors and objects in it, the
                // plants swaying in it (render/cover_map.h). Its layer keeps its depths meanwhile.
                const bool draw_cover = render::cover_map_stale(
                    cover_state_, covering, cover_,
                    render::cover_contents(covering ? zone_renderer_->id() : 0, vk_.shadow_generation(),
                                           covering && objects ? objects->cover_signature() : 0),
                    covering && zone_renderer_->map_moves(render::kCoverLayer));
                const bool draw_water = render::cover_map_stale(
                    water_state_, watering, cover_,
                    render::cover_contents(watering ? zone_renderer_->id() : 0, vk_.shadow_generation(), 0),
                    watering && zone_renderer_->map_moves(render::kWaterLayer));
                // The shadow layers: the sun's cascades, then the cover and water maps when they are drawn. With the worker
                // threads, every layer's draws are recorded at once, a renderer's in a lane of its own (its layers in order,
                // on one thread: render/scene_recorder.h), then each layer's rendering executes its buffers in the inline
                // order. Without them, or with display.parallel_record off, they are drawn inline as before.
                shadow_layers_.clear();
                std::size_t cascade_layers = 0;
                if (shadows)
                    for (std::uint32_t c = 0; c < render::kShadowCascades; ++c)
                        if (shadow_cascades_drawn_ & (1u << c)) {
                            shadow_layers_.push_back(c);
                            ++cascade_layers;
                        }
                if (draw_cover) shadow_layers_.push_back(render::kCoverLayer);
                if (draw_water) shadow_layers_.push_back(render::kWaterLayer);
                render::SceneRecorder& shadow_rec = *shadow_recorder_;
                if (!shadow_layers_.empty() && shadow_rec.begin_frame(*f, parallel_record_)) {
                    for (std::uint32_t layer : shadow_layers_) {
                        shadow_rec.add_target({[this] { return vk_.shadow_inheritance(); },
                                               [this, layer](VkCommandBuffer c) { vk_.set_shadow_state(c, layer); }});
                        shadow_rec.add(*f, zone_renderer_.get(),
                                       [this, layer](const render::FrameInfo& fr) { zone_renderer_->draw_shadow(fr, layer); });
                        if (layer < render::kShadowCascades && actor_renderer_)
                            shadow_rec.add(*f, actor_renderer_.get(), [this, layer](const render::FrameInfo& fr) {
                                actor_renderer_->draw_shadow(fr, layer);
                            });
                        if (world_objects_)
                            shadow_rec.add(*f, world_objects_.get(), [this, layer](const render::FrameInfo& fr) {
                                world_objects_->draw_shadow(fr, layer);
                            });
                    }
                    shadow_rec.record(*f);
                    // The capture tools' label of each timed pass (VkContext::gpu_pass), closed by its mark.
                    const bool cascades = shadows && cascade_layers > 0;
                    vk_.gpu_pass(*f, cascades ? "sun shadows" : "cover and water maps");
                    for (std::size_t i = 0; i < shadow_layers_.size(); ++i) {
                        {
                            const render::DebugLabel label(f->cmd, render::shadow_layer_label(shadow_layers_[i]));
                            vk_.begin_shadow_cascade(*f, shadow_layers_[i], true);
                            shadow_rec.execute(*f, i);
                            vk_.end_shadow_cascade(*f);
                        }
                        // Timed between the renderings (the cascades come first in shadow_layers_).
                        if (cascades && i + 1 == cascade_layers) {
                            vk_.gpu_mark(*f, "sun shadows");
                            vk_.gpu_pass(*f, "cover and water maps");
                        }
                    }
                    shadow_rec.reset();
                    lap.mark("shadow layers recorded");
                    vk_.gpu_mark(*f, "cover and water maps");
                } else {
                    vk_.gpu_pass(*f, "sun shadows");
                    if (shadows)
                        for (std::uint32_t c = 0; c < render::kShadowCascades; ++c) {
                            if (!(shadow_cascades_drawn_ & (1u << c))) continue;
                            const render::DebugLabel label(f->cmd, render::shadow_layer_label(c));
                            vk_.begin_shadow_cascade(*f, c);
                            zone_renderer_->draw_shadow(*f, c);
                            if (actor_renderer_) actor_renderer_->draw_shadow(*f, c);
                            if (world_objects_) world_objects_->draw_shadow(*f, c);
                            vk_.end_shadow_cascade(*f);
                        }
                    lap.mark("sun shadows");
                    vk_.gpu_mark(*f, "sun shadows");
                    vk_.gpu_pass(*f, "cover and water maps");
                    for (std::uint32_t layer : {render::kCoverLayer, render::kWaterLayer}) {
                        if (!(layer == render::kCoverLayer ? draw_cover : draw_water)) continue;
                        const render::DebugLabel label(f->cmd, render::shadow_layer_label(layer));
                        vk_.begin_shadow_cascade(*f, layer);
                        zone_renderer_->draw_shadow(*f, layer);
                        if (world_objects_) world_objects_->draw_shadow(*f, layer);
                        vk_.end_shadow_cascade(*f);
                    }
                    lap.mark("cover and water maps");
                    vk_.gpu_mark(*f, "cover and water maps");
                }
                cover_drawn_ = covering;
                vk_.gpu_pass(*f, "light shadows");
                if (light_shadows)
                    render::draw_point_shadows(vk_, *f, point_shadows_, zone_->lights, point_builds, *zone_renderer_,
                                               actor_renderer_.get(), objects);
                lap.mark("draw point shadows");
                vk_.gpu_mark(*f, "light shadows");
            }
        }
        vk_.gpu_pass(*f, "item previews, browser");
        for (auto& slot : previews_)
            if (slot.view) slot.view->record(*f); // the item previews' own passes (their images)
        if (web_textures_) { // the browser tabs' changes; without a browser, only the retired textures reaped
            if (browser_) web_textures_->record(*f, *browser_);
            else web_textures_->collect();
        }
        lap.mark("item preview record");
        vk_.gpu_mark(*f, "item previews, browser");
        // The sky this frame. The sky is drawn while SetFog leaves CDisplay +0x2d38 set (cleared under water, in lava
        // and with fog ending before 101).
        render::SkyFrame sky_frame{sky_hour, t, horizon_haze};
        vk_.gpu_pass(*f, "sky prepare (clouds)");
        const bool sky_drawn = scene && sky_renderer_ && (!fog_frame || fog_frame->sky);
        if (sky_drawn && modern) {
            // The open sky's daylight under this weather, for the sky and its clouds.
            render::Daylight sky_day = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
            render::apply_storm(sky_day, weather_look_.storm);
            // Not over a zone floating in the sky: its painted dome has its clouds below (render::horizon_open_below).
            sky_frame.atmosphere = !(zone_ && render::horizon_open_below(zone_->name));
            sky_frame.mirror_below = !sky_frame.atmosphere;
            if (in_game && outdoor && horizon_hills_ && !under_water && zone_renderer_ && zone_renderer_->horizon_build()) {
                sky_frame.skyline = exit_skyline_ ? exit_skyline_.get() : &zone_renderer_->horizon_build()->skyline;
                sky_frame.eye = camera_.position;
                sky_frame.haze_length = haze.length;
            }
            sky_frame.to_sun = sky_day.to_sun;
            sky_frame.to_moon = sky_day.to_moon;
            sky_frame.blood_moon = sky_day.blood_moon;
            sky_frame.aurora = opts_.aurora >= 0.0f ? opts_.aurora : sky_clock_.aurora(t);
            sky_frame.cloud_light = render::cloud_light(sky_day) + glm::vec3(weather_look_.flash);
            sky_frame.storm = weather_look_.storm;
            sky_frame.flash = weather_look_.flash;
            sky_frame.volumetric_clouds = volumetric_clouds_;
            sky_frame.to_light = sky_day.to_light;
            sky_frame.light = sky_day.light;
            sky_frame.sky_light = sky_day.sky;
            // Its volumetric clouds are marched before the scene begins (a compute pass), through the plain view.
            sky_renderer_->prepare(*f, camera_.projection(width, height, lit.far_plane), camera_.view(), sky_frame);
        }
        vk_.gpu_mark(*f, "sky prepare (clouds)"); // as the zone viewer's
        // The temporal upscaler follows the plain camera (render/temporal.h); begin_scene hands it to the scene's
        // shaders for their own motion, so it is given first.
        if (scene) vk_.set_temporal_view(camera_.view(), camera_.projection(width, height, lit.far_plane));
        // The scene's draws go into secondary command buffers recorded on the workers (SceneRecorder), or inline.
        render::SceneRecorder& rec = *scene_recorder_;
        // While it records in parallel, the laps below (frame_sections) time only the queuing ("... queued"); the
        // recording itself is in "scene record (opaque)" and "scene record".
        if (scene && modern && zone_renderer_)
            zone_renderer_->prepare_reflection(*f, render::jittered(plain_proj, vk_.projection_jitter()) * camera_.view(),
                                               camera_.position, sky_drawn ? sky_renderer_->cloud_shade() : VkDescriptorImageInfo{},
                                               actor_renderer_.get(), world_objects_ ? world_objects_->renderer() : nullptr);
        rec.begin_frame(*f, scene && parallel_record_);
        // The loading screen's backdrop is black (ui::loading_overlay's too, while the zone settles behind it).
        vk_.begin_scene(*f, screen_ == Screen::Loading ? glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                                                       : glm::vec4(under_water ? water_color
                                                                   // Under a zone floating in the sky, past its
                                                                   // painted dome: open sky, not its fog.
                                                                   : modern && zone_ && render::horizon_open_below(zone_->name)
                                                                       ? render::open_sky_below(render::daylight(sky_hour, true, moon_phase_, blood_moon_).to_sun)
                                                                       : lit.fog_color,
                                                                   1.0f));
        if (scene && modern) {
            vk_.set_ao_view(camera_.ao_view(width, height, lit.far_plane));
            // The zone's fog field, made again when the land was built anew (a new zone) or went.
            auto build = zone_renderer_ ? zone_renderer_->horizon_build() : nullptr;
            if (build != zone_fog_build_) {
                zone_fog_build_ = build;
                zone_fog_field_ = build ? render::zone_fog_field(build->field) : render::ZoneFogField{};
                vk_.set_zone_fog_field(zone_fog_field_);
            }
            if (zone_fog) vk_.set_zone_fog(*zone_fog);
            // The colour grade: the time of day, the weather and the zone's fog hue (render/atmosphere.h).
            render::Daylight day = render::daylight(sky_hour, outdoor, moon_phase_, blood_moon_);
            const auto g = render::color_grade(day, outdoor, render::linear_color(view_.fog_color), weather_look_.storm);
            vk_.set_color_grade(world_detail_.grade(glm::vec4(g.tint, g.saturation),
                                                     render::linear_color(view_.fog_color)));
        }
        // God rays from the sun, in the open under a sky (not under water or a storm's cover).
        if (scene && modern && outdoor && (!fog_frame || fog_frame->sky)) {
            render::Daylight sun = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
            render::apply_storm(sun, weather_look_.storm);
            glm::mat4 vp = camera_.projection(width, height, lit.far_plane) * camera_.view();
            render::SunShafts shafts = render::sun_shafts_for(vp, sun.to_sun, sun.light * 0.35f);
            shafts.strength *= 1.0f - weather_look_.storm;
            vk_.set_sun_shafts(shafts);
        }
        if (scene) {
            // The view as picking, the name plates and the map overlay take it; the scene is drawn through it moved by
            // the temporal upscaler's jitter (none without it), which follows the plain one (render/temporal.h).
            glm::mat4 proj = render::jittered(plain_proj, vk_.projection_jitter());
            glm::mat4 vp = proj * camera_.view();
            // Each draw is a job of the scene recorder, in a lane by what it touches (render/scene_recorder.h): a
            // renderer's own draws in its lane; the characters, the spawn boxes and the markers, which ask the
            // character renderer's caches, in one. Nothing they read changes before rec.flush.
            static const char kActorsLane = 0;
            const void* const actors_lane = &kActorsLane;
            // The GPU passes' marks (VkContext::gpu_mark) in the scene. Recorded on the workers, the scene's rendering
            // holds nothing but the secondary buffers' execution, so each mark is a timestamp in a buffer of its own.
            static const char kGpuMarkLane = 0;
            const auto scene_mark = [&](const render::FrameInfo& fr, const char* name) {
                if (!rec.active()) {
                    vk_.gpu_mark(fr, name);
                    return;
                }
                // Recorded on the workers: the mark is a job of its own, run between the jobs queued before and after
                // it (each job is a secondary buffer, executed in order). The jobs queued since the last mark carry
                // its name as their label, inside their own buffers.
                rec.label(name);
                const int query = vk_.reserve_gpu_mark(fr, name);
                if (query >= 0)
                    rec.add(fr, &kGpuMarkLane, [this, query](const render::FrameInfo& r) { vk_.write_gpu_mark(r.cmd, query); });
                rec.label(nullptr);
            };
            // The label of the pass a scene_mark ends, opened where it begins; recorded on the workers, the jobs are
            // labelled at the mark instead.
            const auto scene_pass = [&](const render::FrameInfo& fr, const char* name) {
                if (!rec.active()) vk_.gpu_pass(fr, name);
            };
            // The land round an outdoor zone (render/horizon.h), under an open sky or none (not the planes' and
            // Luclin's painted skies). Set before the first draw is queued: a queued draw runs at rec.flush and reads
            // the zone renderer's state then.
            const bool distant = in_game && modern && outdoor && horizon_hills_ &&
                                 (!sky_renderer_ || sky_renderer_->has_atmosphere());
            if (zone_renderer_) zone_renderer_->set_distant(distant);
            if (flora_renderer_) flora_renderer_->set_distant(distant);
            const auto draw_background = [&] {
                scene_pass(*f, "sky");
                if (sky_drawn)
                    rec.add(*f, sky_renderer_.get(), [&](const render::FrameInfo& fr) {
                        sky_renderer_->draw(fr, proj, camera_.view(), sky_frame);
                    });
                // Where no sky is drawn, the modern haze; under water, the water.
                if (zone_renderer_ && (under_water || (modern && !sky_drawn)))
                    rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) { zone_renderer_->draw_backdrop(fr, vp); });
                lap.mark(rec.active() ? "sky queued" : "sky");
                scene_mark(*f, "sky");
            };
            // The modern water reads the opaque world: the zone's other draws wait for VkContext::begin_translucent.
            const render::ZonePhase first = modern ? render::ZonePhase::Opaque : render::ZonePhase::All;
            const bool prepass = modern && vk_.scene_options().depth_prepass;
            // Classic draws all zone parts together; WLD details can blend over uncovered samples. Under such details
            // the background follows the pre-pass where it ran (ZoneRenderer::background_after_prepass), else first.
            const bool blends_background = zone_renderer_ && zone_renderer_->opaque_blends_background();
            const bool background_after_prepass =
                prepass && zone_renderer_ && zone_renderer_->background_after_prepass();
            const bool background_first = !modern || (blends_background && !background_after_prepass);
            if (background_first) draw_background();
            const bool world_decals = world_decal_renderer_ && automation_ && !automation_->world_decals().empty();
            const bool silhouette = actor_renderer_ && in_game && iso() && iso_silhouette_;
            // Over the depth pre-pass the zone is coloured after the opaque objects, characters and spawn boxes:
            // where they cover it, its equal test fails and it is not shaded (ZoneRenderer::colour_after_opaque). Not
            // with the world decals or the isometric silhouette, which draw on the zone's colour before the characters.
            const bool zone_late = prepass && zone_renderer_ && zone_renderer_->colour_after_opaque() &&
                                   !world_decals && !silhouette;
            const auto draw_zone_colour = [&] {
                // The zone's light first where it has a pass of its own (display.zone_light): it splits the scene's
                // rendering, so what is queued is recorded first, and the pre-pass has run.
                if (zone_renderer_ && zone_renderer_->light_pass_ready(vp)) {
                    rec.flush(*f);
                    zone_renderer_->draw_light(*f, vp, camera_.position, lit, t);
                }
                scene_pass(*f, "zone");
                if (zone_renderer_)
                    rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                        zone_renderer_->draw(fr, vp, camera_.position, lit, t, first);
                    });
                lap.mark(rec.active() ? "zone queued" : "zone draw");
                scene_mark(*f, "zone");
            };
            if (zone_renderer_)
            {
                scene_pass(*f, "zone depth prepass");
                if (prepass)
                    rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                        zone_renderer_->draw_depth(fr, vp, camera_.position, lit, t);
                    });
                scene_mark(*f, "zone depth prepass");
                if (prepass && zone_renderer_->gpu_visibility()) {
                    rec.flush(*f);
                    zone_renderer_->cull_opaque(*f);
                }
            }
            if (background_after_prepass) draw_background();
            if (!zone_late) draw_zone_colour();
            // Keep the sky in the opaque water copy. The objects' glass and glows
            // wait for the opaque actors and grass, like translucent actor parts.
            if (!background_first && !background_after_prepass) draw_background();
            scene_pass(*f, "objects");
            if (world_objects_ && world_objects_->has_instances()) {
                world_objects_->set_brightness(brightness);
                rec.add(*f, world_objects_.get(), [&](const render::FrameInfo& fr) {
                    world_objects_->draw(fr, vp, camera_.position, lit, render::ObjectPhase::Opaque);
                });
            }
            lap.mark(rec.active() ? "objects queued" : "objects draw");
            scene_mark(*f, "objects");
            const bool world_triangles = in_game && record_world_geometry(vp);
            const bool rings = in_game && ui_.visible() && target_ring_renderer_ &&
                               (target_rings_shown() || iso_marker_shown() || (iso() && iso_hover_.shown));
            // Copy opaque world depth before characters or particles can become decal receivers.
            if (world_decals || rings) {
                rec.flush(*f);
                if (vk_.begin_depth_projectors(*f) && world_decals)
                    rec.add(*f, world_decal_renderer_.get(), [&](const render::FrameInfo& fr) {
                        const auto& decals = automation_->world_decals();
                        for (std::size_t i = 0; i < decals.size(); ++i)
                            if (world_decal_renderer_->draw(fr, vp, decals[i].value, i)) world_decals_recorded_.push_back(i);
                    });
            }
            if (flora_renderer_ && grass_) {
                flora_renderer_->set_reach(flora_reach_);
                flora_renderer_->set_density(static_cast<float>(grass_density_) / 100.0f);
                // The grass bends away from the spawns standing in it (Hailstone's own): the nearest to the camera
                // (in the isometric camera, which stands far off, to the player) within 150 units, by their feet,
                // round them by their size.
                auto& near = flora_near_;
                near.clear();
                const glm::vec3 near_to = iso() ? feet_ : camera_.position;
                if (in_game)
                    for (const auto& [id, s] : conn_->world().spawns) {
                        const glm::vec3 at = s.display_valid ? s.display_position : s.position;
                        const glm::vec2 off = glm::vec2(at) - glm::vec2(near_to);
                        if (!(glm::dot(off, off) <= 150.0f * 150.0f)) continue;
                        const glm::vec3 feet = at - glm::vec3(0.0f, 0.0f, s.heights.avatar_height);
                        near.emplace_back(glm::length(off), glm::vec4(feet, std::clamp(s.size * 0.7f, 3.0f, 12.0f)));
                    }
                // The nearest kMaxPushers, nearest first.
                const auto take = std::min(near.size(), render::FloraRenderer::kMaxPushers);
                const auto nearer = [](const auto& a, const auto& b) { return a.first < b.first; };
                std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(take), near.end(), nearer);
                flora_pushers_.clear();
                for (std::size_t i = 0; i < take; ++i) flora_pushers_.push_back(near[i].second);
                flora_renderer_->set_pushers(flora_pushers_);
            }
            scene_pass(*f, "actors");
            const std::unordered_set<std::uint32_t>* modelled = nullptr;
            // The isometric camera's silhouette of the player (and its mount), where the zone or an object still
            // hides them: before the characters, which cover it where the player is in sight.
            if (actor_renderer_ && in_game && iso() && iso_silhouette_)
                if (const game::Spawn* me = conn_->world().player()) {
                    const std::array<std::uint32_t, 2> ids{me->id, me->mount_id};
                    const std::size_t count = me->mount_id ? 2u : 1u;
                    rec.add(*f, actors_lane, [&, ids, count](const render::FrameInfo& fr) {
                        actor_renderer_->draw_silhouette(fr, vp, camera_.position,
                                                         std::span<const std::uint32_t>(ids.data(), count),
                                                         glm::vec4(0.55f, 0.75f, 1.0f, 0.55f));
                    });
                }
            // The characters' blended and additive parts wait for the grass (below): they write no depth, so grass
            // drawn after them would cover them. The spawn boxes take the set the characters drew (same lane, after).
            if (actor_renderer_)
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    modelled = &actor_renderer_->draw_prepared(fr, vp, camera_.position, lit, render::ActorPhase::Opaque);
                });
            lap.mark(rec.active() ? "actors queued" : "actors draw");
            scene_mark(*f, "actors");
            scene_pass(*f, "spawns");
            if (in_game) {
                const auto hidden = hidden_spawn();
                rec.add(*f, actors_lane, [&, hidden](const render::FrameInfo& fr) {
                    spawn_renderer_->draw(fr, vp, camera_.position, lit, conn_->world(), hidden, modelled);
                });
            }
            lap.mark(rec.active() ? "spawns queued" : "spawns draw");
            scene_mark(*f, "spawns");
            if (zone_late) draw_zone_colour();
            // Project onto the world snapshot, testing against the live depth including actors and spawn boxes.
            // Water and particles need their own, later snapshot. Blended character parts then cover the ring.
            if (rings) {
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    draw_target_ring(fr, vp, lit.far_plane, modern, t);
                });
            } else if (in_game && ui_.visible()) {
                ring_target_ = 0;
                ring_last_seconds_ = t;
            }
            if (modern) {
                rec.flush(*f); // the opaque world, before its copies are taken
                lap.mark("scene record (opaque)");
                vk_.begin_translucent(*f, zone_renderer_ && zone_renderer_->water_in_view(vp));
            }
            scene_pass(*f, "depth copy, flora");
            if (flora_renderer_ && grass_)
                rec.add(*f, flora_renderer_.get(), [&](const render::FrameInfo& fr) {
                    flora_renderer_->draw(fr, vp, camera_.position, t, frame_lighting_, modern);
                });
            lap.mark(rec.active() ? "flora queued" : "flora draw");
            scene_mark(*f, "depth copy, flora");
            scene_pass(*f, "translucent, weather, particles");
            if (world_objects_)
                rec.add(*f, world_objects_.get(), [&](const render::FrameInfo& fr) {
                    world_objects_->draw(fr, vp, camera_.position, lit, render::ObjectPhase::Translucent);
                });
            if (actor_renderer_)
                rec.add(*f, actors_lane, [&](const render::FrameInfo& fr) {
                    actor_renderer_->draw_prepared(fr, vp, camera_.position, lit, render::ActorPhase::Translucent);
                });
            if (modern && zone_renderer_)
                rec.add(*f, zone_renderer_.get(), [&](const render::FrameInfo& fr) {
                    zone_renderer_->draw(fr, vp, camera_.position, lit, t, render::ZonePhase::Translucent);
                });
            // A plugin's world geometry: its hooks here, on the client's thread; its batches in a lane of their own,
            // their outcome reported after rec.flush (record_world_geometry, report_world_geometry).
            const bool spline_lines = in_game && world_geometry_renderer_ && conn_ && !conn_->spline_lines().empty();
            if (world_triangles || spline_lines)
                rec.add(*f, world_geometry_renderer_.get(), [&](const render::FrameInfo& fr) {
                    if (world_triangles) record_world_geometry_batches(fr, vp);
                    if (spline_lines) record_spline_lines(fr, vp);
                });
            // Rain or snow: the precipitation manager's particles. The original draws them in every zone type,
            // with or without a sky (CRender's scene, 0x10097420).
            if (weather_renderer_ && in_game && !weather_.particles().active().empty()) {
                const float pixel = 2.0f / (static_cast<float>(std::max(1, width)) * proj[0][0]);
                rec.add(*f, weather_renderer_.get(), [&, pixel](const render::FrameInfo& fr) {
                    weather_renderer_->draw(fr, vp, camera_.position, camera_.forward(), pixel, weather_.particles(),
                                            1.0f + weather_look_.flash,
                                            modern ? render::kModernPrecipitation : render::kClassicPrecipitation);
                });
            }
            // The modern particles read the depth copy (after begin_translucent above) and the frame's lighting.
            const render::SceneLighting* particle_lighting = modern ? &frame_lighting_ : nullptr;
            if (zone_particles_)
                rec.add(*f, zone_particles_.get(), [&](const render::FrameInfo& fr) {
                    zone_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f, !modern,
                                          particle_lighting);
                });
            if (switch_particles_ && in_game)
                rec.add(*f, switch_particles_.get(), [&](const render::FrameInfo& fr) {
                    switch_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                            particle_lighting);
                });
            if (modern && fire_renderer_)
                rec.add(*f, fire_renderer_.get(), [&](const render::FrameInfo& fr) {
                    fire_renderer_->draw(fr, vp, camera_.position, t, frame_fire_list_, frame_lighting_,
                                         std::min(lit.far_plane, 1500.0f), render::kParticleGlow);
                });
            if (modern && spell_bolts_ && in_game)
                rec.add(*f, spell_bolts_.get(), [&](const render::FrameInfo& fr) {
                    spell_bolts_->draw(fr, vp, camera_.position, t, frame_lighting_, render::kParticleGlow);
                });
            if (actor_emitters_ && scene)
                rec.add(*f, actor_emitters_.get(), [&](const render::FrameInfo& fr) {
                    actor_emitters_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                          particle_lighting);
                });
            if (actor_glows_ && scene)
                rec.add(*f, actor_glows_.get(), [&](const render::FrameInfo& fr) {
                    actor_glows_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                       particle_lighting);
                });
            if (spell_particles_ && in_game)
                rec.add(*f, spell_particles_.get(), [&](const render::FrameInfo& fr) {
                    spell_particles_->draw(fr, vp, camera_.view(), modern ? render::kParticleGlow : 1.0f,
                                           particle_lighting);
                });
            lap.mark(rec.active() ? "translucent, weather, particles queued" : "translucent, weather, particles");
            scene_mark(*f, "translucent, weather, particles");
            rec.flush(*f); // before the name plates read the characters' poses, and before the scene ends
            report_world_geometry();
            lap.mark("scene record");
            if (in_game) { // character select draws no target, names or picking
                if (ui_.visible()) {
                    if (nav_ && nav_->overlay())
                        nav_->draw_overlay(ui_.world_draw_list(), plain_vp,
                                           glm::vec4(view_area_.x, view_area_.y, view_area_.w, view_area_.h));
                    draw_nameplates(*f, plain_vp, vp, f->extent, lit.far_plane, dt, t);
                    lap.mark("nameplates");
                    if (!chat_bubbles_.empty()) draw_chat_bubbles(plain_vp, now);
                    draw_text_overlay();
                    draw_resume_banner();
                    lap.mark("text overlay");
                }
                // The camera as CCamera::GetScreenRay reads it, in the 3D view's window (mouse) coordinates. Picking
                // and its line of sight keep the true camera: the frame's shake is only in the image.
                camera_.position = unshaken_camera;
                auto fov = game::camera_fov(camera_.view_fov_units(), static_cast<int>(f->extent.width), static_cast<int>(f->extent.height));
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
        }
        // Whatever the scene's branches did, the frame ends on the true camera (also when no picking ran above).
        camera_.position = unshaken_camera;
        lap.mark("scene other");
        if (draw_hud && in_game && ui_.visible()) draw_nameplate_personal(ui_host_);
        const auto ui_record_start = opts_.bench_frames ? Clock::now() : Clock::time_point{};
        ui_.render(*f, cached_hud);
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
        hud_sample.reused = cached_hud && !draw_hud && vk_.hud_cache_valid();
        hud_sample.reason = frame_reason;
        hud_meter_.add(hud_sample, now);
        if (draw_hud) {
            last_hud_paint = now;
            previous_paint = cached_hud ? frame_reason : HudPaintReason::FreeRunning;
        }
        if (cached_hud && draw_hud && vk_.hud_cache_valid()) hud_schedule.painted(now, ui_refresh_fps_);
        if (opts_.bench_frames) {
            bench_ui_frame.repaint = draw_hud && ui_.visible();
            bench_ui_frame.reused = cached_hud && !draw_hud && vk_.hud_cache_valid();
            bench_ui_frame.record_ms =
                std::chrono::duration<double, std::milli>(Clock::now() - ui_record_start).count();
        }
        lap.mark("ImGui render");
        perf_ui_.mark(FramePhase::Record);
        try {
            const auto outcome = vk_.end_frame(*f);
            if (in_game && automation_) automation_->world_finish(outcome.submitted, outcome.presented);
            perf_ui_.set_outcome(outcome);
        } catch (...) {
            retire_world_geometry();
            throw;
        }
        perf_ui_.mark(FramePhase::Present);
        settle_frame_.scene = in_game;
        update_zone_settle();
    } catch (const render::DeviceLost& error) {
        // Failures during the rebuild, including exhaustion of the retry limit, must propagate.
        if (recovering) throw;
        vk_.note_device_lost(error.what());
        retire_world_geometry();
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
    vk_.wait_idle();
    audio_.reset();
    core::file_writer().flush(); // the last saves are on the disk before the window goes
    return 0;
}

void ClientApp::poll_debug_animtrace() {
    if (!debug_animtrace_) return;
    DebugAnimTrace& t = *debug_animtrace_;
    // Out of the zone (zoning, camped, disconnected) there is nothing to trace: stopped, not left logging until it
    // times out.
    if (!conn_ || !actor_renderer_ || screen_ != Screen::InGame) {
        log::info("[debug_animtrace] {}: stopped on leaving the zone after {} lines", t.who, t.lines);
        if (conn_) conn_->ui_message("[debug_animtrace] Stopped: left the zone.");
        debug_animtrace_.reset();
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const std::string line = actor_renderer_->trace_animation(t.id);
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
    if (!actor_renderer_->current_render_transform(id, vk_.frames_begun(), transform))
        return actor_renderer_->pending_render_transform(id, vk_.frames_begun()) ? HAILSTONE_WORLD_DEFERRED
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
    if (!world_geometry_scene_current() || !world_geometry_renderer_ || !vk_.frames_begun()) {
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
    context.frame = vk_.frames_begun();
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

void ClientApp::update_scene_particles(float dt, bool in_game, bool pre_game, const glm::vec3& eye) {
    update_particle_set(in_game); // Hailstone: the particle set that follows the player's grouping
    if (actor_emitters_ && actor_renderer_ && ((in_game && conn_) || pre_game)) {
        actor_emitter_list_.clear();
        const auto& world = pre_game ? *pre_game_world_ : conn_->world();
        const auto* actors = actor_renderer_.get();
        // Widen model bounds to keep particles in view beyond the actor. Missiles and objects always emit.
        constexpr float kEmitterViewMargin = 30.0f;
        const bool hold = particle_offscreen_hold_ && emitter_view_proj_.has_value();
        const render::Frustum frustum = render::frustum_from(hold ? *emitter_view_proj_ : glm::mat4(1.0f));
        const bool classic_reach = lighting_mode_ != render::LightingMode::Modern;
        const glm::vec3 ahead = camera_.forward();
        auto in_view = [&](std::uint32_t id) {
            glm::vec3 center;
            float radius = 0.0f;
            if (!hold || !actors->spawn_bounds(id, center, radius)) return true;
            radius += kEmitterViewMargin;
            if (!render::box_in_frustum(frustum, render::sphere_box(center, radius))) return false;
            return !classic_reach || glm::dot(center - eye, ahead) - radius <= 500.0f;
        };
        actor_glow_list_.clear();
        for (const auto& [id, spawn] : world.spawns) {
            const auto* hands = actors->hand_pose(id);
            const auto* mesh = hands ? hands->mesh : actors->drawn_mesh(id);
            if (!mesh || (mesh->emitters.empty() && mesh->glows.empty())) continue;
            ActorEmitters::Actor actor{id, mesh, hands ? actors->standing(*hands) : actors->drawn_standing(id),
                                       hands ? 1.0f : actors->drawn_alpha(id), hands || in_view(id),
                                       spawn.particle_radius, spawn.incarnation, hands != nullptr};
            if (!mesh->emitters.empty()) actor_emitter_list_.push_back(actor);
            if (!mesh->glows.empty()) actor_glow_list_.push_back(actor);
        }

        const WorldObjects* objects = in_game ? world_objects_.get() : nullptr;
        if (objects) {
            for (const auto& m : objects->missile_actors()) actor_emitter_list_.push_back({m.id, m.emitters});
            for (const auto& o : objects->object_actors()) actor_emitter_list_.push_back({o.id, o.emitters});
        }
        ActorEmitters::BoneWorld bones = [actors, objects](std::uint32_t id, int bone, glm::mat4& w) {
            if (id & WorldObjects::kMissileActorBit) return objects && bone == 0 && objects->missile_transform(id, w);
            if (id & WorldObjects::kObjectActorBit) return objects && bone == 0 && objects->object_transform(id, w);
            return actors->effect_bone(id, bone, w);
        };
        if (in_game && conn_) update_level_effects(*conn_);
        actor_emitters_->update(dt, actor_emitter_list_, bones, eye,
                                [actors](std::uint32_t id, std::string_view code, float& time) {
                                    if (auto* hands = actors->hand_pose(id)) return actors->playing(*hands, code, time);
                                    return actors->drawn_playing(id, code, time);
                                });
        actor_emitters_->simulate_async(dt, bones);
        if (actor_glows_) {
            actor_glows_->set_view(camera_.view());
            actor_glows_->update(dt, actor_glow_list_, bones,
                                 [actors](std::uint32_t id, const assets::AnimationClip*& clip, float& time,
                                          bool& loop, float& scale, std::optional<assets::SequenceBlend>& from) {
                                     return actors->drawn_clip(id, clip, time, loop, scale, from);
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
        if (vk_.scene_options().quality.world_fx && lighting_mode_ == render::LightingMode::Modern) {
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
        update_guide();
        spell_particles_->set_guide_line(guide_.line(), guide_.direction_only());
        spell_particles_->set_paths_visible(ui_.visible());
        spell_particles_->set_find_trail_style(find_trail_style_);
        spell_particles_->set_view(camera_.view());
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
    if (!actor_emitters_ || !actor_renderer_ || !spell_particles_) return;
    const render::ActorRenderer* actors = actor_renderer_.get();
    SpellParticles* points = spell_particles_.get();
    // Set again only when what they reach is made again (a zone's load), not every frame.
    if (level_effects_wired_ != std::tuple{actor_emitters_.get(), actors, points}) {
        level_effects_wired_ = {actor_emitters_.get(), actors, points};
        actor_emitters_->set_point_world([actors, points](std::uint32_t id, int point, glm::mat4& world) {
            const auto m = points->spell_point_world(*actors, id, point);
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
        auto app = std::make_unique<client_internal::ClientApp>(options);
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
