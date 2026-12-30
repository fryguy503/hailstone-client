// ClientApp: Zone load and unload, scene fog, listener and music, entering the zone.

#include "app/client_app_internal.h"
#include "app/anti_aliasing_option.h"
#include "app/terrain_cache.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <format>
#include <numbers>

#include <SDL3/SDL_video.h>

#include "assets/ground_refine.h"
#include "assets/texture_overrides.h"
#include "assets/mesh_tangents.h"
#include "assets/zone_flora.h"
#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/ini_file.h"
#include "core/profile.h"
#include "core/server_profile.h"
#include "core/zone_name.h"
#include "game/eq_names.h"
#include "mq/lua_mq.h"
#include "game/mechanics/abilities.h"
#include "game/option_commands.h"
#include "game/particles.h"
#include "game/revamped_zone.h"
#include "nav/zone_nav.h"
#include "platform/crash_log.h"
#include "platform/process.h"
#include "render/zone_build.h"
#include "render/actor_surface.h"
#include "render/device_recovery.h"
#include <unordered_set>

namespace hailstone::app::client_internal {

bool ClientApp::ultra_preset() const {
    return std::ranges::all_of(render::kUltraPreset,
                               [&](const auto& setting) { return display_option(setting.first) == setting.second; });
}

void ClientApp::set_classic_options(render::ZoneRenderOptions& options) const {
    const bool ultra = ultra_preset();
    options.classic_ground = config_.get_bool("display.classic_ground", ultra);
    options.classic_canopy = config_.get_bool("display.classic_canopy", ultra);
    options.classic_relief = config_.get_bool("display.classic_relief", ultra);
    options.classic_detail = config_.get_bool("display.classic_detail", ultra);
}

float ClientApp::flora_zoom(bool in_game, float dt) {
    // The distance asked for, not where a wall holds the camera: the grass would come and go along it.
    const bool first_person = !in_game || (!iso() && camera_type_ == game::kCameraFirstPerson);
    const float zoom = first_person ? 0.0f
                       : game::is_wheel_camera(camera_type_) ? camera_distance_
                                                             : glm::distance(camera_.position, eye_position());
    flora_zoom_ += (zoom - flora_zoom_) * (1.0f - std::exp(-8.0f * std::max(dt, 0.0f)));
    if (std::abs(zoom - flora_zoom_) < 0.05f) flora_zoom_ = zoom;
    return flora_zoom_;
}

ZoneInputs ClientApp::zone_inputs(const std::string& zone) {
    ZoneInputs in;
    in.zone = zone;
    in.smooth_ground = config_.get_bool("display.smooth_ground", true);
    const bool ultra = ultra_preset();
    in.wall_bevels = config_.get_bool("display.wall_bevels", ultra);
    in.round_trunks = config_.get_bool("display.round_trunks", ultra);
    in.particle_density = environment_particle_density_;
    if (nav_)
        in.routes = nav_->route_options(platform::cache_dir() / "navmesh" /
                                        (server_profile_.id.empty() ? std::string("default") : server_profile_.id) /
                                        nav::ZoneNav::cache_name(zone));
    if (!display_.portable()) {
        auto& vk = render::SceneBindings::context(display_);
        in.device = vk.services().zone_device_inputs(vk);
        in.options = vk.services().zone_render_options(game_);
        set_classic_options(in.options);
        in.options.terrain_cache = terrain_cache_path(server_profile_.id, zone);
        in.options.light_shadow_keys = true; // render::plan_point_shadows shadows this zone's lights
    }
    in.files = game_.files_token();
    in.texture_pack = assets::texture_overrides().generation();
    in.texture_pack_maps = assets::texture_overrides().material_maps();
    in.mesh_tangents = assets::mesh_tangents_enabled();
    return in;
}

bool ClientApp::load_zone_scenery(const std::string& short_name, bool gpu_reload) {
    const bool login_scene = login_scene_loading_;
    log_memory("zone load: before unload");
    unload_zone(gpu_reload);
    window_.pump_events();
    loaded_zone_name_ = short_name; // unload_zone clears it again, a failed load included
    daylight_fill_ = config_.get_bool("display.daylight_fill", ultra_preset()); // read here: drawn every frame
    if (audio_ && !gpu_reload) {
        if (!login_scene) audio_->set_zone(short_name);
        sound_events_->reset();
    }
    // The old scene's wait can itself lose the device. Keep the new name for recover_device:
    // take_zone_to_load already consumed the connection's request.
    if (!display_.can_build_scene()) return false;
    loading_view_.detail = "Loading " + short_name;
    auto t0 = Clock::now();
    // What each step of the load leaves in memory, so a load that holds much more than its geometry can be read.
    auto mark = [&](const char* phase) { log_memory(std::string("zone load: ") + phase); };
    mark("start");
    try {
        ZonePrepareHooks hooks;
        bool outdoor = false;
        if (conn_)
            if (const auto& z = conn_->zone_info()) { // OP_NewZone, already here: it asked for this load
                if (iequals(z->zone_short_name, short_name))
                    hooks.safe_point = game::server_to_world({z->safe_x, z->safe_y, z->safe_z});
                // flora/default.txt only where the server calls the zone outdoor (time type 1, 2 or 5), so a
                // dungeon's mossy floor stays bare.
                outdoor = z->time_type == 1 || z->time_type == 2 || z->time_type == 5;
            }
        if (gpu_reload) hooks.emitters = saved_emitters_; // kept until they are in: the load may end in between
        const bool wants_flora = config_.get_bool("display.zone_flora", true);
        const std::optional<float> slope = flora_slope_grown_ = flora_slope_now();
        // A module that draws the zone builds the land below, and the plants wait for it (the lawn grows on it).
        const bool module_zone = display_.portable() && display_.portable()->draws_zone();
        hooks.land_ready = [&](PreparedZone& p) {
            if (wants_flora && !module_zone) p.start_flora(game_, platform::flora_dir(), outdoor, slope);
        };
        // The zone without its GPU objects (app/zone_prepare.h). Its workers go on reading the zone while this thread
        // makes those below, and are waited for where their results are used: nothing changes the zone until then. On
        // an exception they are waited for as `prepared` goes, before the zone is unloaded.
        const auto inputs = zone_inputs(short_name);
        std::unique_ptr<PreparedZone> prepared;
        window_.pump_while([&] {
            // Begun when the server named the zone (start_zone_ahead), if it is still the one wanted.
            if (hooks.emitters.empty()) prepared = zone_ahead_.take(inputs, hooks.land_ready);
            else zone_ahead_.drop("the zone in use is made again");
            if (!prepared)
                prepared = prepare_zone(inputs, game_,
                                        display_.portable() ? nullptr : choice_.scene().services().prepare_zone,
                                        workers_.get(), hooks);
        });
        zone_ = std::move(prepared->zone);
        mark("zone prepared");
        zone_particles_ = std::move(prepared->particles);
        saved_emitters_.clear();
        if (auto* renderer = display_.portable())
            zone_particles_->make_renderer(*renderer, game_, shader_dir_);
        else if (!render::build_for_device(display_, "ZoneParticles", [&] {
                zone_particles_->make_renderer(render::SceneBindings::context(display_), game_, shader_dir_);
            })) return false;
        window_.pump_events();
        if (auto* renderer = display_.portable())
            switch_particles_ = std::make_unique<SwitchParticles>(*renderer, game_, shader_dir_);
        else if (!render::build_for_device(display_, "SwitchParticles", [&] {
                switch_particles_ = display_.make_scene<SwitchParticles>(game_, shader_dir_);
            })) return false;
        window_.pump_events();
        switch_particles_->set_density(environment_particle_density_);
        if (conn_) {
            door_particles_.local_player = [this] {
                return switch_particles_ && conn_ && conn_->world().player();
            };
            door_particles_.update_day_night = [this](game::Door& door) {
                if (door.particle && switch_particles_ && !switch_particles_->active(door)) door.particle = false;
                if (conn_)
                    if (const auto time = conn_->current_time_of_day())
                        game::update_particle_switch_day_night(door, time->hour, weather_.rain_screen());
            };
            door_particles_.start = [this](game::Door& door, std::int32_t effect) {
                const auto* me = conn_ ? conn_->world().player() : nullptr;
                return switch_particles_ && me && switch_particles_->start(door, effect, me->level);
            };
            door_particles_.stop = [this](game::Door& door) {
                if (switch_particles_) switch_particles_->stop(door);
            };
            conn_->set_door_particles(&door_particles_);
        }
        // PlayerClient::PostBuildInit makes the spawns' lights only with ShowDynamicLights (/dynamiclights: "takes
        // effect the next time you zone").
        dynamic_lights_ = config_.get_bool("display.dynamic_lights", true);
        {
            authored_lights_ = prepared->authored_lights;
            fire_lights_dirty_ = false;
            zone_fires_.clear();
            for (const auto& fire : assets::merge_fires(prepared->mesh_fires, zone_particles_->fires()))
                render::add_fire_sources(fire, zone_fires_);
            // Without the particle clouds (EnvironmentParticleDensity 0) only the flame meshes burn.
            zone_mesh_fires_.clear();
            for (const auto& fire : prepared->mesh_fires) render::add_fire_sources(fire, zone_mesh_fires_);
            log::info("zone fires: {} flames, {} lights added for them", zone_fires_.size(), prepared->fire_lights);
            if (!display_.portable() && !fire_renderer_ && !render::build_for_device(display_, "FireRenderer", [&] {
                    fire_renderer_ = display_.make_resource<render::FireRenderer>(shader_dir_);
                })) return false;
            window_.pump_events();
        }
        if (auto* renderer = display_.portable()) {
            // A module that draws the zone (rhi::kDrawsZone) is given the Vulkan renderer's build of it.
            auto options = render::zone_render_options(game_);
            set_classic_options(options);
            options.terrain_cache = terrain_cache_path(server_profile_.id, zone_->name);
            options.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& land) {
                prepared->land = land;
                if (wants_flora) prepared->start_flora(game_, platform::flora_dir(), outdoor, slope);
            };
            options.cancelled = [this] {
                window_.pump_events();
                return false;
            };
            portable_zone_ = std::make_unique<render::PortableZone>(*renderer, *zone_, &options);
            window_.pump_events();
            // A build that never got as far as the land; nothing where the plants have started.
            if (wants_flora) prepared->start_flora(game_, platform::flora_dir(), outdoor, slope);
        } else {
            if (!render::build_for_device(display_, "ZoneRenderer", [&] {
                    zone_renderer_ =
                        display_.make_resource<render::ZoneRenderer>(std::move(prepared->build), shader_dir_);
                })) return false;
            window_.pump_events();
            display_.reset_history(); // the temporal upscaler's history shows the last zone
            mark("zone renderer");
            try {
                if (!render::build_for_device(display_, "WorldGeometryRenderer", [&] {
                        world_geometry_renderer_ = display_.make_resource<render::WorldGeometryRenderer>(shader_dir_);
                    })) return false;
            } catch (const std::exception& e) {
                world_geometry_renderer_.reset();
                if (automation_) automation_->world_unavailable();
                log::warn("world geometry rendering unavailable in {}: {}", short_name, e.what());
            }
            window_.pump_events();
            try {
                if (!render::build_for_device(display_, "WorldDecalRenderer", [&] {
                        world_decal_renderer_ = display_.make_resource<render::WorldDecalRenderer>(shader_dir_);
                    })) return false;
            } catch (const std::exception& e) {
                world_decal_renderer_.reset();
                log::warn("world decal rendering unavailable in {}: {}", short_name, e.what());
            }
            window_.pump_events();
        }
        point_shadows_.reset();
        lamp_plan_.lights_changed();
        if (spell_particles_) spell_particles_->clear();
        // /debug_m2_spell_change's tried blocks, list and /debug_m2_spell_play's landings last until the zone changes.
        game::untry_extra_spell_blocks(false, 0);
        recent_spells_.clear();
        debug_spell_landings_.clear();
        if (spell_bolts_) spell_bolts_->clear();
        if (actor_emitters_) actor_emitters_->clear();
        for (auto& picker : actor_light_pickers_) picker.clear();
        if (actor_glows_) actor_glows_->clear();
        window_.pump_while([&] { prepared->collision_task.wait(); });
        collision_ = std::move(*prepared->collision);
        // Publish the visual mesh only once the GPU construction and both collision jobs have succeeded.
        window_.pump_while([&] { prepared->visual_task.wait(); });
        world_visual_collision_ = std::move(*prepared->visual);
        if (++world_collision_revision_ == 0) ++world_collision_revision_;
        window_.pump_while([&] { prepared->animated_task.wait(); });
        animated_objects_ = std::move(*prepared->animated);
        zone_animation_origin_ms_ = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_time_).count());
        if (!animated_objects_->empty())
            log::info("zone objects: {} animated, {} moving parts", animated_objects_->definition_count(),
                      animated_objects_->part_count());
        mark("collision");
        if (conn_) conn_->reground(); // ground_npcs measured the spawns against no floor, or the last zone's
        window_.pump_while([&] { prepared->ladders_task.wait(); });
        zone_ladders_ = std::move(prepared->ladders);
        if (nav_ && prepared->routes) nav_->take_routes(*collision_, &zone_->regions, std::move(*prepared->routes));
        mark("navigation");
        window_.pump_while([&] { prepared->probe_task.wait(); });
        ambient_probe_ = std::move(*prepared->probe);
        mark("ambient probe");
        probe_blend_.reset();
        world_detail_ = {};
        // The last worker that reads the zone: from here on it may change again.
        window_.pump_while([&] { prepared->flora.finish(*zone_); });
        // A zone with flora of its own takes only the fireflies and wisps of its rules file.
        if (!zone_->flora.empty() && !zone_->flora.grower)
            zone_->flora.night = assets::load_night_life_rules(platform::flora_dir(), zone_->name, outdoor);
        mark("flora");
        flora_renderer_.reset();
        portable_flora_.reset();
        if (auto* renderer = display_.portable()) {
            if (!zone_->flora.empty()) {
                portable_flora_ = std::make_unique<render::PortableFlora>(*renderer, *zone_);
                portable_flora_->set_cover([this](glm::vec2 lo, glm::vec2 hi) { return flora_cover(lo, hi); });
            }
        } else if (!zone_->flora.empty() && !render::build_for_device(display_, "FloraRenderer", [&] {
                flora_renderer_ = display_.make_resource<render::FloraRenderer>(*zone_, shader_dir_);
            })) return false;
        window_.pump_events();
        night_life_.reset();
        if (!zone_->flora.empty() && !zone_->flora.night.empty()) {
            if (auto* renderer = display_.portable())
                night_life_ = std::make_unique<NightLife>(*renderer, game_, shader_dir_);
            else if (!render::build_for_device(display_, "NightLife", [&] {
                    night_life_ = display_.make_scene<NightLife>(game_, shader_dir_);
                })) return false;
            window_.pump_events();
        }
        // The grass keeps off the server's doors and objects and the campfires as well as the zone's own objects.
        flora_campfires_.clear();
        if (world_objects_) world_objects_->take_flora_changes(); // the last zone's: no tile is grown yet
        if (flora_renderer_)
            flora_renderer_->set_cover([this](glm::vec2 lo, glm::vec2 hi) { return flora_cover(lo, hi); });
        // The land round the zone, for a module that does not draw the zone itself.
        if (auto* renderer = display_.portable(); renderer && !(portable_zone_ && portable_zone_->draws_itself()))
            portable_horizon_ = std::make_unique<render::PortableHorizon>(*renderer, *zone_);
        window_.pump_events();
        mark("flora renderer");
        // Zone-line boxes under the terrain (a client addition, game/zone_lines.h): walking over them fires them.
        zone_line_.set_buried(game::find_buried_zone_lines(zone_->regions, *collision_));
        for (const auto& b : zone_line_.buried())
            log::info("zone line {} (box {}) is buried: box z {:.1f}..{:.1f}, ground {:.1f}..{:.1f} over it ({} of {} samples); "
                      "the fallback fires over its footprint up to z {:.1f}",
                      b.tag, b.region, b.box_lo_z, b.box_hi_z, b.ground_lo, b.ground_hi, b.covered, b.samples, b.top_z);
        // --load-stall: a slow disk or a busy machine; the network must ride it out, and the window answers the system
        // while the wait runs.
        if (opts_.load_stall_ms > 0)
            window_.pump_while([&] { std::this_thread::sleep_for(std::chrono::milliseconds(opts_.load_stall_ms)); });
        // The renderer, the visual collision mesh and the flora have read the smoothed ground; nothing reads it
        // after this. Here, at the end of the load, as handing its memory back takes some milliseconds.
        assets::release_drawn_ground(*zone_);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        log::info("zone {} loaded from {}.{} in {} ms ({} triangles)", short_name, zone_->name,
                  zone_->native_world ? "hszone" : zone_->from_eqg ? "eqg" : "s3d", ms, zone_renderer_ ? zone_renderer_->stats().triangles : 0);
    } catch (const std::exception& e) {
        // Missing or malformed zone files: stay connected without scenery.
        log::warn("cannot load zone {}: {}", short_name, e.what());
        if (!login_scene)
            game_view_.chat.add(ui::ChatChannel::Error,
                                "This zone's scenery cannot be loaded (" + short_name + "); spawns are still shown.");
        unload_zone(gpu_reload);
        if (!display_.can_build_scene()) {
            loaded_zone_name_ = short_name;
            return false;
        }
    }
    return true;
}

