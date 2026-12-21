// ClientApp: recovery from a lost GPU device (docs/research/device-loss.md). Hailstone's own.
//
// VkContext notes the loss (VK_ERROR_DEVICE_LOST from a fence wait, a submit, a present) and from then on draws
// nothing and waits for nothing; the frame loop calls recover_device at the top of its next turn. Everything holding
// the device's objects goes, the context is made again in place (the renderers, the UI and the members hold it by
// reference), then all of it is made again and the zone is loaded again behind the loading screen. The connection
// (its session thread keeps the link alive, as through a zone load), the game state, plugins, scripts and the UI's
// windows carry on.

#include "app/client_app_internal.h"

#include <new>
#include <utility>

#include "render/device_build.h"

namespace hailstone::app::client_internal {

void ClientApp::recover_device() {
    auto& vk_ = display_.vulkan();
    // The first teardown clears all three. Keep the original request through a second loss, even when
    // the new device never got as far as making the UI or loading the zone.
    const std::string zone_name = pre_game_loaded_ ? std::string() : loaded_zone_name_;
    const bool all_art = ui_textures_ ? ui_textures_->all_art() : true;
    const auto saved_vsync = vk_.vsync();
    const auto rebuild = [&](DeviceLossAction action) {
        device_options_.disable_sharing |= vk_.sharing_disabled();
        rebuild_device(zone_name, all_art, saved_vsync, action);
        return quit_ || !vk_.device_lost();
    };
    // Options > Graphics' Apply: the device was healthy and drained, so making the renderer again with the saved
    // settings is no loss and counts toward neither limit below. A loss while it rebuilds, or soon after, goes
    // through the counted paths with the settings the renderer had before (revert_recent_graphics_apply).
    if (std::exchange(graphics_apply_requested_, false)) {
        graphics_apply_.begin(graphics_keys_at_start_);
        bool applied = false;
        try {
            reset_graphics_at_start();
            log::info("Graphics settings: making the renderer again to apply them");
            applied = rebuild(DeviceLossAction::Recover);
        } catch (...) {
            // A construction error can escape without setting the device-lost flag.
            revert_recent_graphics_apply();
            throw;
        }
        graphics_apply_.completed(Clock::now());
        if (applied) {
            graphics_reverted_ = false;
            ++graphics_applies_;
            if (!quit_) log::info("Graphics settings: applied");
            return;
        }
    }
    if (!vk_.restart_requested()) revert_recent_graphics_apply();
    // A requested restart has drained a healthy device. Keep its retry limit separate from real losses,
    // including a restart requested while load_zone is drawing the recovery's loading screen.
    const auto restart_renderer = [&] {
        bool rebuilding = false;
        while (vk_.restart_requested()) {
            if (renderer_restarts_.on_loss(Clock::now(), rebuilding) == DeviceLossAction::GiveUp)
                throw std::runtime_error("Repeated renderer restarts (" + vk_.device_lost_reason() + ")");
            if (rebuild(DeviceLossAction::Recover)) return true;
            if (!vk_.restart_requested()) revert_recent_graphics_apply();
            rebuilding = true;
        }
        return false;
    };
    const bool restored = restart_renderer() ||
        device_loss_.recover([] { return Clock::now(); }, [&](DeviceLossAction action) {
            return rebuild(action) || restart_renderer();
        });
    if (!restored)
        throw render::DeviceLost("GPU recovery stopped after three device losses (last: " +
                                 vk_.device_lost_reason() + ")");
    if (!quit_) log::info("GPU recovery: done");
}

GraphicsApply ClientApp::graphics_apply_now() const {
    if (display_.portable() || !graphics_at_start_) return GraphicsApply::None;
    return graphics_apply_state(*graphics_at_start_, restart_graphics(config_, render::kMaxMsaa), safe_graphics_);
}

bool ClientApp::request_graphics_apply() {
    if (display_.portable()) return false;
    auto& vk_ = display_.vulkan();
    if (graphics_apply_requested_ || vk_.device_lost() || graphics_apply_now() != GraphicsApply::Ready) return false;
    const auto next = restart_graphics(config_, render::kMaxMsaa);
    if (const auto problem = proposed_upscaler_problem(next.provider); !problem.empty()) {
        log::warn("Graphics settings: Apply refused: {}", problem);
        game_view_.chat.add(ui::ChatChannel::Error, "[Graphics] " + problem);
        return false;
    }
    // Written first: a lost device while the renderer is made again must not leave the file behind the settings.
    flush_config();
    vk_.request_renderer_restart("graphics settings applied");
    // wait_idle may have found the device already lost: that is a real loss, counted as one.
    graphics_apply_requested_ = vk_.restart_requested();
    return graphics_apply_requested_;
}

void ClientApp::reset_graphics_at_start() {
    graphics_at_start_ = restart_graphics(config_, render::kMaxMsaa);
    graphics_keys_at_start_ = snapshot_graphics(config_);
    device_options_.ray_light = graphics_at_start_->ray_light;
}

void ClientApp::revert_recent_graphics_apply() {
    auto previous = graphics_apply_.take_revert(Clock::now());
    if (!previous) return;
    log::warn("GPU device lost soon after graphics settings were applied: putting back the ones before");
    restore_graphics(config_, *previous);
    save_config_soon();
    flush_config(); // the next start too must not come up with the settings that lost the device
    reset_graphics_at_start();
    graphics_reverted_ = true;
    ++graphics_applies_; // the renderer is made again with the settings before: the Options window reads them anew
}

void ClientApp::rebuild_device(const std::string& zone_name, bool all_art, render::VkContext::Vsync saved_vsync,
                               DeviceLossAction action) {
    auto& vk_ = display_.vulkan();
    const std::string reason = vk_.device_lost_reason();
    if (action == DeviceLossAction::RecoverSafe && !safe_graphics_) {
        // The second loss soon after: the costliest GPU work goes for this session (not saved), as the renderers are
        // made again below. apply_scene_options caps shadow maps and MSAA too.
        safe_graphics_ = true; // SceneOptions::limit_after_device_loss: the upscaler too
        log::warn("GPU device lost again: conservative shadows, 1x MSAA and no frame generation or temporal upscaling until the client starts again");
    }
    log::info("GPU recovery: tearing down the renderer{}", zone_name.empty() ? "" : " (zone " + zone_name + ")");

    // 1. Everything holding the lost device's objects, before the context. An ordinary zone unload keeps
    // the object renderer and its pipelines, so drop them here too.
    world_objects_.reset();
    unload_zone(true); // the zone's renderers, the actor renderer, the previews; character select's scene too
    actor_kept_.reset();
    sky_cache_.reset();
    ui_host_.textures = nullptr;
    ui_host_.char_library = nullptr;
    retired_ui_textures_.reset();
    ui_textures_.reset();
    spell_ui_.reset();
    item_ui_.reset();
    spell_particles_.reset();
    spell_bolts_.reset();
    actor_emitters_.reset();
    actor_glows_.reset();
    emitter_reader_library_.reset();
    level_effects_wired_ = {};
    weather_renderer_.reset();
    precipitation_loaded_ = false;
    fire_renderer_.reset();
    target_ring_renderer_.reset();
    plate_layer_.reset();
    web_textures_.reset();
    spawn_renderer_.reset();
    scene_recorder_.reset();
    shadow_recorder_.reset();
    zone_fog_build_.reset();
    zone_fog_field_ = {};
    ui_.release_device();

    // 2. The context, made again in place: destroying the lost one lets go of its device (and instance); a failed try
    // leaves an Unusable one, so the object is always alive (a give-up's throw destroys it with the rest). A try at
    // once, after a short random wait so the clients on one GPU (a box set) do not all upload at the same moment, then
    // one a second while the driver starts again.
    vk_.~VkContext();
    new (&vk_) render::VkContext(window_, render::VkContext::Unusable{});
    {
        std::mt19937 rng(std::random_device{}());
        std::uniform_int_distribution<int> stagger_ms(0, 1000);
        std::this_thread::sleep_for(std::chrono::milliseconds(stagger_ms(rng)));
    }
    // A spontaneous recovery must never pick up a pending Options change.
    std::string upscaler;
    if (!safe_graphics_ && graphics_at_start_) upscaler = graphics_at_start_->provider;
    if (!upscaler.empty()) {
        if (const auto problem = proposed_upscaler_problem(upscaler); !problem.empty()) {
            log::warn("GPU recovery: leaving out upscaler: {}", problem);
            upscaler.clear();
        }
    }
    std::string last_error;
    bool made = false;
    for (int attempt = 0; attempt < DeviceLossPolicy::kTries && !made; ++attempt) {
        if (attempt > 0) {
            // Window events go on meanwhile (the system must not take the window for hung); a quit ends the tries.
            const auto until = Clock::now() + DeviceLossPolicy::kRetryInterval;
            while (Clock::now() < until) {
                if (!window_.poll_events()) {
                    quit_ = true;
                    log::info("GPU recovery: the window was closed while the device was being made again");
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        vk_.~VkContext();
        try {
            new (&vk_) render::VkContext(render::make_with_provider_fallback(
                render::load_upscaler_setting(upscaler, platform::upscalers_dir(), platform::cache_dir() / "upscalers"),
                [&](std::unique_ptr<render::UpscalerProvider> p) {
                    return render::VkContext(window_, opts_.validation, std::move(p), device_options_);
                }));
            made = true;
        } catch (const std::exception& e) {
            new (&vk_) render::VkContext(window_, render::VkContext::Unusable{});
            last_error = e.what();
            log::warn("GPU recovery: try {} of {}: {}", attempt + 1, DeviceLossPolicy::kTries, last_error);
        }
    }
    // Unusable reports a lost device. Let Apply roll back and retry with the previous settings.
    if (!made && graphics_apply_.rebuilding()) return;
    if (!made)
        throw std::runtime_error("the GPU device was lost (" + reason + ") and could not be made again within " +
                                 std::to_string(DeviceLossPolicy::kRetryFor.count()) + " seconds: " + last_error);
    addon_admission_.renderer_rebuilt();
    log::info("GPU recovery: {} ready", vk_.gpu_description());

    // 3. The context's settings, the UI's backend and the renderers, as at start.
    if (!render::build_for_device(vk_, "recovery scene options", [&] {
            vk_.screenshot_generated(opts_.screenshot_generated);
            apply_scene_options();
            if (!vk_.device_lost()) vk_.set_vsync(saved_vsync);
        })) return;
    // The /viewport rectangle is given again by the frame loop (update_view_area) before the next frame.
    if (!render::build_for_device(vk_, "recovery UI", [&] { ui_.attach_device(); })) return;
    if (lua_ui_) lua_ui_->invalidate_paint(); // the kept Lua windows drew with the old device's textures
    if (!render::build_for_device(vk_, "recovery SpawnRenderer", [&] {
            spawn_renderer_ = std::make_unique<render::SpawnRenderer>(vk_, shader_dir_);
        })) return;
    if (!render::build_for_device(vk_, "recovery ObjectRenderer", [&] {
            world_objects_ = std::make_unique<WorldObjects>(vk_, game_, shader_dir_);
        })) return;
    if (!render::build_for_device(vk_, "recovery target rings", [&] { make_target_ring_renderer(); })) return;
    if (!render::build_for_device(vk_, "recovery icons", [&] {
            spell_ui_ = std::make_unique<SpellUi>(vk_, game_);
            item_ui_ = std::make_unique<ItemUi>(vk_, game_);
            ui_textures_ = std::make_unique<ui::UiTextures>(vk_, game_);
            ui_textures_->set_all_art(all_art);
            ui_host_.textures = ui_textures_.get();
        })) return;
    if (!render::build_for_device(vk_, "recovery spell and actor effects", [&] { make_effect_renderers(); })) return;
    apply_particle_densities();
    if (!render::build_for_device(vk_, "recovery WeatherRenderer", [&] {
            weather_renderer_ = std::make_unique<render::WeatherRenderer>(vk_, shader_dir_);
            if (!vk_.device_lost()) load_precipitation();
        })) return;
    if (!render::build_for_device(vk_, "recovery scene recorders", [&] {
            if (browser_) web_textures_ = std::make_unique<ui::WebTextures>(vk_);
            scene_recorder_ = std::make_unique<render::SceneRecorder>(vk_);
            shadow_recorder_ = std::make_unique<render::SceneRecorder>(vk_, false);
        })) return;

    // 4. The scene. Character select loads its own again on its next frame (pre_game_loaded_ is false); a zone is
    // loaded again here and its spawns dressed behind the loading screen, as after a zone change.
    if (!zone_name.empty() && conn_) {
        load_zone(zone_name, true);
        if (vk_.device_lost()) return;
        if (screen_ == Screen::InGame && player_ready_) begin_zone_settle();
    }
}

} // namespace hailstone::app::client_internal
