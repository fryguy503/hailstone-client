#pragma once

// The playable client's internals, shared by the client_app*.cpp files: the ClientApp class
// and its collision world. Only those files include it.

#include <format>
#include <future>
#include <exception>

#include "app/overlay_sight.h"
#include "app/chat_channel.h"
#include "app/client_restart.h"
#include "app/updater.h"
#include "app/frame_pace.h"
#include "app/stream_options.h"
#include "app/stream_session.h"
#include "platform/stream_window.h"
#include "app/config_save_debounce.h"
#include "app/debug_hide.h"
#include "assets/animation_packs.h"
#include "app/debug_m2_creature.h"
#include "app/debug_m2_item.h"
#include "app/debug_m2_spell.h"
#include "game/breath.h"
#include "game/effect_hooks.h"
#include "app/device_loss.h"
#include "app/graphics_apply.h"
#include "app/group_indicator_options.h"
#include "app/hud_refresh.h"
#include "platform/input_swallow.h"
#include "platform/process.h"
#include "core/ascii_case.h"
#include "core/step_clock.h"
#include "core/worker_pool.h"
#include "render/scene_recorder.h"
#include "app/addon_manager.h"
#include "app/addon_requirements.h"
#include "app/addon_upscaler_policy.h"
#include "app/addon_suggest.h"
#include "app/server_finder.h"
#include "app/ability_bulk.h"
#include "app/window_icon.h"
#include "app/box_copies.h"
#include "app/box_options.h"
#include "app/box_remote_draw.h"
#include "app/box_remote_input.h"
#include "app/box_frame_cost.h"
#include "app/box_launcher.h"
#include "app/box_view.h"
#include "app/window_desc.h"
#include "app/automation.h"
#include "app/progress_ui.h"
#include "app/market_ui.h"
#include "app/client_app.h"
#include "app/chat_bubble_feed.h"
#include "app/chat_bubble_renderer.h"
#include "app/camp_prompt.h"
#include "app/close_camp.h"
#include "app/login_token_session.h"
#include "app/input_script.h"
#include "app/ui_refresh_option.h"
#include "app/zone_settle.h"
#include "app/server_links.h"
#include "app/world_geometry_queries.h"
#include "render/world_geometry_renderer.h"
#include "render/world_decal_renderer.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <unordered_set>
#include <utility>
#include <variant>

#include <SDL3/SDL_filesystem.h>
#include <imgui.h>
#include <imgui_internal.h> // /debug_hudstats: the windows' names

#include "app/character_import_ui.h"
#include "app/settings_profile_session.h"
#include "core/file_writer.h"
#include "core/character_import_source.h"
#include "game/character_import.h"

#include "assets/actor_model_hooks.h"
#include "assets/character.h"
#include "assets/item_model_hooks.h"
#include "assets/models_ahead.h"
#include "assets/sky.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/character_files.h"
#include "core/config.h"
#include "core/game_dir.h"
#include "core/shared_file_cache.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/server_profile.h"
#include "core/wipe.h"
#include "app/nameplate_layer.h"
#include "app/nameplate_manager_render.h"
#include "app/nameplate_manager_personal.h"
#include "app/nameplate_input.h"
#include "app/spawn_pick.h"
#include "game/nameplate_overlap.h"
#include "game/sky_colours.h"
#include "game/option_commands.h"
#include "game/particle_sets.h"
#include "ui/font_faces.h"
#include "game/boats.h"
#include "game/npc_collision.h"
#include "game/clicks.h"
#include "game/mouse_look.h"
#include "game/collision.h"
#include "game/zone_ladders.h"
#include "game/combat.h"
#include "game/accessibility.h"
#include "game/chat_speech.h"
#include "platform/chat_speech.h"
#include "game/qol_options.h"
#include "game/picking.h"
#include "game/zoning.h"
#include "game/mechanics/character.h"
#include "game/chat_input.h"
#include "game/targeting.h"
#include "game/target_indicator.h"
#include "game/trade_rules.h"
#include "game/sky_clock.h"
#include "game/coords.h"
#include "game/distance.h"
#include "game/follow.h"
#include "game/race_models.h"
#include "game/char_create_look.h"
#include "game/cameras.h"
#include "game/iso_camera.h"
#include "game/iso_occlusion.h"
#include "game/char_select_camera.h"
#include "game/eq_names.h"
#include "game/mechanics/character.h"
#include "game/scaled_ambient.h"
#include "game/light_list.h"
#include "app/grass_tweaks.h"
#include "app/light_tweaks.h"
#include "render/scene_lighting.h"
#include "game/scene_fog.h"
#include "game/scene_light.h"
#include "game/view_distance.h"
#include "game/zone_lines.h"
#include "game/zone_names.h"
#include "game/mechanics/touching_switch.h"
#include "net/game_connection.h"
#include "net/login.h"
#include "platform/child_processes.h"
#include "platform/credentials.h"
#include "platform/paths.h"
#include "platform/thread_name.h"
#include "platform/window.h"
#include "render/ambient_probe.h"
#include "render/atmosphere.h"
#include "render/camera.h"
#include "render/camera_fade.h"
#include "render/cover_map.h"
#include "render/fire_renderer.h"
#include "render/flora_renderer.h"
#include "render/head_look.h"
#include "render/target_ring_renderer.h"
#include "render/lamp_shadow_plan.h"
#include "render/point_shadow_pass.h"
#include "render/sun_shadow_pass.h"
#include "render/actor_renderer.h"
#include "render/sky_renderer.h"
#include "render/smaa.h"
#include "render/spawn_renderer.h"
#include "render/display.h"
#include "render/scene_bindings.h"
#include "render/portable_effects.h"
#include "render/portable_particle_frame.h"
#include "render/portable_flora.h"
#include "render/portable_fx.h"
#include "render/portable_horizon.h"
#include "render/portable_zone.h"
#include "render/portable_sky.h"
#include "core/frame_sections.h"
#include "render/portable_weather.h"
#include "render/portable_actors.h"
#include "render/weather_renderer.h"
#include "render/zone_renderer.h"
#include "app/movement_test.h"
#include "app/player_movement.h"
#include "app/player_step.h"
#include "app/play_stage.h"
#include "app/spell_ui.h"
#include "app/item_ui.h"
#include "app/item_preview_view.h"
#include "app/perf_gather.h"
#include "app/perf_ui.h"
#include "app/shared_memory_options.h"
#include "app/stats_ui.h"
#include "app/actions_ui.h"
#include "app/world_objects.h"
#include "app/zone_move_world.h"
#include "app/group_ui.h"
#include "app/soulmark_ui.h"
#include "app/staff_petition_window.h"
#include "app/social_ui.h"
#include "app/sound_events.h"
#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "app/drawn_actors.h"
#include "app/spell_bolts.h"
#include "app/spell_particles.h"
#include "app/zone_particles.h"
#include "app/zone_ahead.h"
#include "app/login_scene.h"
#include "app/login_startup.h"
#include "app/login_scene_reach.h"
#include "app/character_look_model.h"
#include "game/login_scene_camera.h"
#include "app/zone_prepare.h"
#include "app/night_life.h"
#include "app/switch_particles.h"
#include "audio/audio_system.h"
#include "audio/listener.h"
#include "game/server_ext.h"
#include "game/spawn_heights.h"
#include "game/tracking.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"
#include "ui/ui_packs.h"
#include "ui/texture_ids.h"
#include "ui/ui_textures.h"
#include "app/lua_ui.h"
#include "app/gamepad.h"
#include "game/hotbuttons.h"
#include "game/option_commands.h"

#include <bit>
#include <lua.hpp>
#include "ui/cursor_locator.h"
#include "ui/imgui_layer.h"
#include "ui/lua/window_replay.h"
#include "core/web_url.h"
#include "ui/web_textures.h"
#include "web/browser_host.h"
#include "app/web_service.h"
#include "app/guide_path.h"
#include "app/navigator.h"
#include "app/navigator_env.h"
#include "ui/asset_picker.h"
#include "core/mq_login_db.h"
#include "platform/file_dialog.h"
#include "core/asset_folder_choice.h"
#include "mq/chat_text_filter.h"
#include "mq/popup.h"
#include "mq/typed_escapes.h"
#include "app/player_commands.h"
#include "app/ping_control.h"

namespace hailstone::app {

namespace client_internal {

using Clock = std::chrono::steady_clock;

// Movement itself is the original's (app/player_movement.h,
// game/mechanics/movement.h); app/zone_move_world.h is the collision probes around it.
constexpr float kMaxCameraDistance = 60.0f;
// Hailstone: the Graphics options' Max Camera Zoom (display.max_camera_distance) has the NMS /fov's range.
constexpr int kMinCameraZoomSetting = 10;
constexpr int kMaxCameraZoomSetting = 150;


// The window and device both need the saved settings before the first frame.
inline Config startup_config(const std::filesystem::path& path) {
    Config c;
    c.load(path);
    return c;
}

// The UI scale: --ui-scale, else hailstone.ini ui.scale (percent; 0 or none: the display's own scale).
inline float ui_scale_setting(const ClientOptions& o, const Config& c) {
    if (o.ui_scale > 0.0f) return o.ui_scale;
    int percent = c.get_int("ui.scale", 0);
    return percent > 0 ? static_cast<float>(std::clamp(percent, 50, 300)) / 100.0f : 0.0f;
}

// The upscaler provider is loaded before the Vulkan instance takes its requirements.
// Read --upscaler here without applying run overrides to the saved config before first-start detection.
inline std::string start_upscaler_setting(const ClientOptions& o, const Config& c) {
    auto setting = c.get_string("display.upscaler", "off");
    for (const auto& [key, value] : o.display_settings)
        if (key == "display.upscaler") setting = value;
    // An upscaler the player switched off starts as the renderer's fallback for a missing one (app/addon_upscaler_policy.h).
    return upscaler_setting_when_on(setting, addon_switches(platform::data_dir(), read_installed_addons(platform::data_dir())));
}

enum class Screen { Login, Servers, Characters, Create, Loading, InGame };

class ClientApp {
public:
    // Sparse lifecycle snapshots, at debug level (`summary`: info, the one line per zone-in). Heap allocation bytes
    // and RSS overlap on shared-memory GPUs.
    void log_memory(std::string_view phase, bool summary = false) const {
        const log::Level level = summary ? log::Level::Info : log::Level::Debug;
        if (!log::enabled(level)) return;
        constexpr double mib = 1024.0 * 1024.0;
        auto line = [&](std::string text) {
            if (summary) log::info("{}", text);
            else log::debug("{}", text);
        };
        if (auto rss = platform::resident_memory())
            line(std::format("memory checkpoint: {}: resident {:.2f} MiB", phase, double(*rss) / mib));
        if (auto commit = platform::private_commit_memory())
            line(std::format("memory checkpoint: {}: private commit {:.2f} MiB", phase, double(*commit) / mib));
        if (display_.portable()) return;
        const auto heaps = display_.heap_use();
        for (std::size_t i = 0; i < heaps.size(); ++i)
            line(std::format("memory GPU: {}: heap {} ({}), allocation bytes {:.2f} MiB, {} allocations", phase, i,
                             heaps[i].device_local ? "device-local" : "host", double(heaps[i].allocated) / mib,
                             heaps[i].allocations));
    }

    // The Lua UI goes first: its state's finalizers may still reach what the hs.* functions hold (ui_host_, ui_api_,
    // the views), which members declared after it would already have destroyed. Plugins and scripts stop here too, as
    // run() stops them on a clean exit: when run() throws (a lost device), their ShutdownPlugin and the "[Plugin] ...
    // unloaded" line would otherwise come from ~Automation, after conn_ and the rest declared later are gone.
    ~ClientApp() {
        try {
            flush_config(); // a run() that threw (a lost device) still keeps the last Options change
        } catch (...) {
        }
        login_scene_prep_.wait_ended();
        retire_world_geometry();
        if (automation_) automation_->shutdown();
        lua_ui_.reset();
        // The saves handed to the file thread so far are out (it keeps running for the members' own last saves and
        // ends, draining, at exit: core/file_writer.h).
        core::file_writer().flush();
    }
    ClientApp(const ClientApp&) = delete;
    ClientApp& operator=(const ClientApp&) = delete;
    ui::ImGuiLayer make_ui(const ClientOptions& options) {
        ui::ImGuiLayerDesc desc{.scale_override = ui_scale_setting(options, config_),
                                .ini_path = platform::imgui_ini(),
                                .bundled_fonts_dir = platform::fonts_dir()};
        return display_.bind([&](auto& device) { return ui::ImGuiLayer(window_, device, desc); });
    }