bool ClientApp::load_zone_actors(const std::string& short_name) {
    try {
        // The spawns ask for their models from here on, in the order that suits them.
        models_ahead_.request_stop();
        std::shared_ptr<const assets::CharacterLibrary> library;
        window_.pump_while([&] { library = characters_.library_for_zone(game_, short_name); });
        ui_host_.char_library = nullptr; // the old renderer's library goes with it
        if (auto* renderer = display_.portable()) {
            portable_actors_ = std::make_unique<render::PortableActors>(*renderer, library);
            ui_host_.char_library = library.get();
        } else {
            if (!render::build_for_device(display_, "ActorRenderer", [&] {
                    actor_renderer_ = display_.make_resource<render::ActorRenderer>(library, shader_dir_, std::move(actor_kept_));
                })) return false;
            ui_host_.char_library = &actor_renderer_->library();
        }
        window_.pump_events();
        actor_library_ = library;
        apply_hero_forge_filter(); // the Options window's setting, over the library's initial filter
    } catch (const std::exception& e) {
        log::warn("character models unavailable in {}: {}", short_name, e.what());
    }
    // Install once, when the item models for dropped items are known (or unavailable).
    world_objects_->set_zone(zone_ ? &*zone_ : nullptr, actor_library_);
    return display_.can_build_scene();
}

void ClientApp::load_zone(const std::string& short_name, bool gpu_reload) {
    const core::profile::Zone timed("zone load");
    if (!load_zone_scenery(short_name, gpu_reload) || !load_zone_actors(short_name)) return;
    if (conn_)
        if (const auto& z = conn_->zone_info()) {
            game::ZoneFogInput fog;
            fog.fog_enabled = z->zone_type != 0; // SetFog(ztype != 0, ...)
            fog.fog_color = glm::vec3(z->fog_red[0], z->fog_green[0], z->fog_blue[0]) / 255.0f;
            fog.fog_minclip = z->fog_minclip[0];
            fog.fog_maxclip = z->fog_maxclip[0];
            fog.minclip = z->minclip;
            fog.maxclip = z->maxclip;
            fog.fog_density = z->fog_density;
            fog.time_type = z->time_type;
            zone_fog_ = fog;
            view_ = game::compute_view_distance(fog, opts_.clip_plane);
            scene_fog_.set_zone(fog, z->sky != 0);
            // The procedural sky's setting: SkyString2 (not sent), else zone_short_name2 (RealRender_World @0x49d237).
            if (display_.portable()) load_precipitation();
            else if (!render::build_for_device(display_, "WeatherRenderer precipitation", [&] { load_precipitation(); })) return;
            window_.pump_events();
            sky_state_.set_sky(z->zone_short_name2.empty() ? z->zone_short_name : z->zone_short_name2);
            player_light_.reset();
            emitter_view_proj_.reset(); // the last zone's view: every actor counts as in view until a frame is drawn
            camera_region_ = 0;
            // The classic sky (sky.s3d). The time-of-day light follows the
            // original's outdoor zone types 1, 2 and 5 (CDisplay_UpdateSunLighting).
            // The sky itself does not: it is drawn whenever OP_NewZone's sky byte is
            // set (with the Sky option on and SkyString2 or the zone's short name
            // non-empty; SetFog and CDisplay_SetSkyEnabled @0x4b37c0);
            // the time type is never read for it.
            outdoor_light_ = z->time_type == 1 || z->time_type == 2 || z->time_type == 5;
            time_type_ = z->time_type;
            set_zone_sky_model(z->sky);
            if (!display_.can_build_scene()) return;
        }
    if (loading_since_)
        zone_loaded_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *loading_since_).count();
    // A retained scene or another instance must not answer for the current world.
    if (conn_ && zone_ && collision_ && short_name == conn_->world().zone_short_name)
        world_scene_ = {conn_.get(), world_epoch_, conn_->zone_id(), conn_->zone_instance(), short_name};
}

void ClientApp::zone_announced(const std::string& zone) {
    start_zone_ahead(zone); // first: its collision goes before the models in the workers' queue
    start_models_ahead(zone);
}

void ClientApp::start_zone_ahead(const std::string& zone) {
    if (!config_.get_bool("zone.load_ahead", true)) return;
    if (!display_.can_build_scene()) return;
    if (!zone_ahead_may_start({.zoning = conn_->state() == net::ConnectionState::Zoning, .zone_held = zone_ != nullptr,
                               .character_select = pre_game_loaded_, .server_files = overlay_loaded_}))
        return;
    if (assets::zone_needs_safe_point(game_, zone)) return; // OP_NewZone picks between this zone's files
    try {
        if (!zone_ahead_.start(zone_inputs(zone), game_,
                               display_.portable() ? nullptr : choice_.scene().services().prepare_zone, workers_.get()))
            log::info("zone ahead: {} not begun, an earlier zone is still ending", zone);
    } catch (const std::exception& e) {
        log::warn("zone ahead: {}: {}", zone, e.what()); // load_zone prepares it then
    }
}

std::filesystem::path ClientApp::model_list_path(std::string_view server, std::string_view zone) {
    std::string file(zone);
    std::ranges::transform(file, file.begin(), ascii_lower);
    return platform::cache_dir() / "models" / std::string(server.empty() ? std::string_view("default") : server) /
           (file + ".txt");
}

std::vector<assets::ListedModel> ClientApp::read_model_list(std::string_view zone) const {
    // One byte more than a list may have tells a longer file.
    const auto text = read_file_head(model_list_path(server_profile_.id, zone), assets::kModelListBytes + 1);
    return text ? assets::parse_model_list(*text) : std::vector<assets::ListedModel>{};
}

void ClientApp::start_models_ahead(const std::string& zone) {
    if (!config_.get_bool("display.models_ahead", true)) return;
    // A zone still shown keeps its library: its renderer asks it at the unload what the next one may keep. Character
    // select's scene is still there at a login, but asks for one player's meshes only (unload_zone holds the builder).
    if ((actor_library_ && !pre_game_loaded_) || !display_.can_build_scene()) return;
    // A login to a server with files of its own checks them before the zone loads, and may replace the zone's archives:
    // they are not opened before that (Windows does not replace a mapped file).
    if (overlay_loaded_ && conn_ && conn_->state() != net::ConnectionState::Zoning) return;
    std::vector<std::string> codes;
    for (auto& m : read_model_list(zone)) codes.push_back(std::move(m.code));
    if (codes.empty()) return; // the first visit: the models are built as the spawns ask
    models_ahead_.stop(); // an earlier zone's: prepare() takes the lock it builds under
    try {
        log::info("models ahead: {} for {}", codes.size(), zone);
        models_ahead_.start(characters_.prepare(game_, zone), std::move(codes));
    } catch (const std::exception& e) {
        log::warn("models ahead: {}: {}", zone, e.what()); // load_zone makes the library then
    }
}

void ClientApp::finish_models_ahead() {
    models_ahead_.stop(); // asked at the zone's load: long done
    if (!actor_library_ || !config_.get_bool("display.models_ahead", true)) return;
    const auto use = actor_library_->finish_ahead();
    const auto worn = actor_library_->worn_models();
    if (use.worn || use.unworn)
        log::info("models ahead: {} of {} were there, {} not worn", use.worn, worn.size(), use.unworn);
    // A box shown: its own process keeps the server's profile, and it was not announced here.
    if (showing_box() || worn.empty() || !is_zone_short_name(loaded_zone_name_)) return;
    const auto list = assets::next_model_list(read_model_list(loaded_zone_name_), worn);
    core::file_writer().replace(model_list_path(server_profile_.id, loaded_zone_name_), assets::model_list_text(list));
}

void ClientApp::set_zone_sky_model(std::uint8_t id) {
    sky_renderer_.reset();
    portable_sky_.reset();
    if (id == 0 || (!zone_renderer_ && !portable_zone_) || !display_.can_build_scene()) return;
    try {
        const auto* sky_game = zone_ && zone_->native_world ? nullptr : &game_;
        auto sky = assets::load_zone_sky(sky_game, id);
        if (!sky) {
            log::warn("{}: sky {} not found in sky.s3d", loaded_zone_name_, id);
        } else if (auto* renderer = display_.portable()) {
            portable_sky_ = std::make_unique<render::PortableSky>(*renderer, *sky, sky_game, zone_->name);
        } else {
            render::build_for_device(display_, "SkyRenderer", [&] {
                sky_renderer_ = display_.make_resource<render::SkyRenderer>(*sky, shader_dir_, sky_game,
                                                                      zone_ ? zone_->name : std::string(), &sky_cache_);
            });
        }
    } catch (const std::exception& e) {
        log::warn("{}: sky {} unavailable: {}", loaded_zone_name_, id, e.what());
    }
}

void ClientApp::update_zone_environment() {
    if (!conn_ || !conn_->zone_info() || (!zone_renderer_ && !portable_zone_)) return;
    const auto& update = conn_->environment_overrides();
    if (!update || update == environment_overrides_applied_) return;
    const auto previous_sky = environment_overrides_applied_ ? environment_overrides_applied_->sky : conn_->zone_info()->sky;
    if (update->sky != previous_sky) set_zone_sky_model(update->sky);
    scene_fog_.set_zone_sky(update->sky != 0);
    sky_state_.set_sky(update->environment_override.empty() ? update->environment : update->environment_override);
    const auto& weather = update->secondary_environment_override.empty()
                              ? update->secondary_environment : update->secondary_environment_override;
    sky_state_.set_weather(weather, static_cast<float>(update->secondary_parameter));
    environment_overrides_applied_ = update;
}

void ClientApp::update_zone_post_effects(double now) {
    const auto updates = conn_->take_zone_post_effects();
    std::array<float, net::kZonePostEffectCount> strengths{};
    for (std::size_t slot = 0; slot < updates.size(); ++slot) {
        auto& active = zone_post_effects_[slot];
        if (updates[slot]) active = {*updates[slot], now};
        strengths[slot] = active.update.amount((now - active.received) * 1000.0);
    }
    if (display_.portable()) portable_effects_.set_zone_post_effects(strengths, zone_post_effects_[2].update.rgb);
    else display_.set_zone_post_effects(strengths, zone_post_effects_[2].update.rgb);
}

void ClientApp::update_zone_environment_emitters() {
    if (!zone_ || !zone_particles_) return;
    bool fires_changed = false;
    for (const auto& emitter : conn_->take_environment_emitters())
        fires_changed |= zone_particles_->update_named_emitter(emitter.name, emitter.position, emitter.lifetime_ms);
    fire_lights_dirty_ |= fires_changed;
}

void ClientApp::set_dressing_behind_loading_screen(bool behind) {
    if (portable_actors_) portable_actors_->set_dressing_behind_loading_screen(behind);
    if (!actor_renderer_) return;
    using render::ActorRenderer;
    actor_renderer_->set_build_budget_ms(behind ? ActorRenderer::kLoadingBuildBudgetMs : ActorRenderer::kBuildBudgetMs);
    actor_renderer_->set_dress_helpers(behind);
}

void ClientApp::update_character_file_room() {
    using assets::wld::WldFile;
    const auto room = character_file_room(screen_ == Screen::Loading, zone_settling());
    if (room != WldFile::retain_budget()) WldFile::set_retain_budget(room);
}

void ClientApp::tell_play_section() {
    if (!core::profile::connected()) return;
    const bool entered = showing_box() || (conn_ && !conn_->character_name().empty());
    const PlayStage stage = play_stage(screen_ == Screen::InGame && !zone_settling(),
                                       screen_ == Screen::Login || screen_ == Screen::Servers,
                                       screen_ == Screen::Characters || screen_ == Screen::Create, entered);
    play_section_.set(stage_name(stage, loaded_zone_name_).c_str());
}

void ClientApp::begin_zone_settle() {
    auto now = Clock::now();
    if (loading_since_)
        zone_in_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(now - *loading_since_).count();
    zone_settle_.begin(std::chrono::duration<double>(now - start_time_).count());
    log::info("zone-in: the loading screen waits for the appearances{}", showing_box() ? " (a box shown)" : "");
    settle_frame_ = {};
    set_dressing_behind_loading_screen(true);
    loading_view_.detail = zone_settle_.detail();
    loading_view_.progress = 0.5f;
}

namespace {
// Hands the load's free heap pages back after the loading screen's last picture is drawn. It holds the heap's locks
// for some milliseconds: nobody sees that here, while the loading screen still covers the world.
void return_load_memory() {
    const core::profile::Zone timed("return free memory");
    const auto before = platform::resident_memory().value_or(0) >> 20;
    const auto start = std::chrono::steady_clock::now();
    platform::return_free_memory();
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
    log::info("free memory returned in {:.0f} ms: {} MiB resident, {} before", took.count(),
              platform::resident_memory().value_or(0) >> 20, before);
}
} // namespace

// After each frame drawn behind the loading screen: what it left undone, and whether the loading screen can go.
void ClientApp::update_zone_settle() {
    if (!zone_settling()) return;
    if (screen_ != Screen::InGame || !player_ready_) { // gone meanwhile (the link died, zoning again)
        // Said, as a zone-in drawn before its appearances are built shows placeholder boxes for the spawns.
        log::info("zone-in: the loading screen's wait cancelled ({})",
                  screen_ != Screen::InGame ? "the game screen went" : "the player is not ready");
        zone_settle_.cancel();
        set_dressing_behind_loading_screen(false);
        return;
    }
    auto now = Clock::now();
    if (actor_renderer_) settle_frame_.actors_waiting = actor_renderer_->stats().undressed;
    if (portable_actors_) settle_frame_.actors_waiting = portable_actors_->ready() ? 0 : 1;
    if (world_objects_) settle_frame_.objects_waiting = world_objects_->visible_pending();
    if (grass_ && portable_flora_) settle_frame_.grass_waiting = portable_flora_->close_waiting();
    else if (grass_ && flora_renderer_) settle_frame_.grass_waiting = flora_renderer_->close_waiting();
    const double elapsed = std::chrono::duration<double>(now - start_time_).count();
    bool done = zone_settle_.update(settle_frame_, elapsed);
    settle_frame_ = {};
    loading_view_.detail = zone_settle_.detail();
    loading_view_.progress = 0.5f + 0.5f * zone_settle_.progress();
    if (!done) return;
    set_dressing_behind_loading_screen(false);
    auto ms = [](Clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); };
    std::int64_t total = loading_since_ ? ms(now - *loading_since_) : -1;
    std::string grass_note;
    if (!grass_) {
        grass_note = "; grass off";
    } else if (!flora_renderer_ && !portable_flora_) {
        grass_note = "; no grass here";
    } else {
        const std::size_t left = zone_settle_.grass_left();
        const double waited = zone_settle_.grass_wait(elapsed);
        if (left == 0 && waited == 0.0) {
            grass_note = "; grass nearby ready";
        } else {
            grass_note = "; waited " + std::to_string(static_cast<long>(waited * 1000.0)) +
                         " ms for the grass nearby";
            if (left) grass_note += ", " + std::to_string(left) + " tiles still to grow";
        }
    }
    log::info("zone-in: loading screen up {} ms (zone loaded at {} ms, zone-in done at {} ms, then {} frames in {} ms, "
              "{} appearances waiting at most{}{})",
              total, zone_loaded_ms_, zone_in_ms_, zone_settle_.frames(),
              zone_in_ms_ >= 0 && total >= 0 ? total - zone_in_ms_ : -1, zone_settle_.most_waiting(),
              zone_settle_.timed_out() ? "; timed out: " + zone_settle_.detail() : std::string(), grass_note);
    if (showing_box()) log_box_shown_time(total);
    finish_models_ahead();
    log_memory("zone-in: settled appearances", true);
    if (actor_library_) {
        std::size_t loaded = 0, count = 0, bytes = 0, decodes = 0, releases = 0;
        std::unordered_set<const assets::CharacterArchive*> seen;
        for (const auto& archive : actor_library_->archives()) {
            if (!seen.insert(archive.get()).second) continue;
            bytes += archive->parsed_bytes();
            for (const auto& w : archive->wlds) {
                ++count;
                if (w.materialized()) ++loaded;
                const auto stats = w.decode_stats();
                decodes += stats.decodes;
                releases += stats.releases;
            }
        }
        log::info("memory character WLDs: {} / {} materialized, index and decoded estimate {:.2f} MiB "
                  "(retained after use: {:.2f} of {:.0f} MiB)",
                  loaded, count, double(bytes) / (1024.0 * 1024.0),
                  double(assets::wld::WldFile::retained_total()) / (1024.0 * 1024.0),
                  double(assets::wld::WldFile::retain_budget()) / (1024.0 * 1024.0));
        log::info("memory character WLD activity: {} decodes, {} releases (current archives, cumulative)",
                  decodes, releases);
        const auto caches = actor_library_->cache_memory();
        constexpr double mib = 1024.0 * 1024.0;
        log::info("memory character caches: {} models {:.2f} MiB, {} appearances {:.2f} MiB, "
                  "{} item copies {:.2f} MiB (payload estimates)",
                  caches.models, double(caches.model_bytes) / mib, caches.appearances,
                  double(caches.appearance_bytes) / mib, caches.items, double(caches.item_bytes) / mib);
        log::info("memory model breakdown: animation/skeleton {:.2f} MiB, geometry/materials {:.2f} MiB, other {:.2f} MiB",
                  double(caches.model_animation_bytes) / mib, double(caches.model_geometry_bytes) / mib,
                  double(caches.model_other_bytes) / mib);
        log::info("memory EQG sources: {} meshes, {} unique geometry sets {:.2f} MiB",
                  caches.eqg_mesh_files, caches.eqg_geometry_sets, double(caches.eqg_geometry_bytes) / mib);
    }
    // The loading screen's larger room for decoded character files goes first, then all the load left free goes back
    // to the system. Here, as it holds the heap's locks for some milliseconds: nobody sees them behind the loading
    // screen.
    update_character_file_room();
    return_load_memory();
    loading_since_.reset();
    // The zone-in clocks (the input script's, the test drivers') start as the world shows.
    zone_entered_ = now;
}

void ClientApp::unload_zone(bool gpu_reload) {
    const bool was_login_scene = login_scene_loading_ || login_scene_loaded_;
    if (!gpu_reload) {
        camp_prompt_.dismiss();
        staff_petition_open_ = false;
        staff_petition_window_ = {};
        soulmark_ui_ = {};
    }
    close_character_import();
    close_settings_profiles(false);
    retire_world_geometry();
    if (zone_settling()) log::info("zone-in: the loading screen's wait cancelled (the zone unloaded)");
    zone_settle_.cancel();
    target_view_projection_.reset();
    if (pre_game_loaded_) {
        // Character select's scene goes with its zone: the model player and its camera's field of view.
        pre_game_loaded_ = false;
        ui_host_.model_player = nullptr;
        camera_.fov_units = pre_game_saved_fov_;
    }
    if (was_login_scene) {
        login_scene_loaded_ = false;
        login_scene_shown_ = false;
        login_view_.scene = false;
        login_view_.scene_note = false;
        login_scene_dressed_.clear();
    }
    pre_game_world_.reset();
    environment_overrides_applied_.reset();
    missile_particle_cues_.clear(); // for the spell effects, made again after a lost device too
    if (!gpu_reload) {
        missiles_.clear(); // CEverQuest_ClearZoneWorldState -> EQMissile_UpdateAll
        zone_post_effects_ = {};
        if (display_.portable()) portable_effects_.set_zone_post_effects({}, 0);
        else display_.set_zone_post_effects({}, 0);
        weather_.reset();
        weather_look_ = {};
        haze_blend_.reset();
        // CEverQuest_ClearZoneWorldState @0x4939b0: Weather_StopEffect, EmitterSetRaining(0), EmitterSetWind(0). The
        // original's emitters fade out over their release time; set_zone("") cuts the loops at once during the load
        // screen (a deliberate presentation choice, audio/audio_system.cpp). The login screen's own scene leaves the
        // login music playing.
        if (audio_ && !was_login_scene) audio_->set_zone("");
    }
    if (zone_renderer_ || world_geometry_renderer_ || world_decal_renderer_) display_.wait_idle();
    world_geometry_renderer_.reset();
    world_decal_renderer_.reset();
    exit_skyline_.reset();
    ui_host_.zone_exits.clear();
    ui_host_.zone_exits_zone = 0;
    portable_sky_.reset();
    portable_horizon_.reset();
    portable_flora_.reset();
    portable_zone_.reset();
    if (spell_particles_) spell_particles_->set_portable_actors(nullptr);
    portable_actors_.reset();
    zone_renderer_.reset();
    flora_renderer_.reset(); // holds the zone's plants
    if (gpu_reload && zone_particles_) saved_emitters_ = zone_particles_->replacements();
    if (!gpu_reload) saved_emitters_.clear();
    zone_particles_.reset(); // reads the zone's archives
    if (conn_) conn_->set_door_particles(nullptr);
    switch_particles_.reset();
    night_life_.reset();
    zone_fires_.clear();
    zone_mesh_fires_.clear();
    login_scene_obstacles_.clear();
    moving_fires_.clear();
    frame_fires_.clear();
    frame_fire_list_ = {};
    sky_renderer_.reset();
    // Leave room for the incoming zone on a crowded heap. The cache only holds resources we can regenerate.
    if (sky_cache_ && !display_.device_lost()) {
        for (const auto& heap : display_.heap_use())
            if (heap.device_local && heap.budget && heap.usage >= heap.budget - heap.budget / 10) {
                sky_cache_.reset();
                break;
            }
    }
    if (actor_renderer_) {
        // At a login the world's models are being built already, and this asks the library mesh by mesh.
        models_ahead_.hold();
        actor_kept_ = actor_renderer_->release_kept();
        models_ahead_.release();
    }
    actor_renderer_.reset();
    level_effects_wired_ = {}; // its callbacks reached the renderer (update_level_effects)
    ui_host_.char_library = nullptr; // its library went with it (update_ui_host sets it again)
    for (auto& slot : previews_) {
        slot.view.reset();
        slot.retry_frame = 0;
        slot.serial = 0xffffffffu;
    }
    actor_library_.reset();
    // The emitters' texture reader holds the library too: let it go with the zone, not at the next zone's first
    // frame, so the old zone's character archives are not held through the next load (or after a camp).
    if (actor_emitters_) actor_emitters_->set_texture_reader({}, true);
    emitter_reader_library_.reset();
    // The last zone's boats and NPC walls: spawn ids are used again in the next zone, where a spawn standing under an
    // old deck would otherwise ride whatever spawn now has the boat's id (WorldState::smooth's vehicle_under).
    vehicles_.clear();
    vehicles_spare_.clear();
    vehicle_models_.clear();
    npc_bodies_.clear();
    head_look_near_.clear();
    camera_fade_state_.clear();
    if (nav_) nav_->zone_unloaded();
    cancel_iso_clicks(); // the old zone's spawn, door or point must not be clicked in the next one
    collision_.reset();
    world_visual_collision_.reset();
    animated_objects_.reset();
    zone_ladders_.clear();
    zone_line_.set_buried({});
    if (world_objects_) world_objects_->set_zone(nullptr, nullptr); // its models read the zone's archives
    zone_.reset();
    loaded_zone_name_.clear();
}

void ClientApp::load_precipitation() {
    if (precipitation_loaded_ || !game_.has_base()) return;
    precipitation_loaded_ = true;
    if (auto defs = game::PrecipitationDefinitions::load(game_)) {
        if (weather_renderer_) weather_renderer_->load_textures(game_, *defs);
        if (portable_weather_) portable_weather_->load_textures(game_, *defs);
        weather_.set_precipitation_definitions(std::move(*defs));
    } else {
        log::warn("Resources/Precipitation/default.ini not found: no rain or snow falls");
    }
    sky_state_ = game::SkyState(game::SkyDefinitions::load(game_));
}

void ClientApp::update_precipitation(float dt, float sky_hour) {
    // CSky_Update's colour map. The original brings it up to date only while the sky is drawn, so in a zone without
    // a sky its drops keep the colours of the last sky drawn (none since login: 0, invisible); here it follows the
    // zone's setting and the time of day always (docs/unknowns.md, Weather).
    if (sky_state_.enabled() && sky_hour >= 0.0f) {
        sky_state_.set_time_of_day(std::clamp(sky_hour / 24.0f, 0.0f, 1.0f));
        sky_state_.update(dt * 1000.0f, weather_.precipitation(), 0xff000000u);
    }
    game::PrecipitationField::Frame f;
    // The modern look thickens and thins the drops over tens of seconds (render::WeatherLook::precipitation), and
    // starts more of them (render::PrecipitationStyle::density).
    if (lighting_mode_ == render::LightingMode::Modern)
        f.eased_intensity = weather_look_.precipitation * render::kModernPrecipitation.density;
    // On the game clock the drops are counted per step and move by the drawn frame (game::PrecipitationField).
    if (step_clock_.fixed()) f.motion_seconds = dt;
    f.camera = camera_.position;
    f.heading = std::fmod(camera_.yaw * (512.0f / (2.0f * std::numbers::pi_v<float>)), 512.0f);
    if (f.heading < 0.0f) f.heading += 512.0f;
    // CSky +0x38(2 kind) and +0x38(2 kind + 1): colour map rows 4 + 2 kind and 5 + 2 kind, column 31.
    const std::int32_t kind = weather_.particles().kind();
    if (const auto& map = sky_state_.current_map(); map && kind >= 0 && kind < 12) {
        f.colours = {game::colour_cell(*map, 4 + 2 * kind), game::colour_cell(*map, 5 + 2 * kind)};
    }
    f.random = [this] { return std::uniform_int_distribution<std::int32_t>(0, 0x7fff)(weather_random_); };
    f.ground = [this](const glm::vec3& a, const glm::vec3& b,
                      bool back_faces) -> std::optional<game::PrecipitationHit> {
        if (!collision_) return std::nullopt;
        auto hit = collision_->first_hit(a, b, back_faces);
        if (!hit) return std::nullopt;
        return game::PrecipitationHit{hit->t, hit->normal.z};
    };
    weather_.update_particles(f);
}

const render::RainBodies* ClientApp::rain_bodies() {
    const DrawnActors* actors = drawn_actors();
    if (lighting_mode_ != render::LightingMode::Modern || !conn_ || !actors) return nullptr;
    collect_rain_bodies(conn_->world(), *actors, camera_.position, hidden_spawn(), rain_bodies_);
    return &rain_bodies_;
}