    explicit ClientApp(ClientOptions& options)
        : opts_(options), config_path_(default_config_path()), config_(startup_config(config_path_)),
          device_options_{.ray_light = config_.get_bool("display.ray_light", false)},
          workers_(make_worker_pool(config_)),
          login_startup_(early_login_start(options, config_, config_path_, game_, addon_switches_,
                                           shared_cache_started_mib_, workers_.get(), login_scene_prep_)),
          choice_(options.renderer.empty() ? config_.get_string("display.renderer", "vulkan") : options.renderer),
          window_(choice_.open(window_desc(options, &config_))),
          display_(choice_, window_, options.validation, device_options_, start_upscaler_setting(options, config_)),
          ui_(make_ui(options)) {
        core::wipe(options.login_launch.ticket); // opts_ owns the only application copy now
        if (login_startup_.cover) {
            login_cover_.start();
            window_.set_input_blocked(true);
        }
        log_memory("startup: window, renderer, fonts");
        if (!display_.portable()) display_.screenshot_generated(options.screenshot_generated);
        apply_window_icon(window_);
        shader_dir_ = platform::shaders_dir();
        // A box set's other windows keep their window's mode, size and place per character, never in hailstone.ini
        // (core/config.h set_display_per_character; apply_character_window).
        config_.set_display_per_character(opts_.box_child);
        if (opts_.clip_plane != 15) clip_plane_arg_ = opts_.clip_plane;
        if (opts_.max_fps_given) max_fps_arg_ = opts_.max_fps; // --max-fps 0 too: no cap over display.max_fps
        // The asset folder: a saved one was resolved before the window (with the early scene preparation); the
        // picker asks here, once the UI exists.
        if (login_startup_.asset_folder_failed) {
            quit_ = true;
            return;
        }
        if (login_startup_.asset_folder_resolved) {
            asset_source_ = login_startup_.asset_source;
        } else {
            const bool new_profile = config_.entries().empty();
            if (!choose_asset_folder()) {
                quit_ = true;
                return;
            }
            if (game::seed_client_defaults(game_, config_, new_profile)) config_.save(config_path_);
            apply_classic_folder();
            // The clear the Options window's Advanced tab asked for, before anything maps the cache (and whether it is
            // on this run or not).
            switch (app::clear_shared_cache_if_asked(config_, shared_cache_dir())) {
            case app::SharedCacheClear::NotAsked: break;
            case app::SharedCacheClear::Cleared:
                log::info("shared asset cache: cleared, as the Options window asked");
                config_.save(config_path_);
                break;
            case app::SharedCacheClear::NotAll:
                log::warn("shared asset cache: not all of it could be cleared (another client is using it, or its folder "
                          "is not private); the rest stays");
                config_.save(config_path_);
                break;
            }
            if (auto shared = SharedFileCache::configured(config_.get_string("assets.shared_memory", "off"),
                                                          config_.get_int("assets.shared_memory_cache_mb", 1024),
                                                          shared_cache_dir())) {
                log::info("shared asset cache: on, {} MiB disk budget", shared->budget_bytes >> 20);
                shared_cache_started_mib_ = static_cast<int>(shared->budget_bytes >> 20);
                game_.set_shared_file_cache(std::make_shared<SharedFileCache>(std::move(*shared)));
            }
        }
        // A new install's graphics settings for this computer (render/graphics_tier.h), before they are first read.
        detect_graphics_at_first_start();
        // The display flags (--lighting, --msaa ...) over the saved settings for this run, after a new install's own
        // settings are written; a change in the Options window takes over from them (Config::set_run_override).
        for (const auto& [key, value] : opts_.display_settings) {
            config_.set_run_override(key, value);
            if (key == "display.background_fps") background_override_ = true;
            log::info("{} = {} for this run (a command-line flag)", key, value);
        }
        // The settings (hailstone.ini's until a character enters, then the character's: apply_settings), before the
        // renderers: their pipelines take the sample count.
        apply_settings();
        log_memory("startup: settings and render targets");
        // The saved servers (core/server_profile.h), the last one used picked (--server another); the old
        // login.host/port/username keys become the first. A saved folder loaded them before the window.
        // The saved passwords (the system keyring); test logins never read or write them.
        // A fresh install with no saved server starts on the one the asset folder's eqhost.txt names.
        const std::filesystem::path eqhost = login_startup_.login_settings_loaded
                                                 ? login_startup_.eqhost
                                                 : game_.find_base("eqhost.txt").value_or(std::filesystem::path());
        bool named_server = false;
        if (login_startup_.login_settings_loaded) {
            login_view_ = std::move(login_startup_.login_view);
            named_server = login_startup_.named_server;
        } else {
            if (opts_.auto_user.empty() && !opts_.login_launch.token_requested)
                login_view_.credentials = &platform::system_credentials();
            if (ui::load_login_settings(login_view_, config_, platform::servers_dir(), eqhost)) config_.save(config_path_);
            login_view_.show_character = config_.get_bool("login.show_character", true);
            named_server = !opts_.server.empty() && ui::select_profile_named(login_view_, opts_.server);
            if (!opts_.server.empty() && !named_server)
                log::warn("--server {}: no saved server has this id or name", opts_.server);
            if (auto strings = game_.find("eqlsstr_us.txt")) net::load_login_strings(*strings);
        }
        // Redeem short-lived launcher tickets while the expensive assets/renderers initialize. Only this worker
        // touches LoginClient until it is joined below; Session maintains the authenticated connection meanwhile.
        // std::thread is used throughout the client and works with older supported Apple libc++ releases too.
        struct TokenLoginWorker {
            std::atomic<bool> stop{false};
            std::thread thread;
            std::exception_ptr error;
            void finish() {
                stop.store(true, std::memory_order_relaxed);
                if (thread.joinable()) thread.join();
            }
            ~TokenLoginWorker() { finish(); }
        } token_login_worker;
        if (opts_.login_launch.token_requested) {
            start_token_login(named_server, eqhost);
            token_login_worker.thread = std::thread([pending = login_.get(), &token_login_worker] {
                platform::name_thread("token login");
                try {
                    while (!token_login_worker.stop.load(std::memory_order_relaxed)) {
                        pending->update();
                        const auto state = pending->state();
                        if (state == net::LoginState::LoggedIn || state == net::LoginState::Failed) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                } catch (...) { token_login_worker.error = std::current_exception(); }
            });
        }
        world_objects_ = display_.make<WorldObjects>(game_, shader_dir_);
        if (!display_.portable()) {
            spawn_renderer_ = display_.make_resource<render::SpawnRenderer>(shader_dir_);
            make_target_ring_renderer();
        }
        log_memory("startup: world objects");
        spell_ui_ = display_.make<SpellUi>(game_);
        item_ui_ = display_.make<ItemUi>(game_);
        stats_ui_ = std::make_unique<StatsUi>(game_);
        log_memory("startup: icons and stat tables");
        // The user interface (ui/ui_packs.h): the picked server's (ServerProfile::ui), else hailstone.ini ui.name, a
        // folder of <client>/ui; its scripts' settings in ui/settings/<name>.txt of the data folder (the first-start
        // migration brings the old ones).
        refresh_ui_packs(true);
        const ui::UiPack* selected = ui::find_ui_pack(ui_packs_, login_view_.ui);
        ui_selected_ = selected ? selected->id : std::string();
        const ui::UiPack* pack = ui_pack_for_screen(selected);
        ui_name_ = pack ? pack->id : "modern";
        ui_host_.trusted_ui = !pack || ui::trusted_ui_pack(*pack);
        ui_selection_context_ = ui::selected_profile_id(login_view_) + '\n' +
            (login_view_.ui.empty() ? config_.get_string("ui.name", "modern") : login_view_.ui);
        if (pack) loaded_ui_pack_ = *pack;
        lua_ui_ = std::make_unique<ui::lua::LuaUi>(pack ? pack->dir : platform::ui_packs_dir() / "modern",
                                                   platform::ui_settings_file(ui_name_),
                                                   pack ? pack->base_dirs : std::vector<std::filesystem::path>{},
                                                   ui_data_roots(pack));
        login_view_.ui_packs = ui_packs_; // the login screen picks one per server (use_ui_pack at the login)
        if (video_option("renderer")) login_view_.renderer_choices = option_choices("renderer");
        if (const auto& notice = opts_.renderer_notice.empty() ? choice_.notice() : opts_.renderer_notice; !notice.empty())
            login_view_.status = {notice, true};
        refresh_game_folders();
        ui_textures_ = display_.make<ui::UiTextures>(game_);
        ui_textures_->set_all_art(pack && pack->game_art);
        log_memory("startup: Lua and UI textures");
        ui_host_.textures = ui_textures_.get();
        ui_host_.interface_list = [this] { return ui_packs_; };
        ui_host_.interface_status = [this] { return interface_status(); };
        ui_host_.keep_cpp_windows = config_.get_bool("ui.cpp_windows", false);
        // the layout copy brings the UI's window layout of the character copied from (none: the shared layout)
        ui_host_.copy_ui_layout = [this](const std::filesystem::path& dir) {
            if (lua_ui_) lua_ui_->copy_character_layout(CharacterFiles{dir}.ui_settings(ui_name_));
        };
        ui_host_.layout_profile_pack = [this] {
            return std::pair<ui::lua::LuaUi*, std::string_view>{lua_ui_.get(), ui_name_};
        };
        apply_video_options();
        game_view_.dev_windows = config_.get_bool("ui.dev_windows", false);
        lua_ui_->set_show_control(game_view_.dev_windows);
        ui_api_ = std::make_unique<UiApi>(ui_host_);
        ui::lua::set_replaced_check([this](std::string_view screen) { return ui_api_ && ui_api_->replaces(screen); });
        // As use_ui_pack sets it on a pack loaded at the login: without it a kept window's screens lapse, and their
        // C++ windows are drawn into the cached HUD between its live draws.
        lua_ui_->set_paint_listener([this](std::string_view window, bool kept) {
            if (ui_api_) ui_api_->window_painted(window, kept);
        });
        lua_ui_->set_caller_scope(lua_caller_scope());
        lua_ui_->set_clipboard_check(lua_clipboard_check());
        // Plugins and MacroQuest Lua scripts (app/automation.h): under the server's hailstone.cfg, from the zone-in.
        web_service_ = std::make_unique<WebService>(WebServiceEnv{
            [this] { return browser(); }, [this] { return web_textures_.get(); },
            [this] {
                // UTF-8, as the helper's --data= is (it holds each profile to that folder).
                return path_utf8(platform::data_dir() / "web" /
                                 (server_profile_.id.empty() ? "default" : server_profile_.id));
            },
            [this] {
                const auto& rules = conn_ ? conn_->server_rules() : std::nullopt;
                return rules ? rules->web_allow : std::vector<std::string>{};
            },
            [this] { web_text_input_ = true; }});
        // The navigator's environment, as a box builds it too (app/navigator_env.h).
        NavigatorSources nsrc;
        nsrc.connection = [this] { return conn_.get(); };
        nsrc.collision = [this]() -> const game::CollisionMesh* { return collision_ ? &*collision_ : nullptr; };
        nsrc.objects = [this]() -> const WorldObjects* { return world_objects_.get(); };
        nsrc.character = [this]() -> const game::mechanics::Character* {
            return stats_ui_ ? stats_ui_->character() : nullptr;
        };
        nsrc.navigator = [this] { return nav_.get(); };
        nsrc.chat_without_connection = [this](const std::string& t) { game_view_.chat.add(ui::ChatChannel::System, t); };
        Navigator::Env nenv = navigator_env(std::move(nsrc), config_);
        nav_ = std::make_unique<Navigator>(std::move(nenv));
        AutomationEnv aenv;
        aenv.nav = [this]() -> nav::NavControl* { return nav_.get(); };
        aenv.web = web_service_.get();
        aenv.install_dir = platform::install_dir();
        aenv.data_dir = platform::data_dir();
        aenv.config = &config_;
        aenv.autoload = config_.get("plugins.autoload").value_or("*");
        aenv.script_autoload = config_.get("scripts.autoload").value_or("");
        aenv.connection = [this] { return conn_.get(); };
        aenv.server_name = [this] { return char_view_.server_name; };
        aenv.actors_network = config_.get("actors.network").value_or("local") != "off";
        aenv.account_name = [this] { return login_view_.username; };
        aenv.server_profile = [this] { return server_profile_.id; };
        aenv.profile_name = [this] { return server_profile_.name; };
        // The .cfg files' server and character layers (app/autoexec.h): the folders the character's files use.
        aenv.server_dir = [this]() -> std::filesystem::path {
            if (server_profile_.id.empty() && char_view_.server_name.empty()) return {};
            return profile_dir(files_profile(), login_view_.servers_dir);
        };
        aenv.character_dir = [this]() -> std::filesystem::path {
            if (!conn_ || conn_->character_name().empty() || char_view_.server_name.empty()) return {};
            return character_files(files_profile(), char_view_.server_name, conn_->character_name()).dir;
        };
        aenv.window_open = [this](std::string_view w) { return ui_api_ && ui_api_->window_shown(w); };
        // Window.Child's reads, DoOpen / DoClose and the click methods (mq::Context): UiApi's windows are state
        // alone (UiHost and the connection), built with or without anything drawn.
        aenv.window_child = [this](std::string_view w, std::string_view c, bool rows) -> std::optional<mq::WindowChild> {
            if (!ui_api_) return std::nullopt;
            return ui_api_->window_child(w, c, rows);
        };
        aenv.window_act = [this](std::string_view w, std::string_view c, std::string_view action) {
            return window_act(w, c, action);
        };
        aenv.cursor_attachment = [this] { return cursor_hold(ui_host_); };
        aenv.world_placement_scene = [this] { return world_placement_scene(); };
        aenv.world_placement_input_allowed = [this] { return world_placement_input_allowed(); };
        aenv.face = [this](double degrees, bool) { face_degrees(degrees); };
        // CameraAngle's units are 256 to a half turn; the look keys and LookSpring take it from there.
        aenv.look = [this](float angle) {
            pitch_ = std::clamp(angle * std::numbers::pi_v<float> / 256.0f, -1.5f, 1.5f);
            wheel_follow_pitch_offset_ = 0.0f;
        };
        aenv.keypress = [this](std::string_view command, int mode) { return script_keypress(command, mode); };
        aenv.max_camera_distance = [this] { return max_camera_distance_; };
        // EverQuest's font table is the chat windows' (ui::chat_font, the same EQGraphicsDX9 table MQ's GetEQImFont
        // reads).
        aenv.ui_font = [](plugin::UiFontKind kind, std::int32_t index) -> void* {
            return kind == plugin::UiFontKind::Eq ? static_cast<void*>(ui::chat_font(index)) : nullptr;
        };
        aenv.ui_icon = [this](plugin::UiIconKind kind, std::int32_t icon) -> std::optional<plugin::UiIconImage> {
            if (!ui_textures_) return std::nullopt;
            const auto cell = kind == plugin::UiIconKind::Gem      ? ui_textures_->gem_icon(icon)
                              : kind == plugin::UiIconKind::Item   ? ui_textures_->item_icon(static_cast<std::uint32_t>(icon))
                                                                   : ui_textures_->spell_icon(icon);
            if (!cell || !ui::texture_id_live(cell->id)) return std::nullopt;
            return plugin::UiIconImage{reinterpret_cast<std::uintptr_t>(cell->id), cell->u0, cell->v0, cell->u1,
                                       cell->v1};
        };
        // os.execute's link, which the script host lets through only on the player's click in that script's window:
        // opened as the player's page, as a link the player clicks in chat (open_web_page).
        aenv.open_link = [this](const std::string& url) { open_web_page(url); };
        // mq.CreateTexture: a script's own picture file (checked by the script host), or a game folder image.
        aenv.script_texture = [this](const std::filesystem::path& file,
                                     std::string_view game_relative) -> std::optional<mq::ScriptTexture> {
            if (!ui_textures_) return std::nullopt;
            const ui::UiTextures::Texture* t = nullptr;
            if (!file.empty()) t = ui_textures_->interface_file(file);
            else if (const auto path = ui::ui_image_path(game_relative)) t = ui_textures_->game_file(*path);
            if (!t || !ui::texture_id_live(t->id)) return std::nullopt;
            return mq::ScriptTexture{t->id, t->width, t->height};
        };
        aenv.set_max_camera_distance = [this](float d) {
            max_camera_distance_ = d;
            camera_selection_.set_zoom(std::min(camera_distance_, d));
        };
        aenv.hot_button = [this](int bar, int page, int button) -> std::optional<std::string> {
            return actions_ui_ ? actions_ui_->hot_button_spec(bar, page, button) : std::nullopt;
        };
        aenv.set_hot_button = [this](int bar, int page, int button, const std::string& spec) {
            return actions_ui_ && actions_ui_->set_hot_button_spec(bar, page, button, spec);
        };
        aenv.hot_bar_page = [this](int bar) { return actions_ui_ ? actions_ui_->hot_bar_page(bar) : -1; };
        aenv.set_hot_bar_page = [this](int bar, int page) {
            if (actions_ui_) actions_ui_->set_hot_bar_page(bar, page);
        };
        aenv.foreground = [this] { return window_.focused(); };
        aenv.ability = [this](mq::AbilityKind kind, std::string_view name) {
            return ability_state(ui_host_, kind, name);
        };
        aenv.autoskill_list = [this] { return autoskill_list(ui_host_); };
        aenv.use_ability = [this](mq::AbilityKind kind, std::string_view name) { return use_ability(ui_host_, kind, name); };
        aenv.ability_bulk = [this] { return ability_bulk_rows(ui_host_); };
        aenv.spell_description = [this](const game::SpellData& s) {
            return ui_host_.conn ? spell_description(s, ui_host_.conn->strings(),
                                                     description_player(*ui_host_.conn, ui_host_.character))
                                 : std::string();
        };
        aenv.can_see = [this](std::uint32_t id) -> std::optional<bool> {
            return conn_ ? can_see_spawn(id) : std::nullopt;
        };
        aenv.line_of_sight = [this](const std::array<float, 3>& a, const std::array<float, 3>& b) -> std::optional<bool> {
            if (!collision_) return std::nullopt;
            return collision_->line_of_sight(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2]));
        };
        automation_ = std::make_unique<Automation>(aenv);
        ui_host_.map_filters = &automation_->map_filters();
        ui_host_.chat_text_filters = &automation_->chat_text_filters();
        automation_->chat_text_filters().set_on_change([this] { config_.save(config_path_); });
        ui_host_.nameplates = &automation_->nameplates();
        lua_ui_->add_ui_api([this](lua_State* L) { register_ui_api(L); });
        automation_->hooks().add_command(plugin::Hooks::kClient, "/lighting",
                                         [this](std::string_view args) { lighting_command(args); });
        // MacroQuest's commands that act for the player (app/player_commands.h), shared with a headless box.
        player_commands_ = std::make_unique<PlayerCommands>(PlayerCommandEnv{
            [this] { return conn_.get(); }, [this] { return ui_api_.get(); }, &ui_host_,
            [] {
                const ImGuiIO& io = ImGui::GetIO();
                return net::SlotClickKeys{io.KeyShift, io.KeyCtrl, io.KeyAlt};
            },
            [this](std::uint32_t id) { left_click_spawn(id); },
            [this](std::uint32_t id) { right_click_spawn(id); }, [this] { return actions_ui_.get(); }});
        player_commands_->add_to(automation_->hooks());
        automation_->set_beacon_command([this](std::string_view args) { ping_command(args); });
        // MQ's /beep: a sound only, as /echo writes only (beep_command).
        automation_->hooks().add_command(plugin::Hooks::kClient, "/beep", [this](std::string_view args) {
            beep_command(args);
        });
        // MQ's /foreground: brings the game's window to the front with the focus (Window::raise_focused). It takes
        // no arguments, as MQ's; it touches only the window, so it needs no permission, as /beep.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/foreground", [this](std::string_view) {
            window_.raise_focused();
        });
        stats_ui_->set_open(opts_.show_stats);
        // The performance window (app/perf_ui.h): Ctrl+Shift+P, /perf, or ui.perf_window=1.
        perf_ui_.set_open(config_.get_bool("ui.perf_window", false));
        perf_ui_.set_log_hitches(config_.get_bool("ui.perf_log_hitches", false));
        automation_->hooks().add_command(plugin::Hooks::kClient, "/perf", [this](std::string_view) { perf_ui_.toggle(); });
        automation_->hooks().add_command(plugin::Hooks::kClient, "/screenshot", [this](std::string_view) { take_screenshot(); });
        // /hsbox attach | detach | camp | close | close-all: the box set's windows from the chat line (app/hsbox_command.h).
        automation_->hooks().add_command(plugin::Hooks::kClient, "/hsbox", [this](std::string_view args) { hsbox_command(args); });
        // /debug_weather_show <kind> [1-10] | off: a weather forced on this client alone, through the same path as
        // OP_Weather (game::Weather::force); `off` or `clear` plays the server's last weather again. A zone change
        // ends it.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_weather_show", [this](std::string_view args) {
            if (!conn_) return;
            const auto w = game::parse_debug_weather(args);
            if (!w)
                return conn_->ui_message(
                    "Usage: /debug_weather_show rain | storm | snow | blizzard [1-10] | none | off");
            if (w->server) {
                if (!weather_.forced())
                    return conn_->ui_message("[debug_weather_show] The server's weather is already shown.");
                weather_.release();
                return conn_->ui_message("[debug_weather_show] Back to the server's weather.");
            }
            weather_.force(w->kind, w->intensity);
            const bool outdoor = time_type_ == 1 || time_type_ == 2 || time_type_ == 5;
            const std::string where = outdoor ? "" : " (an indoor zone: no fades, sounds or lightning)";
            if (w->kind == 0xff)
                return conn_->ui_message("[debug_weather_show] No weather until /debug_weather_show off" + where + ".");
            conn_->ui_message(std::format("[debug_weather_show] {} at intensity {} until /debug_weather_show off{}.",
                                          w->kind == 1 ? "Snow" : "Rain", w->intensity, where));
        });
        // /debug_animinfo: the target's (or your own) model, the clips its bone groups play, the bones left at rest
        // (render::describe_pose) and the bones head tracking turns (a debugging aid of Hailstone's), with whichever
        // renderer draws it.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_animinfo", [this](std::string_view) {
            if (!conn_) return;
            const auto& w = conn_->world();
            const std::uint32_t id = w.target_id ? w.target_id : w.player_id;
            auto it = w.spawns.find(id);
            const std::string who = it != w.spawns.end() ? it->second.name : std::to_string(id);
            const DrawnActors* actors = drawn_actors();
            const auto lines = actors ? actors->describe_animation(id) : std::vector<std::string>{};
            if (lines.empty()) return conn_->ui_message("[debug_animinfo] " + who + " is not drawn as a character model");
            conn_->ui_message("[debug_animinfo] " + who + ":");
            for (const auto& line : lines) conn_->ui_message("  " + line);
            if (const assets::CharacterModel* model = actors->drawn_model(id)) {
                std::int32_t neck = -1, head = -1;
                const auto name = [&](std::int32_t b) {
                    return b >= 0 && static_cast<std::size_t>(b) < model->bone_names.size()
                               ? model->bone_names[static_cast<std::size_t>(b)] : std::string("-");
                };
                conn_->ui_message(render::find_head_look_bones(*model, neck, head)
                                      ? std::format("  head tracking: neck {}, head {}", name(neck), name(head))
                                      : std::string("  head tracking: none (no head bone on a neck bone it knows)"));
                // Whom it is told to look at now (render::head_look_at), what the server said of its target's target,
                // and how far its head is turned as drawn (its pose's HeadLook).
                const render::HeadLookTargets targets = head_look_targets(screen_ == Screen::InGame);
                const auto spawn_name = [&](std::uint32_t s) {
                    const auto found = w.spawns.find(s);
                    return found != w.spawns.end() ? game::display_name(found->second.name) : std::to_string(s);
                };
                std::string about;
                if (!targets.enabled) about = "off";
                else if (const std::uint32_t at = render::head_look_at(id, w, targets))
                    about = std::format("looks at {}{}", spawn_name(at), at == w.player_id ? " (you)" : "");
                else if (render::head_near_at(id, w, targets)) about = "near you: looks at you when you are in front of it";
                else about = "looks at nobody";
                if (id == w.target_id)
                    about += conn_->target_of_target_known()
                                 ? (conn_->target_of_target() ? "; its target: " + spawn_name(conn_->target_of_target())
                                                              : std::string("; its target: none"))
                                 : std::string("; its target: not sent");
                const render::HeadLook turn = actors->drawn_look(id);
                about += turn.active() ? std::format("; head turned {:.0f} deg {}, {:.0f} deg {}",
                                                     std::abs(glm::degrees(turn.yaw)), turn.yaw > 0 ? "left" : "right",
                                                     std::abs(glm::degrees(turn.pitch)), turn.pitch > 0 ? "up" : "down")
                                       : "; head ahead";
                conn_->ui_message("  head tracking: " + about);
            }
        });
        // /debug_light_carriedlight [even|above|old]: how a carried light lights the character carrying it (debug_carried_light_).
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_light_carriedlight", [this](std::string_view args) {
            if (!conn_) return;
            constexpr std::string_view kUsage = "Usage: /debug_light_carriedlight [even | above [0-100] | old]";
            if (!parse_carried_light(args, debug_carried_light_, debug_carried_light_even_))
                return conn_->ui_message(std::string(kUsage));
            const std::string now = debug_carried_light_ == DebugCarriedLight::Even
                                        ? "even: inside the body, lighting its carrier evenly"
                                    : debug_carried_light_ == DebugCarriedLight::Above
                                        ? std::format("above: just over the head, by its facing, {}% of the way to "
                                                      "even near its carrier ({} by default)", debug_carried_light_even_,
                                                      static_cast<int>(render::kCarriedLightEven * 100.0f + 0.5f))
                                        : "old: inside the body, by its facing";
            conn_->ui_message(std::format("[debug_light_carriedlight] Carried lights {}.", now));
        });
        // /debug_animtrace [seconds]: the target's (or your own) animation logged every frame, for a jerk a snapshot
        // (/debug_animinfo) cannot catch; 5 seconds unless given (1 to 30), `off` stops it, and so does leaving the
        // zone (poll_debug_animtrace).
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_animtrace", [this](std::string_view args) {
            if (!conn_ || !drawn_actors()) return;
            if (screen_ != Screen::InGame) return conn_->ui_message("[debug_animtrace] Only in a zone.");
            // One word: "1 0" is not 10.
            const auto first = args.find_first_not_of(" \t");
            if (first != std::string_view::npos) args.remove_prefix(first);
            const std::string_view word = args.substr(0, args.find_first_of(" \t"));
            if (args.substr(word.size()).find_first_not_of(" \t") != std::string_view::npos)
                return conn_->ui_message("Usage: /debug_animtrace [seconds | off]");
            if (word == "off" || word == "stop") {
                debug_animtrace_.reset();
                return conn_->ui_message("[debug_animtrace] Stopped.");
            }
            int seconds = 5;
            if (!word.empty()) {
                seconds = 0;
                for (char ch : word) {
                    if (ch < '0' || ch > '9' || seconds > 30) return conn_->ui_message("Usage: /debug_animtrace [seconds | off]");
                    seconds = seconds * 10 + (ch - '0');
                }
                if (seconds < 1 || seconds > 30) return conn_->ui_message("Usage: /debug_animtrace [seconds | off] (1 to 30)");
            }
            const auto& w = conn_->world();
            const std::uint32_t id = w.target_id ? w.target_id : w.player_id;
            auto it = w.spawns.find(id);
            const auto now = std::chrono::steady_clock::now();
            debug_animtrace_ = DebugAnimTrace{id, it != w.spawns.end() ? it->second.name : std::to_string(id),
                                              now + std::chrono::seconds(seconds), now, 0};
            conn_->ui_message(std::format("[debug_animtrace] Logging {}'s animation every frame for {} s.",
                                          debug_animtrace_->who, seconds));
        });
        // /debug_anipack [enable|disable]: the animation packs' clips switched off and on again at run time
        // (assets::set_animation_packs_enabled), to compare a pack's clip with the game's own; no word flips them.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_anipack", [this](std::string_view args) {
            if (!conn_) return;
            std::string word;
            for (char ch : args)
                if (!std::isspace(static_cast<unsigned char>(ch)))
                    word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
            if (word == "reload") {
                // The packs' files read again on the file thread; poll_debug_anipack lays them into the models.
                if (!assets::start_animation_pack_reload())
                    return conn_->ui_message("[debug_anipack] Still reading the packs again.");
                return conn_->ui_message("[debug_anipack] Reading the animation packs' files again ...");
            }
            const auto on = assets::debug_anipack_switch(args, assets::animation_packs_enabled());
            if (!on) return conn_->ui_message("[debug_anipack] Usage: /debug_anipack [enable|disable|reload]");
            assets::set_animation_packs_enabled(*on);
            const auto packs = assets::animation_packs();
            std::string names;
            for (const auto& p : packs) names += (names.empty() ? "" : ", ") + path_utf8(p.filename());
            log::info("/debug_anipack: animation packs {}", *on ? "on" : "off");
            conn_->ui_message(std::format("[debug_anipack] Animation packs {} ({}); each animation changes as it next "
                                          "starts.", *on ? "on" : "off",
                                          names.empty() ? "none set: display.animation_packs" : names));
        });
        // /debug_anipack_play <animation> | off: your model plays an animation of the packs' files (or a clip of its
        // own) on its whole body, looping, without a manifest naming it or a restart (ActorRenderer::set_debug_clip).
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_anipack_play", [this](std::string_view args) {
            if (!conn_) return;
            while (!args.empty() && std::isspace(static_cast<unsigned char>(args.front()))) args.remove_prefix(1);
            while (!args.empty() && std::isspace(static_cast<unsigned char>(args.back()))) args.remove_suffix(1);
            const std::string name(args);
            auto same = [](std::string_view a, std::string_view b) {
                return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                           return std::tolower(static_cast<unsigned char>(x)) ==
                                  std::tolower(static_cast<unsigned char>(y));
                       });
            };
            if (name.empty())
                return conn_->ui_message("[debug_anipack_play] Usage: /debug_anipack_play <animation name or clip code> | off");
            const auto& w = conn_->world();
            if (!actor_renderer_ || !w.spawns.contains(w.player_id))
                return conn_->ui_message("[debug_anipack_play] Not in a zone.");
            if (same(name, "off") || same(name, "stop")) {
                actor_renderer_->set_debug_clip(w.player_id, nullptr, nullptr);
                debug_anipack_read_.reset();
                return conn_->ui_message("[debug_anipack_play] Your own animations again.");
            }
            const auto model = actor_renderer_->spawn_model_ptr(w.player_id);
            if (!model) return conn_->ui_message("[debug_anipack_play] Your model is not built yet.");
            // A clip the model holds already: a clip code, or an animation a manifest named.
            for (const auto& [n, clip] : model->clips) {
                if (n.empty() || !same(n, name)) continue;
                debug_anipack_read_.reset();
                actor_renderer_->set_debug_clip(w.player_id, std::make_shared<const assets::AnimationClip>(clip),
                                                model.get());
                const char* whose = clip.pack_game   ? "its own, at a pack's settings"
                                    : clip.from_pack ? "a pack's"
                                                     : "its own";
                return conn_->ui_message(std::format("[debug_anipack_play] {} plays {} ({}, {:.2f} s), looping; "
                                                     "/debug_anipack_play off ends it.",
                                                     model->code, n, whose, clip.duration_seconds()));
            }
            debug_anipack_read_ = DebugAnipackRead{
                w.player_id, model.get(),
                core::file_writer().read([skeleton = assets::pack_skeleton(*model), name] {
                    return assets::read_pack_animation(skeleton, name);
                }),
                name};
            conn_->ui_message(std::format("[debug_anipack_play] Reading {} from the packs' files for {} ...", name,
                                          model->code));
        });
        // /debug_anipack_list [filter]: the animations the packs' files hold for your model, for /debug_anipack_play.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_anipack_list", [this](std::string_view args) {
            if (!conn_) return;
            while (!args.empty() && std::isspace(static_cast<unsigned char>(args.front()))) args.remove_prefix(1);
            while (!args.empty() && std::isspace(static_cast<unsigned char>(args.back()))) args.remove_suffix(1);
            const auto& w = conn_->world();
            if (!actor_renderer_ || !w.spawns.contains(w.player_id))
                return conn_->ui_message("[debug_anipack_list] Not in a zone.");
            const auto model = actor_renderer_->spawn_model_ptr(w.player_id);
            if (!model) return conn_->ui_message("[debug_anipack_list] Your model is not built yet.");
            debug_anipack_list_ = DebugAnipackListing{
                model->code, std::string(args),
                core::file_writer().read([skeleton = assets::pack_skeleton(*model), filter = std::string(args)] {
                    return assets::list_pack_animations(skeleton, filter);
                })};
        });
        // /debug_model <code> | off [target]: your own model, or your target's, swapped on this client alone
        // (GameConnection::debug_model), to try an animation pack on another race without making a character of it.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_model", [this](std::string_view args) {
            if (!conn_) return;
            using M = net::GameConnection::DebugModel;
            // "target" as either word: the target's model, not yours.
            std::string code;
            bool on_target = false;
            for (std::size_t at = 0; at < args.size();) {
                const std::size_t start = args.find_first_not_of(" \t", at);
                if (start == std::string_view::npos) break;
                const std::size_t end = std::min(args.find_first_of(" \t", start), args.size());
                const std::string_view word = args.substr(start, end - start);
                if (iequals(word, "target")) on_target = true;
                else code += word;
                at = end;
            }
            const auto& w = conn_->world();
            const std::uint32_t id = on_target ? w.target_id : w.player_id;
            switch (conn_->debug_model(code, on_target)) {
            case M::Changed: {
                const auto& sp = w.spawns.at(id);
                const auto* rm = game::find_race_model(sp.race, sp.gender);
                const std::string who = on_target ? std::format("{} is", game::display_name(sp.name)) : std::string("You are");
                conn_->ui_message(std::format("[debug_model] {} drawn as {} (race {}, gender {}) on this client only; "
                                              "/debug_model off or a zone change ends it.",
                                              who, rm ? rm->code : std::string_view("?"), sp.race, sp.gender));
                break;
            }
            case M::Restored:
                conn_->ui_message(on_target ? "[debug_model] Your target's own model again."
                                            : "[debug_model] Every model it changed is its own again.");
                break;
            case M::NotChanged:
                conn_->ui_message("[debug_model] Usage: /debug_model <model code, e.g. DAF> | off [target]");
                break;
            case M::NoTarget: conn_->ui_message("[debug_model] You have no target."); break;
            case M::UnknownCode: conn_->ui_message("[debug_model] No model has that code (DAF, HIM, BAM, OGF ...)."); break;
            case M::NoPlayer: conn_->ui_message("[debug_model] Not in a zone."); break;
            }
        });
        // /debug_gpulost: the GPU device taken as lost at the next frame (the device really idle first), so recovery
        // (recover_device, docs/research/device-loss.md) can be tried without a GPU reset. The player's alone.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_gpulost", [this](std::string_view) {
            if (!plugin::caller_name().empty()) {
                if (conn_) conn_->ui_message(std::format("[MQ] {}: /debug_gpulost is the player's", plugin::caller_name()));
                return;
            }
            log::info("/debug_gpulost: the GPU device is taken as lost at the next frame");
            if (conn_) conn_->ui_message("[debug_gpulost] The GPU device is taken as lost; the renderer is made again.");
            display_.simulate_device_lost();
        });
        // /debug_hide: doors or ground objects of a type taken out of the world and put back (app/debug_hide.h), to
        // find which one causes a problem in a zone. The player's alone.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_hide", [this](std::string_view args) {
            if (!conn_) return;
            if (!plugin::caller_name().empty()) {
                conn_->ui_message(std::format("[MQ] {}: /debug_hide is the player's", plugin::caller_name()));
                return;
            }
            ObjectTypeCounts present;
            for (const auto& d : conn_->doors()) ++present.doors[d.type];
            for (const auto& o : conn_->ground_objects()) ++present.ground[o.type];
            for (const auto& line : run_debug_hide(hidden_objects_, args, present)) {
                log::info("/debug_hide: {}", line);
                conn_->ui_message(line);
            }
        });
        // /debug_m2_creature_change: the target (else yourself) drawn as an M2 creature, a CreatureDisplayInfo row at a
        // scale, to try one before writing it in m2/eq_race_model_overrides.txt (app/debug_m2_creature.h).
        automation_->hooks().add_command(
            plugin::Hooks::kClient, "/debug_m2_creature_change", [this](std::string_view args) {
            if (!conn_) return;
            constexpr std::string_view kPrefix = "[debug_m2_creature_change] ";
            std::string error;
            const auto change = parse_creature_change(args, &error);
            if (!change) return conn_->ui_message(std::string(kPrefix) + error);
            const auto& w = conn_->world();
            const std::uint32_t id = w.target_id ? w.target_id : w.player_id;
            const auto it = w.spawns.find(id);
            if (it == w.spawns.end() || !debug_actors()) return conn_->ui_message(std::string(kPrefix) + "no target");
            const game::Spawn& s = it->second;
            if (change->show) {
                // The block that draws it as it is drawn now: its look, scale and grips (a change or grip tried, or
                // the race's own block).
                const auto model = debug_model_for(s);
                const auto lines = model ? race_block_lines(s.race, s.appearance.texture, *model)
                                         : std::vector<std::string>{};
                if (lines.empty())
                    return conn_->ui_message(std::format("{}{} (race {}) is not drawn as an M2 creature; "
                                                         "/debug_m2_creature_change <creaturedisplay> [scale] "
                                                         "[skin1=<file>] tries one",
                                                         kPrefix, s.name, s.race));
                conn_->ui_message(std::format("{}{}: for m2/eq_race_model_overrides.txt (the race's block's "
                                              "other keys, such as its animations, as they are):",
                                              kPrefix, s.name));
                for (const std::string& line : lines) {
                    log::info("/debug_m2_creature_change: {}: {}", s.name, line);
                    conn_->ui_message(std::string(kPrefix) + line);
                }
                return;
            }
            if (change->off) {
                debug_set_spawn_model(id, nullptr);
                return conn_->ui_message(std::format("{}{}: drawn as its own model again", kPrefix, s.name));
            }
            if (change->sounds || change->sound) {
                // The row it is drawn as (a change tried, or its race's block): its creature sounds by EQ kind.
                const auto model = debug_model_for(s);
                const std::int32_t look = model ? model->look : 0;
                if (change->sounds) {
                    if (!look)
                        return conn_->ui_message(std::format("{}{} (race {}) is not drawn as an M2 creature", kPrefix,
                                                             s.name, s.race));
                    const auto files = assets::extra_look_sound_files(look);
                    std::vector<std::string> lines;
                    for (std::size_t k = 0; k < files.size(); ++k) {
                        if (files[k].empty()) continue;
                        std::string line = std::string(assets::race_sound_kind_name(k)) + ":";
                        for (std::size_t i = 0; i < files[k].size() && i < 4; ++i) line += " " + files[k][i];
                        if (files[k].size() > 4) line += std::format(" and {} more", files[k].size() - 4);
                        lines.push_back(std::move(line));
                    }
                    if (lines.empty())
                        return conn_->ui_message(std::format("{}{}: creaturedisplay {} has no creature sounds in the "
                                                             "archive folder; EQ's play",
                                                             kPrefix, s.name, look));
                    conn_->ui_message(std::format("{}{}: creaturedisplay {}'s creature sounds (a race block's "
                                                  "sounds = creature; its other kinds are silent, sound_<kind> = eq "
                                                  "plays EQ's):",
                                                  kPrefix, s.name, look));
                    for (const std::string& line : lines) {
                        log::info("/debug_m2_creature_change: {}: {}", s.name, line);
                        conn_->ui_message(std::string(kPrefix) + line);
                    }
                    return;
                }
                // sound <kind>: as the game would play it: its race's block's (sounds = creature, sound_<kind>) if
                // the block gives that kind; else, for a row with creature sounds, the row's (silent for a kind it has
                // none of, as sounds = creature makes it); else EQ's. eq: EQ's own.
                const std::size_t kind = *change->sound;
                const std::string_view name = assets::race_sound_kind_name(kind);
                const bool race_gives = !change->sound_eq && ((assets::extra_race_sound_kinds(s.race) >> kind) & 1u);
                const auto row_files = look && !change->sound_eq && !race_gives
                                           ? assets::extra_look_sound_files(look)
                                           : std::array<std::vector<std::string>, assets::kRaceSoundKinds>{};
                const bool row_sounds =
                    std::any_of(row_files.begin(), row_files.end(), [](const auto& f) { return !f.empty(); });
                if (row_sounds && row_files[kind].empty())
                    return conn_->ui_message(std::format("{}{}: {}: silent with sounds = creature (its row has no {} "
                                                         "sound; sound_{} = eq in the block plays EQ's: try sound {} "
                                                         "eq)",
                                                         kPrefix, s.name, name, name, name, name));
                static std::uint32_t roll = 0x5eedu;
                roll = roll * 1664525u + 1013904223u;
                std::optional<assets::ActorSound> sound;
                if (row_sounds) sound = assets::find_extra_look_sound(look, static_cast<std::uint8_t>(kind), roll >> 8);
                const std::string played =
                    sound_events_ ? sound_events_->play_kind(s, kind, sound, change->sound_eq, id == w.player_id)
                                  : std::string();
                if (played.empty())
                    return conn_->ui_message(std::format("{}{}: {}: silent{}", kPrefix, s.name, name,
                                                         race_gives ? " (its race's block gives it none)" : ""));
                const char* from = change->sound_eq ? "EQ's own"
                                   : race_gives     ? "its race's block"
                                   : sound          ? "its row's creature sound (sounds = creature)"
                                                    : "EQ's";
                log::info("/debug_m2_creature_change: {}: {} played {} ({})", s.name, name, played, from);
                return conn_->ui_message(std::format("{}{}: {}: {} ({})", kPrefix, s.name, name, played, from));
            }
            // The EQ model's code, whose ROffset lowers the M2's feet to the ground (an EQG model's rule).
            const std::string_view eq_code = game::height_model_code(s.race, s.gender);
            auto model = assets::find_extra_actor_look(change->display, {change->scale, change->skins, change->held_scale}, s.race,
                                                       eq_code, &error);
            if (!model)
                return conn_->ui_message(std::format("{}{}: no model for creaturedisplay {}: {}", kPrefix, s.name,
                                                     change->display, error));
            const std::size_t clips = model->clips.size() - (model->clips.contains("") ? 1 : 0);
            const float held = model->held_scale;
            log::info("/debug_m2_creature_change: {} (race {}) as creaturedisplay {} at scale {}, held items {} "
                      "({}, {} clips)",
                      s.name, s.race, change->display, change->scale, held, model->source, clips);
            debug_set_spawn_model(id, std::move(model));
            conn_->ui_message(std::format("{}{} (race {}): creaturedisplay {} at scale {}, held items at {:g} of "
                                          "EQ's size, {} clips; /debug_m2_creature_change off puts its own back",
                                          kPrefix, s.name, s.race, change->display, change->scale, held,
                                          clips));
        });
        // /debug_m2_creature_grip: how EQ's items sit in the target's (else your own) hands, when it is drawn as an M2
        // creature, to try a grip before writing it in its race's block (app/debug_m2_creature.h).
        automation_->hooks().add_command(
            plugin::Hooks::kClient, "/debug_m2_creature_grip", [this](std::string_view args) {
            if (!conn_) return;
            constexpr std::string_view kPrefix = "[debug_m2_creature_grip] ";
            std::string error;
            const auto change = parse_creature_grip(args, &error);
            if (!change) return conn_->ui_message(std::string(kPrefix) + error);
            const auto& w = conn_->world();
            const std::uint32_t id = w.target_id ? w.target_id : w.player_id;
            const auto it = w.spawns.find(id);
            if (it == w.spawns.end() || !debug_actors()) return conn_->ui_message(std::string(kPrefix) + "no target");
            const game::Spawn& s = it->second;
            const auto model = debug_model_for(s);
            if (!model || std::all_of(model->grip_bones.begin(), model->grip_bones.end(),
                                      [](std::int32_t b) { return b < 0; }))
                return conn_->ui_message(
                    std::format("{}{}: not drawn as an M2 creature with hand points", kPrefix, s.name));
            assets::HandGrips grips = model->grips;
            if (change->none) grips = {};
            for (std::size_t i = 0; i < grips.size(); ++i)
                if (change->points[i]) grips[i] = change->grip;
            if (!change->show)
                debug_set_spawn_model(
                    id, std::make_shared<const assets::CharacterModel>(assets::with_grips(*model, grips)));
            for (const std::string& line : grip_lines(grips)) {
                log::info("/debug_m2_creature_grip: {}: {}", s.name, line);
                conn_->ui_message(std::format("{}{}: {}", kPrefix, s.name, line));
            }
        });
        // /debug_m2_item_change: an item model number drawn as an M2 look on every spawn holding it, to try one before
        // writing it in m2/eq_item_model_overrides.txt (app/debug_m2_item.h).
        automation_->hooks().add_command(
            plugin::Hooks::kClient, "/debug_m2_item_change", [this](std::string_view args) {
            if (!conn_) return;
            constexpr std::string_view kPrefix = "[debug_m2_item_change] ";
            std::string error;
            const auto change = parse_item_change(args, &error);
            if (!change) return conn_->ui_message(std::string(kPrefix) + error);
            if (!debug_actors()) return;
            if (change->which == ItemChange::Which::All) {
                debug_clear_item_swaps();
                return conn_->ui_message(std::string(kPrefix) + "every item drawn as its own again");
            }
            std::uint32_t number = change->number;
            if (change->which != ItemChange::Which::Number) {
                // What the target (else you) holds in that hand.
                const auto& w = conn_->world();
                const std::uint32_t id = w.target_id ? w.target_id : w.player_id;
                const auto it = w.spawns.find(id);
                if (it == w.spawns.end()) return conn_->ui_message(std::string(kPrefix) + "no target");
                const bool primary = change->which == ItemChange::Which::Primary;
                number = it->second.appearance.material[primary ? 7 : 8];
                if (number == 0)
                    return conn_->ui_message(std::format("{}{} holds nothing in its {} hand", kPrefix,
                                                         it->second.name, primary ? "primary" : "secondary"));
            }
            if (change->off) {
                debug_set_item_swap(number, 0);
                return conn_->ui_message(std::format("{}IT{} drawn as its own again", kPrefix, number));
            }
            const std::uint32_t look = assets::try_extra_item_look(change->keys, &error);
            if (!look) return conn_->ui_message(std::format("{}IT{}: {}", kPrefix, number, error));
            debug_set_item_swap(number, look);
            log::info("/debug_m2_item_change: IT{} drawn as tried look {}: {}", number, look, change->keys);
            conn_->ui_message(std::format("{}IT{} drawn as the look below on every spawn holding it; "
                                          "/debug_m2_item_change {} off puts it back. Its block:",
                                          kPrefix, number, number));
            conn_->ui_message(std::format("{}[model {}]", kPrefix, number));
            for (std::size_t at = 0; at < change->keys.size();) {
                const std::size_t end = std::min(change->keys.find('\n', at), change->keys.size());
                if (end > at) conn_->ui_message(std::string(kPrefix) + change->keys.substr(at, end - at));
                at = end + 1;
            }
        });
        // /debug_m2_spell_change: a spell's (or effect's) block of m2/eqspell_overrides.txt tried in place of the
        // file's, what each of its stages plays and why, and the spells last cast (app/debug_m2_spell.h).
        automation_->hooks().add_command(
            plugin::Hooks::kClient, "/debug_m2_spell_change", [this](std::string_view args) {
            if (!conn_) return;
            auto say = [this](const std::string& line) {
                log::info("/debug_m2_spell_change: {}", line);
                conn_->ui_message("[debug_m2_spell_change] " + line);
            };
            std::string error;
            const auto change = parse_spell_change(args, &error);
            if (!change) return say(error);
            const auto number = static_cast<std::int32_t>(change->number);
            const std::string block = std::format("[{} {}]", change->effect ? "effect" : "spell", number);
            switch (change->action) {
            case SpellChange::Action::Recent:
                if (recent_spells_.empty()) return say("no spell has been cast near you in this zone");
                say("the spells last cast near you, the latest first:");
                for (const RecentSpell& r : recent_spells_) {
                    const game::SpellData* sp = conn_->spell_table().get(r.spell);
                    say(std::format("spell {} {}{}{}", r.spell, sp ? sp->name : std::string("(unknown)"),
                                    sp && sp->spell_anim >= 1 ? std::format(", effect {}", sp->spell_anim)
                                                              : std::string(),
                                    r.caster.empty() ? std::string() : ", by " + r.caster));
                }
                return;
            case SpellChange::Action::AllOff:
                return say(game::untry_extra_spell_blocks(false, 0) ? "every tried block dropped: the file's play again"
                                                                    : "no block was tried");
            case SpellChange::Action::Off:
                return say(game::untry_extra_spell_blocks(change->effect, number)
                               ? block + " dropped: the file's block plays again"
                               : block + " was not tried");
            case SpellChange::Action::Try:
                if (!game::try_extra_spell_block(change->effect, number, change->keys, &error))
                    return say(block + ": " + error);
                say(std::format("{} tried in place of the file's until the zone changes; /debug_m2_spell_change "
                                "{}{} off puts it back. Its block:",
                                block, change->effect ? "effect " : "", number));
                say(block);
                for (std::size_t at = 0; at < change->keys.size();) {
                    const std::size_t end = std::min(change->keys.find('\n', at), change->keys.size());
                    if (end > at) say(change->keys.substr(at, end - at));
                    at = end + 1;
                }
                break;
            case SpellChange::Action::Describe: break;
            }
            // What each stage plays now.
            game::SpellStageRequest request;
            std::string title;
            if (change->effect) {
                request.effect = change->number;
                title = std::format("effect {}", number);
            } else {
                request.spell = change->number;
                const game::SpellData* sp = conn_->spell_table().get(change->number);
                if (sp && sp->spell_anim >= 1) request.effect = static_cast<std::uint32_t>(sp->spell_anim);
                title = std::format("spell {} ({}){}", number, sp ? sp->name : std::string("not in the spell table"),
                                    request.effect ? std::format(", effect {}", request.effect) : std::string());
            }
            const auto lines = game::describe_extra_spell(request);
            if (lines.empty()) return say(title + ": no extension gives spells looks");
            say(title + ":");
            for (const std::string& line : lines) say(line);
        });
        // /debug_m2_spell_play: a spell's cast and landing stages played now, on you and your target, for their
        // particles and sounds alone (app/debug_m2_spell.h); nothing is sent.
        automation_->hooks().add_command(
            plugin::Hooks::kClient, "/debug_m2_spell_play", [this](std::string_view args) {
            if (!conn_) return;
            auto say = [this](const std::string& line) {
                log::info("/debug_m2_spell_play: {}", line);
                conn_->ui_message("[debug_m2_spell_play] " + line);
            };
            std::string error;
            const auto play = parse_spell_play(args, &error);
            if (!play) return say(error);
            const game::SpellData* sp = conn_->spell_table().get(play->spell);
            if (!sp) return say(std::format("spell {} is not in the spell table", play->spell));
            const auto& w = conn_->world();
            const std::uint32_t me = w.player_id;
            const std::uint32_t target = w.target_id ? w.target_id : me;
            const auto cast_ms = static_cast<std::int32_t>(std::min<std::uint32_t>(sp->cast_time, 60'000));
            if (play->casting) conn_->play_spell_stage_locally(false, me, 0, play->spell, cast_ms);
            if (play->landing) {
                if (play->casting)
                    debug_spell_landings_.push_back(
                        {std::chrono::steady_clock::now() + std::chrono::milliseconds(cast_ms), play->spell, me,
                         target});
                else
                    conn_->play_spell_stage_locally(true, me, target, play->spell);
            }
            const auto t = w.spawns.find(target);
            say(std::format("spell {} ({}): {}{}", play->spell, sp->name,
                            play->casting && play->landing
                                ? std::format("cast for {} ms, then landing on ", cast_ms)
                            : play->casting ? std::string("casting, on you")
                                            : std::string("landing on "),
                            play->landing ? (t != w.spawns.end() ? t->second.name : std::string("you"))
                                          : std::string()));
            if (!spell_effects_) say("spell effects are off (/showspelleffects): only the sounds play");
        });
        // /debug_hudstats: the HUD's last seconds (docs/dev-ui.md "Kept windows"), in chat and the log: how often it was
        // drawn and why, the routine refreshes skipped, the windows drawn and kept per paint, the Lua windows drawn
        // every refresh with the call that makes them, and the other windows (the client's, plugins', scripts') drawn
        // and kept on the last paint. It draws nothing itself, unlike the performance window.
        // `/debug_hudstats skip on|off` switches ui.skip_unchanged_refreshes first (saved), to compare the two.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_hudstats", [this](std::string_view args) {
            std::vector<std::string> lines;
            // The words, lower case, single spaces ("Skip  ON " is "skip on").
            std::string words;
            for (char c : args) {
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                    if (!words.empty() && words.back() != ' ') words += ' ';
                } else {
                    words += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
            }
            if (!words.empty() && words.back() == ' ') words.pop_back();
            if (words == "skip on" || words == "skip off") {
                set_video_option("ui_skip_unchanged_refreshes", words == "skip on" ? 1 : 0);
                lines.push_back(std::format("Skipping unchanged refreshes is now {} (saved). The numbers below cover the "
                                            "last 5 s, before the switch: run /debug_hudstats again in a few seconds.",
                                            hud_skip_unchanged_ ? "ON" : "OFF"));
            } else if (!words.empty()) {
                lines.emplace_back("Usage: /debug_hudstats [skip on|off]");
            }
            if (ui_refresh_fps_ <= 0) lines.emplace_back("UI Refresh Rate: Uncapped (the HUD is drawn every frame)");
            else lines.push_back(std::format("UI Refresh Rate: {} FPS; unchanged refreshes {}", ui_refresh_fps_,
                                             hud_skip_unchanged_ ? "skipped (ui.skip_unchanged_refreshes = 1)"
                                                                 : "painted (ui.skip_unchanged_refreshes = 0)"));
            for (auto& line : hud_rates_text(hud_meter_.rates(std::chrono::steady_clock::now())))
                lines.push_back(std::move(line));
            if (lua_ui_) {
                auto every = lua_ui_->volatile_windows();
                std::sort(every.begin(), every.end());
                std::string text;
                for (const auto& [window, call] : every)
                    text += std::format("{}{} ({})", text.empty() ? "" : ", ", window, call);
                lines.push_back(std::format("Lua windows drawn every refresh ({}): {}", every.size(),
                                            text.empty() ? "none" : text));
                auto stamped = lua_ui_->volatile_windows(true);
                std::sort(stamped.begin(), stamped.end());
                text.clear();
                for (const auto& [window, call] : stamped)
                    text += std::format("{}{} ({})", text.empty() ? "" : ", ", window, call);
                if (!stamped.empty())
                    lines.push_back(std::format("Lua windows never kept but no bar to a skip, frame stamps ({}): {}",
                                                stamped.size(), text));
                std::string drawn, kept;
                std::size_t drawn_count = 0, kept_count = 0;
                for (const auto& w : lua_ui_->other_windows()) {
                    const ImGuiWindow* window = ImGui::GetCurrentContext() ? ImGui::FindWindowByID(w.id) : nullptr;
                    if (!window) continue;
                    std::string_view name(window->Name);
                    if (const auto id = name.find("##"); id != 0 && id != std::string_view::npos) name = name.substr(0, id);
                    std::string& list = w.kept ? kept : drawn;
                    list += std::format("{}{}", list.empty() ? "" : ", ", name);
                    ++(w.kept ? kept_count : drawn_count);
                }
                lines.push_back(std::format("other windows drawn ({}): {}", drawn_count, drawn.empty() ? "none" : drawn));
                lines.push_back(std::format("other windows kept ({}): {}", kept_count, kept.empty() ? "none" : kept));
                if (auto tally = hud_window_tally_text(hud_windows_.totals(std::chrono::steady_clock::now()));
                    !tally.empty())
                    lines.push_back(std::move(tally));
                // What woke the routine refreshes that painted for a Lua window: the first window found, and why.
                const auto wakes = hud_wakes_.totals(std::chrono::steady_clock::now());
                if (wakes.paints > 0) {
                    std::vector<std::pair<std::uint32_t, std::string_view>> by;
                    for (const auto& [what, c] : wakes.windows) by.emplace_back(c.drawn, what);
                    std::sort(by.begin(), by.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                    std::string woken;
                    for (std::size_t i = 0; i < by.size() && i < 8; ++i)
                        woken += std::format("{}{} x{}", woken.empty() ? "" : ", ", by[i].second, by[i].first);
                    lines.push_back(std::format("routine refreshes woken by a Lua window ({}), first found: {}",
                                                wakes.paints, woken));
                }
                // The zone packets that bumped every game area (GameConnection's catch-all): each wakes every window
                // reading the game, closed ones too (their shown checks). A frequent one can be narrowed to its areas.
                if (conn_) {
                    std::vector<std::pair<std::uint32_t, std::uint16_t>> packets;
                    for (const auto& [wire, n] : conn_->catch_all_packets(std::chrono::steady_clock::now()))
                        packets.emplace_back(n, wire);
                    std::sort(packets.begin(), packets.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                    std::string named;
                    for (std::size_t i = 0; i < packets.size() && i < 10; ++i) {
                        const net::Op op = net::from_wire(packets[i].second);
                        named += op == net::Op::Unknown
                            ? std::format("{}0x{:04x} x{}", named.empty() ? "" : ", ", packets[i].second, packets[i].first)
                            : std::format("{}OP_{} x{}", named.empty() ? "" : ", ", net::op_name(op), packets[i].first);
                    }
                    lines.push_back(std::format("packets that bump every game area: {}", named.empty() ? "none" : named));
                }
            }
            {
                // The file thread (core/file_writer.h), since the start: and saves still made on the frame's thread.
                const auto files = core::file_writer().stats();
                const auto frame = core::frame_thread_writes();
                lines.push_back(std::format("file thread: {} saved, {} unchanged (not written), {} superseded, {} failed, "
                                            "{} KB appended, {} jobs, {} reads; saves on the frame's thread: {}{}",
                                            files.replaced, files.unchanged, files.coalesced, files.failed,
                                            files.appended / 1024, files.jobs, files.reads, frame.count,
                                            frame.last.empty() ? "" : " (last " + frame.last + ")"));
            }
            for (const auto& line : lines) {
                log::info("/debug_hudstats: {}", line);
                if (conn_) conn_->ui_message("[debug_hudstats] " + line);
            }
        });
        // /debug_perfdump: everything the performance window measures of where the time goes, into a file in one go
        // (app/perf_ui.h perf_report_lines, perf_dump_file_name): the renderer, the frame rate and 1% low, the main
        // loop's phases, every frame section with its slowest frame, the GPU's passes when timed, the zone and what
        // the renderer holds. Chat and the log say where it went.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_perfdump", [this](std::string_view) {
            auto* module = display_.portable();
            auto lines = perf_ui_.report(std::string(choice_.name()),
                                         zone_ ? zone_->name : std::string(), conn_ ? conn_->world().spawns.size() : 0,
                                         display_.present_mode(), display_.frame_waits());
            if (module)
                for (auto& line : present_report_lines(module->take_present_stats())) lines.push_back(std::move(line));
            // What the place is (to compare runs in different zones) and what the renderer holds on the card.
            if (zone_) {
                ZoneTraits traits;
                traits.time_type = time_type_;
                traits.outdoor = time_type_ == 1 || time_type_ == 2 || time_type_ == 5;
                traits.modern = lighting_mode_ == render::LightingMode::Modern;
                if (zone_renderer_) traits.water = zone_renderer_->has_water();
                else if (portable_zone_) traits.water = portable_zone_->has_water();
                lines.push_back(zone_traits_line(traits));
            }
            ViewTraits view;
            view.x = camera_.position.x;
            view.y = camera_.position.y;
            view.z = camera_.position.z;
            view.yaw = glm::degrees(camera_.yaw);
            view.pitch = glm::degrees(camera_.pitch);
            view.fov_units = camera_.view_fov_units();
            const auto size = display_.swapchain_extent();
            view.width = size.width;
            view.height = size.height;
            lines.push_back(view_traits_line(view));
            for (auto& line : memory_report_lines(display_.memory_report())) lines.push_back(std::move(line));
            // A file of its own under <data>/debug, as /debug_framedump's and /debug_perf_gather's, through the file
            // thread; the log gets only where it went.
            std::string text;
            for (const auto& line : lines) text += line + '\n';
            const auto file = platform::data_dir() / "debug" /
                              perf_dump_file_name(choice_.name(),
                                                  zone_ ? std::string_view(zone_->name) : std::string_view(),
                                                  std::chrono::system_clock::now());
            core::file_writer().replace(file, std::move(text));
            log::info("/debug_perfdump: {} lines written to {}", lines.size(), path_utf8(file));
            if (conn_)
                conn_->ui_message(std::format("[debug_perfdump] {} lines written to {}", lines.size(), path_utf8(file)));
        });
        // /debug_timeday [hour[:minute] | off]: the light and sky drawn at that hour of a 24-hour day, for testing the
        // sun and shadows; the game's clock, /time and the music keep the server's time. Without an argument, or with
        // off, back to the game's hour.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_timeday", [this](std::string_view args) {
            if (!game::parse_sky_hour(args, debug_sky_hour_)) {
                if (conn_) conn_->ui_message("[debug_timeday] usage: /debug_timeday 14, /debug_timeday 6:30 or off");
                return;
            }
            if (!conn_) return;
            if (debug_sky_hour_) {
                const int minutes = static_cast<int>(std::lround(*debug_sky_hour_ * 60.0f)) % 1440;
                conn_->ui_message(std::format("[debug_timeday] the light and sky at {}:{:02} (/debug_timeday off to undo)",
                                              minutes / 60, minutes % 60));
            } else {
                conn_->ui_message("[debug_timeday] the light and sky follow the game's time again");
            }
        });
        // /debug_framedump: the next frame as the renderer drew it (render::Display::dump_next_frame), under
        // <data>/debug/framedump-<time>: its log (frame.txt: the passes' order, the zone's runs, the scene's draws, where
        // each depth image was read) and the depth images read back (.f32), for a renderer bug a picture cannot show.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_framedump", [this](std::string_view) {
            const auto now = std::chrono::system_clock::now();
            const auto folder = platform::data_dir() / "debug" /
                                std::format("framedump-{:%Y%m%d-%H%M%S}",
                                            std::chrono::floor<std::chrono::seconds>(now));
            display_.dump_next_frame(folder,
                                    {std::format("zone {}", zone_ ? zone_->name : std::string()),
                                     std::format("camera position {} {} {} yaw {} pitch {} near {}", camera_.position.x,
                                                 camera_.position.y, camera_.position.z, camera_.yaw, camera_.pitch,
                                                 camera_.near_plane)});
            log::info("/debug_framedump: the next frame into {}", path_utf8(folder));
            if (conn_) conn_->ui_message("[debug_framedump] the next frame goes to " + path_utf8(folder));
        });
        // /debug_gpu_skip [pass ...|off] (temporary, to find what costs the GPU's power): each named pass of the
        // Direct3D 12 module switched off or on again (render::Renderer::gpu_skip_names, rhi::Frame::skip), off for
        // all drawn again; no argument names those left out and those there are.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_gpu_skip", [this](std::string_view args) {
            auto* module = display_.portable();
            if (!module) {
                if (conn_) conn_->ui_message("[debug_gpu_skip] only with the Direct3D 12 renderer");
                return;
            }
            std::uint32_t skip = module->gpu_skip();
            std::string unknown;
            std::size_t at = 0;
            while (at < args.size()) {
                const auto end = std::min(args.find(' ', at), args.size());
                const auto word = args.substr(at, end - at);
                at = end + 1;
                if (word.empty()) continue;
                if (word == "off") skip = 0;
                else if (const auto bit = render::Renderer::gpu_skip_bit(word)) skip ^= bit;
                else unknown += std::string(unknown.empty() ? "" : ", ") + std::string(word);
            }
            module->set_gpu_skip(skip);
            std::string left_out, names;
            for (const auto& [name, bit] : render::Renderer::gpu_skip_names()) {
                if (skip & bit) left_out += std::string(left_out.empty() ? "" : " ") + std::string(name);
                names += std::string(names.empty() ? "" : " ") + std::string(name);
            }
            log::info("/debug_gpu_skip: {}", left_out.empty() ? "nothing left out" : left_out);
            if (!conn_) return;
            if (!unknown.empty())
                conn_->ui_message("[debug_gpu_skip] no such pass: " + unknown + " (passes: " + names + ")");
            conn_->ui_message(left_out.empty() ? "[debug_gpu_skip] every pass drawn (passes: " + names + ")"
                                               : "[debug_gpu_skip] left out: " + left_out + " (/debug_gpu_skip off)");
        });
        // /debug_zone_light [on|off|auto] (temporary): Coarse Lamp Light's pass forced on or off wherever it can run
        // (render/zone_light_pass.h ZoneLightForce), or left to the lamp light in view; either renderer.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_zone_light", [this](std::string_view args) {
            while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
            while (!args.empty() && args.back() == ' ') args.remove_suffix(1);
            if (args == "on") zone_light_force_ = render::ZoneLightForce::On;
            else if (args == "off") zone_light_force_ = render::ZoneLightForce::Off;
            else if (args == "auto") zone_light_force_ = render::ZoneLightForce::Auto;
            else if (!args.empty()) {
                if (conn_) conn_->ui_message("[debug_zone_light] /debug_zone_light [on|off|auto]");
                return;
            }
            const char* now = zone_light_force_ == render::ZoneLightForce::On    ? "forced on"
                              : zone_light_force_ == render::ZoneLightForce::Off ? "forced off"
                                                                                  : "by the lamp light in view";
            log::info("/debug_zone_light: {}", now);
            if (conn_)
                conn_->ui_message(std::format("[debug_zone_light] Coarse Lamp Light's pass {} (it still needs the "
                                              "option on, MSAA off, the depth pre-pass and modern lighting)",
                                              now));
        });
        // /debug_tile_memory [part ...|off|on] (temporary): the parts of the drawing for a GPU with tile memory
        // (render/scene_options.h tile_part) switched off or on again, all off, or all on.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_tile_memory", [this](std::string_view args) {
            if (!display_.tile_memory()) {
                if (conn_) conn_->ui_message("[debug_tile_memory] only on a GPU with tile memory (the Metal renderer)");
                return;
            }
            std::string unknown;
            const std::uint32_t parts = render::tile_part::toggled(tile_parts_off_, args, &unknown);
            tile_parts_off_ = parts;
            apply_scene_options();
            std::string left_out, names;
            for (const auto& [name, part] : render::tile_part::kNames) {
                if (parts & part) left_out += std::string(left_out.empty() ? "" : " ") + std::string(name);
                names += std::string(names.empty() ? "" : " ") + std::string(name);
            }
            log::info("/debug_tile_memory: {}", left_out.empty() ? "every part on" : "off: " + left_out);
            if (!conn_) return;
            if (!unknown.empty())
                conn_->ui_message("[debug_tile_memory] no such part: " + unknown + " (parts: " + names + ")");
            conn_->ui_message(left_out.empty() ? "[debug_tile_memory] every part on (parts: " + names + ")"
                                               : "[debug_tile_memory] off: " + left_out + " (/debug_tile_memory on)");
        });
        // /debug_perf_gather [quick|stop]: the steps of app/perf_gather.h, each measured with the card's
        // power, the results to the log and <data>/debug/perf-gather-<renderer>-<time>.txt.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/debug_perf_gather",
                                         [this](std::string_view args) { start_perf_gather(args); });
        // /web [address]: the in-game browser (docs/browser.md; a client extension), on the address in a new tab.
        // The player's own: a script or plugin opens pages with /url, under its 'web' permission.
        automation_->hooks().add_command(plugin::Hooks::kClient, "/web", [this](std::string_view args) {
            if (!plugin::caller_name().empty()) {
                if (conn_) conn_->ui_message(std::format("[MQ] {}: /web is the player's; scripts use /url", plugin::caller_name()));
                return;
            }
            while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
            if (args.empty()) {
                if (ui_api_) ui_api_->toggle("BrowserWnd");
                return;
            }
            std::string url(args);
            if (url.find("://") == std::string::npos) url = "https://" + url;
            if (!web::url_allowed(url, {})) {
                if (conn_) conn_->ui_message(url + " is not an http or https address.");
                return;
            }
            if (!open_web_page(url) && conn_) conn_->ui_message("Opening " + url + " in your web browser.");
        });
        automation_->hooks().add_command(plugin::Hooks::kClient, "/servermanagement", [this](std::string_view args) {
            if (!conn_ || !plugin::caller_name().empty()) return;
            if (!args.empty()) return conn_->ui_message("Usage: /servermanagement");
            if (!server_management_ui()) return conn_->ui_message("Server Management is available in the Modern interface.");
            if (!conn_->open_server_management()) conn_->ui_message("Server Management is unavailable on this session.");
        });
        actions_ui_ = std::make_unique<ActionsUi>(config_, config_path_);
        // The gamepad (app/gamepad.h, docs/gamepad.md; a client extension): hailstone.ini gamepad.*.
        gamepad_ = std::make_unique<Gamepad>(config_, config_path_);
        gamepad_->set_state(&window_.input().pad);
        gamepad_->set_rumble([this](float low, float high, int ms) { return window_.rumble_gamepad(low, high, ms); });
        ui_host_.gamepad = gamepad_.get();
        if (!opts_.input_script.empty())
            input_script_ = std::make_unique<InputScript>(
                opts_.input_script, window_,
                InputScript::Hooks{[this](const std::string& path) { display_.request_screenshot(path); },
                                   [this] {
                                       return std::string("pad ") + (gamepad_->active() ? "active" : "inactive") +
                                              ", mode " + pad_mode_name(gamepad_->mode()) + ", " + ui_.debug_state();
                                   },
                                   [this] {
                                       if (conn_) conn_->simulate_link_loss();
                                   }});
        // HandleWindowCloseRequest: the window's close button camps in game (window_close_request).
        window_.set_hold_close_requests(true);
        group_ui_.set_testing(opts_.auto_commands, opts_.auto_accept_invite);
        social_ui_.set_testing(opts_.auto_accept_invite);
        // Sound (audio/): the settings are hailstone.ini's audio.* keys; no device = silent.
        audio_ = std::make_unique<audio::AudioSystem>(game_, audio::load_audio_settings(config_), !opts_.no_audio);
        log_memory("startup: audio scheduled");
        sound_events_ = std::make_unique<SoundEvents>(*audio_, game_);
        // A crash last run: its report is made now and its window shown (app/client_app_bugreport.cpp).
        report_last_crash();
        // audio.pregame_music: the login, server and character select themes (the login screen's Music box).
        pregame_music_ = config_.get_bool("audio.pregame_music", true);
        login_view_.pregame_music = pregame_music_;
        {
            // ui/loadingbackgrounds, made empty so it can be found: the client's pictures (ui/screen_pictures.h).
            // Never shipped from the source tree, so an update or build never removes the player's.
            std::error_code ec;
            std::filesystem::create_directories(platform::ui_packs_dir() / ui::kPictureFolder, ec);
        }
        audio_->music_selection(audio::kMusicLogin, pregame_music_); // CDisplay_InitDisplay
        make_effect_renderers();
        log_memory("startup: spell particles");
        apply_particle_densities();
        if (!display_.portable()) {
            weather_renderer_ = display_.make_resource<render::WeatherRenderer>(shader_dir_);
        } else {
            portable_weather_ = std::make_unique<render::PortableWeather>(*display_.portable());
        }
        load_precipitation();
        view_ = game::compute_view_distance({}, opts_.clip_plane);
        camera_distance_ = drawn_camera_distance_ = opts_.camera_distance;
        camera_type_ = camera_distance_ > 0.0f ? game::kCameraWheelFollow : game::kCameraFirstPerson;
        // The isometric camera when it was the one in use (hailstone.ini camera.iso, /camera).
        if (config_.get_bool("camera.iso", false)) set_camera_type(game::kCameraIsometric);
        game::reset_camera_defaults(cameras_);
        if (opts_.login_launch.token_requested) {
            token_login_worker.finish();
            if (token_login_worker.error) std::rethrow_exception(token_login_worker.error);
            apply_server_profile(server_profile_);
            use_ui_pack(server_profile_.ui);
        } else if (!opts_.auto_user.empty()) {
            // Test logins never use the player's remembered server: a test account's password must not reach a
            // server someone else runs. Only a server named with --server is used; else --host/--port (or the dev
            // server) as a transient profile, never saved.
            if (!named_server) {
                ui::LoginView fresh;
                login_view_.transient = true;
                login_view_.selected = -1;
                login_view_.host = opts_.auto_host.empty() ? fresh.host : opts_.auto_host;
                login_view_.port = opts_.auto_port > 0 ? opts_.auto_port : fresh.port;
                login_view_.addon_ucs = fresh.addon_ucs;
            } else if (!opts_.auto_host.empty() || opts_.auto_port > 0) {
                // --server with --host / --port: the address typed is the one the test password goes to; the
                // profile gives the assets folder and the characters' files. A test login saves nothing.
                if (!opts_.auto_host.empty()) login_view_.host = opts_.auto_host;
                if (opts_.auto_port > 0) login_view_.port = opts_.auto_port;
                log::warn("--server {} with --host/--port: logging in to {}:{} (not the profile's address)",
                          opts_.server, login_view_.host, login_view_.port);
            }
            login_view_.username = opts_.auto_user;
            login_view_.password = opts_.auto_password;
            core::wipe(opts_.auto_password); // the copy in the fields is the one start_login uses and lets go
            start_login();
        } else if (!opts_.account.empty()) {
            start_account_login();
        }
        if (login_startup_.early_prepared) {
            login_scene_zones_ = std::move(login_startup_.scene_zones);
            login_scene_zone_ = 0;
            login_scene_zone_pending_ = false;
            login_scene_prep_pending_ = false;
            login_scene_overlay_ = std::move(login_startup_.overlay);
            login_scene_early_job_ = true;
            login_scene_first_prepare_ = true;
            login_scene_look_row_ = login_startup_.look_row;
            login_scene_look_text_ = login_startup_.look_text;
            login_scene_look_ = login_startup_.look;
        }
    }

    int run();