// One frame of CDisplay_UpdateSkyWeatherAndFog -> ApplyWeatherFog -> SetFog (game::SceneFog), with the region type
// at the camera (the camera driver's 0x48c890 after IsPointInWorld; outside the world the last one stays),
// infravision and ultravision (the race's innate slots +0x3248 / +0x3264, SPA 65 / 66) and the player's light level.
game::SceneFogFrame ClientApp::scene_fog_frame(float sky_hour, double t) {
    game::SceneFogInput in;
    float h = std::fmod(sky_hour, 24.0f);
    if (h < 0.0f) h += 24.0f;
    int hour = static_cast<int>(std::floor(h));
    in.minute = std::clamp(static_cast<int>((h - static_cast<float>(hour)) * 60.0f), 0, 59);
    in.hour = hour < 1 ? hour + 24 : hour; // GetSkyTime: 1..24
    // The isometric camera (Hailstone's own) floats over the scenery: the region is the player's eye's, so its water
    // and lava tints are the player's and not the air's or the hillside's the camera hangs in.
    const glm::vec3 region_at = iso() ? eye_position() : camera_.position;
    if (zone_ && !zone_->regions.empty() && zone_->regions.in_world(region_at))
        camera_region_ = static_cast<std::uint8_t>(zone_->regions.lookup(region_at).flags & 0xff);
    in.camera_region = camera_region_;
    if (conn_) {
        // EQ_Character::InitInnates with the actor's race (an illusion's too) and the profile's class: the client's
        // own innates, not the profile packet's (EQEmu sends 0xff in every slot).
        if (const auto& p = conn_->profile()) {
            std::uint32_t race = p->race;
            if (const game::Spawn* me = conn_->world().player()) race = me->race;
            const auto innates = game::mechanics::init_innates(race, p->class_);
            in.infravision_innate = innates[game::mechanics::kInnateInfravision] != 0xff;
            in.ultravision_innate = innates[game::mechanics::kInnateUltravision] != 0xff;
        }
    }
    if (const game::mechanics::Character* ch = stats_ui_ ? stats_ui_->character() : nullptr) {
        in.infravision_effect = ch->total_effect(65);
        in.ultravision_effect = ch->total_effect(66);
    }
    in.infravision_strength = static_cast<float>(infravision_strength_) / 100.0f;
    in.ultravision_strength = static_cast<float>(ultravision_strength_) / 100.0f;
    in.actor_light = player_light_.update(static_cast<std::uint32_t>(t * 1000.0), feet_ + glm::vec3(0, 0, floor_offset_),
                                          collision_ ? &*collision_ : nullptr);
    in.clip_plane = opts_.clip_plane;
    // bRain: while a weather is on, the fog keeps the band it moved (game/weather.h), and a lightning strike's frame
    // lights the scene white (CDisplay_UpdateSkyWeatherAndFog). The modern lighting has its own storm haze and
    // lightning (render::weather_haze, render::lightning_flash), which would come on top of these: it keeps the
    // zone's fog, and the band ApplyWeatherState moves is put back each frame.
    const bool classic = lighting_mode_ == render::LightingMode::Classic;
    in.raining = classic && weather_.weather_fog();
    in.lightning = classic && weather_flash_;
    if (step_clock_.fixed()) in.steps = static_cast<int>(frame_steps_.size()); // per step of the game clock
    return scene_fog_.frame(in);
}

void ClientApp::update_listener() {
    // RealRender_World: the local player's position (PlayerBase +0x64..+0x6c, the feet plus AvatarHeight) with the
    // camera's heading; EqSoundManager::SetListenerLocation turns the heading into radians.
    glm::vec3 position = feet_ + glm::vec3(0, 0, floor_offset_);
    float heading = game::yaw_to_heading(camera_.yaw);
    audio::ListenerLocation loc = audio::eq_listener_location(0, 0, 0, std::bit_cast<std::uint32_t>(heading));
    audio_->set_listener(position, std::bit_cast<float>(loc.angle));

    // CDisplay::SetupEmitterEnvironment @0x48a500 (audio/listener.h): indoors when the player actor's scaled ambient
    // (its +0xf0, CActor::GetScaledAmbient: game/scaled_ambient.h) is below 0.48; EmitterSetIndoors tells the sound
    // manager, which keeps the rain and wind emitters off indoors.
    listener_indoors_ = player_light_.level() < audio::kIndoorAmbient;
    audio_->set_indoors(listener_indoors_);
    // CDisplay::ApplyWeatherState: EmitterSetRaining once the rain has faded in, EmitterSetWind once the snow has
    // (LightningStrike too), both off once faded out.
    audio_->set_weather(weather_.raining(), weather_.windy());

    // PlayerZoneClient's HeadWet change: under water (5) sets room type 0x16 and the special flag
    // (0x48a480); coming out runs UpdateListenerEnvironment again.
    std::uint8_t head_wet = motion_head_wet_;
    if (head_wet != head_wet_) {
        if (head_wet == 5) {
            audio_->set_special_room(audio::kRoomUnderwater);
            special_room_ = true;
        } else if (head_wet_ == 5) {
            audio_->set_special_room(std::nullopt);
            special_room_ = false;
        }
        head_wet_ = head_wet;
    }
    // StunMe sets room type 0x17 and the special flag the same way; EndStun runs UpdateListenerEnvironment.
    if (const bool stunned = conn_ && conn_->stunned(); stunned != stun_room_) {
        audio_->set_special_room(stunned ? std::optional<std::int32_t>(audio::kRoomDrugged) : std::nullopt);
        special_room_ = stunned;
        stun_room_ = stunned;
    }
    if (special_room_) return; // RealRender_World skips the update while +0x2d68 is set

    // CDisplay_UpdateListenerEnvironment: the ceiling is PlayerClient +0x11b4, which CanIFitHere writes when the
    // player fits under one (game/mechanics/can_i_fit_here.h); the floor is FloorHeight (+0x28).
    listener_ceiling_ = movement_.player_ceiling();
    float floor = movement_.floor_height().value_or(feet_.z);
    std::int32_t environment = audio::kEnvironmentOutside; // no ceiling found yet: open sky
    if (listener_ceiling_)
        environment = audio::listener_environment(true, *listener_ceiling_, floor, listener_indoors_).value_or(environment);
    if (environment != audio_->listener_environment())
        log::debug("listener: feet {:.2f} {:.2f} {:.2f}, floor {:.2f}, ceiling {}", feet_.x, feet_.y, feet_.z, floor,
                   listener_ceiling_ ? std::to_string(*listener_ceiling_) : std::string("none"));
    audio_->set_listener_environment(environment);
}

void ClientApp::update_music() {
    if (!audio_) return;
    bool in_world = screen_ == Screen::InGame && player_ready_ && conn_;
    auto select = [this](bool& on, bool want, std::int32_t id) {
        if (on == want) return;
        on = want;
        audio_->music_selection(id, want);
    };
    // CEverQuest::SetAutoAttack: on a change, entry 2 with the attack on and the CombatMusic option, else off.
    bool attack = in_world && conn_->auto_attack();
    if (attack != music_attack_) {
        music_attack_ = attack;
        audio_->music_selection(audio::kMusicCombat, attack && audio_->settings().combat_music);
    }
    // The bank (CBankWnd), merchant (CMerchantWnd) and trainer (CTrainWnd) windows: their music while open.
    select(music_bank_, in_world && conn_->bank().has_value(), audio::kMusicBank);
    select(music_merchant_, in_world && conn_->merchant() && conn_->merchant()->open, audio::kMusicMerchant);
    select(music_trainer_, in_world && conn_->training().has_value(), audio::kMusicTrainer);
    // The loot window: Handle_OP_MoneyOnCorpse @0x6be950 selects entry 5 when the corpse opens (responses 1 and 3)
    // and unk_CLootWnd_ResetLootSession @0x6bd0b0 drops it. The entry has no asset, so the zone's music is silent
    // while looting.
    select(music_loot_, in_world && conn_->loot_session() && conn_->loot_session()->open, audio::kMusicLoot);
    // PlayerClient's death of the local player (IDied): the death music, until the next zone-in.
    if (conn_ && conn_->player_status().dead && !music_dead_) {
        music_dead_ = true;
        audio_->music_selection(audio::kMusicDeath, true);
    }
}

void ClientApp::enter_zone() {
    local_body_movement_.reset();
    driven_eye_ = 0;
    cancel_iso_clicks();
    const game::Spawn* me = conn_->world().player();
    if (!me) return;
    const double zone_clip = view_.far_plane;
    if (conn_->zone_info() && zone_clip >= 1.0 && zone_clip <= std::numeric_limits<std::uint32_t>::max()) {
        const auto actor_setting = std::min(actor_clip_plane_, (std::numeric_limits<int>::max() - 50) / 10);
        const auto actor_clip = game::actor_clip_distance(actor_setting, view_.far_plane);
        conn_->report_zone_view_distances({static_cast<std::uint32_t>(actor_clip),
                                           static_cast<std::uint32_t>(zone_clip)});
    }
    // The body at the spawn, inside the world's regions (app/player_step.h: CreatePlayerActor's in-world test).
    player_step_.enter_zone(*conn_, zone_ ? &zone_->regions : nullptr);
    // The last zone's last step is not drawn across into this one: the body and camera are drawn between steps
    // (update_player), and a frame before the first step here would offset them by it.
    step_move_ = glm::vec3(0.0f);
    step_turn_ = step_pitch_ = 0.0f;
    sit_camera_animation_ = {};
    if (audio_ && music_dead_) {
        // The death music stops on the zone-in after it (MSG_READY / the repop).
        audio_->music_selection(audio::kMusicDeath, false);
        music_dead_ = false;
    }
    listener_ceiling_.reset();
    head_wet_ = 0; // (the listener's; the body's own is player_step_'s)
    if (audio_ && special_room_) audio_->set_special_room(std::nullopt);
    special_room_ = false;
    stun_room_ = false;
    wheel_follow_pitch_offset_ = 0.0f;
    target_manager_ = {};
    zone_entered_ = Clock::now();
    // The character's own files: servers/<profile>/characters/<world>/<name>/ (core/character_files.h).
    std::string profile = files_profile();
    const auto character = game::display_name(me->name);
    CharacterFiles files = character_files(profile, char_view_.server_name, character);
    // The log goes on in the character's own file, logs/<YYYYMMDD-HHMMSS>-<pid>_<character>_<server>.log, named as
    // the chat log is (GameConnection::open_chat_log: the server's short name, sanitize_file_name), so each client of
    // a box set is plain to see. The start's lines are copied in; at the same character's next zone-in nothing
    // happens.
    // (Not for a box shown, step 3d: its log is the box's; this window's stays its own.)
    if (const std::string server = conn_->mail_server();
        !showing_box() && !conn_->character_name().empty() && !server.empty()) {
        const std::string log_name = sanitize_file_name(conn_->character_name() + "_" + server);
        const std::filesystem::path log_was = log::file_path();
        if (!log::switch_run_log(log_name))
            log::warn("could not create the log file for {}: the log stays in {}", log_name, path_utf8(log_was));
        else if (log::file_path() != log_was) {
            platform::update_crash_log_path();
            log::info("log: {} from now on (was {})", path_utf8(log::file_path()), path_utf8(log_was));
        }
    }
    use_character_settings(files.dir); // (taken over at the entry into the world: the same, unless the name differs)
    actions_ui_->enter_zone(files.hot_buttons());
    // The character's autorun scripts (the Scripts window; the same file at each zone-in starts nothing again).
    // (Not for a box shown: its scripts run in the box.)
    if (automation_ && !showing_box()) automation_->set_zone_autorun_file(files.scripts_ini());
    // The UI's window layout is the character's (ui-<pack>.txt), its other settings shared.
    ui_character_dir_ = files.dir;
    const auto& ticket = conn_->ticket();
    const auto& crest_world = ticket.server_name.empty() && !server_profile_.id.empty()
        ? server_profile_.name : ticket.server_name;
    ui_host_.nameplate_settings.open(files.dir,
        nameplates::legacy_crest_lua_path(platform::data_dir(), ticket.world_host, crest_world, character));
    native_nameplates_.reset();
    if (lua_ui_) lua_ui_->set_character_settings(files.ui_settings(ui_name_));
    conn_->set_character_ini(
        [this](std::string_view section, std::string_view key, int fallback) {
            return actions_ui_ ? actions_ui_->char_ini_int(section, key, fallback) : fallback;
        },
        [this](std::string_view section, std::string_view key, const std::string& value) {
            if (actions_ui_) actions_ui_->write_char_ini(section, key, value);
        });
    conn_->load_name_change_flags();
    conn_->restore_blocked_buffs();
    if (ui_api_) {
        // The window places: the character's UI.ini over the game's defaults.ini; the game's own
        // UI_<name>_<server>.ini, when there is one, is the starting layout (InitCharacterIniFilenames). Both are
        // only read. The map edits go to the server's maps folder.
        std::string file = files.ui_ini().string();
        if (file != layout_for_) {
            layout_for_ = file;
            ui_host_.maps_dir = profile_maps_dir(profile);
            ui_host_.server_dir = profile_dir(profile);
            // Made empty, so the player sees where maps for every server go.
            ui_host_.global_maps_dir = platform::maps_dir();
            std::error_code maps_ec;
            std::filesystem::create_directories(ui_host_.global_maps_dir, maps_ec);
            auto defaults = game_.find("defaults.ini");
            auto seed = game_.find("UI_" + game::display_name(me->name) + "_" + char_view_.server_name + ".ini");
            std::error_code ui_ec;
            bool first_entry = !files.empty() && !seed && !std::filesystem::exists(files.ui_ini(), ui_ec);
            // A box shown: its character's UI.ini is the box's to write (it saves it at its exit and camp), so this
            // window's copy is read only from here until it loads a character of its own; written, it put the
            // window's idea of the box's windows (the group window shown) over what the box had saved.
            if (!showing_box()) ui_api_->set_layout_read_only(false); // (a box's changes dropped, not written)
            ui_api_->load_layout(defaults ? *defaults : std::filesystem::path(), files.ui_ini(),
                                 seed ? *seed : std::filesystem::path());
            if (showing_box()) ui_api_->set_layout_read_only(true);
            // CDisplay::InitGameUI: the story window when there is a new story and Automatic is on, above level 1.
            if (conn_->player_status().level > 1) ui_api_->activate_window("StoryWnd", 0);
            // Hailstone: a character with no layout of its own yet is offered another character's (the layout copy
            // window's activate, app/lua_ui_layout.cpp; not in the original).
            if (first_entry) ui_api_->activate_window("LayoutCopyWindow", 0);
        }
        // CEverQuest::ProcessGame at each zone-in: the tip of the day (CTipWnd::Activate(pinstCTipWnd_1, -1, 0)).
        ui_api_->activate_tip_of_day(false);
    }
    if (!opts_.abilities_test.empty()) {
        std::vector<std::uint32_t> skills;
        for (std::size_t pos = 0; pos < opts_.abilities_test.size();) {
            std::size_t comma = opts_.abilities_test.find(',', pos);
            skills.push_back(static_cast<std::uint32_t>(std::atoi(opts_.abilities_test.substr(pos, comma - pos).c_str())));
            pos = comma == std::string::npos ? opts_.abilities_test.size() : comma + 1;
        }
        actions_ui_->setup_test_buttons(skills);
        actions_ui_->open_all();
    }
    ++ui_host_.zone_entry;
    player_ready_ = true;
}


namespace {
constexpr std::size_t kSpellLights = 8; // of render::kMaxSceneLights
constexpr std::size_t kBoltLights = 6;
constexpr std::size_t kMovingFireLights = 8; // door and ground fires draw on the dynamic scene budget
} // namespace

void ClientApp::update_night_life(bool shows, bool outdoor, float hour, double seconds) {
    if (!night_life_) return;
    night_life_->clear();
    // With the grass off they go too: they belong to it, and its tiles no longer follow the camera.
    if (!shows || !grass_ || night_life_amount_ <= 0 || assets::is_water_type(camera_region_)) return;
    render::NightLifeView view;
    view.strength = render::night_life_strength(render::daylight(hour, outdoor).to_sun.z, outdoor, weather_look_);
    if (view.strength <= 0.0f) return;
    view.player = feet_;
    view.seconds = seconds;
    view.amount = static_cast<float>(night_life_amount_) / 100.0f;
    night_swarms_.clear();
    if (portable_flora_) portable_flora_->night_swarms(feet_, render::kNightLifeReach, night_swarms_);
    else if (flora_renderer_) flora_renderer_->night_swarms(feet_, render::kNightLifeReach, night_swarms_);
    night_life_->update(night_swarms_, zone_->flora.night, view);
}

render::SceneLighting ClientApp::scene_lighting(const game::SceneLight& scene, const render::Daylight& sky,
                                                render::DynamicShadowLights* moving) const {
    std::vector<game::LightSource> carried; // the carried lights, kept apart for Carried Light Stacking
    std::optional<game::LightSource> player_light;
    std::vector<game::LightSource> dynamic; // the other dynamic lights
    std::vector<game::LightSource> lights;
    std::size_t carried_count = 0;
    if (lighting_mode_ == render::LightingMode::Modern) {
        // Mesh fires burn even with environment sprites off. They follow Baked Lamp Light, but move
        // each frame and therefore use the same dynamic slots as effects, outside the carried prefix.
        if (dynamic_lights_ && zone_ && !moving_fires_.empty() && sky.lamp_light > 0.0f) {
            for (const auto& l : assets::moving_fire_lights(moving_fires_, zone_->lights, camera_.position,
                                                           static_cast<float>(lamp_light_distance_), kMovingFireLights)) {
                dynamic.push_back({l.position, l.color * sky.lamp_light, l.radius});
                if (moving) moving->spells.push_back(dynamic.back());
            }
        }
        // The carried lights, the player's at about chest height. The player's light comes from its own inventory,
        // every other carrier's from its spawn record and SpawnAppearance 5 (game::carrier_light_value says why).
        // A spawn the viewer cannot see (this frame's market_hidden_ set) carries none. Without dynamic
        // lights (/dynamiclights off at the zone-in) none of these lights is made.
        if (dynamic_lights_ && conn_ && screen_ == Screen::InGame && player_ready_) {
            const std::uint32_t player_id = conn_->world().player_id;
            for (const auto& [id, spawn] : conn_->world().spawns) {
                if (market_hidden_.contains(id)) continue;
                std::optional<game::LightSource> l;
                // Just over the head (game::carried_light_lift); /debug_light_carriedlight even and old: inside.
                const std::optional<float> lift = debug_carried_light_ == DebugCarriedLight::Above
                                                      ? std::nullopt
                                                      : std::optional<float>(game::kCarriedLightInside);
                if (id == player_id)
                    l = game::player_carried_light(spawn, conn_->inventory(),
                                                   feet_ + glm::vec3(0.0f, 0.0f, floor_offset_), driven_eye_ != 0, lift);
                else
                    l = game::spawn_carried_light(spawn, lift);
                // As strong and as far as Options > Carried Light and Carried Light Reach make it.
                if (l) l = game::scaled_carried_light(*l, static_cast<float>(carried_light_) / 100.0f,
                                                      static_cast<float>(carried_light_reach_) / 100.0f);
                if (!l) continue;
                if (id == player_id) player_light = *l;
                else carried.push_back(*l);
                if (moving && id == player_id) {
                    moving->carried = *l;
                    moving->carrier = id;
                }
            }
        }
        // Character select and creation: a key light on the model (game::char_select_key_light; not the original's).
        if (!pre_game_hidden_ && pre_game_scene())
            if (auto it = pre_game_world_->spawns.find(kModelPlayerId); it != pre_game_world_->spawns.end()) {
                // A spawn's position is AvatarHeight (about half its height) above its feet.
                const game::SpawnHeights& h = it->second.heights;
                dynamic.push_back(game::char_select_key_light(
                    it->second.position - glm::vec3(0.0f, 0.0f, h.avatar_height), h.avatar_height * 2.0f,
                    camera_.position));
                if (zone_ && zone_->look) dynamic.back().color *= zone_->look->key_light;
            }
        // The glowing spell effects light what is round them, and the bolts and comets what they pass.
        if (spell_particles_ && dynamic_lights_)
            for (const auto& l : spell_particles_->lights(kSpellLights, camera_.position)) {
                dynamic.push_back(l);
                if (moving) moving->spells.push_back(l);
            }
        if (spell_bolts_ && dynamic_lights_)
            for (const auto& l : spell_bolts_->lights(kBoltLights, camera_.position)) {
                dynamic.push_back(l);
                if (moving) moving->spells.push_back(l);
            }
        // The nearest fireflies' and wisps' faint lights. They cast no shadows.
        if (night_life_ && dynamic_lights_)
            for (const auto& l : night_life_->lights()) dynamic.push_back(l);
        if (actor_emitters_ && dynamic_lights_) {
            // The same modern glow as spell particles, following the model's posed effect nodes. A crowd's weapons
            // can give more than Character Effect Lights allows: the picker keeps the set steady
            // (game::EffectLightPicker).
            const double now = std::chrono::duration<double>(Clock::now() - start_time_).count();
            auto add_actor_lights = [&](const game::ParticleSystem& particles, bool cloud) {
                const auto glows = game::particle_lights(
                    particles, [this, cloud](const std::string& texture) {
                        return actor_emitters_->texture_color(texture, cloud);
                    }, render::kMaxSceneLights, camera_.position);
                const auto max = static_cast<std::size_t>(character_effect_lights_);
                for (const auto& l : actor_light_pickers_[cloud ? 1 : 0].pick(glows, max, camera_.position, now)) {
                    dynamic.push_back(l);
                    if (moving) moving->spells.push_back(l);
                }
            };
            add_actor_lights(actor_emitters_->simulation(), false);
            add_actor_lights(actor_emitters_->cloud_simulation(), true);
        }
        std::span<const assets::PointLight> zone_lights;
        if (zone_) zone_lights = zone_->lights;
        const auto range = static_cast<float>(lamp_light_distance_);
        const auto rest = game::select_lights(zone_lights, dynamic, camera_.position, range, render::kMaxSceneLights,
                                              sky.lamp_light);
        const auto effects = std::min(rest.size(), dynamic.size());
        lights = game::select_carried_lights(carried, player_light, camera_.position, range, render::kMaxSceneLights,
                                              effects, rest.size() - effects);
        carried_count = lights.size();
        lights.insert(lights.end(), rest.begin(), rest.begin() + std::min(rest.size(), render::kMaxSceneLights - carried_count));
    }
    render::SceneLighting out = render::make_scene_lighting(scene, lights, carried_count + dynamic.size(), lighting_mode_,
                                                            sky, carried_count,
                                                            static_cast<float>(carried_light_stacking_) / 100.0f);
    out.carried.z = static_cast<float>(lamp_light_distance_);
    // /debug_light_carriedlight: how far the carrier is lit evenly by its light (render::kCarriedLightEven as made).
    if (debug_carried_light_ == DebugCarriedLight::Even) out.carried.w = 1.0f;
    else if (debug_carried_light_ == DebugCarriedLight::Old) out.carried.w = 0.0f;
    else out.carried.w = static_cast<float>(debug_carried_light_even_) / 100.0f;
    out.params.w = 0.04f; // the light characters and objects never fall below (readable in the dark), linear
    // Armor Minimum Brightness: how dark worn armour may be shown, a share of white (actor.frag).
    out.to_light.w = static_cast<float>(armor_min_brightness_) / 100.0f;
    // Less of the fill light (display.ambient_light; Hailstone's own, the modern lighting only): the floor goes with the
    // special ambient (scaled where the frame computes the scene light), so at 0 what no light reaches is dark.
    // Infravision and ultravision have their own strengths (SceneLighting::vision).
    if (ambient_light_ < 100 && lighting_mode_ == render::LightingMode::Modern)
        out.params.w *= static_cast<float>(ambient_light_) / 100.0f;
    return out;
}

namespace {

// The Display page's sliders: 21 ticks over each setting's range.
struct SliderRange {
    std::string_view name;   // display_option's name
    std::string_view key;    // hailstone.ini
    float at_zero, per_tick; // value = at_zero + tick x per_tick
    float fallback;
};
constexpr SliderRange kSliders[] = {
    {"view_distance", "display.view_distance", 1.0f, 0.25f, 2.5f}, // 1x .. 6x
    {"exposure", "display.exposure", -2.0f, 0.2f, 0.0f},           // -2 .. +2 EV
    {"brightness", "display.brightness", -0.2f, 0.02f, 0.0f},
    {"contrast", "display.contrast", 0.5f, 0.05f, 1.0f},
    {"gamma", "display.gamma", 0.5f, 0.05f, 1.0f},
    {"bloom", "display.bloom", 0.0f, 0.05f, 0.5f}, // 0 off .. 1
    {"sharpness", "display.sharpness", 0.0f, 0.05f, 0.5f}, // FSR 1's, 0 none .. 1
};

const SliderRange* slider_range(std::string_view name) {
    for (const auto& r : kSliders)
        if (r.name == name) return &r;
    return nullptr;
}

constexpr std::uint32_t kShadowSizes[] = {0, 1024, 2048, 4096}; // Off, Low, Medium, High
constexpr const char* kTonemaps[] = {"auto", "none", "agx", "aces"};

} // namespace

void ClientApp::update_view_area() {
    // The window in its own coordinates (ImGui's, the mouse's) and in pixels (the swapchain's).
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_.sdl_window(), &ww, &wh);
    std::uint32_t pw = 0, ph = 0;
    window_.framebuffer_size(pw, ph);
    logical_window_ = {static_cast<std::uint32_t>(std::max(ww, 1)), static_cast<std::uint32_t>(std::max(wh, 1))};
    if (display_.portable()) {
        view_area_ = {0.0f, 0.0f, static_cast<float>(ww), static_cast<float>(wh)};
        return;
    }
    if (!viewport_ || screen_ != Screen::InGame || ww <= 0 || wh <= 0) {
        display_.set_scene_rect({});
        return;
    }
    game::ViewRect r = game::viewport_rect(*viewport_, ww, wh);
    const render::WindowView requested {static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.w), static_cast<float>(r.h)};
    const float sx = static_cast<float>(pw) / static_cast<float>(ww), sy = static_cast<float>(ph) / static_cast<float>(wh);
    render::ViewRect px{};
    px.offset = {static_cast<std::int32_t>(std::lround(requested.x * sx)), static_cast<std::int32_t>(std::lround(requested.y * sy))};
    px.extent = {static_cast<std::uint32_t>(std::max(1L, std::lround(requested.w * sx))),
                 static_cast<std::uint32_t>(std::max(1L, std::lround(requested.h * sy)))};
    display_.set_scene_rect(px);
}

namespace {

// The density kinds' places in game::kParticleSetOptions (spell, the three sources, environment, actor).
constexpr std::size_t kSpellDensityOption = 0, kFirstSourceOption = 1, kEnvironmentDensityOption = 4,
                      kActorDensityOption = 5;

std::size_t density_option(std::string_view kind) {
    if (kind == "spell") return kSpellDensityOption;
    if (kind == "actor") return kActorDensityOption;
    return kEnvironmentDensityOption;
}

bool is_source_option(std::size_t option) {
    return option >= kFirstSourceOption && option < kFirstSourceOption + game::kSpellFxSourceCount;
}

} // namespace

void ClientApp::set_particle_density(std::string_view kind, float density) {
    density = std::clamp(density, 0.0f, 1.0f);
    const std::size_t option = density_option(kind);
    // Hailstone: the set in force takes the change (a raid's /particledensity leaves the solo value).
    if (particle_set_ == game::ParticleSet::Solo)
        set_solo_particle_value(option, density);
    else
        config_.set_int(game::particle_set_key(particle_set_, option), game::particle_density_choice(density));
    apply_particle_set();
}

void ClientApp::set_solo_particle_value(std::size_t option, float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    particle_solo_[option] = value;
    // The densities keep their value (an initial one such as 0.7 too); the per-source ones a choice 0..3.
    const std::string key = std::format("display.{}", game::kParticleSetOptions[option]);
    if (is_source_option(option))
        config_.set_int(key, game::particle_density_choice(value));
    else
        config_.set(key, std::format("{:.2f}", value));
}

void ClientApp::apply_particle_value(std::size_t option, float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    if (option == kSpellDensityOption) {
        if (spell_particles_) spell_particles_->set_density(value);
    } else if (is_source_option(option)) {
        if (spell_particles_)
            spell_particles_->set_source_density(static_cast<game::SpellFxSource>(option - kFirstSourceOption), value);
    } else if (option == kActorDensityOption) {
        if (actor_emitters_) actor_emitters_->set_density(value);
    } else {
        fire_lights_dirty_ |= (environment_particle_density_ == 0.0f) != (value == 0.0f);
        environment_particle_density_ = value;
        if (zone_particles_) zone_particles_->set_density(value);
        if (switch_particles_) switch_particles_->set_density(value);
    }
}