private:
    void start_login();
    void start_token_login(bool named_server, const std::filesystem::path& eqhost);
    void start_session_login();
    // The box sets (client_app_box.cpp). start_box_set plays the login screen's picked set: saves the server, then
    // logs this window in to its first entry (unless the set keeps this window as the launcher) and queues the
    // rest, each a Hailstone of its own (--server --account --character --world --box-child).
    void start_box_set();
    void box_sets_changed();
    void box_copy_settings();
    void box_copy_undo();
    void box_save_passwords();
    void box_add_account(); // the box set screen's New account (ui::box_add_account), then saved
    // The box set screen's import of a MacroQuest login.db (ui/mq_import.h): the picker (or the path typed), and the
    // import once the player chose; update_mq_import takes the picker's answer and the file, read on the reader thread.
    void box_mq_pick();
    void box_mq_import();
    void update_mq_import();
    // Once a frame: the launch's windows (their processes, their status files), the next start, the panel's view
    // and its buttons; on the login screen, which accounts' windows run.
    void update_box_launch();
    void update_box_display();
    void close_box_display();
    // Showing a headless box (step 3d, docs/research/headless-boxes.md "Attaching"; client_app_box.cpp): a launcher
    // window (one that plays no character of its own) draws the attached box's copy as its own game, view only.
    // show_box asks for the copy (the loading screen until it comes); once a frame update_box_shown takes it into
    // conn_ when it arrives or is built again, and leaves when its box goes; hide_box lets go of it and returns to the
    // login screen. cannot_show_box says why this window cannot show one (nullopt: it can).
    void show_box(const net::box::Epoch& epoch);
    void hide_box();
    void update_box_shown();
    // The shown box's windows (step 5, piece 3): the display's UI told to the box, its textures made, its frame drawn,
    // and the display's own windows of the same names hidden while the box's are shown.
    void update_box_windows(Clock::time_point now);
    void draw_box_windows();
    void show_own_box_windows();
    net::box::UiSetup box_ui_setup() const;
    std::optional<std::string> cannot_show_box() const;
    // This window plays a character of its own (a normal login): it neither shows a box nor holds the display.
    bool plays_own_character() const;
    // The set the windows' view shows (app/box_view.h), and its server's id: this window's launch's, else the Box Set
    // window's in the world, else the login screen's. nullopt: none.
    std::optional<BoxSet> box_view_set(std::string& server_id) const;
    bool showing_box() const { return box_shown_.has_value(); }
    // The box's character follows its own state: the window's body is not stepped, the camera placed behind it.
    void follow_box_player(float dt);
    // The mouse wheel's zoom of the camera (update_player, and a shown box's follow_box_player).
    void wheel_zoom(float wheel);
    // update_player's end: the camera from feet_, yaw_ and pitch_ (shared with follow_box_player); the body drawn at
    // `body_yaw` when given (a box's own heading), else at the camera's.
    void place_camera(float dt, std::optional<float> body_yaw = std::nullopt);
    // "This character is played by its box." in the chat, once a second at most (step 4 routes input to the box).
    void refuse_box_input();
    // A line typed while a box is shown (step 4a, app/box_view_input.h box_line_home): the display's own commands run
    // here, on the shown copy (their replies kept in box_local_chat_: the copy's own chat is let go of); any other
    // line goes to the box, whose chat lines say what came of it.
    void box_world_click(); // a world left click while a box is shown, sent to the box (4e)
    void box_world_right_click(); // a world right click on a spawn while a box is shown, sent to the box
    void submit_box_line(const std::string& line);
    // A key (step 4c, app/box_view_input.h box_key_home) or a hot button sent to the shown box; false when it could
    // not be (no copy yet).
    bool send_box_key(net::box::Command command);
    bool send_box_hot_button(int bar, int button);
    // A shown box's key presses by their home (box_key_home): the display's act here, the character's, a target
    // cycle's and a hot button's go to the box; a movement key takes the body (step 4d) when `take_body`, else it
    // was the movement's already. `refused` / `acted` gather what the frame did.
    void route_box_key(const game::KeyMap::Event& e, bool take_body, bool& refused, bool& acted);
    // Step 4d: this window takes the shown box's body (the box's place and heading, at rest), and gives it back.
    // `by_player`: the player's own key, mouse look or click took it (the box's movers end: Motion::player_moved).
    void begin_box_drive(bool by_player);
    void end_box_drive(bool tell_box);
    // After this frame's steps while it moves the body: their result to the box (Motion), then the give-back check.
    void send_box_motion(bool player_moved);
    // A management command (step 4b) to the set's headless box of `account` over the stream's link: false when this
    // window does not reach it (no display, or its status names no link yet).
    bool box_management(std::string_view account, net::box::Command command);
    void log_box_shown_time(std::int64_t total_ms); // step 3e, when the loading screen goes
    void log_box_frame_cost();                      // step 3e, when the box is hidden
    // The shown box's connection let go of (before its copy goes back to the display's worker, which would otherwise
    // call this window's callbacks from its own thread): every callback the window gave it cleared, and what the
    // window keeps per spawn of it (boats, NPC walls, missiles, effects). The zone stays loaded for the next box.
    void let_go_of_box_connection();
    // A shown box's zone is the one loaded already (the last box's): the new connection takes it as it is, with what
    // load_zone gives a connection, instead of a load.
    void reuse_zone_for_box();
    void start_box_window(std::size_t i, Clock::time_point now);
    void box_launch_action(ui::BoxLaunchAction action, int index);
    void hsbox_command(std::string_view args); // /hsbox (app/hsbox_command.h)
    // /hsbox's actions, run at the next update_box_launch as the Box Set window's buttons are: the command runs inside a
    // line's handling on conn_, which attaching to another box (or detaching) replaces.
    std::vector<std::pair<ui::BoxLaunchAction, int>> hsbox_actions_;
    // The in-game Box Set window's sets (ui::BoxPickView): the picked set's characters, ticked for this run only, and
    // Start, which adds the ticked ones to this window's launch (BoxLauncher::add) while this window plays.
    void update_box_pick(Clock::time_point now);
    void refresh_box_pick();
    void box_pick_action(ui::BoxPickAction action, int index);
    void start_box_entries();
    // The account this window plays (--account in a box window, else the login screen's), "" before a login.
    std::string box_self_account() const;
    // The status file of a window that started a launch and plays in it (BoxLauncher's self row), as a box window
    // writes its own, so other windows count its character as online. Removed once it no longer plays in one.
    void update_box_self_status(Clock::time_point now);
    void take_box_lock(platform::HeldLock& lock, const std::filesystem::path& dir, std::string_view account);
    // Once a frame in a box window: its status file and the launcher's commands; its login tried again.
    void update_box_child();
    void end_box_child(); // a box window leaving: its status file goes, so no one counts it as playing
    BoxStatus own_box_status() const;
    // A box window's login the login server did not answer (net::login_error_kind `kind`): tried again after a
    // growing wait. False when it is not (not a box window, another error, or tried enough).
    bool box_login_retry(std::string_view kind);
    // --account: the saved account's keyring password, then start_login(); else the login screen says why.
    void start_account_login();
    // The login screen's Characters list: logs in to the picked character's account (its saved password, or the
    // one typed), plays its world and enters it.
    void play_character();
    // The picture behind the pre-game and loading screens (ui/screen_pictures.h): a new one at random on coming to
    // the login screen, on zoning, and when the server whose pictures they are changes. Called first in draw_ui; the
    // picture beneath a screen is drawn last in it (draw_screen_picture_behind), after the screen's actions.
    void update_screen_picture();
    void draw_screen_picture_behind();
    // Records the character entered in the account's SavedAccount::character and world, for the next box login and
    // the Characters list.
    void note_entered_character(const std::string& name);
    bool try_enter_character(const std::string& name, bool return_home = false);
    // Records the characters this account's character select lists on this world (the Characters list), when they
    // changed since the last frame's.
    void note_listed_characters();
    // Reads the server's accounts again after a note_* wrote them, for the login screen.
    void reload_saved_accounts();
    // The login screen's Save, Delete and Open folder (client_app_login.cpp).
    void login_action(ui::LoginAction action);
    // The updater (client_app_update.cpp): started with the run, its news put in the login view each frame, the
    // login screen's update buttons, and what the end of the run does (run_client).
    void start_updater();
    void update_updater();
    void update_login_action(ui::LoginAction action);
    // The add-on manager (app/client_app_addons.cpp, docs/addons.md).
    void start_addons();
    void update_addons();
    void addons_login_action(ui::LoginAction action);
    // Deletes a hand-placed add-on the player asked to remove (app/client_app_addons.cpp).
    void remove_manual_row(const ui::AddonRowView& row);
    void update_addon_cfg_ask(const std::vector<InstalledAddon>& installed, const std::string& profile);
    void answer_addon_cfg(const std::string* place); // the place's key; null: the lines stay out
    // Find servers (app/client_app_server_index.cpp, docs/server-index.md): the view, from the add-on manager's
    // status as update_addons() has it, and its buttons.
    void update_server_index_view(const AddonsStatus& st);
    void server_index_login_action(ui::LoginAction action);
    std::vector<ServerFinderEntry> server_finder_; // what the view shows, with the add-on index's sources and keys
    std::vector<RequiredAddonCandidate> addon_requirement_candidates(const plugin::Rules& rules,
                                                                     bool verify_files = true) const;
    // The opted-in add-on policy (docs/plugins.md "Opt-in add-on policies"), each frame of a connection
    // (AddonAdmission): the cached rules only inform the login screen. No code is installed here.
    bool addon_world_allowed();
    // The Server add-ons warning (ui::AddonPolicyView, hs.AddonPolicy): a required add-on that failed in the world,
    // from AddonAdmission's failure; the player's Retry; the client's own window, drawn when the interface does not
    // replace it ("AddonPolicy") and until the player closes it (back for the next failure).
    void update_addon_policy_view();
    void retry_required_addons();
    void addon_policy_window();
    void show_addon_requirement(const std::vector<AddonRequirementProblem>& problems, std::string message);
    // Validate the proposed provider before loading it, and the actual copy after a rebuild.
    std::string proposed_upscaler_problem(std::string_view provider) const;
    std::string upscaler_addon_problem(const plugin::Rules& rules) const;
    // Starts the installed tool add-on `name` (tools/<name>/, docs/addons.md), told the data folder; false with
    // *error why not (not installed, its program gone, or the system would not start it).
    bool start_addon_tool(std::string_view name, std::string* error);
    // Hailstone Texture Studio's add-on name (projecthailstone/hailstone-texstudio): Options' "Texture Studio..."
    // starts it once it is installed, from that repository and signed with the project's add-on key
    // (kTextureStudioKey, the key the add-on index lists for the project's add-ons): the button starts a program by
    // name, so another add-on that took the name, or an unsigned one, is not started from it (its row's Start still
    // works, where the player sees what it is).
    static constexpr std::string_view kTextureStudio = "texstudio";
    static constexpr std::string_view kTextureStudioRepo = "projecthailstone/hailstone-texstudio";
    static constexpr std::string_view kTextureStudioKey =
        "1cec1c02c81c578912f0b8dcae84277c60ddb80271cfa28793cc06bc7ae51608";
    bool texture_studio_installed() const;
    bool start_texture_studio(std::string* error);