game::ParticleSetChoices ClientApp::particle_set_choices(game::ParticleSet set) const {
    game::ParticleSetChoices out;
    out.fill(game::kParticleSetSameAsSolo);
    if (set == game::ParticleSet::Solo) return out;
    for (std::size_t i = 0; i < game::kParticleSetOptionCount; ++i) {
        const std::string key = game::particle_set_key(set, i);
        out[i] = game::particle_set_choice(config_.get(key) ? std::optional<int>(config_.get_int(key, -1)) : std::nullopt);
    }
    return out;
}

void ClientApp::apply_particle_set() {
    const auto values = game::resolve_particle_set(particle_solo_, particle_set_choices(particle_set_));
    for (std::size_t i = 0; i < values.size(); ++i) apply_particle_value(i, values[i]);
}

void ClientApp::update_particle_set(bool in_world) {
    // A raid over a group over solo; out of the world, solo. Only a change applies anything.
    const auto set = in_world && conn_ ? game::particle_set_for(conn_->group().active, conn_->raid().active)
                                       : game::ParticleSet::Solo;
    if (set == particle_set_) return;
    particle_set_ = set;
    apply_particle_set();
    log::info("particles: the {} set", game::particle_set_name(set));
}

void ClientApp::apply_particle_densities() {
    // hailstone.ini initial.Defaults.EnvironmentParticleDensity (CEverQuest's constructor, default 1); the spell and actor
    // ones were read by their emitters.
    const auto& defaults = game_.client_defaults();
    std::optional<float> environment;
    if (auto v = defaults.get("Defaults", "EnvironmentParticleDensity"); v && !v->empty())
        environment = std::strtof(v->c_str(), nullptr);
    particle_solo_[kSpellDensityOption] = spell_particles_ ? spell_particles_->initial_density() : 1.0f;
    particle_solo_[kEnvironmentDensityOption] = game::spell_particle_settings(environment, std::nullopt).density;
    particle_solo_[kActorDensityOption] = actor_emitters_ ? actor_emitters_->initial_density() : 1.0f;
    for (std::size_t option : {kSpellDensityOption, kEnvironmentDensityOption, kActorDensityOption}) {
        std::string key = std::format("display.{}", game::kParticleSetOptions[option]);
        if (config_.get(key)) particle_solo_[option] = std::clamp(config_float(key, 1.0f), 0.0f, 1.0f);
    }
    // Hailstone: the per-source spell particle densities (display.spell_particles_self / _players / _npcs, the
    // choice 0..3; High when unset).
    for (std::size_t i = 0; i < game::kSpellFxSourceCount; ++i) {
        const std::size_t option = kFirstSourceOption + i;
        int choice = std::clamp(config_.get_int(std::format("display.{}", game::kParticleSetOptions[option]), 3), 0, 3);
        particle_solo_[option] = game::particle_density_value(choice);
    }
    apply_particle_set();
}

bool ClientApp::flora_slope_waits() const {
    return grass_ && zone_ && conn_ && conn_->state() == net::ConnectionState::InZone && flora_slope_now() != flora_slope_grown_ &&
           config_.get_bool("display.zone_flora", true);
}

std::optional<int> ClientApp::display_option(std::string_view name) const {
    if (const int limit = render::quality_limit(name); limit >= 0)
        return render::shown_quality_choice(name, std::clamp(config_.get_int("display." + std::string(name), 0), 0, limit));
    // The advanced display window's shadow clip plane slider (0..100) and Radial Flora box (ShowGrass).
    if (name == "shadow_clip_plane") return shadow_clip_plane_;
    if (name == "grass") return grass_ ? 1 : 0;
    // Hailstone: how far the flora but the lawn is drawn, in units (render::FloraRenderer::set_reach).
    if (name == "night_life") return night_life_amount_;
    if (name == "flora_distance") return static_cast<int>(std::lround(flora_reach_));
    if (name == "grass_density") return grass_density_;
    if (name == "grass_density_far") return grass_density_far_;
    if (name == "grass_full_distance") return grass_full_distance_;
    if (name == "grass_far_start") return grass_far_start_;
    if (name == "grass_far_end") return grass_far_end_;
    for (const auto& field : kGrassFineFields)
        if (name == field.option) return grass_fine_.*field.value;
    if (name == "grass_fill_angle") return grass_fill_angle_;
    if (name == "grass_slope_limit") return grass_slope_limit_;
    if (name == "grass_slope_fade") return grass_slope_fade_;
    if (name == "grass_fade_amount") return grass_fade_amount_;
    if (name == "grass_fade_length") return grass_fade_length_;
    if (name == "grass_moss_height") return grass_moss_height_;
    if (name == "grass_length") return grass_length_;
    if (name == "grass_length_far") return grass_length_far_;
    // The Grass preset the sliders match (option_choices "grass_tweaks"), its size Custom.
    if (name == "grass_tweaks") return static_cast<int>(grass_tweak_preset(grass_tweaks()));
    if (auto look = lawn_look_; const float* share = render::lawn_look_option(name, look).share)
        return static_cast<int>(std::lround(*share * 100.0f));
    // Hailstone: the tier this computer is (render/graphics_tier.h): 0 Low, 1 Medium, 2 High; Options > Graphics'
    // Detect applies it (set_display_option "detect_graphics").
    if (name == "gpu_tier") {
        if (display_.portable()) return std::nullopt;
        return static_cast<int>(render::detect_graphics_tier(graphics_profile()));
    }
    // The Options window's particle density combos (SyncDisplayPage's DensityChoice) and Hailstone's per-source ones:
    // the solo values. Hailstone: the group and raid sets' entries (game/particle_sets.h) are 0 for "Same as solo",
    // else the choice + 1; particle_set is the set in force (0 solo, 1 group, 2 raid).
    if (auto i = game::particle_set_option_index(name)) return game::particle_density_choice(particle_solo_[*i]);
    if (auto e = game::parse_particle_set_option(name)) return particle_set_choices(e->first)[e->second] + 1;
    if (name == "particle_set") return static_cast<int>(particle_set_);
    if (const auto* r = slider_range(name))
        return std::clamp(static_cast<int>(std::lround((config_float(r->key, r->fallback) - r->at_zero) / r->per_tick)), 0, 20);
    // 0 Classic, 1 Smooth Classic, 2 Modern (render::LightingMode, low to high).
    if (name == "lighting") return static_cast<int>(lighting_mode_);
    if (name == "ao") return config_.get_bool("display.ao", true) ? 1 : 0;
    // The AO worked out at half size (render::SceneOptions::ao_half), on by default.
    if (name == "ao_half") return config_.get_bool("display.ao_half", true) ? 1 : 0;
    if (name == "render_scale")
        return std::clamp(config_.get_int("display.render_scale", 100), render::kMinRenderScalePercent, 100);
    // Frame generation (render/frame_gen.h): a frame made between each two real ones, with a temporal upscaler.
    if (name == "frame_gen") return config_.get_bool("display.frame_gen", false) ? 1 : 0;
    // The upscale quality presets (render/temporal.h UpscaleQuality): 0 Native AA .. 4 Ultra Performance, 5 Custom.
    if (name == "upscale_quality")
        return static_cast<int>(render::upscale_quality_for(
            std::clamp(config_.get_int("display.render_scale", 100), render::kMinRenderScalePercent, 100)));
    // 0 Off, -1 Fast, 1 FSR 1 (spatial), 2 temporal, 3 FSR 3.1, 4 on the installed upscaler providers
    // (render/temporal.h upscaler_choice, option_choices "upscaler_providers"); as saved, which shows at the next
    // start. Fast is only offered where fast_upscale_available (Vulkan).
    if (name == "active_upscaler") {
        if (display_.portable()) return 0;
        if (const auto* provider = display_.active_upscaler_provider()) {
            // A provider switched off since start still runs: past the offered ones, so its label is "an add-on".
            auto listed = upscaler_providers();
            if (std::find(listed.begin(), listed.end(), provider->name()) == listed.end()) listed.push_back(provider->name());
            return render::upscaler_choice(provider->name(), listed);
        }
        const auto mode = display_.scene_options().upscaler;
        if (mode == render::Upscaler::Fsr1 && display_.scene_options().render_scale >= 1.0f) return 0;
        if (mode == render::Upscaler::Fsr1 && display_.scene_options().fast_upscale) return render::kFastUpscaleChoice;
        return mode == render::Upscaler::Fsr3 ? 3 : mode == render::Upscaler::Fsr1 ? 1 : 2;
    }
    // 1 where Fast can run (Vulkan), else absent from the Options window.
    if (name == "fast_upscale") {
        if (fast_upscale_available()) return 1;
        return std::nullopt;
    }
    if (name == "upscaler") {
        const int choice = render::upscaler_choice(config_.get_string("display.upscaler", "off"), upscaler_providers());
        if (choice == render::kFastUpscaleChoice && !fast_upscale_available()) return 1;
        return choice;
    }
    if (name == "distance_blur") return config_.get_bool("display.distance_blur", true) ? 1 : 0;
    if (name == "ray_light") return config_.get_bool("display.ray_light", false) ? 1 : 0;
    // Hailstone: Options > Graphics' Apply (app/graphics_apply.h): 0 nothing waits, 1 Apply makes the renderer again
    // with the saved sample count, upscaler, quality set and ray-traced light, 2 they wait for a restart (safe
    // graphics after lost devices); the Applies made so far, for the window's notes; and 1 when the
    // last one was undone after a lost device.
    // 1 too where only the grass waits for a new Slope Limit.
    if (name == "apply_graphics") {
        const GraphicsApply state = graphics_apply_now();
        return static_cast<int>(state == GraphicsApply::None && flora_slope_waits() ? GraphicsApply::Ready : state);
    }
    if (name == "grass_slope_waits") return flora_slope_waits() ? 1 : 0;
    if (name == "graphics_applied") return graphics_applies_;
    if (name == "graphics_reverted") return graphics_reverted_ ? 1 : 0;
    // The zone's depth pre-pass (render/zone_renderer.h set_depth_prepass), on by default; switched at once.
    if (name == "depth_prepass") return config_.get_bool("display.depth_prepass", true) ? 1 : 0;
    // Hailstone: the zone's light in a pass of its own (render/zone_light_pass.h), 2x2 by default; applied at once.
    if (name == "zone_light")
        return render::zone_light_choice(
            render::parse_zone_light_rate(config_.get_string("display.zone_light", render::kZoneLightDefaultName))
                .value_or(render::ZoneLightRate::Off));
    // Hailstone: Character Lamp Light (render/actor_lamps.h), Fast by default; applied at once.
    if (name == "actor_lamps")
        return render::actor_lamp_choice(
            render::parse_actor_lamp_light(config_.get_string("display.actor_lamps", "fast"))
                .value_or(render::ActorLampLight::Fast));
    // Hailstone: the sun cascades kept between frames (render/shadows.h ShadowCascadeCache), on by default.
    if (name == "shadow_keep") return config_.get_bool("display.shadow_keep", true) ? 1 : 0;
    if (name == "color_grade") return config_.get_bool("display.color_grade", true) ? 1 : 0;
    if (name == "horizon_hills") return horizon_hills_ ? 1 : 0;
    if (name == "relief") return relief_ ? 1 : 0;
    if (name == "volumetric_clouds") return volumetric_clouds_ ? 1 : 0;
    if (name == "breath") return breath_ ? 1 : 0;
    if (name == "spell_crowd_limit") return spell_crowd_limit_ ? 1 : 0;
    // Hailstone: the modern lighting's darkness controls, percent (render::daylight's ambient and baked_lamps).
    if (name == "ambient_light") return ambient_light_;
    if (name == "baked_lamp_light") return baked_lamp_light_;
    // How far from the camera the zone's lamps light characters and objects, units (game::select_lights' range).
    if (name == "lamp_light_distance") return lamp_light_distance_;
    // How strong and how far-reaching carried lights are, percent (game::scaled_carried_light).
    if (name == "carried_light") return carried_light_;
    if (name == "carried_light_reach") return carried_light_reach_;
    if (name == "carried_light_stacking") return carried_light_stacking_;
    // Hailstone: how far and how fast the wind moves flags and banners, percent (render::ClothSway).
    if (name == "flag_sway") return flag_sway_;
    if (name == "flag_sway_speed") return flag_sway_speed_;
    if (name == "banner_sway") return banner_sway_;
    if (name == "banner_sway_speed") return banner_sway_speed_;
    // How many lights the characters' own effects give (game::kMaxCharacterEffectLights).
    if (name == "character_effect_lights") return character_effect_lights_;
    // Hailstone: Armor Minimum Brightness and Dye Boost, percent (shaders/actor.frag, render::boosted_dye).
    if (name == "armor_min_brightness") return armor_min_brightness_;
    if (name == "dye_boost") return dye_boost_;
    // Hailstone: the Light Tweaks preset the sliders match (option_choices "light_tweaks"), its size Custom.
    if (name == "light_tweaks") return static_cast<int>(light_tweak_preset(light_tweaks()));
    // Hailstone: how strong infravision and ultravision are, percent (game::SkyWeatherInput's strengths).
    if (name == "infravision_strength") return infravision_strength_;
    if (name == "ultravision_strength") return ultravision_strength_;
    if (name == "zone_fog") return edge_fog_ ? 1 : 0;
    if (name == "tree_detail") return tree_detail_;
    // Hailstone: NPCs the server leaves in the air are drawn on the floor (game::WorldState::ground_npcs), on by default.
    if (name == "ground_npcs") return config_.get_bool("display.ground_npcs", true) ? 1 : 0;
    if (name == "find_trail_style")
        return static_cast<int>(game::normalize_find_trail_style(config_.get_int("display.find_trail_style", 0)));
    // Hailstone: the target ring's cues (the sweep on a new target, the pulse while attacking), on by default, and its
    // hidden part showing faintly through what stands in front, off by default (app/target_ring.cpp).
    if (name == "target_ring_cues") return ring_cues_ ? 1 : 0;
    if (name == "target_ring_xray") return ring_xray_ ? 1 : 0;
    if (auto r = ring_option(name)) return r;
    if (name == "light_shadows")
        return std::clamp(config_.get_int("display.light_shadows", 8), 0, static_cast<int>(render::kMaxPointShadows));
    if (name == "shadows") {
        int size = config_.get_int("display.shadows", 2048);
        int best = 0;
        for (int i = 0; i < 4; ++i)
            if (std::abs(static_cast<int>(kShadowSizes[i]) - size) < std::abs(static_cast<int>(kShadowSizes[best]) - size))
                best = i;
        return best;
    }
    if (name == "msaa") // Off, 2x MSAA, 4x MSAA or SMAA (app/anti_aliasing_option.h)
        return anti_aliasing_choice(config_.get_int("display.msaa", kDefaultAntiAliasing.msaa_samples),
                                    saved_smaa_preset());
    if (name == "tonemap") {
        std::string t = config_.get_string("display.tonemap", "auto");
        for (int i = 0; i < 4; ++i)
            if (t == kTonemaps[i]) return i;
        return 0;
    }
    return std::nullopt;
}

bool ClientApp::set_display_option(std::string_view name, int value) {
    if (name == "ray_light") {
        // Device feature negotiation happens when the device is made (at start, or Apply), outside the presets.
        config_.set_bool("display.ray_light", value != 0);
        save_config_soon();
        return true;
    }
    if (name == "apply_graphics") {
        // Options > Graphics' Apply: the renderer made again at the top of the next frame (recover_device).
        // It loads the zone again, which grows the grass by a new Slope Limit; that alone needs only the zone.
        if (value != 0 && graphics_apply_now() == GraphicsApply::None) flora_reload_ = flora_reload_ || flora_slope_waits();
        else if (value != 0) request_graphics_apply();
        return true;
    }
    if (const int limit = render::quality_limit(name); limit >= 0) {
        config_.set_int("display." + std::string(name), std::clamp(value, 0, limit));
        save_config_soon();
        return true;
    }
    if (name == "detect_graphics") {
        if (display_.portable()) return true;
        // The first start's settings for this computer again (render/graphics_tier.h), over the ones there; the
        // sample count shows at the next start, as the Options window says.
        const render::GraphicsTier tier = render::detect_graphics_tier(graphics_profile());
        config_.set(render::kGraphicsTierKey, render::graphics_tier_name(tier));
        render::apply_graphics_tier(config_, tier);
        save_config_soon();
        apply_settings();
        return true;
    }
    if (name == "find_trail_style") {
        find_trail_style_ = game::normalize_find_trail_style(value);
        config_.set_int("display.find_trail_style", static_cast<int>(find_trail_style_));
        save_config_soon();
        return true;
    }
    if (name == "grass") {
        // CAdvancedDisplayOptionsWnd's +0x22c: ShowGrass, the scene's flora (virtual +0xb8), saved.
        grass_ = value != 0;
        config_.set_bool("display.grass", grass_);
        save_config_soon();
        return true;
    }
    if (name == "night_life") {
        night_life_amount_ = std::clamp(value, 0, render::kMaxNightLife);
        config_.set_int("display.night_life", night_life_amount_);
        save_config_soon();
        return true;
    }
    if (name == "flora_distance") {
        flora_reach_ = std::clamp(static_cast<float>(value), render::kFloraReach, render::kMaxFloraReach);
        config_.set_int("display.flora_distance", static_cast<int>(std::lround(flora_reach_)));
        save_config_soon();
        return true;
    }
    if (const auto o = render::lawn_look_option(name, lawn_look_); o.share) {
        *o.share = std::clamp(static_cast<float>(value) / 100.0f, o.least, o.most);
        config_.set_int("display." + std::string(name), static_cast<int>(std::lround(*o.share * 100.0f)));
        save_config_soon();
        return true;
    }
    if (name == "grass_tweaks") {
        choose_grass_tweaks(value);
        return true;
    }
    if (name == "grass_length" || name == "grass_length_far") {
        int& length = name == "grass_length" ? grass_length_ : grass_length_far_;
        length = render::grass_length_percent(value);
        config_.set_int("display." + std::string(name), length);
        save_config_soon();
        return true;
    }
    if (name == "grass_moss_height") {
        grass_moss_height_ = render::moss_grass_height(value);
        config_.set_int("display.grass_moss_height", grass_moss_height_);
        save_config_soon();
        return true;
    }
    if (name == "grass_fade_amount" || name == "grass_fade_length") {
        int& percent = name == "grass_fade_amount" ? grass_fade_amount_ : grass_fade_length_;
        percent = render::grass_fade_percent(value);
        config_.set_int("display." + std::string(name), percent);
        save_config_soon();
        return true;
    }
    if (name == "grass_slope_fade") {
        grass_slope_fade_ = render::slope_fade_distance(value);
        config_.set_int("display.grass_slope_fade", grass_slope_fade_);
        save_config_soon();
        return true;
    }
    if (name == "grass_slope_limit") {
        grass_slope_limit_ = assets::flora_slope_limit(value);
        config_.set_int("display.grass_slope_limit", grass_slope_limit_);
        save_config_soon();
        return true;
    }
    if (name == "grass_fill_angle") {
        grass_fill_angle_ = render::fill_start_angle(value);
        config_.set_int("display.grass_fill_angle", grass_fill_angle_);
        save_config_soon();
        return true;
    }
    if (name == "grass_full_distance" || name == "grass_far_start") {
        if (name == "grass_full_distance") grass_full_distance_ = render::grass_full_distance(value);
        else grass_far_start_ = render::grass_far_start(value);
        config_.set_int("display." + std::string(name), name == "grass_full_distance" ? grass_full_distance_ : grass_far_start_);
        save_config_soon();
        return true;
    }
    for (const auto& field : kGrassFineFields) {
        if (name != field.option) continue;
        grass_fine_.*field.value = std::clamp(value, field.least, field.most);
        config_.set_int("display." + std::string(name), grass_fine_.*field.value);
        save_config_soon();
        return true;
    }
    if (name == "grass_far_end") {
        grass_far_end_ = render::grass_far_end(value);
        config_.set_int("display.grass_far_end", grass_far_end_);
        save_config_soon();
        return true;
    }
    if (name == "grass_density" || name == "grass_density_far") {
        if (name == "grass_density") grass_density_ = render::grass_density_percent(value);
        else grass_density_far_ = render::grass_far_density_percent(value);
        config_.set_int("display." + std::string(name), name == "grass_density" ? grass_density_ : grass_density_far_);
        save_config_soon();
        return true;
    }
    if (name == "relief") {
        // A texture pack's height maps in relief (render/zone_renderer.h set_relief), from the next frame.
        relief_ = value != 0;
        config_.set_bool("display.relief", relief_);
        save_config_soon();
        return true;
    }
    if (name == "horizon_hills") {
        // The distant hills round an outdoor zone (render/horizon.h).
        horizon_hills_ = value != 0;
        config_.set_bool("display.horizon_hills", horizon_hills_);
        save_config_soon();
        return true;
    }
    if (name == "zone_fog") {
        // The fog bank past an outdoor zone's edge (render/zone_fog.h).
        edge_fog_ = value != 0;
        config_.set_bool("display.zone_fog", edge_fog_);
        save_config_soon();
        return true;
    }
    if (name == "volumetric_clouds") {
        // The modern sky's clouds marched through the air, or its painted layer and patches (render/sky_renderer.h).
        volumetric_clouds_ = value != 0;
        config_.set_bool("display.volumetric_clouds", volumetric_clouds_);
        save_config_soon();
        return true;
    }
    if (name == "breath") {
        // Breath steaming in the cold (game/breath.h); off, the rhythms are dropped at the next frame.
        breath_ = value != 0;
        config_.set_bool("display.breath", breath_);
        save_config_soon();
        return true;
    }
    if (name == "spell_crowd_limit") {
        // Crowded spell effects thinned (render/spell_fill.h); off, the next build is as before.
        spell_crowd_limit_ = value != 0;
        config_.set_bool("display.spell_crowd_limit", spell_crowd_limit_);
        save_config_soon();
        return true;
    }
    if (name == "lamp_light_distance") {
        lamp_light_distance_ = std::clamp(value, static_cast<int>(render::kMinLampLightDistance),
                                          static_cast<int>(render::kMaxLampLightDistance));
        config_.set_int("display.lamp_light_distance", lamp_light_distance_);
        save_config_soon();
        return true;
    }
    if (name == "light_tweaks") {
        // A preset sets every slider it covers; Custom (or anything past the presets) leaves them.
        if (value >= 0 && static_cast<std::size_t>(value) < kLightTweakPresets.size())
            apply_light_tweaks(kLightTweakPresets[static_cast<std::size_t>(value)].values);
        return true;
    }
    if (name == "character_effect_lights") {
        character_effect_lights_ = std::clamp(value, 0, game::kMaxCharacterEffectLights);
        config_.set_int("display.character_effect_lights", character_effect_lights_);
        save_config_soon();
        return true;
    }
    if (name == "carried_light" || name == "carried_light_reach") {
        const bool reach = name == "carried_light_reach";
        int& v = reach ? carried_light_reach_ : carried_light_;
        v = reach ? std::clamp(value, static_cast<int>(game::kMinCarriedReach * 100.0f),
                               static_cast<int>(game::kMaxCarriedReach * 100.0f))
                  : std::clamp(value, 0, static_cast<int>(game::kMaxCarriedLight * 100.0f));
        config_.set_int("display." + std::string(name), v);
        save_config_soon();
        return true;
    }
    if (name == "armor_min_brightness" || name == "dye_boost") {
        const bool brightness = name == "armor_min_brightness";
        int& v = brightness ? armor_min_brightness_ : dye_boost_;
        v = std::clamp(value, 0, brightness ? render::kMaxArmorMinBrightness : 100);
        config_.set_int("display." + std::string(name), v);
        save_config_soon();
        return true;
    }
    if (name == "infravision_strength" || name == "ultravision_strength" || name == "ambient_light" ||
        name == "baked_lamp_light" || name == "carried_light_stacking") {
        int& strength = name == "infravision_strength" ? infravision_strength_
                      : name == "ultravision_strength" ? ultravision_strength_
                      : name == "ambient_light"        ? ambient_light_
                      : name == "carried_light_stacking" ? carried_light_stacking_
                                                       : baked_lamp_light_;
        strength = std::clamp(value, 0, &strength == &baked_lamp_light_ ? static_cast<int>(render::kMaxBakedLamps * 100.0f)
                                                                         : 100);
        config_.set_int("display." + std::string(name), strength);
        save_config_soon();
        return true;
    }
    if (name == "flag_sway" || name == "flag_sway_speed" || name == "banner_sway" || name == "banner_sway_speed") {
        const bool speed = name.ends_with("_speed");
        int& v = name == "flag_sway" ? flag_sway_ : name == "flag_sway_speed" ? flag_sway_speed_
               : name == "banner_sway" ? banner_sway_ : banner_sway_speed_;
        v = std::clamp(value, 0, static_cast<int>((speed ? render::kMaxClothSpeed : render::kMaxClothSway) * 100.0f));
        config_.set_int("display." + std::string(name), v);
        save_config_soon();
        return true;
    }
    if (name == "tree_detail") {
        tree_detail_ = std::clamp(value, 50, 200);
        config_.set_int("display.tree_detail", tree_detail_);
        save_config_soon();
        return true;
    }
    if (name == "ground_npcs") {
        config_.set_bool("display.ground_npcs", value != 0);
        save_config_soon();
        if (conn_) conn_->set_ground_npcs(value != 0);
        return true;
    }
    if (set_ring_option(name, value)) return true;
    if (name == "target_ring_cues" || name == "target_ring_xray") {
        (name == "target_ring_cues" ? ring_cues_ : ring_xray_) = value != 0;
        config_.set_bool("display." + std::string(name), value != 0);
        save_config_soon();
        return true;
    }
    if (name == "shadow_clip_plane") {
        // CAdvancedDisplayOptionsWnd's slider: CDisplay_SetShadowClipPlane, saved as ShadowClipPlane.
        shadow_clip_plane_ = std::clamp(value, 0, 100);
        config_.set_int("display.shadow_clip_plane", shadow_clip_plane_);
        save_config_soon();
        return true;
    }
    if (auto i = game::particle_set_option_index(name)) {
        // The solo values. SetDensity: choices 0..3 are 0, 0.25, 0.5, 1; others leave it. Hailstone's per-source
        // ones (Off / Low / Medium / High, on top of the spell particle density) clamp. In force unless the group or
        // raid set in force has an entry of its own.
        if (is_source_option(*i)) value = std::clamp(value, 0, 3);
        if (value >= 0 && value <= 3) {
            set_solo_particle_value(*i, game::particle_density_value(value));
            apply_particle_set();
        }
        save_config_soon();
        return true;
    }
    if (auto e = game::parse_particle_set_option(name)) {
        // Hailstone: a group or raid set's entry: 0 "Same as solo" (no key), 1..4 the choices Off..High.
        const std::string key = game::particle_set_key(e->first, e->second);
        if (value <= 0)
            config_.erase(key);
        else
            config_.set_int(key, std::min(value, 4) - 1);
        if (e->first == particle_set_) apply_particle_set();
        save_config_soon();
        return true;
    }
    if (const auto* r = slider_range(name)) {
        float v = r->at_zero + static_cast<float>(std::clamp(value, 0, 20)) * r->per_tick;
        config_.set(std::string(r->key), std::format("{:.2f}", v));
        if (name == "view_distance") view_distance_ = v;
    } else if (name == "lighting") {
        lighting_command(render::lighting_mode_name(static_cast<render::LightingMode>(std::clamp(value, 0, 2))));
        // (saves and applies)
        return true;
    } else if (name == "ao" || name == "ao_half" || name == "distance_blur" || name == "color_grade" ||
               name == "depth_prepass" || name == "shadow_keep") {
        config_.set_bool("display." + std::string(name), value != 0);
    } else if (name == "render_scale") {
        config_.set_int("display.render_scale", std::clamp(value, render::kMinRenderScalePercent, 100));
        scale_edit_.changed();
        save_config_soon();
        return true;
    } else if (name == "frame_gen") {
        config_.set_bool("display.frame_gen", value != 0);
    } else if (name == "upscale_quality") {
        // A preset sets the render scale; Custom (or anything else) leaves it to the slider.
        const int percent = render::upscale_quality_percent(static_cast<render::UpscaleQuality>(std::clamp(value, 0, 5)));
        if (percent == 0) return true;
        scale_edit_.cancel();
        config_.set_int("display.render_scale", percent);
    } else if (name == "upscaler") {
        // Taken at start-up, as display.msaa: the temporal upscaler draws with one sample. Off's full size and no
        // frame generation apply at once (apply_scene_options), and so does Fast (-1 -> "fast").
        config_.set("display.upscaler",
                    render::upscaler_choice_name(value, upscaler_providers()));
    } else if (name == "zone_light") {
        const render::ZoneLightRate rate = render::zone_light_from_choice(value);
        config_.set("display.zone_light", std::string(render::zone_light_rate_name(rate)));
    } else if (name == "actor_lamps") {
        const render::ActorLampLight mode = render::actor_lamp_from_choice(value);
        config_.set("display.actor_lamps", std::string(render::actor_lamp_light_name(mode)));
    } else if (name == "light_shadows") {
        config_.set_int("display.light_shadows", std::clamp(value, 0, static_cast<int>(render::kMaxPointShadows)));
    } else if (name == "shadows") {
        config_.set("display.shadows", std::to_string(kShadowSizes[std::clamp(value, 0, 3)]));
    } else if (name == "msaa") {
        // The sample count is taken at start-up: the renderers' pipelines are built for it. SMAA's preset applies at
        // once, through apply_scene_options below.
        const AntiAliasingSetting setting = anti_aliasing_setting(value, saved_smaa_preset());
        config_.set("display.msaa", std::to_string(setting.msaa_samples));
        config_.set("display.smaa", std::string(render::smaa_preset_name(setting.smaa)));
    } else if (name == "tonemap") {
        config_.set("display.tonemap", kTonemaps[std::clamp(value, 0, 3)]);
    } else {
        return false;
    }
    save_config_soon();
    apply_scene_options();
    return true;
}