public:
    struct UpdateExit {
        bool install = false; // a downloaded update is installed now
        bool restart = false; // and started
    };
    UpdateExit update_exit();
private:
    // Logs in with this saved server: its assets folder becomes the GameDir's overlay, and what was read from the
    // game files before login is read again when the layers change (reload_server_files).
    void apply_server_profile(const ServerProfile& profile);
    // at_login false: the server's files came during the zone-in (net/server_files.h); the login music stays off.
    void reload_server_files(bool at_login = true);
    // The server's [assets] rule (net::server_asset_only) on the overlay, from what its folder holds now; true when
    // what counts changed.
    bool apply_asset_rules(const std::filesystem::path& profile_dir, const plugin::Rules* rules = nullptr);
    std::optional<std::set<std::string>> asset_only_; // the overlay files that count (nullopt: all)
    std::uint32_t asset_rules_serial_ = 0;             // the connection's server_rules_serial() last seen
    // Makes the user interface `id` (a folder of ui/; empty: hailstone.ini ui.name) the running one, when it is not
    // already: a new Lua state with its scripts and settings. Only before character select, where no Lua window is up.
    void use_ui_pack(std::string_view id, bool force = false);
    // The pack to load for `selected` on this screen: the login and server select screens (the password, the add-on
    // manager) are always a pack Hailstone ships (ui::trusted_ui_pack), the selected one's built-in base or Modern;
    // from the character select on, the selected pack itself.
    const ui::UiPack* ui_pack_for_screen(const ui::UiPack* selected) const;
    // Loads the selected pack once the screen allows it (after the login), the built-in one when it no longer does.
    void follow_ui_pack_screen();
    ui::lua::LuaUi::DataRoots ui_data_roots(const ui::UiPack* pack) const;
    bool select_ui_pack(std::string_view id); // persist an exact installed choice, then queue its safe-frame load
    void refresh_ui_packs(bool force = false);
    ui::InterfaceStatus interface_status() const;
    // The loaded plugins' windows for this UI pack (<plugin folder>/ui/<pack>/) into the Lua UI, and the bridge into
    // the hs API (plugin/ui_bridge.h).
    void sync_plugin_windows();
    // What a plugin's code in the Lua UI runs under: a plugin::CallerScope with that plugin's capabilities
    // (LuaUi::set_caller_scope).
    ui::lua::LuaUi::CallerScope lua_caller_scope();
    // Whether a plugin's code in the Lua UI may use the player's clipboard: only an owner with every capability, as
    // for a script (LuaUi::set_clipboard_check).
    ui::lua::LuaUi::ClipboardCheck lua_clipboard_check();
    // The user interface the current server uses from its next login (its profile's, else ui.name).
    std::string wanted_ui_pack() const;
    void update_login();
    // The login server's worlds into server_view_: favourites first, then by name; the picked world stays picked.
    void take_server_list();
    void list_worlds();
    // Marks or unmarks the server select's row as a favourite (hailstone.ini login.favorite_worlds.<profile>).
    void toggle_favorite_world(int row);
    std::string world_key(std::string_view what) const;
    // The 302 / 114 play reply's question ("remove the character still logged in?"), Yes / No to the login client.
    void draw_kick_question();
    void update_connection();
    void show_zone_client_messages(bool collapse);
    // The OS window's title: the picked server's name, and the character's in the world (client_window_title).
    void update_window_title();
    // The original's slash commands that act on the client (app/client_app_commands.cpp), by handler name; true =
    // handled. GameConnection::run_slash_command hands them over.
    bool client_command(std::string_view handler, const std::string& args);
    void open_character_import();
    void draw_character_import();
    void open_settings_profiles();
    void close_settings_profiles(bool leaving);
    void draw_settings_profiles();
    bool profiles_available() const;
    void load_settings_profiles(std::optional<ProfileEvent> event);
    void show_settings_profiles();
    void close_character_import();
    bool character_import_target_active() const;
    CharacterImportUi::Preview preview_character_import(const CharacterImportUi::Choice& choice);
    CharacterImportUi::Result apply_character_import(const CharacterImportUi::Selection& selection);
    CharacterImportUi::Result restore_character_import();
    bool has_character_import_restore() const;
    void refresh_imported_settings(std::span<const std::string> ids);
    std::string character_import_market_error(std::string_view id) const;
    // /channel, /url, /www and /outputfile (app/client_app_info.cpp).
    bool client_info_command(std::string_view handler, const std::string& args);
    void outputfile_command(const std::string& args);
    // `gpu_reload`: the same zone again after a lost GPU device (recover_device): its weather, missiles in flight
    // and sounds go on, as they would have had the device not been lost.
    void load_zone(const std::string& short_name, bool gpu_reload = false);
    // load_zone's two long parts, for the login screen's scene, which takes a frame for each: the zone with its
    // renderers (zone_ is empty when it cannot be loaded), then the character models. False: the device was lost.
    bool load_zone_scenery(const std::string& short_name, bool gpu_reload);
    bool load_zone_actors(const std::string& short_name);
    void unload_zone(bool gpu_reload = false);
    // What a load of `zone` is made from now. On the main thread, with a device.
    ZoneInputs zone_inputs(const std::string& zone);
    // The experimental classic-zone looks (display.classic_*), for either renderer's build.
    void set_classic_options(render::ZoneRenderOptions& options) const;
    // The Options window's settings are its Ultra preset's (render::kUltraPreset).
    bool ultra_preset() const;
    void start_zone_ahead(const std::string& zone);
    // The zone the server is sending us to, before it answers for it (GameConnection::take_announced_zone).
    void zone_announced(const std::string& zone);
    // A lost GPU device (docs/research/device-loss.md, app/client_app_device.cpp): everything holding the device's
    // objects goes, the device is made again (tried for a while) and so is all of it; the zone is loaded again behind
    // the loading screen. The connection, the game and the UI's state carry on. Throws when it gives up.
    // A new member that owns GPU objects (and is not per zone) must be reset and made again there.
    void recover_device();
    void release_scene_resources();
    void rebuild_device(const std::string& zone_name, bool all_art, render::Vsync saved_vsync,
                        DeviceLossAction action);
    // The spell effects, bolts, emitters and glows (made at start, again when the game files change and after a lost
    // device).
    void make_effect_renderers();
    // The precipitation's definitions (Resources/Precipitation/default.ini) and textures, and the sky's colour maps
    // (Resources/Sky), once the asset folder is known.
    void load_precipitation();
    // One frame of the falling drops and flakes (game/precipitation.h): after weather_.update.
    void update_precipitation(float dt, float sky_hour);
    // The characters near the camera that the modern look's drops end at (render/rain_bodies.h), as last drawn; null
    // with the classic lighting, whose drops are the original's.
    const render::RainBodies* rain_bodies();
    void update_zone_environment();
    void update_zone_environment_emitters();
    void set_zone_sky_model(std::uint8_t sky);
    void update_zone_post_effects(double now);
    // The scene behind character select and creation (app/client_app_pregame.cpp): CEverQuest::StartNetworkGame's
    // zone 190 (clz), or Hailstone's own scene, with the model player (the local player of GameState 1 / 2) at 0, 0
    // on the floor, the scene's hour (noon in clz), and the
    // EQCamera_User of game/char_select_camera.h. update_pre_game loads it, keeps the model on the character selected
    // or being made and steps the camera; pre_game_scene() says whether the frame draws it.
    void update_pre_game(float dt);
    bool pre_game_scene() const {
        return pre_game_loaded_ && pre_game_world_ &&
               (screen_ == Screen::Characters || screen_ == Screen::Create ||
                (screen_ == Screen::Login && login_scene_shown_));
    }
    std::uint32_t pre_game_hidden_id() const { return pre_game_hidden_ ? kModelPlayerId : 0; }
    // The login screen's scene (app/client_app_login_scene.cpp): prepared and loaded through LoginSceneGate, dressed
    // and framed for the picked character, dropped when the screen, the option or the server changes.
    void update_login_scene();
    void update_login_cover(const LoginSceneWish& wish);
    void stop_login_cover(LoginCoverEnd why);
    void prepare_login_scene(const LoginSceneWish& wish);
    void advance_login_scene_prepare();
    LoginSceneRequest login_scene_request() const;
    void take_login_scene_files(LoginSceneFiles files);
    void load_login_scene();
    void step_login_scene_load(const LoginSceneWish& wish);
    void dress_login_scene(const SavedCharacter& character); // the picked row, when the model does not wear it yet
    void drop_login_scene();
    void update_login_camera();
    std::shared_ptr<const assets::CharacterModel> login_scene_model();
    // The zone candidates for display.select_scene, in order; read only when a scene is wanted.
    std::vector<std::string> pre_game_scene_zones() const;
    // Play from the login screen with the scene option on: the loading screen while the login runs (app/login_launch.h).
    void update_play_launching();
    void draw_play_loading_screen();
    void load_pre_game_scene(const std::vector<std::string>& zones);
    // Its parts after the zone: the light, fog and sky (false: the device was lost), and the model player's world.
    bool set_pre_game_look();
    void make_pre_game_world(std::shared_ptr<const game::HeightTables> heights);
    // The loaded scene's flames and smoke as spheres the login camera keeps out of; fixed once per scene load.
    void collect_login_scene_obstacles();
    void show_select_model();        // CCharacterListWnd::SelectCharacter's model (SetPlayerAppearanceFromPInfo)
    void sync_create_model();        // the client's own creation screen (no stock CharacterCreation): its choices
    void switch_model_player();      // CharSelect_SwitchPlayerModel's heights, floor and camera
    game::CCreateInputs ccreate_inputs() const;
    // What CDisplay::SetCCreateCamera reads of a spawn (the model player, or the player in game).
    game::CCreateInputs ccreate_inputs_for(const game::Spawn& m, const game::HeightTables* tables) const;
    game::Spawn* model_player();
    static constexpr std::uint32_t kModelPlayerId = 1;
    // The missiles in flight (game/missiles.h): the server's new ones launched (their source's attack animation,
    // its length the delay), stepped, and handed to the world objects to draw. Once a frame in game.
    void update_missiles();
    void update_local_animation();
    void apply_missile_particle_cues();
    // The spell bolts' clock (app/spell_bolts.h), in seconds.
    static double bolt_clock() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }
    game::MissileList missiles_;
    struct MissileParticleEffect {
        game::Missile missile;
        int stage;
    };
    // An effect's placement at dispatch, or the serial whose effects end. Replay in event order after posing.
    std::vector<std::variant<MissileParticleEffect, std::uint32_t>> missile_particle_cues_;
    void enter_zone();
    void update_player(float dt);
    // The world's mouse presses and releases (__ProcessMouseEvents): the mouse look (game/mouse_look.h), the left
    // click to act on (left_click_) and whether the right release clicks (right_click_).
    void update_mouse_look();
    void tilt_view(float delta);
    // A movement key command (game/mechanics/controls.h execute_movement_command) to the controls; CENTERVIEW's
    // CameraAngle = 0 in the first person camera is here, as the pitch is pitch_.
    void movement_command(int command, bool down, bool accept);
    // SetCameraType @0x48adf0 (game/cameras.h). Into or out of the isometric camera (7) the field of view
    // changes to its own and back.
    void set_camera_type(int type);
    void apply_shoulder_offset(int value);
    // /camera (Hailstone's own): which camera, and the isometric camera's settings.
    void camera_command(const std::string& args);
    // CDisplay::ToggleView @0x494160 (TOGGLECAM, the hot button's): the next camera of game::toggle_view_next.
    void toggle_view();
    // The gamepad's camera button (Hailstone's own): first person, or the camera behind the player at its last
    // distance.
    void set_view(bool behind);
    // Cameras 1..5: the spawn they follow (the player, as drawn this frame), and their update into camera_.
    game::CameraTarget camera_target(const glm::vec3& feet) const;
    void update_game_camera(const glm::vec3& feet);
    // unk_EQCamera_SetPosition's sweep for the third-person cameras (game/cameras.h).
    game::CameraSweep camera_sweep() const;
    const game::Spawn* view_actor() const;
    std::uint8_t view_actor_posture(const game::Spawn& actor) const;
    // The view actor's eye. The rendered first-person view follows the actor's crouch.
    glm::vec3 eye_position(bool first_person_view = false) const;
    std::optional<glm::vec3> first_person_sit_position(float dt);
    void draw_ui(float fps, const AbilityView& ability);
    bool update_in_game_ui(AbilityView& ability);
    // The listener's place, environment and room (audio/listener.h) and the global music selections
    // (audio/music_manager.h), once a frame.
    void update_listener();
    game::SceneFogFrame scene_fog_frame(float sky_hour, double t);
    void update_music();
    // The `hs` table of the Lua UI over this client's state.
    void register_ui_api(lua_State* L);
    void trace_spawn(float dt);
    // The floor game::WorldState::ground_npcs measures a spawn against: the zone's and the doors', the higher.
    std::optional<float> grounding_floor(const glm::vec3& p) const;
    void draw_nameplates(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& scene_view_proj,
                         render::Extent extent, float far_plane, float dt, double seconds);
    glm::vec3 actor_nameplate_head(const game::Spawn& spawn, glm::vec3 base) const;
    // The characters as this frame's renderer drew them (app/drawn_actors.h): Vulkan's actor renderer or Direct3D 12's
    // portable actors; null while neither exists (no zone, no character select). Valid while that renderer is.
    const DrawnActors* drawn_actors() const;
    // The M2 debug commands' overrides on whichever renderer draws the actors (render::ActorRenderer's or
    // render::PortableActors' of the same names); debug_actors: false with neither.
    bool debug_actors() const { return actor_renderer_ || portable_actors_; }
    std::shared_ptr<const assets::CharacterModel> debug_model_for(const game::Spawn& spawn) {
        if (actor_renderer_) return actor_renderer_->model_for(spawn);
        return portable_actors_ ? portable_actors_->model_for(spawn) : nullptr;
    }
    void debug_set_spawn_model(std::uint32_t id, std::shared_ptr<const assets::CharacterModel> model) {
        if (actor_renderer_) actor_renderer_->set_spawn_model(id, std::move(model));
        else if (portable_actors_) portable_actors_->set_spawn_model(id, std::move(model));
    }
    void debug_set_item_swap(std::uint32_t from, std::uint32_t to) {
        if (actor_renderer_) actor_renderer_->set_item_swap(from, to);
        else if (portable_actors_) portable_actors_->set_item_swap(from, to);
    }
    void debug_clear_item_swaps() {
        if (actor_renderer_) actor_renderer_->clear_item_swaps();
        else if (portable_actors_) portable_actors_->clear_item_swaps();
    }
    void receive_chat_bubble(const net::ChatEvent& event);
    void draw_chat_bubbles(const glm::mat4& view_proj, Clock::time_point now);
    void draw_group_indicators(const glm::mat4& view_proj);
    void clear_chat_bubbles();
    // The 3D target indicator (app/target_ring.cpp, game/target_indicator.h): the ring at the target's feet, drawn
    // on the world depth snapshot after opaque characters and before begin_translucent.
    void make_target_ring_renderer();
    void add_target_rings(render::TargetRingBatch& batch, double seconds);
    // This frame's rings into frame_rings_; false: none show. Once a frame: it advances their turn.
    bool collect_target_rings(bool in_game, double seconds);
    // Hands frame_rings_ to the ground's own shaders where they can paint them whole (VkContext::set_ground_rings).
    bool ground_paints_rings(render::VkContext& vk);
    void draw_target_ring(const render::FrameInfo& frame, const glm::mat4& view_proj, float far_plane, bool modern);
    render::TargetRingBatch frame_rings_;
    // Direct3D 12's: this frame's rings for the module (rhi::Rings) into portable_rings_, or null when none show.
    // The world's depth is copied before draw `world_end` and the rings drawn before draw `draw_at` (indices into the
    // frame's draws as submitted).
    const render::rhi::Rings* portable_target_rings(bool in_game, const glm::mat4& view_proj, float far_plane,
                                                    const glm::vec4& haze, double seconds, std::uint32_t world_end,
                                                    std::uint32_t draw_at);
    render::rhi::Rings portable_rings_;
    bool target_rings_shown() const; // the option on and a personal or raid assist target in the world
    std::array<std::uint32_t, 3> raid_assist_ring_targets() const;
    mutable std::optional<game::TargetIndicatorSettings> target_indicator_; // TargetIndicator.ini, read on first use
    // Hailstone's look (game::target_ring_look): the target it last showed and since when, the dashes' turn.
    std::uint32_t ring_target_ = 0;
    double ring_target_since_ = -1.0;
    double ring_last_seconds_ = -1.0;
    float ring_spin_ = 0.0f;
    bool ring_cues_ = true;  // display.target_ring_cues: the sweep on a new target, the pulse while attacking
    bool ring_xray_ = false; // display.target_ring_xray: the hidden part shows faintly through
    game::TargetRingColors ring_colors_; // display.target_ring_color.*, _opacity, _glow (Options > Display "Target Ring")
    int ring_max_size_ = game::kTargetRingMaxSizeOff; // display.target_ring_max_size, 0 off (Hailstone's cap)
    void load_ring_colors();
    const game::TargetIndicatorSettings& target_indicator() const; // read on first use
    std::optional<int> ring_option(std::string_view name) const;
    bool set_ring_option(std::string_view name, int value);
    void draw_text_overlay();
    void draw_resume_banner(); // the zone resume's "Reconnecting to the zone..." (CR3)
    void update_combat_input();
    // The gamepad (app/client_app_gamepad.cpp; docs/gamepad.md, a client extension), once a frame before the UI
    // frame: its mode, and in game mode its key commands (pad_events_, run with the keys' in update_player), its own
    // actions, the camera; in cursor mode the pad's pointer.
    void update_gamepad(float dt);
    void pad_action(const game::PadEvent& e);
    void pad_key(game::KeyCommand c);
    void pad_camera(const platform::GamepadState& pad, float dt);
    void pad_cursor(const platform::GamepadState& pad, float dt);
    void pad_interact();
    void pad_cancel();
    bool pad_window_takes_b_ = false; // a UI window closed itself on this B (hs.gamepad.takes_b)
    void pad_target_group();
    void release_pad_game_input();
    // The original's key map (app/actions_ui.h, game/keymap.h): one command started or ended by a key.
    void key_command(const game::KeyMap::Event& e);
    PingControl pings_;
    void update_pings();
    void ping_command(std::string_view args);
    void ping_key(const game::KeyMap::Event& e);
    bool ping_mouse(bool left_pressed, bool right_pressed);
    PingTarget ping_actor(std::uint32_t id) const;
    PingTarget ping_at_cursor(bool ground_only, bool fallback);
    void choose_ping(game::pings::Kind kind, PingAim aim);
    void send_ping(game::pings::Kind kind, PingTarget target);
    void show_ping(const game::pings::Ping& ping);
    void draw_ping_controls();
    void draw_ping_markers(const glm::mat4& view_proj);
    void add_ping_rings(render::TargetRingBatch& batch) const;
    void chat_key(int slot);
    void screen_keys();
    // __ExecuteCmd(0x1ec) (key 492, /facepick): the player customization window.
    void player_customization_key();
    AbilityView ability_view() const;
    std::optional<bool> can_see_spawn(std::uint32_t id) const;
    bool world_line_of_sight(const glm::vec3& from, const glm::vec3& to,
                             const game::IsoReveal* reveal = nullptr) const;
    void prepare_target_cycle();
    std::optional<float> melee_range_to(std::uint32_t id) const;
    void abilities_test(MovementKeys& mk);
    void melee_test(MovementKeys& mk);
    void face_target();
    // The frame's lighting for every renderer: the scene light, and in the modern mode the daylight `sky`, the
    // player's carried light and the zone's lights near the camera.
    // `moving`, when given: the carried light and the spells' as the light list has them, for their shadows
    // (render::PointShadows::set_dynamic).
    render::SceneLighting scene_lighting(const game::SceneLight& scene, const render::Daylight& sky,
                                         render::DynamicShadowLights* moving = nullptr) const;
    // This frame's fireflies and wisps and their lights, before scene_lighting. On this thread, before the grass is
    // recorded or built.
    void update_night_life(bool shows, bool outdoor, float hour, double seconds);
    void lighting_command(std::string_view args);
    // MQ's window methods read in a line (mq::Context::window_act): a click goes as /notify sends it, DoOpen and
    // DoClose show or hide the stock window.
    bool window_act(std::string_view window, std::string_view child, std::string_view action);
    // The shared asset cache's folder (docs/layout.md "Shared archive memory").
    static std::filesystem::path shared_cache_dir() { return platform::cache_dir() / "assets" / "v1" / "pfs"; }
    // The disk budget this run's cache started with, in MiB; 0 while it is off.
    int shared_cache_started_mib_ = 0;
    // The Advanced tab's shared_memory_disk_mb: the cache's files, in MiB rounded up (-1 when the folder cannot be
    // read), read again at most every 2 seconds, as the tab asks each frame (client_app_options.cpp).
    int shared_cache_disk_mib() const;
    mutable std::optional<std::chrono::steady_clock::time_point> shared_cache_disk_at_;
    mutable int shared_cache_disk_mib_ = 0;
    // /beep [sound]: the chosen Beep sound, a game sound by name, or MQ's tone (client_app_options.cpp).
    void beep_command(std::string_view args);
    static constexpr const char* kBeepTone = "Tone"; // option_choices("beep_sound")[0]
    // option_choices("beep_sound"): the tone, the short list (beep_featured_ entries), every other sound file; kept
    // for the sound system they were read from (client_app_options.cpp).
    const std::vector<std::string>& beep_choices() const;
    mutable std::vector<std::string> beep_choices_;
    mutable std::size_t beep_featured_ = 0;
    mutable const audio::AudioSystem* beep_choices_for_ = nullptr;
    static constexpr double kBeepToneHz = 1280.0;    // MQ's Beep(0x500, 250)
    static constexpr std::uint32_t kBeepToneMs = 250;
    // MacroQuest's player commands (/itemnotify, /notify, /nomodkey ...: app/player_commands.h), made with automation_.
    std::unique_ptr<PlayerCommands> player_commands_;
    bool server_management_ui() const { return lua_ui_ && ui_host_.trusted_ui && ui_name_ == "modern"; }
    // Config::get_float: NaN and the infinities are the fallback, so a bad hailstone.ini value never reaches a
    // matrix or a clamp that lets NaN through.
    float config_float(std::string_view key, float fallback) const { return config_.get_float(key, fallback); }
    // The Options window's Display page (app/lua_ui_dialogs.cpp OptionsWindow): its controls as whole steps (combo box
    // choices, slider ticks 0..20); nullopt for a name that is not a display setting.
    std::optional<int> display_option(std::string_view name) const;
    bool set_display_option(std::string_view name, int value);
    // Every option the Options window (ui/<pack>/options.lua: hs.Option / hs.SetOption) shows, by name
    // (app/client_app_options.cpp): the display ones above, the window and frame ones (video_option), the names,
    // mouse and sound settings; nullopt for a name the client does not have.
    std::optional<int> option_value(std::string_view name) const;
    // The server's hailstone.cfg rules for this session (net::GameConnection::server_rules), or null.
    const plugin::Rules* server_rules() const { return conn_ && conn_->server_rules() ? &*conn_->server_rules() : nullptr; }
    void set_option_value(std::string_view name, int value);
    // Hailstone: the Test button of the Individual Sounds window (audio/individual_sounds.h).
    bool play_sound_test(std::string_view option);
    // A combo box's choices the client fills ("resolution": the display's modes); empty for others.
    std::vector<std::string> option_choices(std::string_view name) const;
    // The Light Tweaks sliders as they are, and a preset's applied and saved (app/light_tweaks.h).
    LightTweaks light_tweaks() const;
    void apply_light_tweaks(const LightTweaks& values);
    // The same for the Grass sliders (app/grass_tweaks.h). A preset chosen over custom ones keeps those for Custom.
    GrassTweaks grass_tweaks() const;
    void apply_grass_tweaks(const GrassTweaks& values);
    void choose_grass_tweaks(int entry);
    // The window mode, resolution, vertical sync, frame caps, field of view (hailstone.ini display.*); at start
    // and as the Options window changes them.
    std::optional<int> video_option(std::string_view name) const;
    bool set_video_option(std::string_view name, int value);
    // The login a restart logs in with again (app/client_restart.h), and the restart itself: this client's
    // arguments for a new process, which is started before this one closes. False (said in chat) when it cannot.
    RestartLogin restart_login() const;
    bool restart_client();
    // The window's mode at start (display.window_mode, display.resolution: shared, so only then).
    void apply_video_options();
    // A box set's other window, its character's file attached: the window as that character keeps it (its mode, and
    // in a window its size, place and maximized), when the file has its own.
    void apply_character_window();
    // window.*: the window's normal place and size and whether it is maximized (the character's, in a box window).
    void remember_window_geometry();
    // Vertical sync, the frame caps and the field of view (apply_settings).
    void apply_frame_options();
    void apply_vsync(); // display.vsync, or off while a /debug_perf_gather is not held (PerfGather::unheld)
    // The hero's forge filter in force (hailstone.ini display.hero_forge_filter once the Options window has
    // set it, else the character library's, from the shared defaults), and putting the saved one
    // on the zone's character library (client_app_zone.cpp, and as the option changes).
    std::uint32_t hero_forge_filter() const;
    void apply_hero_forge_filter();
    // Sets game_'s base folder (core/asset_folder_choice.h), running the asset-folder picker when nothing usable is
    // known; false when the player quit it (app/client_app_options.cpp).
    bool choose_asset_folder();
    // The GPU in use and the CPU's threads (render/graphics_tier.h GpuProfile).
    render::GpuProfile graphics_profile() const;
    // render::first_start_graphics on hailstone.ini, saved and logged.
    void detect_graphics_at_first_start();
    // The Options window's "Change Asset Folder" (assets.pick) once the login screen is idle: the picker again, its
    // folder made game_'s base and the game files read again (reload_server_files); Cancel keeps the folder. Not
    // with --game-dir or EQ_GAME_DIR, which the picker does not change.
    void change_asset_folder_at_login();
    // Makes `folder` the asset folder while the login screen is idle: remembered as assets.path once the game runs
    // with it, and the game files read before the login read again. False when it cannot be used (logged).
    bool switch_asset_folder(const std::filesystem::path& folder);
    // The login screen's Game files row: the folder in use, then the ones used before, each checked (RoF2, live,
    // gone).
    void refresh_game_folders();
    // hailstone.ini assets.classic as game_'s classic folder (GameDir::set_classic): with a live base its copies of
    // the zones live changed come first (classic_preferred_file). Not with --game-dir / EQ_GAME_DIR.
    void apply_classic_folder();
    // The screenshot key (the key map's SCREENCAP, or Print Screen while no other command has it) and /screenshot:
    // the next frame goes to a new screenshots/hailstone-<date>-<time>.png (platform::new_screenshot_path).
    void take_screenshot();
    // Bug reports (app/client_app_bugreport.cpp): the UiHost hooks, a report with the client's facts and files
    // added, and the report made at the start from the last run's crash.
    void wire_bug_reports(UiHost& h);
    void leave_character(); // the connection gone (camp, logout, link death): the character's state let go
    // The settings read into the client and applied: at start, and again when a character's settings take over from
    // hailstone.ini or give way to it (use_character_settings). The settings taken only at start are shared
    // (Config::is_shared_key), so they are not read again.
    void apply_settings();
    // Hailstone: the character's settings (its hailstone.ini, Config::attach_character) over the shared ones from
    // the entry into the world; an empty folder goes back to the shared ones. Nothing happens for the folder in use.
    void use_character_settings(const std::filesystem::path& character_dir);
    // What the command line set, which the saved settings do not change (apply_settings).
    std::optional<int> clip_plane_arg_, max_fps_arg_;
    bool settings_applied_ = false; // apply_settings has run once
    // The connection's settings (the combat and camp switches, ground_npcs, illusion_mounts): as it is made, and again
    // with a character's settings.
    void apply_connection_settings();
    std::future<std::optional<SavedBugReport>> save_bug_report(BugReport report);
    // The client's facts, files and the screenshot's bytes into a report, as they are now (at its Send).
    void fill_bug_report(BugReport& report);
    // The account names and home folder a report takes out of its files (BugReport::accounts, home).
    void add_private_names(BugReport& report) const;
    void report_last_crash();
    void poll_crash_note(); // takes a crash report note's save once done, and starts the one waiting
    bool print_screen_takes_screenshot() const;
    // The spawns PlayerZoneClient::IsInvisible hides for Hide Traders and Hide Buyers (GameConnection::market_hidden),
    // gathered each frame: not drawn, named or clicked.
    void update_market_hidden(bool in_game);
    // Hailstone's head tracking (render/head_look.h): who looks at whom this frame, for either renderer; nobody
    // before the game (character select) or with display.head_tracking off.
    render::HeadLookTargets head_look_targets(bool in_game) const;
    // One frame of the NPCs near the player (display.npc_looks), before head_look_targets.
    void update_head_look(bool in_game, float dt);
    render::HeadLookNear head_look_near_;
    // Invisible or hidden as the name plates mark it (GameConnection::name_invisibility).
    bool head_look_invisible(std::uint32_t id) const;
    // The viewer's see-invisible rank for a batch of spawn_invisible tests: GameConnection::see_invisible_rank
    // builds the character sheet, so it is asked only when some spawn is hidden at a rank (0 otherwise, which no
    // test then reads). Drawing asks once a frame; lighting reads market_hidden_.
    std::int32_t viewer_see_invisible_rank() const;
    std::unordered_set<std::uint32_t> market_hidden_;
    game::PlateFade plate_fade_; // each overlapped name's fade toward its target alpha (game/nameplate_overlap.h)
    // The spawn not to draw: the active view actor in first person.
    std::uint32_t hidden_spawn() const {
        return camera_type_ != game::kCameraFirstPerson || ui_host_.customization_zoom >= 0 ? 0u
            : conn_->world().view_spawn_id();
    }
    // display.smaa as hailstone.ini (or --smaa) has it, the default when it has none; anything unknown is off.
    render::SmaaPreset saved_smaa_preset() const {
        const auto saved = config_.get("display.smaa");
        if (!saved) return unsaved_smaa_preset(config_.get("display.msaa").has_value());
        return render::parse_smaa_preset(*saved).value_or(render::SmaaPreset::Off);
    }
    // display.msaa (samples, read at start-up), display.smaa (off | low | medium | high | ultra: SMAA 1x of the final
    // picture, render/smaa.h; read every call, so a change applies at once; the renderer skips it on more than one
    // sample or under a temporal upscaler), display.tonemap (auto | none | agx | aces; auto is AgX with the modern
    // lighting and none with the classic), display.exposure (EV), display.shadows (the shadow map's size per cascade,
    // 0 off; the modern lighting only), display.ao (screen-space ambient occlusion, the modern lighting only),
    // display.ao_half (that AO worked out at half size; on by default), display.distance_blur,
    // display.depth_prepass (the zone's depth pre-pass, the modern lighting only; switched from the next frame),
    // display.zone_light (off | 1x1 | 2x1 | 2x2, 2x2 by default: the zone's light in a pass of its own,
    // render/zone_light_pass.h),
    // display.actor_lamps (exact | fast: Character Lamp Light, render/actor_lamps.h),
    // display.shadow_keep (the sun cascades kept between frames: render/shadows.h ShadowCascadeCache),
    // display.bloom (0 off .. 1), display.brightness / contrast / gamma (the grade after the
    // tonemap), display.render_scale (percent, 33..100: below 100 the upscaler upscales), display.sharpness (0..1) and
    // display.upscaler (off, the default | fsr1 | fast | taa | fsr3; off, fsr1 and fast switch among each other at
    // once, taa and fsr3 apply at start-up: render/temporal.h). The Options window's Display page sets them
    // (display_option / set_display_option).
    void apply_scene_options() {
        render::SceneOptions scene;
        // The sample count stays the one of the first call after the renderer is made: its pipelines are built for
        // it, and scene targets of another count under them lose the device on some drivers (Intel on Windows). The
        // quality set and the upscaler are taken then too (the temporal upscaler draws with one sample, so it changes
        // the pipelines' count). A change in the Options window is saved and shows at the next start, or at once
        // with the window's Apply, which makes the renderer again (app/graphics_apply.h, request_graphics_apply).
        if (!graphics_at_start_) reset_graphics_at_start();
        scene.msaa = graphics_at_start_->msaa;
        scene.smaa = saved_smaa_preset();
        scene.quality = graphics_at_start_->quality;
        scene.modern_lighting = lighting_mode_ == render::LightingMode::Modern;
        scene.upscaler = graphics_at_start_->upscaler;
        // Fast upscale: the same Fsr1 path as Off and FSR 1, so it switches at once without Apply.
        scene.fast_upscale =
            fast_upscale_available() && config_.get_string("display.upscaler", "off") == render::kUpscalerFast;
        // Frame generation (render/frame_gen.h): applied at once (the swapchain is made again); only with a temporal
        // upscaler, which the device checks. It keeps vertical sync on: off while a measuring run is not to be held.
        scene.frame_gen = config_.get_bool("display.frame_gen", false) && !perf_gather_.unheld();
        std::string tonemap = config_.get_string("display.tonemap", "auto");
        scene.tonemap = tonemap != "auto" ? render::parse_tonemap(tonemap) : render::automatic_tonemap(lighting_mode_);
        scene.exposure = std::strtof(config_.get_string("display.exposure", "0").c_str(), nullptr);
        scene.shadow_size = static_cast<std::uint32_t>(std::clamp(config_.get_int("display.shadows", 2048), 0, 8192));
        scene.light_shadows = static_cast<std::uint32_t>(
            std::clamp(config_.get_int("display.light_shadows", 8), 0, static_cast<int>(render::kMaxPointShadows)));
        scene.light_shadow_size =
            static_cast<std::uint32_t>(std::clamp(config_.get_int("display.light_shadow_size", 512), 128, 1024));
        scene.ambient_occlusion = config_.get_bool("display.ao", true);
        scene.ao_half = config_.get_bool("display.ao_half", true);
        scene.distance_blur = config_.get_bool("display.distance_blur", true);
        scene.depth_prepass = config_.get_bool("display.depth_prepass", true);
        scene.zone_light =
            render::parse_zone_light_rate(config_.get_string("display.zone_light", render::kZoneLightDefaultName))
                .value_or(render::ZoneLightRate::Off);
        scene.actor_lamps = render::parse_actor_lamp_light(config_.get_string("display.actor_lamps", "fast"))
                                .value_or(render::ActorLampLight::Fast);
        scene.shadow_keep = config_.get_bool("display.shadow_keep", true);
        scene.tile_parts_off = tile_parts_off_;
        scene.color_grade = config_.get_bool("display.color_grade", true);
        scene.bloom = std::clamp(config_float("display.bloom", 0.5f), 0.0f, 1.0f);
        scene.brightness = config_float("display.brightness", 0.0f);
        scene.contrast = config_float("display.contrast", 1.0f);
        scene.gamma = config_float("display.gamma", 1.0f);
        scene.render_scale = static_cast<float>(std::clamp(config_.get_int("display.render_scale", 100), render::kMinRenderScalePercent, 100)) / 100.0f;
        if (scale_edit_.pending()) scene.render_scale = display_.scene_options().render_scale;
        scene.sharpness = std::clamp(config_float("display.sharpness", 0.5f), 0.0f, 1.0f);
        // Upscaling off (render/temporal.h upscaling_off): full size and no frame generation, at once; a temporal
        // upscaler the client started with stays on as anti-aliasing until the next start.
        if (render::upscaling_off(config_.get_string("display.upscaler", "off"))) {
            scene.render_scale = 1.0f;
            scene.frame_gen = false;
        }
        if (safe_graphics_) scene.limit_after_device_loss();
        display_.set_scene_options(scene, shader_dir_);
    }
    // hailstone.ini a moment after the Options window's last change (app/config_save_debounce.h): the settings
    // apply at once, the file is written from the frame loop once the changes stop, and at once before anything that
    // needs it written (quit, a character's settings taken up or left).
    void save_config_soon() { config_save_.mark(Clock::now()); }
    void flush_config() {
        if (config_save_.take_pending()) config_.save(config_path_);
    }
    ConfigSaveDebounce config_save_;
    render::RenderScaleEdit scale_edit_;
    // apply_scene_options: what the renderer was made with (the client's start, or the last Apply), and those keys as
    // saved then: what a lost device soon after an Apply goes back to (graphics_apply_).
    std::optional<RestartGraphics> graphics_at_start_;
    GraphicsSnapshot graphics_keys_at_start_;
    GraphicsApplyGuard graphics_apply_;
    bool graphics_apply_requested_ = false; // recover_device: the renderer restart is an Apply, counted as no loss
    bool graphics_reverted_ = false;        // the last Apply was undone: it failed or lost the device (Options' note)
    int graphics_applies_ = 0; // Applies made or undone (Option "graphics_applied"): the window reads anew
    // Options > Graphics' Apply (set_display_option "apply_graphics"): drains the device and has the next frame make
    // the renderer again, uncounted (recover_device). False when nothing can be applied now (graphics_apply_now).
    bool request_graphics_apply();
    GraphicsApply graphics_apply_now() const;
    void reset_graphics_at_start();
    // Puts back the settings from before a recent Apply; false when there was none. `error`: why the renderer could
    // not be made with the new ones, empty for a lost device.
    bool revert_recent_graphics_apply(std::string_view error = {});
    DeviceLossPolicy renderer_restarts_;
    DeviceLossPolicy device_loss_; // recover_device: when to give up
    bool safe_graphics_ = false;   // recover_device: frame generation and upscalers off after a second lost device
    // Fast upscale (SceneOptions::fast_upscale): Vulkan alone (Metal is Vulkan's module without portable()).
    bool fast_upscale_available() const { return !display_.portable() && choice_.name() != "metal"; }
    // The upscalers after the client's: the renderer's own and those installed (render/upscaler_provider.h
    // upscaler_choices_after_client) and not switched off. The Options window asks every frame it is open, so the
    // folder is listed once and again only after the add-on manager changed something (update_addons).
    const std::vector<std::string>& upscaler_providers() const {
        if (!upscaler_providers_)
            upscaler_providers_ = render::upscaler_choices_after_client(
                built_in_upscalers(),
                upscaler_providers_on(render::installed_upscaler_providers(platform::upscalers_dir()), addon_switches_));
        return *upscaler_providers_;
    }
    const std::vector<render::BuiltInUpscaler>& built_in_upscalers() const {
        if (!built_in_upscalers_) built_in_upscalers_ = display_.built_in_upscalers();
        return *built_in_upscalers_;
    }
    mutable std::optional<std::vector<render::BuiltInUpscaler>> built_in_upscalers_;
    mutable std::optional<std::vector<std::string>> upscaler_providers_;
    // The player's switches of every add-on (core/addon_switch.h): read at start and with the add-on list (update_addons).
    AddonSwitches addon_switches_;
    // An animation pack folder (animations/<name>) the player switched off: it is not offered and loads nothing.
    bool animation_pack_switched_off(const std::filesystem::path& folder) const;
    // The animation packs Options offers: the folders of animations/ that are not switched off, sorted.
    std::vector<std::string> animation_pack_choices() const;
    // The scenes of select-scenes/ that are switched on.
    std::vector<std::string> select_scene_choices() const;
    // display.animation_packs' packs that are switched on, and the sealed keys of the installed ones, set again.
    void apply_animation_packs();
    // /face: MQ's heading, degrees clockwise from north.
    void face_degrees(double degrees);
    // /keypress: a key command by name, tapped (0), held (1) or let go (2); false for an unknown name.
    bool script_keypress(std::string_view command, int mode);
    bool room_to_stand() const;
    void back_to_login(std::string message, bool is_error);
    // A finished camp (GameConnection::camped_out): character select through world again on the same ticket
    // (kind 0), the client closes (1, /camp desk) or the login screen (2, /camp server: the front end).
    void camp_finished(std::uint32_t kind);
    // HandleWindowCloseRequest @0x5f9660: the window's close button. In game it is Cmd_camp(local player, "desktop")
    // (/camp desk, with its checks; a second close during the camp abandons it); elsewhere the client quits.
    void window_close_request(bool automated = false);
    // A link death (GameConnection::link_death): HandleWorldDisconnect's disconnected screen (CEverQuest::DisplayScreen
    // "Discon.bmp": eqstr 12353 on an empty screen) for its 3 s, and in game DoMainLoop's 16 s more; then on as a camp
    // ends (camp_finished with the camp kind) in game, else the front end.
    void update_link_death();
    // The world and zone connection for a world ticket (the server list's Play, or a camp back to character select).
    void start_game(const net::WorldTicket& ticket);
    void update_item_input();
    void draw_items();
    // Mouse picking as the original does it (game/picking.h, game/clicks.h):
    // the actor under a window point, from last frame's camera.
    struct PickTarget {
        enum class Kind : std::uint8_t { None, Spawn, Door, Object, Placed, Ladder, SceneLadder };
        Kind kind = Kind::None;
        std::uint32_t id = 0; // Ladder: the index in zone_ladders_
        glm::vec3 point{0.0f};
        std::uint32_t re = 0, item = 0; // Placed: the real estate object's ids
    };
    // The zone's surface under a window point (the pick ray against the zone mesh), world coordinates.
    std::optional<glm::vec3> world_point_at(float x, float y);
    std::optional<plugin::WorldPlacementScene> world_placement_scene() const;
    bool world_placement_input_allowed() const;
    std::optional<plugin::WorldPlacementPoint> world_placement_point_at(float x, float y) const;
    // Item placement mode (game/placement.h) each frame: the ghost under the mouse, re-validated.
    std::pair<glm::vec3, glm::vec3> housing_placement_bounds() const;
    void update_placement();
    // `why` names the pick in the log; null picks quietly.
    PickTarget pick_at(float x, float y, std::uint32_t required, std::uint32_t skip, const char* why);
    bool plate_input_blocked(bool ignore_right_button = false) const;
    bool nameplate_spawn_clickable(const game::Spawn& spawn) const;
    std::optional<float> nameplate_pixel_depth(glm::vec2 at) const;
    // A spawn as the click tests see it (app/spawn_pick.h), its pose left to the caller.
    SpawnPickSource spawn_pick_source(std::uint32_t id, const game::Spawn& spawn) const;
    std::optional<std::uint32_t> nameplate_at(glm::vec2 at, bool for_ping = false) const;
    bool activate_nameplate(std::uint32_t id);
    // CEverQuest::LeftClickedOnPlayer.
    void left_click_spawn(std::uint32_t id);
    // False when the spawn has no right-click action. Only mouse callers enable the Consider shortcut.
    bool right_click_spawn(std::uint32_t id, bool consider_npc = false, bool consider_corpse = false);
    // Doors and ground objects (app/world_objects.h): a left click or the
    // USE key on one, the open tradeskill container, the --auto-door test.
    bool click_world(const PickTarget& hit);
    // CEverQuest::ClickedSwitch's key and skill, then EQSwitch::UseSwitch.
    bool use_door(std::uint8_t id, std::optional<glm::vec3> hit = std::nullopt);
    bool door_reachable(std::uint8_t id, std::optional<glm::vec3> hit = std::nullopt) const;
    // Ladder_MountClickedLadder on a clicked ladder (a ground object or one of the zone's).
    void climb_ladder(const game::mechanics::LadderSwitch& ladder);
    // `at_cursor` false: what is at the middle of the screen instead of under the mouse (the gamepad's interact).
    void use_key(bool at_cursor = true);
    void draw_world_container();
    void drive_auto_door(MovementKeys& mk);
    void drive_auto_board();
    Clock::time_point auto_board_zone_{}; // the zone-in HAILSTONE_AUTO_BOARD last boarded after
    bool auto_board_helm_ = false;
    // PlayerZoneClient::DoTeleport for a zone-line region's teleport text (game/zoning.h).
    void region_teleport(const std::string& text);
    // PlayerZoneClient::DoTeleportB @0x507ca0 for the local player (game/zoning.h): the same zone moves the player
    // here, nothing sent; another zone goes through MoveToZone. `what` names the caller in the log.
    bool teleport_b(const game::TeleportBArgs& a, const char* what,
                    std::optional<glm::vec3> zone_line_position = std::nullopt);
    void drive_pick_test(MovementKeys& mk);
    int pick_test_step_ = 0;
    std::vector<std::uint32_t> pick_test_ids_;
    bool pick_test_clicked_ = false;
    std::uint8_t pick_test_door_ = 0;
    Clock::time_point pick_test_at_{};
    void drive_door_walk(MovementKeys& mk, const game::Door& door);
    void drive_drop_pickup();

    ClientOptions opts_;
    GameDir game_; // empty until choose_asset_folder() gives it its base, before anything holds it
    // The saved server of this login (core/server_profile.h): its id names servers/<id>/ for the per-server and
    // per-character files; empty before the first login and for a test login's transient one.
    ServerProfile server_profile_;
    std::filesystem::path config_path_;
    Config config_;
    // display.renderer as saved at start (not --renderer's, which is this run's alone): Options offers to restart when
    // the saved one changes (Option "renderer_restart", restart_client).
    std::string renderer_saved_at_start_ = config_.get_string("display.renderer", std::string(render::kDefaultRenderer));
    render::DeviceOptions device_options_;
    std::filesystem::path shader_dir_;
    // The frame's worker threads (core/worker_pool.h; display.worker_threads), made before the early scene
    // preparation. Declared before every renderer and actor_emitters_, so it outlives the work they hand it.
    std::unique_ptr<core::WorkerPool> workers_;
    // The login screen's scene preparation, started early when a saved folder and settings allow it. Its destructor
    // joins the thread; ~ClientApp waits for it before other members go.
    LoginScenePrep login_scene_prep_;
    EarlyLoginStart login_startup_;
    render::RendererChoice choice_;
    platform::Window window_;
    std::string window_title_; // what update_window_title() set last
    render::Display display_;
    StreamOptions stream_options_;
    StreamSession stream_session_;
    platform::StreamWindow stream_window_;
    void update_stream_output(bool in_world, bool pre_game, bool minimized);
    void record_stream_output(const render::FrameTarget& target, Clock::time_point tick);
    void blank_stream_output();
    void stop_stream_output(std::string_view problem);
    std::unique_ptr<render::PortableZone> portable_zone_;
    // What a renderer module may let go in the zone in play (rhi::Effects::let_go, render/sun_shadow_need.h
    // module_let_go), worked out each frame in run().
    std::uint32_t module_let_go_ = 0;
    std::unique_ptr<render::PortableSky> portable_sky_;
    std::unique_ptr<render::PortableWeather> portable_weather_;
    std::unique_ptr<render::PortableActors> portable_actors_;
    // drawn_actors' view of actor_renderer_ or portable_actors_ (a reference only), made again for a new renderer.
    mutable std::optional<VulkanDrawnActors> vulkan_drawn_;
    mutable std::optional<PortableDrawnActors> portable_drawn_;
    render::PortableEffects portable_effects_;
    // The particle layers' streams for a module that draws them (rhi::Particles), deferred as they are appended and
    // built once the frame's lighting is known (render/portable_particle_frame.h).
    render::PortableParticleFrame particle_frame_;
    std::unique_ptr<render::PortableFlora> portable_flora_; // the flora for the renderer module (Direct3D 12)
    std::unique_ptr<render::PortableHorizon> portable_horizon_;
    std::unique_ptr<render::PortableFx> portable_fire_;
    void set_pick_camera(int width, int height, const glm::mat4& plain_proj, const game::IsoReveal& reveal);
    // The same clock, view and environment feed both paths. Backends own recording and presentation.
    struct SceneFrame {
        Clock::time_point now;
        double seconds;
        float dt, sky_hour, brightness, haze_scale;
        bool in_game, pre_game, outdoor, modern, show_sky;
        game::ViewDistance view;
        render::HazeTarget haze;
        game::SceneLight light;
    };
    void draw_portable(const SceneFrame& input, render::FrameTarget& target, core::frame_sections::Lap& lap);
    // The zone's exits for the map and its zone finder (UiHost::zone_exits), once its zone points are in; with the
    // land's build (null: none), the distant ranges by them (exit_skyline_).
    void update_zone_exits(bool in_game, const render::HorizonBuild* land);
    void record_scene(const SceneFrame& input, render::FrameInfo& target, core::frame_sections::Lap& lap);

    // Declared after display_, so it is destroyed before the Vulkan device it holds objects of: draw_nameplates makes it at its
    // first use.
    std::unique_ptr<NameplateLayer> plate_layer_; // draw_nameplates, made at its first use
    nameplates::Renderer native_nameplates_;
    PersonalFade personal_fade_;
    std::weak_ptr<void> native_nameplate_registry_;
    game::NameplateCanvasOwner native_nameplate_owner_ = 0;
    ChatBubbleFeed chat_bubbles_;
    ChatBubbleRenderer chat_bubble_renderer_;
    // Plates' and bubbles' line of sight (app/overlay_sight.h), its rays capped a frame (begun in draw_nameplates).
    std::array<OverlaySight, ChatBubbleFeed::capacity> chat_bubble_sight_{};
    std::array<OverlaySight, 512> plate_sight_{};
    mutable OverlaySightBudget sight_budget_;
    bool visible_head(OverlaySight& sight, const game::Spawn& spawn, glm::vec3 head, std::uint64_t time) const;
    bool chat_bubble_press_ = false;
    // The scene's draws recorded on the worker threads (render/scene_recorder.h; display.parallel_record), made in
    // run(); after display_, so it goes before the device.
    std::unique_ptr<render::SceneRecorder> scene_recorder_;
    // The shadow layers' draws recorded the same way (display.parallel_record), with buffers of their own.
    std::unique_ptr<render::SceneRecorder> shadow_recorder_;
    bool parallel_record_ = true;
    // draw_nameplates' lists, kept for their capacity (and the plates' strings for theirs): the first plate_count_.
    struct PlateEntry {
        std::uint32_t id = 0;
        std::uint64_t incarnation = 0;
        NameplateText plate;
        glm::vec3 head{0.0f};
        float distance = 0;
        std::uint64_t canvas_owner = 0;
        std::size_t managed_candidate = game::kCanvasMaxCandidates;
    };
    std::vector<PlateEntry> plates_;
    std::size_t plate_count_ = 0;
    std::string plate_market_prefix_; // draw_nameplates: a player's market words, its storage kept from plate to plate
    std::vector<game::PlateBox> plate_boxes_;
    std::vector<std::size_t> plate_box_entries_;
    game::NameplateCanvasFrame plate_canvas_frame_;
    std::vector<std::size_t> plate_canvas_order_, plate_canvas_entries_;
    std::vector<game::NameplateCanvasSubmission> plate_canvas_submissions_;
    std::vector<float> plate_alpha_;
    std::vector<std::size_t> plate_order_;
    std::vector<NameplateHit> plate_hits_; // actual draw order, from the most recent displayed frame only
    const net::GameConnection* plate_hit_connection_ = nullptr;
    std::uint64_t plate_hit_serial_ = 0;
    std::uint16_t plate_hit_zone_ = 0;
    Clock::time_point plate_hit_time_{};
    glm::mat4 plate_inverse_view_{1.0f};
    glm::vec3 plate_camera_{0.0f}, plate_forward_{1, 0, 0};
    glm::vec4 plate_hit_view_{0.0f};
    NameplateGesture plate_gesture_;
    // The shown box's windows (step 5): before ui_, so it goes after it (the renderer destroys its textures).
    BoxRemoteDraw box_remote_draw_;
    BoxInputRouter box_input_; // the display's mouse and keys for the shown box's windows (step 4)
    platform::InputSwallow diagnostic_keys_; // keep a captured key's repeats and text out of chat until release
    // A call of the display's own windows that acts on the character, sent to the shown box (app/box_ui_call.h); false
    // when it is not one, or the box's windows have not come yet (it runs here).
    DisplayOptionsFeed box_options_feed_; // the shown box's windows' options (app/box_options.h)
    Clock::time_point box_option_choices_at_{};
    void run_display_line(const std::string& line); // one of the display's own, the box sent back
    void run_display_request(const net::box::DisplayRequest& request); // the box's windows ask this display
    bool send_box_call(const UiCall& call);
    std::uint64_t box_chat_layouts_ = 0; // the box's chat layouts taken (BoxCopy::chat_layouts)
    ui::ImGuiLayer ui_;
    bool quit_ = false;
    bool close_pending_ = false; // a window close request held through a loading screen
    bool close_automated_ = false; // the held request came from an unattended exit
    bool launcher_quit_ = false;
    CloseCamp close_camp_;       // a window close request's camp, made again when a zone change ended it
    CampPrompt camp_prompt_;

    Screen screen_ = Screen::Login;
    // Where the player is, on a profiler's timeline: told at each frame's start, so that a section begins with a frame.
    [[no_unique_address]] core::profile::Section play_section_{core::profile::SectionKind::Stage};
    void tell_play_section();
    ui::LoginView login_view_;
    ui::ServerSelectView server_view_;
    ui::CharacterSelectView char_view_;
    ui::CharacterCreateView create_view_;
    ui::LoadingView loading_view_;
    ui::InGameView game_view_;

    // The in-game browser, before automation_: plugins and scripts close their tabs as they shut down.
    std::unique_ptr<WebService> web_service_;      // who may do what with the tabs (plugin/web_access.h)
    std::unique_ptr<web::BrowserHost> browser_;      // browser(); its helper starts with the first tab
    std::unique_ptr<ui::WebTextures> web_textures_; // the tabs' images
    // Before conn_: the connection raises its hooks, so they outlive it.
    std::unique_ptr<Automation> automation_;
    std::unique_ptr<net::LoginClient> login_;
    std::vector<net::ServerInfo> servers_;
    // The server select's rows in the order it lists them (ui::server_list_order): row -> index into servers_.
    std::vector<std::size_t> server_rows_;
    bool auto_play_sent_ = false;
    bool token_login_active_ = false; // through world/character selection; no keyring/account persistence
    // The login view is the launcher's (ui::begin_launcher_login_view) until back_to_login restores the normal one,
    // on the saved server picked before it when the ticket's server was not a saved one.
    bool launcher_view_ = false;
    std::string pre_launch_profile_id_;
    LoginTokenSession login_token_session_; // only a token explicitly returned by the login server
    // A box login (Log in box, --account): play the world played last on the server without the server select, and
    // enter box_character_ (one time: after a camp the player chooses).
    bool box_play_ = false;
    std::string box_world_; // the world to play (empty: the last played on the server, else the first)
    std::string box_character_;
    std::string listed_characters_; // what note_listed_characters() wrote last (a signature)
    // The pre-game screens are built again when what they show changes, not each frame: the connection's
    // characters_serial() and the login's servers_serial() last built from, and when the server select's add-on
    // hint (which reads the server's folder) was last made.
    std::uint32_t characters_listed_serial_ = 0;
    std::uint32_t select_message_shown_serial_ = 0; // GameConnection::select_message_serial() last put in the status
    std::uint32_t servers_listed_serial_ = 0;
    Clock::time_point server_hint_at_{};
    std::vector<std::string> worlds_noted_; // the worlds the login server listed, as set_listed_worlds() last had them
    platform::ChildProcesses box_clients_; // the box set's other windows
    // The box set launched from this window (app/box_launcher.h, client_app_box.cpp): its queue, its server, the
    // folder of its windows' status files (core/box_status.h), and the view its panel shows.
    BoxLauncher box_launcher_;
    std::string box_server_id_;
    std::filesystem::path box_dir_;
    Clock::time_point box_poll_at_{};
    // The other windows' status files, read on the reader thread (core/file_writer.h): the launch's, the login
    // screen's running accounts, and the in-game box set window's.
    BoxStatusWatch box_launch_watch_, box_online_watch_, box_pick_watch_;
    ui::BoxLaunchView box_launch_view_;
    std::vector<BoxViewRow> box_view_; // its rows (app/box_view.h): box_launch_view_.rows and the actions index both
    // The display's end for the set's headless boxes (app/box_copies.h, docs/research/headless-boxes.md step 2e),
    // while one of them runs: display.lock held in its folder, display.stream written, and every box's own state and
    // the kept copy gathered on a worker. Which box's copy is kept is the attach's (step 3): none yet.
    std::unique_ptr<BoxCopies> box_copies_;
    platform::HeldLock box_display_lock_;
    std::filesystem::path box_display_dir_;
    std::vector<BoxCopies::Box> box_display_boxes_;
    bool box_display_failed_ = false; // (said once in the log, not tried again until the set ends)
    std::set<std::string> box_display_refused_; // the box runs (epochs) whose other build was said
    // Why a running box cannot be shown, by account (another build): the launch panel's row says it (its note).
    std::map<std::string, std::string> box_display_refusals_;
    // The box shown (show_box), its character and world (its status's), and whether its copy is in conn_ yet.
    std::optional<net::box::Epoch> box_shown_;
    std::string box_shown_character_, box_shown_world_;
    bool box_shown_taken_ = false;
    // What the box's UI setup was last built from (box_ui_setup): built again when one changes.
    struct BoxUiKey {
        std::string pack;
        std::uint32_t fonts = 0;
        float width = 0.0f, height = 0.0f;
        bool operator==(const BoxUiKey&) const = default;
    };
    std::optional<BoxUiKey> box_ui_key_;
    const void* box_windows_hidden_in_ = nullptr; // the Lua UI whose box windows are hidden (none: shown)
    float box_look_yaw_ = 0.0f; // the mouse's turn of the camera from the box's heading
    // Step 4d: this window moves the shown box's body (docs/research/headless-boxes.md "Who moves the body"): by
    // default (display_moves_body), let go when the box takes it (its body_resets change: a mover started, the
    // server placed it) and while its movers run.
    bool box_drive_ = false;
    bool box_drive_announce_ = false; // the first motion says the player's keys moved it (they end the box's movers)
    std::uint32_t box_resets_seen_ = 0;
    // A motion goes out when it differs from the last sent (or carries events); unchanged, only every
    // kBoxDriveKeepAlive, which keeps the box's hold (BoxBody::kDisplayQuiet).
    std::optional<net::box::Motion> box_motion_sent_;
    Clock::time_point box_motion_sent_at_{};
    static constexpr std::chrono::milliseconds kBoxDriveKeepAlive{100};
    // What the last step left that the motion carries and the copy's report does not keep.
    struct BoxDriveFrame {
        float speed_heading = 0.0f;
        std::uint8_t feet_wet = 0, fly_mode = 0, colliding_type = 0;
        bool moving = false;
    } box_drive_frame_;
    Clock::time_point box_refused_said_{};
    // Step 3e's measurements (docs/research/headless-boxes.md): when Show was asked, when the copy came (ms after it,
    // -1 not yet), whether the zone loaded was kept for it (reuse_zone_for_box), logged when the loading screen
    // goes; and what applying its stream cost the frame, logged when it is hidden.
    Clock::time_point box_show_at_{};
    std::int64_t box_handed_ms_ = -1;
    bool box_zone_kept_ = false;
    BoxFrameCost box_frame_cost_;
    std::vector<net::ChatEvent> box_local_chat_; // what the display's own commands said, for the chat windows
    // When the mouse was last pressed on a shown box's windows (a merchant's Buy): the box's next chat line after it
    // is logged with the time between (the merchant timing; the box's own log has the request and the answer).
    std::optional<Clock::time_point> box_click_at_;
    ui::BoxPickView box_pick_view_;
    std::string box_pick_set_; // the set the in-game window shows ("" not picked yet)
    // The in-game window's ticks that differ from the set's own, by "<set>\n<account>" (lower case); this run only.
    std::map<std::string, bool> box_picks_;
    std::map<std::string, bool> box_pick_headless_; // the same for its Box ticks (BoxEntry::headless)
    Clock::time_point box_pick_at_{};
    // update_box_self_status: the status file written (its folder and account; empty: none), what it said, and the
    // account's lock, held while this window plays it.
    std::filesystem::path box_self_dir_;
    std::string box_self_written_;
    BoxStatus box_self_last_;
    platform::HeldLock box_self_lock_;
    // A box window's own side (--box-child --account): its status file and what it wrote last, its account's lock,
    // when it last looked for a command (and the look under way on the reader thread), and its login's retries when the
    // login server does not answer.
    std::filesystem::path box_child_dir_;
    BoxStatus box_child_written_;
    platform::HeldLock box_child_lock_;
    bool box_child_lock_tried_ = false;
    platform::FileDialog mq_dialog_;
    std::future<MqLoginRead> mq_read_;
    Clock::time_point box_child_cmd_at_{};
    std::future<std::optional<std::string>> box_child_cmd_;
    std::optional<Clock::time_point> box_retry_at_;
    int box_retries_ = 0;
    bool box_entering_ = false; // its character was entered: loading until the zone is in
    platform::ChildProcesses tools_;       // the tool add-ons the player started (left running when Hailstone quits)
    // The updater (app/client_app_update.cpp, docs/updater.md): null when updates are off for this run.
    std::unique_ptr<Updater> updater_;
    UpdateSettings update_settings_;
    bool update_restart_ = false;   // Restart now: install at the end of the run, then start the new version
    bool update_asked_ = false;     // the player pressed Download this run (a quit may then install it)
    bool update_installs_at_quit() const;
    bool update_confirmed_ = false; // the login screen was shown: a pending update started fine
    // The add-on manager (app/client_app_addons.cpp): null when nothing can be fetched this run. The lists beside the
    // add-ons (the picked server's own, the ones put in by hand, that server's rules) are read every few seconds.
    std::unique_ptr<AddonManager> addons_;
    std::uint32_t addons_serial_ = ~0u;
    std::uint32_t addons_message_serial_ = 0;
    bool addons_dirty_ = false; // installed.txt changed without the manager (a removal): the ceilings again
    std::string addons_profile_;
    Clock::time_point addons_listed_{};
    // update_addons: the view as built from AddonManager::changes() and the picked server's id, name and address.
    bool addons_view_built_ = false;
    std::uint32_t addons_changes_ = 0;
    std::string addons_view_key_;
    // The InGame.cfg question (app/addon_cfg.h): the add-on whose row's button asked for it ("" the one waiting, if
    // any), and what the one shown was built for (its places are read from the disk only when that changes).
    // addon_cfg_asked_: the add-on and lines the serial stands for, so one put away for later stays away.
    std::string addon_cfg_wanted_, addon_cfg_key_, addon_cfg_profile_, addon_cfg_asked_;
    std::uint32_t addon_cfg_serial_ = 0;
    std::set<std::string> addons_pending_notices_;
    std::set<std::string> addons_dismissed_notices_;
    std::vector<ServerAddon> server_addons_;
    std::vector<ManualAddon> manual_addons_;
    plugin::Rules addons_rules_;
    AddonAdmission addon_admission_;
    std::vector<AddonRequirementProblem> addon_problems_; // the zone-in's, for the install card
    ui::AddonPolicyView addon_policy_view_;
    std::uint64_t addon_policy_failure_serial_ = 0, addon_policy_closed_ = 0;
    // Suggested add-ons (app/addon_suggest.h): the picked server's, as the login screen shows them, and those put
    // away for this run (by profile and addon_repo_key).
    std::vector<AddonSuggestion> suggestions_;
    std::set<std::string> suggest_later_;
    std::vector<std::string> addons_listed_worlds_; // the picked server's worlds (worlds.ini), read with the lists
    void update_server_select_hint();
    // The suggestions for a login to `host` on profile `profile` whose login server lists `worlds`, with that server's
    // cached rules and own files (none without the add-on manager, or with hailstone.ini addons.suggest = 0).
    std::vector<AddonSuggestion> suggestions_for(std::string_view profile, std::string_view host,
                                                 const std::vector<std::string>& worlds, const AddonIndex* index,
                                                 const plugin::Rules& rules, const std::vector<ServerAddon>& server_own);
    bool pregame_music_ = true;             // hailstone.ini audio.pregame_music
    // update_screen_picture(): the pictures of the server in question (and which folder they came from), the one
    // shown, and the screen of the last frame.
    std::vector<std::filesystem::path> pictures_;
    std::string pictures_source_ = "?";
    std::filesystem::path picture_;
    Screen picture_screen_ = Screen::InGame;
    bool picture_behind_ = false; // picture_ goes beneath this frame's screen
    bool redraw_screen_picture_ = false; // the login scene left after draw_ui: draw the picture again this frame
    std::mt19937 picture_rng_{std::random_device{}()};
    // The window's connection: its own login's, or (step 3d) an attached box's copy (BoxCopies::shown), shared with the
    // copy that feeds it; let go of before the copy goes back to the display's worker.
    std::shared_ptr<net::GameConnection> conn_;
    bool creating_ = false;
    bool auto_enter_sent_ = false;

    std::unique_ptr<assets::Zone> zone_;
    std::string loaded_zone_name_; // load_zone's short name while its zone is loaded (recover_device loads it again)
    std::unique_ptr<render::ZoneRenderer> zone_renderer_;
    render::SkyRenderer::Cache sky_cache_;
    std::unique_ptr<render::SkyRenderer> sky_renderer_; // outdoor zones (OP_NewZone sky > 0)
    bool outdoor_light_ = false;                        // time-of-day light (time type 1, 2 or 5)
    int time_type_ = 0;                                 // OP_NewZone time_type (scene lighting)
    game::SkyClock sky_clock_;                          // from OP_TimeOfDay
    float sky_hour_ = -1.0f;                            // its hour this frame (1.0 .. 24.99), -1 before the first
    std::optional<net::TimeOfDay> sky_time_seen_;
    std::unique_ptr<render::SpawnRenderer> spawn_renderer_;
    std::unique_ptr<SpellUi> spell_ui_; // spell gems, book, cast bar, buffs (app/spell_ui.h)
    game::TargetManager target_manager_; // the target keys' cycle lists and remembered targets
    std::uint32_t frame_target_ = 0;     // DoPassageOfTime's last frame's target (0xb827f8)
    Clock::time_point auto_key_time_{};  // --auto-keys
    std::unique_ptr<ItemUi> item_ui_;   // inventory, bags, loot, item info (app/item_ui.h)
    std::unique_ptr<StatsUi> stats_ui_; // character / stats window (app/stats_ui.h)
    PerfUi perf_ui_;                    // performance window (app/perf_ui.h)
    // /debug_perf_gather (app/perf_gather.h): the run, the card's power reader while it runs, the settings it began
    // with (each step starts from them, and they are put back at the end), and the GPU frames read so far.
    PerfGather perf_gather_;
    GatherGraphics perf_gather_baseline_;
    GatherCheck perf_gather_check_;
    std::unique_ptr<platform::GpuPowerMonitor> perf_gather_power_;
    std::vector<std::pair<std::string, int>> perf_gather_saved_;
    // Each changed option's own settings entry as it was (absent: none), written back as it was at the end.
    std::vector<std::pair<std::string, std::optional<std::string>>> perf_gather_saved_keys_;
    render::ZoneLightForce zone_light_force_ = render::ZoneLightForce::Auto; // /debug_zone_light
    std::uint32_t perf_gather_saved_skip_ = 0;
    render::ZoneLightForce perf_gather_saved_zone_light_ = render::ZoneLightForce::Auto;
    std::uint32_t tile_parts_off_ = 0; // /debug_tile_memory (SceneOptions::tile_parts_off)
    std::uint32_t perf_gather_saved_tiles_ = 0;
    std::uint64_t perf_gather_gpu_serial_ = 0;
    std::chrono::system_clock::time_point perf_gather_started_{};
    void start_perf_gather(std::string_view args);
    void update_perf_gather(std::chrono::steady_clock::time_point now, float frame_ms);
    // Puts the run's settings back (Options' Apply where one of them needs it).
    void restore_perf_gather_settings();
    void finish_perf_gather();
    // Writes the file with what is measured so far; the file and its lines.
    std::pair<std::filesystem::path, std::vector<std::string>> write_perf_gather();
    std::unique_ptr<ui::lua::LuaUi> lua_ui_; // the Lua script windows (ui/<name>, src/ui/lua)
    std::vector<ui::UiPack> ui_packs_;      // the user interfaces installed (ui/ui_packs.h)
    std::optional<ui::UiPack> loaded_ui_pack_;
    std::vector<std::string> ui_diagnostics_;
    std::string ui_selection_error_;
    std::string ui_selection_context_; // profile plus logical requested ID, including a selection using a fallback
    std::chrono::steady_clock::time_point ui_registry_rescan_{};
    std::uint32_t ui_policy_serial_ = 0;
    bool ui_reload_pending_ = false;
    bool ui_hidden_ = false; // session presentation only; window visibility and layout settings remain unchanged
    std::string plugin_ui_pack_;          // filesystem fallback is rescanned with the UI, not on every frame
    std::vector<std::pair<std::string, std::filesystem::path>> plugin_ui_sources_;
    std::chrono::steady_clock::time_point plugin_ui_rescan_{};
    // The plugins' UI folders being worked out on the reader thread (sync_plugin_windows), for that pack and sources.
    std::future<std::vector<ui::lua::LuaUi::Folder>> plugin_ui_resolving_;
    std::string plugin_ui_resolving_pack_;
    std::vector<std::pair<std::string, std::filesystem::path>> plugin_ui_resolving_sources_;
    std::string ui_name_;                    // the one running
    std::string ui_selected_;                // the one picked (ui_name_ unless ui_pack_for_screen stands in)
    AssetFolderSource asset_source_ = AssetFolderSource::Picker; // where game_'s base folder came from
    std::string layout_for_;                 // the character's UI.ini the windows are placed from
    std::filesystem::path ui_character_dir_; // the character in the world: its folder (its UI layout, ui-<pack>.txt)
    // The profile whose servers/<id>/ holds the character's files: the active server profile's id
    // (server_profile_), or for a test login's transient one the folder made from the world's name
    // (transient_profile_id). Set when the login server accepts the world.
    std::string files_profile_;
    std::string files_profile() const {
        return files_profile_.empty() ? transient_profile_id(char_view_.server_name, server_profile_.host,
                                                             server_profile_.port)
                                      : files_profile_;
    }
    std::filesystem::path bug_capture_;              // the bug report window's screenshot (cache/), empty: none
    std::optional<BugReport> crash_report_;          // the last run's crash, as reported at this start
    std::optional<SavedBugReport> crash_saved_;      // its file; reset when the player closes the window
    std::future<std::optional<SavedBugReport>> crash_note_saving_; // the report written again with the note
    std::optional<std::string> crash_note_pending_;  // a note to write in once that is done
    float fps_ = 0.0f;                               // the frame rate draw_ui last had, for bug reports
    bool screenshot_this_frame_ = false; // take_screenshot() ran this frame (the key and the key map's both)
    bool overlay_loaded_ = false; // the game files read last came from a server assets folder with files
    std::unique_ptr<ui::UiTextures> ui_textures_; // the stock UI art for them (ui/ui_textures.h)
    // The art reload_server_files replaced, kept until the frame whose draw lists may still name it is submitted.
    std::unique_ptr<ui::UiTextures> retired_ui_textures_;
    UiHost ui_host_;                         // what their hs.* API reads (app/lua_ui.h)
    std::unique_ptr<UiApi> ui_api_;
    void update_ui_host();
    // The in-game browser (docs/browser.md): its tab host, made on first use when browser/hailstone-web is installed
    // (null without it: pages go to the system's browser); open_web_page opens one in its window (true), else there.
    web::BrowserHost* browser();
    // `tab`: the tab it opened, 0 when it went to the system's browser.
    bool open_web_page(const std::string& url, std::uint32_t* tab = nullptr);
    ServerLinks server_links_; // OP_Weblink's limits (app/server_links.h)
    void open_server_link(const std::string& url);
    // Closes the tabs of scripts that stopped and plugins that unloaded (once a frame).
    void close_orphan_tabs();
    // The item previews' subjects (app/item_preview_view.h) from the connection's last replies, before the UI draws:
    // the object preview window's (CObjectPreviewWnd) and the marketplace's pane (CMarketplaceWnd's preview page).
    struct PreviewSlot {
        std::uint64_t retry_frame = 0;
        std::unique_ptr<ItemPreviewView> view;
        std::uint32_t serial = 0xffffffffu; // the reply the view shows
        game::Appearance look;              // the player's look it was built from
        float scale = 0.0f;                  // the scale last used to frame the armor dye preview
    };
    void sync_item_preview();
    void sync_item_preview(PreviewSlot& slot, const net::GameConnection::ItemPreview* ip);
    bool ensure_preview_view(PreviewSlot& slot);
    bool sync_armor_dye_preview(PreviewSlot& slot);
    ProgressUi progress_ui_;            // AA, training and task debug windows (app/progress_ui.h)
    MarketUi market_ui_;                // duel, inspect, bazaar and mail debug windows (app/market_ui.h)
    std::unique_ptr<ActionsUi> actions_ui_; // key map, hot bar, Actions window, skills (app/actions_ui.h)
    struct PendingCharacterImport {
        game::CharacterImportPlan plan;
        game::CharacterImportFiles current;
        std::size_t source;
        std::vector<CharacterImportInput> inputs;
        bool inherited_layout = false;
    };
    CharacterImportUi character_import_ui_;
    SettingsProfilesUi profiles_ui_;
    ProfileEvents profile_events_;
    std::vector<ProfileEvent> profile_queue_;
    std::optional<SettingsProfileSession> profile_session_;
    std::future<SettingsProfileSession> profile_load_;
    std::future<SettingsProfileSession> profile_apply_;
    std::vector<std::optional<std::string>> profile_before_;
    std::vector<CharacterImportSource> character_import_sources_;
    std::optional<PendingCharacterImport> pending_character_import_;
    std::filesystem::path character_import_root_;
    std::filesystem::path character_import_target_;
    std::vector<game::KeyMap::Event> key_events_; // this frame's key commands
    bool automated_input_ = false; // queued /keypress and socials can activate the player's UI controls
    // The gamepad (app/gamepad.h): its mode, settings and bindings; this frame's key commands from it; the left
    // stick's movement as last sent; the group member its target_group gave last (0 yourself);
    // the frames menu mode has had no window that asked for the pad open.
    std::unique_ptr<Gamepad> gamepad_;
    std::vector<game::KeyMap::Event> pad_events_;
    game::StickMove pad_stick_;
    int pad_group_member_ = 0;
    std::unique_ptr<InputScript> input_script_; // --input-script (testing)
    int pad_menu_idle_ = 0;
    // /keypress's commands for the next frame, and a tap's release for the one after.
    std::vector<game::KeyMap::Event> script_keys_, script_key_release_;
    render::LightingMode lighting_mode_ = render::LightingMode::Classic;
    float view_distance_ = 2.5f; // display.view_distance
    // The player's body and its per-step rules, shared with a box (app/player_step.h). The members below that name
    // its parts (movement_, feet_, yaw_ ...) are references into it, so it must come first.
    PlayerStep player_step_;
    glm::vec3& last_velocity_ = player_step_.last_velocity; // the last frame's SpeedX/Y/Z (hide checks)
    bool& follow_detour_ = player_step_.follow_detour; // /follow's last step went round by the mesh (for the log)
    bool& follow_assist_strafed_ = player_step_.follow_assist_strafed; // this frame's strafe was /follow's mesh help
    float& last_speed_run_ = player_step_.last_speed_run; // the last frame's SpeedRun (+0x7c, /follow's bands)
    bool& follow_move_ = player_step_.follow_move; // the last follow step (for the log)
    bool& follow_run_ = player_step_.follow_run;
    bool& enhanced_follow_motion_ = player_step_.enhanced_follow_motion; // it owns the generated autorun bit
    std::uint32_t& follow_logged_ = player_step_.follow_logged;
    std::size_t abilities_test_step_ = 0;         // --abilities-test
    Clock::time_point abilities_test_at_{};
    int melee_test_phase_ = 0;                   // --melee-test
    Clock::time_point melee_test_at_{}, melee_test_fight_{};
    GroupUi group_ui_;                  // group window, invitation, pet window (app/group_ui.h)
    StaffPetitionWindow staff_petition_window_;
    SoulmarkUi soulmark_ui_;
    bool staff_petition_open_ = false;
    SocialUi social_ui_;                // guild, raid and friends windows (app/social_ui.h)
    Clock::time_point items_since_{};   // --show-items timer
    glm::vec2 right_down_pos_{0.0f};    // where the right button went down (the right click's place)
    // The mouse look (game/mouse_look.h) and the buttons as update_mouse_look last saw them; the left click to act
    // on this frame (at the press, or at the release after MouseTurnZoom's look) and its place; the right release
    // that clicks (RMouseUp); the wheel-follow camera's heading apart from the player's (EQCamera_WheelFollow +0x38
    // less the heading, radians), which a left-button look turns.
    game::MouseLook mouse_look_;
    bool mouse_left_held_ = false, mouse_right_held_ = false;
    bool world_placement_right_held_ = false;
    std::optional<glm::vec2> left_click_pending_;
    std::optional<glm::vec2> left_click_;
    bool right_click_ = false;
    float chase_heading_ = 0.0f;
    float wheel_follow_pitch_offset_ = 0.0f;
    Clock::time_point in_zone_since_{};
    Clock::time_point chat_saved_{}; // the chat history's last save (save_chat_history, every 10 s)
    bool auto_cast_done_ = false, auto_shot_ = false;
    int scribe_step_ = 0; // --auto-scribe: 0 sit, 1 scroll on the cursor, 2 scribing, 3 memorizing, 4 done
    Clock::time_point scribe_at_{};
    void auto_scribe(Clock::time_point now);
    // Global character archives, kept between zones; the Luclin player
    // models load according to the shared UseLuclin* settings.
    assets::CharacterArchiveCache characters_{true};
    // The next zone itself, prepared meanwhile (zone.load_ahead). After workers_ and choice_, which it needs to its end.
    ZoneAhead zone_ahead_;
    // The next zone's models, built while the server moves the player there (display.models_ahead).
    assets::ModelsAhead models_ahead_;
    static std::filesystem::path model_list_path(std::string_view server, std::string_view zone);
    std::vector<assets::ListedModel> read_model_list(std::string_view zone) const;
    void start_models_ahead(const std::string& zone);
    void finish_models_ahead(); // the loading screen goes: what was worn is listed for the next visit
    std::unique_ptr<render::ActorRenderer> actor_renderer_; // character models; boxes for the rest
    // /debug_anipack_play: an animation being read from the packs for your model (assets::read_pack_animation),
    // played once read if you are still drawn with that model.
    struct DebugAnipackRead {
        std::uint32_t id = 0;
        const assets::CharacterModel* model = nullptr;
        std::future<assets::PackAnimationLookup> reading;
        std::string name;
    };
    std::optional<DebugAnipackRead> debug_anipack_read_;
    // /debug_anipack_list: the packs' files for your model being listed (assets::list_pack_animations).
    struct DebugAnipackListing {
        std::string code, filter;
        std::future<std::vector<assets::PackAnimationList>> reading;
    };
    std::optional<DebugAnipackListing> debug_anipack_list_;
    // The Options window's animation pack changed: the packs are read again as soon as no reload is running
    // (poll_debug_anipack), and that reload says nothing in chat.
    bool anipack_reload_wanted_ = false;
    bool anipack_reload_quiet_ = false;
    // The installed animation add-ons as last seen (name and version a line): a change reads the packs again.
    std::string anipack_addons_;
    void poll_debug_anipack();
    // /debug_animtrace: the spawn whose animation goes to the log every frame until `until`
    // (render::ActorRenderer::trace_animation), with the time since the line before.
    struct DebugAnimTrace {
        std::uint32_t id = 0;
        std::string who;
        std::chrono::steady_clock::time_point until, last;
        std::size_t lines = 0;
    };
    std::optional<DebugAnimTrace> debug_animtrace_;
    // /debug_light_carriedlight: where a carried light sits and how it lights its carrier, to compare. Above (the
    // default): just over the head (game::carried_light_lift), by its facing but debug_carried_light_even_ % of the
    // way to even near the carrier, so the face is not left in shadow (render::kCarriedLightEven). Even: inside the
    // body, lighting the carrier evenly (shaders/carried_even.glsl). Old: inside the body by its facing, as before
    // (the hair flickered as the character ran). Not saved.
    DebugCarriedLight debug_carried_light_ = DebugCarriedLight::Above;
    std::optional<float> debug_sky_hour_; // /debug_timeday: the light and sky's hour (game::SkyClock::hour's scale)
    int debug_carried_light_even_ = static_cast<int>(render::kCarriedLightEven * 100.0f + 0.5f);
    void poll_debug_animtrace();
    std::unique_ptr<render::WorldGeometryRenderer> world_geometry_renderer_;
    std::unique_ptr<render::WorldDecalRenderer> world_decal_renderer_;
    std::vector<std::size_t> world_decals_recorded_;
    std::uint32_t world_epoch_ = 1, world_collision_revision_ = 1, world_floor_generation_ = 0;
    std::uint64_t world_animation_time_ = 0;
    WorldSceneKey world_scene_;
    std::unordered_map<std::uint32_t, HailstoneWorldAnchor> world_anchors_; // this render attempt's drawn poses
    void retire_world_geometry();
    bool world_geometry_scene_current() const;
    // The plugins' world frame (their hooks, on this thread); true when they left batches to record.
    bool record_world_geometry(const glm::mat4& view_projection);
    void record_world_geometry_batches(const render::FrameInfo& frame, const glm::mat4& view_projection); // a lane's job
    void record_spline_lines(const render::FrameInfo& frame, const glm::mat4& view_projection);
    void report_world_geometry(); // after rec.flush
    std::uint64_t world_record_frame_ = 0;
    std::vector<std::pair<std::size_t, std::uint32_t>> world_recorded_; // batch index, vertices recorded
    int world_geometry_floor(float x, float y, float z, float& height) const;
    int world_geometry_anchor(std::uint32_t id, HailstoneWorldAnchor& anchor);
    // The last zone's character meshes and textures from the global archives, for the next zone's renderer
    // (render::ActorRenderer::release_kept): a zone change does not build and upload them again.
    std::unique_ptr<render::ActorRenderer::Kept> actor_kept_;
    std::shared_ptr<const assets::CharacterLibrary> actor_library_; // the zone's, for the item preview
    // The library actor_emitters_'s texture reader holds (it is set again when actor_library_ changes).
    std::shared_ptr<const assets::CharacterLibrary> emitter_reader_library_;
    std::array<PreviewSlot, 3> previews_; // indexed by UiHost's preview view
    bool browser_tried_ = false;
    bool web_text_input_ = false;                    // a page has the keyboard this frame
    std::unique_ptr<WorldObjects> world_objects_;           // doors and ground objects (app/world_objects.h)
    HiddenObjectTypes hidden_objects_; // /debug_hide: door and ground object types left out (app/debug_hide.h)
    std::uint32_t grounded_doors_ = 0;                      // world_objects_' floor_generation the spawns were grounded on
    // The land round an outdoor zone in the modern lighting (render/horizon.h); display.horizon_hills.
    bool horizon_hills_ = true;
    // A texture pack's height maps drawn in relief on the zone (render/zone_renderer.h set_relief); display.relief.
    bool daylight_fill_ = false; // display.daylight_fill, read as a zone loads
    bool relief_ = true;
    // The modern sky's volumetric clouds (render/cloud_renderer.h); display.volumetric_clouds.
    bool volumetric_clouds_ = true;
    // Hailstone: breath steaming in the cold (game/breath.h, update_breath); display.breath.
    bool breath_ = true;
    // Hailstone: crowded spell effects are thinned (render/spell_fill.h); display.spell_crowd_limit.
    bool spell_crowd_limit_ = true;
    game::Breathing breathing_;
    std::vector<game::Breather> breathers_; // update_breath's, kept so its memory is reused
    // The modern lighting's darkness controls, percent (100 as before, 0 none): the fill light in the dark
    // (render::daylight's ambient, the special ambient, the characters' floor and the haze; display.ambient_light) and
    // the baked colour's lamps' part (render::daylight's baked_lamps; display.baked_lamp_light, up to 300).
    int ambient_light_ = 100;
    int baked_lamp_light_ = 100;
    // How far from the camera the zone's lamps light characters and objects, units (display.lamp_light_distance;
    // render::kLampLightDistance).
    int lamp_light_distance_ = static_cast<int>(render::kLampLightDistance);
    // How strong and how far-reaching carried lights are, percent (display.carried_light, 0..300;
    // display.carried_light_reach, 25..200; game::scaled_carried_light).
    int carried_light_ = 100;
    int carried_light_reach_ = 100;
    // How much carried lights add to the brightest one where they overlap, percent (display.carried_light_stacking;
    // SceneLighting::carried): 100 all of it, 0 the brightest alone (the default).
    int carried_light_stacking_ = 0;
    // How far and how fast the wind moves flags and banners, percent (display.flag_sway, flag_sway_speed, banner_sway,
    // banner_sway_speed; render::ClothSway).
    int flag_sway_ = 100, flag_sway_speed_ = 100;
    int banner_sway_ = 100, banner_sway_speed_ = 100;
    // How strong infravision and ultravision are, percent (display.infravision_strength / ultravision_strength,
    // game::SkyWeatherInput's): 100 the original's, 0 none.
    int infravision_strength_ = 100;
    int ultravision_strength_ = 100;
    // How many lights the characters' own effects give, each of the EDD's and the clouds' (display.character_effect_lights,
    // 0..game::kMaxCharacterEffectLights; scene_lighting).
    int character_effect_lights_ = game::kDefaultCharacterEffectLights;
    // Hailstone's own, for dark dyes (docs/graphics.md "Armor minimum brightness and dye boost"), percent, 0 off: how
    // dark worn armour may be shown, a share of white (display.armor_min_brightness, 0..50; SceneLighting::to_light.w),
    // and how far the darkest armour tints are raised (display.dye_boost; render::boosted_dye).
    int armor_min_brightness_ = 0;
    int dye_boost_ = 0;
    // The fog bank past an outdoor zone's edge (render/zone_fog.h); display.zone_fog. The land's build its field was
    // last made from (the zone renderer's; a new one, or none, uploads it again).
    bool edge_fog_ = true;
    std::shared_ptr<const render::HorizonBuild> zone_fog_build_;
    std::unique_ptr<render::HorizonSkyline> exit_skyline_;
    render::ZoneFogField zone_fog_field_; // the uploaded field, for the camera's distance past the zone
    // How far the replacement models' (a texture pack's generated trees') levels of detail reach, in percent of their
    // own distances (render::ZoneRenderer::set_lod_scale); display.tree_detail, 50 to 200.
    int tree_detail_ = 100;
    std::unique_ptr<audio::AudioSystem> audio_;             // emitters, music, event sounds (audio/)
    std::unique_ptr<SoundEvents> sound_events_;             // what plays which sound (app/sound_events.h)
    // The listener (audio/listener.h): PlayerClient +0x11b4 (the last ceiling found above the player), CDisplay
    // +0x28ec (indoors) with its 500 ms check, HeadWet, and CDisplay +0x2d68 (a special room is set).
    std::optional<float> listener_ceiling_;
    bool listener_indoors_ = false;
    std::uint8_t head_wet_ = 0;
    bool special_room_ = false;
    bool stun_room_ = false; // the stun's room 0x17 is set (StunMe), until the stun ends
    // The global music selections made (EqSoundManager::SetMusicSelection's callers).
    bool music_attack_ = false, music_bank_ = false, music_merchant_ = false, music_trainer_ = false, music_loot_ = false;
    bool music_dead_ = false, music_select_ = false;
    std::uint8_t& motion_head_wet_ = player_step_.head_wet; // this frame's HeadWet (PlayerMovement)
    std::uint8_t& motion_body_wet_ = player_step_.body_wet; // this frame's BodyWet (+0xa2)
    std::unique_ptr<ZoneParticles> zone_particles_;         // the zone's torch and lantern flames (app/zone_particles.h)
    std::unique_ptr<SwitchParticles> switch_particles_;     // server-placed legacy particle switches
    // The fireflies and wisps over the grass at night (app/night_life.h); null where the zone's rules ask for none.
    std::unique_ptr<NightLife> night_life_;
    std::vector<assets::NightSwarm> night_swarms_; // update_night_life's, kept for its memory
    int night_life_amount_ = 100; // Hailstone's Fireflies and Wisps (display.night_life), percent
    // The modern lighting's flames in place of the zone's own (render/fire_renderer.h): the zone's, found when it
    // loads (assets/zone_fires.h), and this frame's with the doors' and ground objects' added.
    std::unique_ptr<render::FireRenderer> fire_renderer_;
    // The EQG heightmap zones' radial flora (render/flora_renderer.h), drawn while ShowGrass is on (/showgrass, the
    // Options window's Radial Flora; display.grass).
    std::unique_ptr<render::FloraRenderer> flora_renderer_;
    bool grass_ = true;
    // Hailstone's Flora Distance (display.flora_distance): how far the flora but the lawn is drawn, in units.
    float flora_reach_ = render::kFloraReach;
    // Hailstone's Close Grass Density and Far Grass Density (display.grass_density, display.grass_density_far; percent):
    // how thick the lawn is near the player and where it has thinned out (render::LawnDensity).
    int grass_density_ = GrassTweaks{}.density, grass_density_far_ = GrassTweaks{}.density_far;
    // Hailstone's Close Grass Distance (display.grass_full_distance, units): how far the lawn stands whole.
    int grass_full_distance_ = GrassTweaks{}.full_distance;
    // Far Start Distance and Far End Distance (display.grass_far_start, display.grass_far_end; units): where it has thinned to
    // the far density, and how far it is drawn.
    int grass_far_start_ = GrassTweaks{}.far_start, grass_far_end_ = GrassTweaks{}.far_end;
    GrassTweaks grass_fine_; // the ones in kGrassFineFields alone
    int grass_fill_angle_ = GrassTweaks{}.fill_angle; // display.grass_fill_angle (render::lawn_fill_view)
    // How far the camera is zoomed out for the grass (FloraSelection::set_zoom), eased over the wheel's steps.
    float flora_zoom(bool in_game, float dt);
    float flora_zoom_ = 0.0f;
    int grass_slope_fade_ = GrassTweaks{}.slope_fade; // display.grass_slope_fade, units (render::lawn_layer_fade)
    // display.grass_fade_amount and grass_fade_length (percent): render::GrassFade.
    int grass_fade_amount_ = GrassTweaks{}.fade_amount, grass_fade_length_ = GrassTweaks{}.fade_length;
    render::GrassFade grass_fade() const {
        return {static_cast<float>(grass_fade_amount_) / 100.0f, static_cast<float>(grass_fade_length_) / 100.0f};
    }
    // Close Grass Length and Far Grass Length (display.grass_length, display.grass_length_far; percent, render::lawn_length).
    int grass_length_ = GrassTweaks{}.length, grass_length_far_ = GrassTweaks{}.length_far;
    int grass_moss_height_ = GrassTweaks{}.moss_height; // display.grass_moss_height, percent (render::moss_grass_height)
    render::LawnLook lawn_look_; // the lawn on slopes and from above (render::kLawnLookOptions)
    // Hailstone's Slope Limit (display.grass_slope_limit, degrees), and the limit the loaded zone's grass was grown by:
    // where they differ, Apply (Option "apply_graphics") has the frame loop load the zone again in place.
    int grass_slope_limit_ = GrassTweaks{}.slope_limit;
    std::optional<float> flora_slope_grown_;
    bool flora_reload_ = false;
    std::optional<float> flora_slope_now() const { return assets::flora_max_slope(grass_slope_limit_); }
    bool flora_slope_waits() const;
    ZoneParticles::Replacements saved_emitters_; // retain timed changes through a device rebuild
    std::size_t authored_lights_ = 0;
    bool fire_lights_dirty_ = false;
    std::vector<render::FireSource> zone_fires_;
    std::vector<render::FireSource> zone_mesh_fires_; // the flame meshes' alone (no particle clouds)
    std::vector<render::FireSource> frame_fires_;            // the zone's with the moving ones', when there are any
    std::span<const render::FireSource> frame_fire_list_;    // what the flames draw this frame
    std::vector<assets::ZoneFire> moving_fires_;             // the doors' and objects' this frame (capacity kept)
    std::vector<std::pair<float, glm::vec4>> flora_near_;    // the spawns standing in the grass (capacity kept)
    std::vector<glm::vec4> flora_pushers_;
    // The grass bends away from the spawns standing in it: flora_pushers_ for this frame (either renderer's flora).
    void update_flora_pushers(bool in_game);
    // Mist and world interactions: the steps of the player and the spawns near the camera, into lighting's marks
    // (the grass pressed down, ripples, impressions). In the game only.
    void write_world_marks(render::SceneLighting& lighting);
    // What covers the grass besides the zone's files (FloraRenderer::set_cover): the doors and objects
    // (WorldObjects::flora_cover) and the campfire spawns standing now (assets::campfire_cover), kept by
    // update_flora_cover, which grows again the grass where any came or went.
    std::vector<assets::CoverDisc> flora_campfires_;
    std::vector<assets::CoverDisc> flora_campfires_now_; // update_flora_cover's this frame (capacity kept)
    void update_flora_cover();
    std::function<bool(const glm::vec3&)> flora_cover(glm::vec2 lo, glm::vec2 hi) const;
    render::SceneLighting frame_lighting_{}; // this frame's lighting, for the flames' haze and depth terms
    // display.find_trail_style as set (apply_settings, set_display_option), not read from the config every frame.
    game::FindTrailStyle find_trail_style_ = game::FindTrailStyle::Navigation;
    // update_level_effects: the emitters, actor renderer and spell points its callbacks were last set with.
    std::tuple<const void*, const void*, const void*> level_effects_wired_{};
    std::unique_ptr<SpellParticles> spell_particles_;       // spell stage particles (app/spell_particles.h)
    std::unique_ptr<SpellBolts> spell_bolts_;               // the modern lighting's bolts and comets (app/spell_bolts.h)
    std::unique_ptr<render::TargetRingRenderer> target_ring_renderer_; // target, raid and isometric markers
    std::unique_ptr<ActorEmitters> actor_emitters_;         // the models' and held items' own (app/actor_emitters.h)
    // The lights actor_emitters_' glows give, kept steady from frame to frame (scene_lighting): the EDD's and the clouds'.
    mutable std::array<game::EffectLightPicker, 2> actor_light_pickers_;
    std::vector<ActorEmitters::Actor> actor_emitter_list_;  // this frame's actors that have some
    std::unique_ptr<ActorGlows> actor_glows_;               // held items' glows, an extension's (app/actor_glows.h)
    std::vector<ActorEmitters::Actor> actor_glow_list_;     // this frame's actors that have some
    // Hailstone: an actor out of view emits no particles (ActorEmitters::Actor::in_view; display.particle_offscreen_hold,
    // read at start-up), judged against the scene's view as drawn last frame (none yet: every actor in view).
    bool particle_offscreen_hold_ = true;
    std::optional<glm::mat4> emitter_view_proj_;
    game::Weather weather_;                                 // OP_Weather played out (game/weather.h)
    std::optional<net::ZoneEnvironmentOverrides> environment_overrides_applied_;
    struct ActiveZonePostEffect {
        net::ZonePostEffect update;
        double received = 0.0;
    };
    std::array<ActiveZonePostEffect, net::kZonePostEffectCount> zone_post_effects_;
    bool weather_flash_ = false; // a lightning strike in this frame's weather steps (the scene fog's flash)
    render::WeatherLook weather_look_;                      // its wet ground, snow and storm light
    render::RainBodies rain_bodies_;                        // rain_bodies()
    render::HazeBlend haze_blend_;                          // the modern haze, eased between places (zone-in resets)
    render::AmbientProbe ambient_probe_;                    // the zone's baked light round a point (characters, doors)
    render::ProbeBlend probe_blend_;
    render::WorldDetail world_detail_;
    std::unique_ptr<render::WeatherRenderer> weather_renderer_;
    std::minstd_rand weather_random_{0x5eed};               // the lightning's timing and thunder, the drops' rand()
    bool precipitation_loaded_ = false;                     // Resources/Precipitation/default.ini read (load_precipitation)
    // The procedural sky's colour maps (game/sky_colours.h), for the precipitation's colours (CSky +0x38).
    game::SkyState sky_state_;
    render::CoverMap cover_;                                // this frame's cover map (render/cover_map.h)
    bool cover_drawn_ = false;
    render::CoverMapState cover_state_, water_state_; // what the cover and water maps last showed
    std::unique_ptr<render::SunShadows> sun_shadows_;      // the sun cascades kept between frames (Vulkan)
    render::PointShadows point_shadows_;                    // the zone lights' shadow cubes (render/point_shadows.h)
    render::LampShadowPlan lamp_plan_;                      // their plan for a renderer module (render/lamp_shadow_plan.h)
    float moon_phase_ = 0.5f;                               // game::SkyClock::moon_phase (or --moon)
    float blood_moon_ = 0.0f;                               // game::SkyClock::blood_moon (or --blood-moon)
    SoundEvents::LocalMotion motion_;                       // this frame's local movement, for its sounds
    int auto_door_step_ = 0;                                // --auto-door progress
    std::uint8_t auto_door_id_ = 0;
    std::uint8_t auto_door_state_ = 0;
    glm::vec3 auto_door_center_{0.0f}, auto_door_last_{0.0f}, auto_door_beyond_{0.0f};
    Clock::time_point auto_door_moved_at_{}, auto_door_logged_{};
    int auto_door_retries_ = 0;
    float auto_door_min_ = 0.0f;
    bool drop_confirm_ = false;               // "drop the cursor item?" is showing
    // The options window's Display page (eqclient.ini PCNames / NPCNames / ClipPlane in the original; here
    // hailstone.ini display.*): the name sprites by kind, and the zone's fog for the view distance.
    bool pc_names_ = true, npc_names_ = true;
    bool own_name_ = true; // Hailstone's switch for the player's own name sprite (display.own_name; game::NameSpriteSwitches)
    bool player_menu_ = true; // Hailstone's right-click menu on players (mouse.player_menu; game::opens_player_menu)
    bool right_click_consider_ = true; // mouse.right_click_consider; Hailstone: RoF2 always considers, on is RoF2
    bool right_click_corpse_consider_ = true; // mouse.right_click_corpse_consider; Hailstone: RoF2 always considers, on is RoF2
    bool con_name_colour_ = true;     // Hailstone: NPC names in their consider colour (display.con_name_colour)
    bool show_invis_undead_ = false; // Hailstone: "[Name]" for known invisibility versus undead (display.show_invis_undead)
    bool plate_overlap_fade_ = true; // Hailstone: a covered name fades (display.plate_overlap_fade)
    bool head_tracking_ = true; // Hailstone: models turn their heads to whom they look at (display.head_tracking)
    bool npc_looks_ = true;     // Hailstone: NPCs look at the player near them (display.npc_looks)
    bool target_plate_through_walls_ = false; // Hailstone: the target's name shown behind walls (display.target_plate_through_walls)
    GroupIndicatorOptions group_indicator_options_;
    game::Spawn group_indicator_snapshot_; // reuse owned storage across map visibility callbacks
    bool target_plate_highlight_ = true; // Hailstone: the target's name on a dark plate with a marker (display.target_plate_highlight)
    game::PlateStyle plate_style_;    // Hailstone: the name plates' font, size, edge and shrink (game/nameplate_style.h)
    game::QolOptions qol_;            // Hailstone: the Options window's QoL tab switches (game/qol_options.h)
    // Hailstone: colour vision, con labels, minimum text size and screen effects (game/accessibility.h), also put in
    // force for the process (game::set_accessibility) and the UI layer (ui::ImGuiLayer::set_min_text_size).
    game::Accessibility accessibility_;
    ui::CursorHotkey cursor_hotkey_;
    bool cursor_pulse_ = false;
    void apply_accessibility();
    game::ChatSpeech chat_speech_;
    mutable platform::ChatSpeech speech_output_; // the voice picker starts discovery on its first read
    void save_chat_speech();
    void speak_chat(std::string text);
    int show_names_ = 4;              // __ShowNames (/shownames 1..6, display.show_names): the player name sprite's parts
    bool spell_effects_ = true;       // ShowSpellEffects (/showspelleffects, display.spell_effects): spell particles
    // /debug_m2_spell_change's list: the spells last cast in the zone, the latest first, each once (their cues, as
    // the frame takes them), at most kRecentSpells.
    struct RecentSpell {
        std::uint32_t spell = 0;
        std::string caster;
    };
    static constexpr std::size_t kRecentSpells = 8;
    std::vector<RecentSpell> recent_spells_;
    void note_recent_spells(std::span<const net::SpellEffectCue> cues);
    // /debug_m2_spell_play's landings, each queued (GameConnection::play_spell_stage_locally) when its cast time is
    // up; a zone change drops them.
    struct DebugSpellLanding {
        std::chrono::steady_clock::time_point at;
        std::uint32_t spell = 0, caster = 0, target = 0;
    };
    std::vector<DebugSpellLanding> debug_spell_landings_;
    // EnvironmentParticleDensity (/particledensity and the Options window's combo; display.environment_particle_density,
    // else the shared defaults): what the zone's particle clouds emit, 0 none .. 1 all.
    float environment_particle_density_ = 1.0f;
    // ShowDynamicLights (/dynamiclights, display.dynamic_lights) as the zone was entered: the carried light and the
    // spells' lights.
    bool dynamic_lights_ = true;
    // ShadowClipPlane (/shadows on <n>, the Options window; display.shadow_clip_plane, 0..100): the actors within
    // game::shadow_clip_distance of the camera cast shadows.
    int shadow_clip_plane_ = game::kDefaultShadowClipPlane;
    // The 3D view's rectangle (/viewport, display.viewport; the original keeps it in the UI ini's ViewPort section):
    // kept as typed, and where it falls this frame in window coordinates (the whole window without one, or out of the
    // game). The scene is drawn there (render::set_scene_rect); the windows stay over the whole window.
    std::optional<game::Viewport> viewport_;
    render::WindowView view_area_;
    render::Extent logical_window_;
    void update_view_area(); // request in pixels, committed only after acquiring a frame
    // The UI font's face (/fontface, the Options window's font list; ui.font_face, the original's Fonts /
    // Font.<set>.0): every UI font is drawn in it (ui::ImGuiLayer::set_font_face); empty or not found, the Arial-class
    // font. The system's faces are read the first time they are needed.
    const std::vector<ui::FontFace>& font_faces() const;
    mutable std::optional<std::vector<ui::FontFace>> font_faces_;
    void apply_font_face();
    // The Font Size option (ui.font_size, a percent) for the UI layer's fonts, from the next frame.
    void apply_font_size();
    // The name plates' font (plate_style_) to the UI's atlas (ui::ImGuiLayer::set_plate_font): its face looked up in
    // font_faces() like the UI's; empty or not found, the UI's font.
    void apply_plate_font();
    // A particle density by kind ("spell", "environment", "actor"; /particledensity) into the particle set in force:
    // solo's display.<kind>_particle_density (0..1), or the group or raid set's entry (game/particle_sets.h).
    void set_particle_density(std::string_view kind, float density);
    // At the start and when the settings change hands (a character's): the solo values (hailstone.ini's over
    // the shared defaults), then the set in force applied.
    void apply_particle_densities();
    // Hailstone: particle sets (game/particle_sets.h, docs/graphics.md "Particle sets"). The set in force follows the
    // player's grouping (update_particle_set, each frame); particle_solo_ holds the normal settings' values, in
    // game::kParticleSetOptions' order. A group or raid set's entries are read from config_ when applied.
    game::ParticleSet particle_set_ = game::ParticleSet::Solo;
    game::ParticleSetValues particle_solo_{1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    game::ParticleSetChoices particle_set_choices(game::ParticleSet set) const;
    void apply_particle_set();                            // the values in force to the emitters
    void apply_particle_value(std::size_t option, float value); // one setting's value to its emitters, not saved
    void set_solo_particle_value(std::size_t option, float value); // particle_solo_ and its hailstone.ini key
    void update_particle_set(bool in_world);
    // ActorClipPlane (display.actor_clip_plane, default 50): how far spawns are drawn (game::actor_clip_distance).
    int actor_clip_plane_ = game::kDefaultActorClipPlane;
    std::optional<std::string> pending_ui_pack_; // /loadskin: the UI pack loaded before the next frame
    // The options window's Mouse page (hailstone.ini mouse.*): the look's
    // vertical direction, its speed (0..20, 10 the stock 0.0025 radians a pixel) and the wheel's camera zoom.
    bool mouse_invert_y_ = false, mouse_wheel_zoom_ = true;
    int mouse_sensitivity_ = 10;
    std::optional<int> background_fps_; // display.background_fps (0 as max_fps, unset takes the window's default)
    bool background_override_ = false; // command line or an explicit change during this session
    int window_background_rate(bool settling = false) const;
    int ui_refresh_fps_ = kDefaultUiRefreshFps; // ui.refresh_fps: passive in-game UI draws per second
    bool hud_skip_unchanged_ = kDefaultSkipUnchangedRefreshes; // ui.skip_unchanged_refreshes (hud_routine_paints)
    HudWindowTally hud_windows_; // the other windows each paint drew or kept, by name (/debug_hudstats)
    HudWindowTally hud_wakes_;   // a routine refresh's first Lua window that needed drawing, and why (/debug_hudstats)
    HudRefreshMeter hud_meter_; // the HUD's last seconds: the performance window's "HUD refresh", /debug_hudstats
    // MousePointerSpeedMod (/mousespeed, mouse.pointer_speed): the cursor's speed (platform::Window::set_pointer_speed);
    // test runs (--input-script, --auto-user) never take the desktop's cursor.
    void set_pointer_speed(int speed) {
        window_.set_pointer_speed(speed, opts_.input_script.empty() && opts_.auto_user.empty());
    }
    float mouse_look_scale() const { return 0.0025f * static_cast<float>(mouse_sensitivity_ + 1) / 11.0f; }
    game::ZoneFogInput zone_fog_{};
    std::set<std::uint32_t> auto_drop_seen_;  // --auto-door 4: ground objects before the drop
    Clock::time_point auto_door_at_{};
    std::optional<game::CollisionMesh> collision_;
    std::optional<game::CollisionMesh> world_visual_collision_; // exact renderer-selected mesh; never movement physics
    // The zone objects that play their own animation (game/animated_objects.h): their moving parts, out of
    // collision_, posed each movement step on the zone's animation clock (zone_animation_ms).
    std::optional<game::AnimatedObjects> animated_objects_;
    // When the zone was loaded, on the steps' clock (Clock::now() - start_time_, ms): the animation clock's origin.
    std::uint64_t zone_animation_origin_ms_ = 0;
    // The zone's animation clock at `ms` on the steps' clock: every placed object's controller started with the zone.
    std::uint64_t zone_animation_ms(std::uint64_t ms) const {
        return ms > zone_animation_origin_ms_ ? ms - zone_animation_origin_ms_ : 0;
    }
    std::vector<game::ZoneLadder> zone_ladders_; // the zone's own ladders (game/zone_ladders.h), clickable
    // Navigation (app/navigator.h): /nav, /moveto and the Navigation TLO; after collision_, which it reads.
    std::unique_ptr<Navigator> nav_;
    // The Find window's guide path (app/guide_path.h) over nav_'s mesh, drawn by spell_particles_ and the maps.
    GuidePath guide_;
    std::string guide_zone_; // the zone it was started in: zoning ends it (spawn ids are the zone's)
    bool start_actor_guide(std::uint32_t id, std::function<bool()> action);
    void update_guide();
    // `eye`: the camera without OP_CameraEffect's shake, for the emitters' reach and density.
    void update_scene_particles(float dt, bool in_game, bool pre_game, const glm::vec3& eye);
    // The server's level-up effects (OP_LevelAppearance): started on the spawns' spell points.
    void update_level_effects(net::GameConnection& conn);
    // Breath in the cold (game/breath.h): the spawns near the camera breathe out puffs on their mouth points.
    void update_breath(net::GameConnection& conn, float dt);
    game::ZoneLineTrigger& zone_line_ = player_step_.zone_line;
    game::ViewDistance view_;
    // The per-frame fog and scene light (CDisplay_UpdateSkyWeatherAndFog and SetFog), the player's light level
    // (CActor::GetScaledAmbient) and the region type at the camera (0xd1f3c0).
    game::SceneFog scene_fog_;
    game::ScaledAmbient player_light_;
    std::uint8_t camera_region_ = 0;

    bool player_ready_ = false;
    glm::vec3& feet_ = player_step_.feet;
    float& yaw_ = player_step_.yaw;
    float& pitch_ = player_step_.pitch;
    // The game clock (core/step_clock.h, game.fixed_step): this drawn frame's steps, and what the last step moved and
    // turned the player by (the camera is drawn between the last two steps).
    core::StepClock step_clock_;
    std::span<const core::StepClock::Step> frame_steps_;
    glm::vec3 step_move_{0.0f};
    float step_turn_ = 0.0f, step_pitch_ = 0.0f;
    std::array<game::mechanics::SwitchSpawn, 1>& rider_spawns_ = player_step_.rider_spawns;
    game::DoorRiders& door_riders_ = player_step_.door_riders;
    game::DoorParticles door_particles_;
    PlayerMovement& movement_ = player_step_.movement;
    std::optional<PlayerMovement> local_body_movement_; // the passive body while an Eye has the controls
    std::uint32_t driven_eye_ = 0;
    float local_body_height_ = 0.0f, local_body_yaw_ = 0.0f, local_body_pitch_ = 0.0f;
    float local_body_wheel_pitch_offset_ = 0.0f;
    // Riding (game/mounts.h): the link's questions answered from the models and the movement's room test
    // (client_app_player.cpp), and the mount the controls moved last frame (0: the player itself).
    // The mount answers are the body's (app/player_step.h), but for the mount point: a bone of the drawn models.
    struct MountAnswers final : BodyMountAnswers {
        ClientApp* app = nullptr;
        bool mount_point(const game::Spawn& rider, const game::Spawn& mount) override;
    };
    MountAnswers mount_answers_;
    std::uint32_t& riding_id_ = player_step_.riding_id;
    Clock::time_point& riding_logged_ = player_step_.riding_logged;
    void update_riding();
    // The vehicle spawns' hulls for the floor test and the walls, shared with a box (app/vehicle_hulls.h): the
    // window takes them from the drawn model, and again every 200 ms, so a model's own animation moves its collision
    // too (game/boats.h).
    std::vector<ZoneMoveWorld::Vehicle>& vehicles_ = player_step_.vehicles.placed;
    std::vector<ZoneMoveWorld::Vehicle>& vehicles_spare_ = player_step_.vehicles.spare;
    std::unordered_map<std::uint32_t, VehicleHull>& vehicle_models_ = player_step_.vehicles.hulls;
    std::optional<glm::vec3>& boat_hold_ = player_step_.boat_hold; // a zone-in onto a boat holds the player here
    void update_vehicles();
    // Hailstone: the live NPCs near the player as the movement sweep's walls (game/npc_collision.h), unless the
    // server's hailstone.cfg turns them off ([movement] npc_collision).
    std::vector<game::NpcBody>& npc_bodies_ = player_step_.npc_bodies;
    void update_npc_bodies();
    // PlayerClient::TouchingSwitch for the local player on door `id` (game/mechanics/touching_switch.h); returns
    // whether pTouchingSwitch is cleared afterwards.
    bool touching_switch(std::uint8_t id);
    std::uint32_t& touch_time_ = player_step_.touch_time;                     // PlayerClient +0x3d8
    std::optional<std::uint8_t>& last_damage_switch_ = player_step_.last_damage_switch; // 0xe6418c
    std::minstd_rand& touch_rng_ = player_step_.touch_rng;
    MovementTest move_test_{opts_.move_test};
    Clock::time_point start_time_ = Clock::now();
    Clock::time_point zone_entered_{};
    // The loading screen's last stretch (app/zone_settle.h): after the zone-in the world runs and draws behind it
    // until it has been drawn whole. settle_frame_ gathers what this frame left undone; loading_since_ is when the
    // loading screen came up, zone_loaded_ms_ / zone_in_ms_ when the zone was loaded and the zone-in done (the times
    // logged when it goes).
    ZoneSettle zone_settle_;
    ZoneSettleFrame settle_frame_;
    std::optional<Clock::time_point> loading_since_;
    std::int64_t zone_loaded_ms_ = -1, zone_in_ms_ = -1;
    bool zone_settling() const { return zone_settle_.active(); }
    // The server plugins' consent question waited when this frame's UI began: the loading screen is drawn beneath
    // it, after the other windows (ClientApp::run), in draw_ui and the settling alike, even if it is answered meanwhile.
    bool loading_under_question_ = false;
    void set_dressing_behind_loading_screen(bool behind);
    void begin_zone_settle();
    void update_zone_settle();
    void update_character_file_room();
    // When the character select screen last appeared (the input script's "c<seconds>" clock); unset off it.
    std::optional<Clock::time_point> select_shown_;
    // When the link death's disconnected screen appeared (update_link_death; the input script's "d<seconds>" clock).
    std::optional<Clock::time_point> link_death_since_;
    // The player's AvatarHeight (+0x138, its spawn's heights): its z is feet_ + this.
    float& floor_offset_ = player_step_.floor_offset;
    game::CameraSelection camera_selection_;
    float& camera_distance_ = camera_selection_.distance;
    int shoulder_offset_ = game::kDefaultShoulderOffset;
    // Wheel zoom glides to camera_distance_ (place_camera). At 0 the camera follows until it reaches the eye.
    float drawn_camera_distance_ = 0.0f;
    // CDisplay::cameraType (game/cameras.h): 0 first person, 1..5 the original's other cameras (cameras_), 6 the
    // camera behind the player, 7 the isometric camera (iso_camera_), 9 and 10 the two shoulders.
    int& camera_type_ = camera_selection_.type;
    std::uint32_t consciousness_changes_ = 0;
    std::uint32_t drunkenness_updates_ = 0;
    float drunk_fov_offset_ = 0.0f; // on top of camera_.fov_units (game::drunkenness_fov_offset)
    std::optional<int> unconscious_camera_;
    std::array<game::GameCamera, 6> cameras_;
    game::SitCameraAnimation sit_camera_animation_;
    // The isometric camera (game/iso_camera.h): its state, its settings (hailstone.ini camera.iso_*), the field of
    // view the other cameras use while it has its own, and this frame's distance from the player (the view and the
    // shadow cascades are measured from the player with it).
    game::IsoCamera iso_camera_;
    game::IsoCameraSettings iso_settings_;
    float iso_saved_fov_ = game::kStockFovUnits;
    float iso_focus_distance_ = 0.0f;
    bool iso() const { return camera_type_ == game::kCameraIsometric; }
    // Click to move (Hailstone's own; docs/isometric.md "Click to move in every camera"): always in the isometric
    // camera, and in the others when mouse.click_move is set (Options, the click_move option). Off by default, so
    // the other cameras click as the original does.
    bool click_move_ = false;
    bool click_moves() const { return iso() || click_move_; }
    // Places camera_ for the isometric camera this frame, looking at the player drawn at `feet`.
    void update_iso_camera(const glm::vec3& feet, float dt);
    // The isometric camera's click to move and movement relative to the camera (app/client_app_iso.cpp): WASD
    // relative to the camera or classic (hailstone.ini camera.iso_wasd); the gamepad's stick as last read in game mode
    // (x right, y up; zero when it moves nothing); a click's walk under way, and what to click when it arrives; the
    // left button held on the ground (the walk follows the cursor).
    bool iso_wasd_camera_ = true;
    glm::vec2 pad_iso_stick_{0.0f};
    bool iso_walking_ = false;
    struct IsoPending {
        PickTarget hit;
        bool right = false;
    };
    std::optional<IsoPending> iso_pending_;
    bool iso_hold_ = false;
    glm::vec3 iso_hold_point_{0.0f};
    Clock::time_point iso_hold_at_{};
    // A click in the isometric camera (game/click_intent.h): true when it walks instead of the original's click.
    bool iso_click(const glm::vec2& at, const PickTarget& hit, bool right);
    // Each frame: a key ends a click's walk, the held button aims it, an arrival makes its click.
    void update_iso_clicks(bool player_moved);
    // Forgets a click's walk, its pending click and marker, and a left click still waiting for the button's release:
    // they name spawns, doors and points of a world that is going (a zone change, a camp, a respawn elsewhere).
    void cancel_iso_clicks();
    // How near a walk to spawn `id` goes before its click.
    float iso_spawn_arrive(std::uint32_t id) const;
    // Each step: the movement keys as a heading relative to the camera (turns the player) and the forward key the
    // controls see (PlayerMovement::set_key_override); nullopt outside the isometric camera or with no key held.
    std::optional<bool> iso_key_override();
    // Each frame: the turn keys turn the isometric camera.
    void iso_turn_keys(float dt);
    // The cut through what stands in front of the player this frame (game/iso_occlusion.h): off outside the isometric
    // camera or with camera.iso_reveal 0 (its radius at the player).
    float iso_reveal_radius_ = 20.0f;
    game::IsoReveal iso_reveal() const;
    // The cut's parts (game/iso_occlusion.h): the cone only while something is in the way (or always), the roof while
    // something is over the player (camera.iso_roof); their strengths eased each frame, and the roof's height.
    bool iso_reveal_always_ = false;
    bool iso_roof_ = true;
    float iso_roof_radius_ = 60.0f;
    float iso_cone_strength_ = 0.0f, iso_roof_strength_ = 0.0f, iso_roof_height_ = 0.0f;
    void update_iso_reveal(float dt);
    // The player's silhouette where something the cut leaves still hides them (camera.iso_silhouette).
    bool iso_silhouette_ = true;
    // The click marker and the hover ring, each switchable (camera.iso_marker, camera.iso_hover).
    bool iso_marker_on_ = true, iso_hover_on_ = true;
    // What is under the cursor (a spawn, a door, a ground object) and its ring on the floor; picked ten times a
    // second or when the mouse moves.
    struct IsoHover {
        bool shown = false;
        std::uint32_t spawn = 0;
        glm::vec3 feet{0.0f};
        float radius = 2.0f;
    };
    IsoHover iso_hover_;
    glm::vec2 iso_hover_at_{-1.0f};
    Clock::time_point iso_hover_time_{};
    void update_iso_hover();
    void add_iso_hover(render::TargetRingBatch& batch, double seconds);
    // The isometric camera's options (hs.Option / hs.SetOption "iso_*") and settings (hailstone.ini camera.iso_*).
    std::optional<int> iso_option(std::string_view o) const;
    bool set_iso_option(std::string_view o, int v);
    void load_iso_settings();
    void save_iso_settings();
    // The zone's triangles for a pick, less what the isometric camera's cut takes away there.
    std::function<void(const game::PickSegment&, const game::PickTriangleSink&)> pick_world() const;
    // The same on another mesh (the drawn one, world_visual_collision_, for world placement).
    std::function<void(const game::PickSegment&, const game::PickTriangleSink&)>
    pick_mesh(const game::CollisionMesh& m) const;
    // How far above the feet the isometric camera looks: the middle of the body.
    float iso_focus_height() const { return floor_offset_ * 0.5f + 2.0f; }
    // The mark where a click's walk ends (a ring on the ground, drawn as the target ring is): where, since when (the
    // click's flash), and when the walk ended (it fades); its own ring renderer, made on first use.
    struct IsoMarker {
        glm::vec3 point{0.0f};
        bool active = false;
        bool click = false;      // a new click, its flash timed from the next draw (not the held button's aim)
        bool ending = false;     // the walk ended, its fade timed from the next draw
        double since = 0.0;      // the click (the draw's clock)
        double ended = -1.0;     // < 0: the walk goes on
    };
    IsoMarker iso_marker_;
    void set_iso_marker(const glm::vec3& point, bool click);
    bool iso_marker_shown() const { return click_moves() && iso_marker_.active; }
    void add_iso_marker(render::TargetRingBatch& batch, double seconds);
    Clock::time_point last_mouse_look_{}; // the last mouse look's time (the chase camera's height rate)
    // The Options window's Max Camera Zoom sets it (10..150, saved); the NMS patch's /fov too (not saved).
    float max_camera_distance_ = kMaxCameraDistance;
    render::CameraFadeSettings camera_fade_settings_;
    render::CameraFadeState camera_fade_state_;
    glm::vec3 camera_focus_eye_{};
    render::CameraFadeView update_camera_fade(bool in_game, float dt);
    render::FlyCamera camera_;
    std::optional<game::WorldState> pre_game_world_; // the model player's world (one spawn, kModelPlayerId)
    bool pre_game_loaded_ = false;                   // the select scene is the loaded zone
    float pre_game_hour_ = 12.0f;                    // its time of day (assets::ZoneSceneLook)
    bool select_scene_changed_ = false;              // display.select_scene was: update_pre_game loads it
    bool pre_game_failed_ = false;                   // it did not load: not tried again until the next connection
    bool pre_game_hidden_ = true;                    // no character selected: the actor hidden (OnProcessFrame)
    // The login screen's scene: its gate, what it owns, and the picked row's parsed look.
    LoginSceneGate login_scene_gate_;
    LoginCover login_cover_;
    bool login_scene_early_job_ = false;  // login_scene_prep_ was started before the gate's first Prepare
    bool login_scene_first_prepare_ = true; // the launch's first preparation (no delay and no area at startup)
    bool login_scene_failed_ = false;     // the scene cannot appear for the current server and scene
    bool login_first_frame_logged_ = false;
    std::vector<std::string> login_scene_zones_; // the scene candidates of the current preparation
    std::size_t login_scene_zone_ = 0;           // the candidate zone_ahead_ holds, or last failed
    bool login_scene_zone_pending_ = false;      // the candidate still has to start on zone_ahead_
    bool login_scene_prep_pending_ = false;      // login_scene_prep_ still has to start
    std::optional<std::filesystem::path> login_scene_overlay_; // the picked server's assets folder
    bool login_scene_preparing_ = false;         // between Prepare and Load/Drop
    bool login_scene_zone_ahead_ = false;   // its scene is being prepared by zone_ahead_
    bool login_scene_loaded_ = false;       // its scene zone is loaded
    bool login_scene_shown_ = false;        // the gate says it is drawn behind the card
    bool login_scene_in_ui_ = false;        // the interface last painted was painted with it shown
    bool login_scene_loading_ = false;      // the zone load or unload is ours: the login music stays
    // The gate's Load was handed out and not yet answered: what the next frame makes of it (step_login_scene_load).
    enum class LoginSceneLoad : std::uint8_t { None, Zone, Actors, Look, Character };
    LoginSceneLoad login_scene_load_ = LoginSceneLoad::None;
    std::shared_ptr<const game::HeightTables> login_scene_heights_; // for the load's last step
    float login_scene_load_ms_ = 0.0f, login_scene_load_worst_ms_ = 0.0f; // its steps on this thread: all, the longest
    std::string login_scene_dressed_;       // the row and look the model shows ("" nothing yet)
    int login_scene_look_row_ = -2;
    std::string login_scene_look_text_;
    std::optional<CharacterLook> login_scene_look_;
    // The standing pose's reach, found only when the character, look or model changes.
    std::optional<LoginSceneReach> login_scene_reach_;
    std::string login_scene_reach_key_;
    std::shared_ptr<const assets::CharacterModel> login_scene_reach_model_;
    std::vector<game::SceneObstacle> login_scene_obstacles_; // the scene's flames and smoke (collect_login_scene_obstacles)
    bool play_launching_ = false;           // Play with the option on: the loading screen stands in for the login screens
    bool play_world_missing_ = false;       // Play's world was not on the login server's list
    bool play_refused_ = false;             // the login server refused Play's world; its message waits
    game::UserCamera pre_game_camera_;
    double pre_game_step_ = 0.0;                     // the 50 ms camera step's clock
    float pre_game_saved_fov_ = 0.0f;                // the in-game camera's field of view, put back after
    std::string pre_game_shown_;                     // what the model shows ("" nothing yet)
    std::pair<std::uint32_t, int> pre_game_shown_for_{}; // the characters_serial() and row it was built from
    std::array<std::uint32_t, 3> pre_game_model_key_{}; // race, gender, class it was switched to
    std::array<std::uint32_t, 3> create_choice_{};      // the client's own creation screen's race, gender, class
    int pre_game_zoom_ = -1, pre_game_feature_ = 0;      // the customization camera last placed
    // The player customization window in game: Cameras[7] while it shows (update_camera), and the client's field of
    // view to put back when it hides (RestoreSavedCameraType).
    game::UserCamera customization_camera_;
    bool customization_camera_on_ = false;
    float customization_saved_fov_ = 0.0f;
    game::CharCreateLook char_create_look_;          // creation's copy of the model's look (UiHost::char_create_look)
    std::mt19937 pre_game_rng_{std::random_device{}()};
    game::PickCamera pick_camera_;   // last frame's, for mouse picking (CCamera as GetScreenRay reads it)
    bool pick_camera_valid_ = false;
    std::uint32_t pick_camera_epoch_ = 0;
    std::optional<glm::mat4> target_view_projection_; // the same camera with the rendered scene's projection
    game::IsoReveal target_iso_reveal_; // the cut from the same frame as target_view_projection_
};

} // namespace client_internal

} // namespace hailstone::app