void ClientApp::lighting_command(std::string_view args) {
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    std::string a(args);
    for (char& c : a) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (a.empty()) {
        // Without a mode: modern and a classic one in turn, as before the smooth classic.
        lighting_mode_ = lighting_mode_ == render::LightingMode::Modern ? render::LightingMode::Classic
                                                                        : render::LightingMode::Modern;
    } else if (auto mode = render::parse_lighting_mode(a)) {
        lighting_mode_ = *mode;
    } else {
        if (conn_) conn_->ui_message("Usage: /lighting [modern | smooth | classic]");
        return;
    }
    config_.set("display.lighting", std::string(render::lighting_mode_name(lighting_mode_)));
    config_.save(config_path_);
    apply_scene_options(); // the automatic tonemap follows the mode
    if (conn_)
        conn_->ui_message(lighting_mode_ == render::LightingMode::Modern
                              ? "Lighting: modern (per-pixel sun, sky and point lights)."
                          : lighting_mode_ == render::LightingMode::SmoothClassic
                              ? "Lighting: smooth classic (the original's light, worked out per pixel)."
                              : "Lighting: classic (the original's look).");
}

void ClientApp::update_local_animation() {
    for (const auto& offer : conn_->take_local_animation_offers()) {
        const auto* spawn = conn_->world().player();
        if (!spawn || offer.incarnation != spawn->incarnation) continue;
        const auto& cmd = offer.command;
        const auto* race = game::find_race_model(spawn->race, spawn->gender);
        const bool new_style = race && (race->flags & game::kNewStyleModel);
        const auto* spell = conn_->spell_table().get(cmd.spell_id);
        const std::uint8_t anim = spell ? spell->casting_anim
                                      : game::missile_launch_animation(cmd.skill, cmd.item_type, cmd.range,
                                                                       spawn->race, spawn->class_id,
                                                                       motion_body_wet_, new_style);
        std::uint32_t clip_ms = 0;
        if (anim != 0xfe && anim != 0x4f) {
            conn_->play_animation(spawn->id, anim);
            const DrawnActors* actors = drawn_actors();
            if (cmd.range && actors) {
                if (const auto model = actors->choose_model(*spawn).model) {
                    const auto code = game::action_clip(
                        anim, [&](std::string_view c) { return model->clip(c) != nullptr; }, new_style && model->eqg,
                        {spawn->player_state, 0, spawn->weapon_animation_columns[0], spawn->mount_id != 0});
                    if (const auto* clip = model->clip(code)) clip_ms = assets::clip_length_ms(*clip);
                }
            }
        }
        conn_->answer_local_animation(offer, game::missile_launch_delay(clip_ms, cmd.range));
    }
}

void ClientApp::update_missiles() {
    missile_particle_cues_.clear();
    if (!conn_) return;
    const std::uint32_t now = net::GameConnection::eq_time();
    const auto& world = conn_->world();
    for (game::MissilePacket& p : conn_->take_missiles()) {
        // The constructor: with the source spawn, Send_OP_Animation_0058f540 plays its attack animation and
        // the launch waits for 70 % of it (PlayerClient::CalcAnimLength).
        std::uint32_t delay = 0;
        if (auto it = world.spawns.find(p.source_id); it != world.spawns.end()) {
            const game::Spawn& s = it->second;
            // PlayAttackAnimation reads the source's class and BodyWet (+0xa2: the player's own, other spawns' as
            // WorldState::smooth probes them) and asks NpcManager_IsNewStyleModelRace.
            const auto* rm = game::find_race_model(s.race, s.gender);
            const bool new_style = rm && (rm->flags & game::kNewStyleModel);
            const std::uint8_t body_wet = s.id == world.player_id ? motion_body_wet_ : s.body_wet;
            std::uint8_t anim =
                game::missile_launch_animation(p.skill, p.item_type, p.range, s.race, static_cast<std::uint8_t>(game::rules_class(s.class_id)), body_wet, new_style);
            if (anim != 0xfe && anim != 0x4f) conn_->play_animation(s.id, anim);
            const assets::AnimationClip* anim_clip = nullptr;
            if (const DrawnActors* actors = drawn_actors()) {
                if (auto model = actors->choose_model(s).model) {
                    // CalcAnimLength: the clip's length (a new-style model's first variant).
                    std::string code = game::action_clip(
                        anim, [&](std::string_view c) { return model->clip(c) != nullptr; },
                        new_style && model->eqg, {s.player_state, 0, -1});
                    anim_clip = code.empty() ? nullptr : model->clip(code);
                }
            }
            delay = game::missile_launch_delay(anim_clip, p.range);
        }
        log::debug("missile {} from {} at {} ({} type {} range {}), launch in {} ms", p.model, p.source_id, p.target_id,
                   p.item_id, p.item_type, p.range, delay);
        missiles_.add(game::make_missile(p, now, delay));
        // A spell the server flies (item type 20): in the modern lighting its bolt follows the missile.
        if (spell_bolts_ && lighting_mode_ == render::LightingMode::Modern && p.item_type == 20)
            spell_bolts_->missile(missiles_.missiles().back().serial, p.source_id, p.target_id, bolt_clock());
    }
    if (missiles_.missiles().empty()) {
        if (world_objects_) world_objects_->set_missiles({});
        return;
    }
    game::MissileWorld mw;
    mw.zone_id = conn_->zone_id();
    mw.spell = [this](std::uint32_t id) { return conn_->spell_table().get(id); };
    mw.launch_point = [this](std::uint32_t id) -> std::optional<glm::vec3> {
        glm::vec3 point(0.0f);
        const DrawnActors* actors = drawn_actors();
        return actors && actors->name_position(id, point) ? std::optional(point) : std::nullopt;
    };
    mw.effect = [this](const game::Missile& m, int stage) {
        if (spell_particles_ && spell_effects_) missile_particle_cues_.emplace_back(MissileParticleEffect{m, stage});
    };
    mw.ended = [this](const game::Missile& m) {
        if (spell_particles_) missile_particle_cues_.emplace_back(m.serial);
    };
    mw.spell_hit = [this](const game::Missile& m) { conn_->spell_missile_hit(m); };
    if (spell_particles_)
        spell_particles_->set_missile_pose([this](std::uint32_t serial) -> std::optional<glm::mat4> {
            for (const auto& m : missiles_.missiles())
                if (m.serial == serial && m.has_actor && !m.done) {
                    constexpr float unit = 2.0f * std::numbers::pi_v<float> / 512.0f;
                    glm::mat4 t = glm::translate(glm::mat4(1), m.actor_position);
                    t = glm::rotate(t, m.heading * unit, glm::vec3(0, 0, 1));
                    t = glm::rotate(t, -m.tilt * unit, glm::vec3(0, 1, 0));
                    return glm::scale(t, glm::vec3(m.actor_scale));
                }
            return std::nullopt;
        });
    mw.spawn = [this, &world](std::uint32_t id) -> std::optional<game::MissileSpawn> {
        auto it = world.spawns.find(id);
        if (it == world.spawns.end()) return std::nullopt;
        const game::Spawn& s = it->second;
        game::MissileSpawn m;
        m.id = s.id;
        m.position = s.position;
        m.avatar_height = s.heights.avatar_height;
        m.height = s.heights.height;
        m.race = s.race;
        m.dead = s.stand_state == 0x78;
        m.speed_run = s.speed_run;
        m.is_npc = s.is_npc;
        m.rider_id = s.rider_id;
        m.has_actor = s.actor_made;
        if (s.physics_step_ms) {
            const auto epoch = static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(start_time_.time_since_epoch()).count());
            m.stepped_at = epoch + (*s.physics_step_ms - 1u);
        }
        return m;
    };
    mw.local_id = world.player_id;
    mw.spawns = [&world, spawn = mw.spawn] {
        std::vector<game::MissileSpawn> out;
        out.reserve(world.spawns.size());
        for (const auto& [id, s] : world.spawns)
            if (auto entry = spawn(id)) out.push_back(*entry);
        return out;
    };
    mw.visible = [this](const glm::vec3& from, const glm::vec3& to) {
        return !collision_ || collision_->line_of_sight(from, to);
    };
    mw.contact = [this, &world](const game::Missile& m, const game::MissileSpawn& target) {
        const auto* spell = conn_->spell_table().get(m.packet.spell);
        if (!m.area_contact || !spell || !spell->has_effect(76)) return;
        if (target.id == world.player_id) conn_->ui_message(conn_->strings().format(0x1a44, {}), 0, 0x108);
        else if (auto it = world.spawns.find(target.id); it != world.spawns.end())
            conn_->ui_message(conn_->strings().format(0x1a45, std::vector<std::string>{game::display_name(it->second.name)}), 0, 0x108);
    };
    mw.sweep = [this](const glm::vec3& from, const glm::vec3& to, float radius) {
        game::SphereSweep sweep = game::SphereSweep::make(from, to, radius);
        if (!sweep.valid()) return false;
        if (collision_) collision_->sweep_sphere(sweep);
        if (world_objects_) world_objects_->sweep_sphere(sweep);
        return sweep.collided;
    };
    mw.inside = [this](const glm::vec3& p) {
        if (!collision_ || !collision_->bounds()) return true;
        const auto& [lo, hi] = *collision_->bounds();
        return p.x >= lo.x && p.y >= lo.y && p.x <= hi.x && p.y <= hi.y;
    };
    // Stepped once per step of the game clock (core/step_clock.h), at the step's time on eq_time's clock: a missile
    // moves every other step (its 32 ms gate), as at 60 frames a second in the original. Per-frame mode: once now.
    if (!step_clock_.fixed()) {
        missiles_.update(now, mw);
    } else {
        for (const auto& st : frame_steps_) missiles_.update(step_eq_time(start_time_, st.ms), mw);
    }
    if (world_objects_) {
        // The missiles a spell bolt follows are not drawn as their models.
        const SpellBolts* bolts = spell_bolts_.get();
        world_objects_->set_missiles(missiles_.missiles(), [bolts](std::uint32_t serial) {
            return bolts && bolts->follows(serial);
        });
    }
}

void ClientApp::apply_missile_particle_cues() {
    if (spell_particles_ && conn_) {
        for (const auto& cue : missile_particle_cues_) {
            if (const auto* effect = std::get_if<MissileParticleEffect>(&cue))
                spell_particles_->missile_effect(*conn_, effect->missile, effect->stage, actor_renderer_.get());
            else
                spell_particles_->end_missile(std::get<std::uint32_t>(cue));
        }
    }
    missile_particle_cues_.clear();
}


void ClientApp::update_flora_pushers(bool in_game) {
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
    const auto take = std::min(near.size(), render::kMaxFloraPushers);
    const auto nearer = [](const auto& a, const auto& b) { return a.first < b.first; };
    std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(take), near.end(), nearer);
    flora_pushers_.clear();
    for (std::size_t i = 0; i < take; ++i) flora_pushers_.push_back(near[i].second);
}

void ClientApp::write_world_marks(render::SceneLighting& lighting) {
    world_detail_.track(0, feet_, 6.0f);
    for (const auto& [id, s] : conn_->world().spawns) {
        const auto p = s.display_valid ? s.display_position : s.position;
        if (id == conn_->world().player_id || s.is_corpse || id == conn_->standing_on() ||
            glm::distance(p, camera_.position) > 65.0f) continue;
        world_detail_.track(id, p - glm::vec3(0, 0, s.heights.avatar_height), s.size);
    }
    world_detail_.write_marks(lighting);
}

void ClientApp::update_flora_cover() {
    if (!flora_renderer_ && !portable_flora_) return;
    auto regrow = [&](glm::vec2 lo, glm::vec2 hi) {
        if (portable_flora_) portable_flora_->regrow(lo, hi);
        else flora_renderer_->regrow(lo, hi);
    };
    // The doors and objects that came, went or moved: the grass round them grows again.
    if (world_objects_)
        for (const auto& [lo, hi] : world_objects_->take_flora_changes()) regrow(lo, hi);
    // The campfire spawns (race 567) standing now, by their feet; they do not move, so a list that differs from the
    // last frame's means one came or went.
    std::vector<assets::CoverDisc>& fires = flora_campfires_now_; // capacity kept
    fires.clear();
    if (conn_)
        for (const auto& [id, s] : conn_->world().spawns)
            if (s.race == game::Race::Campfire)
                fires.push_back(
                    assets::campfire_cover(s.position - glm::vec3(0.0f, 0.0f, s.heights.avatar_height), s.size));
    if (fires == flora_campfires_) return;
    const auto regrow_missing = [&](const std::vector<assets::CoverDisc>& from,
                                    const std::vector<assets::CoverDisc>& in) {
        for (const auto& d : from)
            if (std::find(in.begin(), in.end(), d) == in.end())
                regrow(glm::vec2(d.feet) - d.radius, glm::vec2(d.feet) + d.radius);
    };
    regrow_missing(flora_campfires_, fires); // gone
    regrow_missing(fires, flora_campfires_); // came
    std::swap(flora_campfires_, fires);
}

std::function<bool(const glm::vec3&)> ClientApp::flora_cover(glm::vec2 lo, glm::vec2 hi) const {
    // Called as a tile grows (FloraRenderer::draw, maybe on a recording thread): the test copies what it needs.
    std::function<bool(const glm::vec3&)> objects = world_objects_ ? world_objects_->flora_cover(lo, hi) : nullptr;
    std::vector<assets::CoverDisc> fires;
    for (const auto& d : flora_campfires_)
        if (d.feet.x + d.radius >= lo.x && d.feet.y + d.radius >= lo.y && d.feet.x - d.radius <= hi.x &&
            d.feet.y - d.radius <= hi.y)
            fires.push_back(d);
    if (fires.empty()) return objects;
    return [test = std::move(objects), discs = std::move(fires)](const glm::vec3& at) {
        for (const auto& d : discs)
            if (d.covers(at)) return true;
        return test && test(at);
    };
}

} // namespace hailstone::app::client_internal
