// Scene submission through the renderer module API.
#include "app/client_app_internal.h"
#include "render/horizon.h"

namespace hailstone::app::client_internal {

void ClientApp::draw_portable(const SceneFrame& input, render::FrameTarget& target) {
    const bool in_game = input.in_game, pre_game = input.pre_game;
    const float dt = input.dt, sky_hour = input.sky_hour, far_plane = input.view.far_plane;
    const double seconds = input.seconds;
    const bool show_sky = input.show_sky;
    if (portable_zone_) portable_zone_->set_scene_light(input.light);
    auto& draws = *target.draws;
    target.rings = nullptr;
    target.flora = nullptr;
    const auto size = target.size;
    // The level effects' cues are played by update_level_effects, on the actor emitters; without them, let them go.
    if (in_game && conn_ && !actor_emitters_) conn_->take_level_effect_cues();
    if (in_game) update_precipitation(dt, sky_hour);
    if (automation_) automation_->world_unavailable();
    const auto width = static_cast<int>(size.width), height = static_cast<int>(size.height);
    const render::rhi::Effects* passes = nullptr;
    if (in_game || pre_game) {
        const auto projection = render::scene_projection(camera_, width, height, far_plane);
        const auto vp = projection * camera_.view();
        if (show_sky && portable_sky_)
            portable_sky_->append(draws, projection, camera_.view(), sky_hour, seconds, weather_look_.storm,
                                  input.modern);
        if (portable_zone_)
            portable_zone_->append(draws, vp, camera_.position, static_cast<std::uint64_t>(seconds * 1000.0),
                                   input.modern ? render::ScenePass::Lit : render::ScenePass::Classic);
        const render::HorizonSkyline* skyline = nullptr;
        glm::vec4 ring_haze(0.0f); // the modern lighting's (Vulkan's draw_target_ring reads frame_lighting_'s)
        render::SceneLighting flora_lighting{}; // the modern lighting's, for the flora's shaders
        const bool distant = in_game && input.modern && input.outdoor && horizon_hills_ && portable_horizon_;
        if (distant && !assets::is_water_type(camera_region_)) {
            portable_horizon_->append(draws, vp, camera_.position, input.haze.length, weather_look_.storm);
            skyline = portable_horizon_->skyline();
        }
        const auto instances = draws.size();
        if (grass_ && portable_flora_) {
            // The flora (render/portable_flora.h): the Vulkan renderer's plants and shaders, drawn by the module after
            // the opaque characters (below).
            update_flora_cover();
            portable_flora_->set_reach(flora_reach_);
            portable_flora_->set_density(static_cast<float>(grass_density_) / 100.0f);
            portable_flora_->set_distant(distant);
        }
        if (world_objects_) world_objects_->append(draws, vp, camera_.position, seconds, input.modern);
        moving_fires_.clear();
        if (input.modern && world_objects_) world_objects_->prepared_fires(moving_fires_);
        update_market_hidden(in_game);
        // Where the characters begin and their first blended part: the target rings' depth copy and their place.
        const auto actors_begin = draws.size();
        if (portable_actors_ && (in_game || pre_game_world_)) {
            const auto& world = pre_game ? *pre_game_world_ : conn_->world();
            portable_actors_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, far_plane));
            portable_actors_->set_hidden_spawns(&market_hidden_);
            portable_actors_->set_camera_view(camera_.view());
            portable_actors_->append(draws, vp, camera_.position, world,
                                     pre_game ? pre_game_hidden_id() : hidden_spawn(), seconds, input.modern);
        }
        auto actors_blended = actors_begin;
        while (actors_blended < draws.size() && (draws[actors_blended].blend == render::rhi::Blend::Opaque ||
                                                  draws[actors_blended].blend == render::rhi::Blend::Cutout))
            ++actors_blended;
        emitter_view_proj_ = vp; // the actors' effects: whether each is in view
        update_scene_particles(dt, in_game, pre_game, camera_.position);
        if (zone_particles_) zone_particles_->append(draws, vp, camera_.view(), input.modern);
        if (in_game && switch_particles_) switch_particles_->append(draws, vp, camera_.view(), input.modern);
        if (input.modern && portable_fire_) {
            const auto& sources = environment_particle_density_ > 0.0f ? zone_fires_ : zone_mesh_fires_;
            std::span<const render::FireSource> fires = sources;
            if (!moving_fires_.empty()) {
                frame_fires_.assign(sources.begin(), sources.end());
                for (const auto& fire : moving_fires_) render::add_fire_sources(fire, frame_fires_);
                fires = frame_fires_;
            }
            portable_fire_->append_fires(draws, vp, camera_.position, fires, std::min(far_plane, 1500.0f));
        }
        if (input.modern && in_game && spell_bolts_) spell_bolts_->append(draws, vp, camera_.position);
        // The actors' own emitters and their items' glows (an M2 item's fire), placed on the bones just drawn.
        if (actor_emitters_) actor_emitters_->append(draws, vp, camera_.view(), input.modern);
        if (actor_glows_) actor_glows_->append(draws, vp, camera_.view(), input.modern);
        if (in_game && spell_particles_) spell_particles_->append(draws, vp, camera_.view(), input.modern);
        if (in_game) {
            const auto proj = camera_.projection(width, height, far_plane);
            if (portable_weather_ && !weather_.particles().active().empty()) {
                const float pixel = 2.0f / (static_cast<float>(width) * proj[0][0]);
                portable_weather_->append(draws, vp, camera_.position, camera_.forward(), pixel, weather_.particles(),
                                          1.0f + weather_look_.flash, lighting_mode_ == render::LightingMode::Modern
                                              ? render::kModernPrecipitation : render::kClassicPrecipitation);
            }
            const auto view_proj = proj * camera_.view();
            if (ui_.visible()) {
                if (nav_ && nav_->overlay())
                    nav_->draw_overlay(ui_.world_draw_list(), view_proj,
                                       glm::vec4(view_area_.x, view_area_.y, view_area_.w, view_area_.h));
                draw_nameplates({}, view_proj, view_proj, size, far_plane, dt, seconds);
                if (!chat_bubbles_.empty()) draw_chat_bubbles(view_proj, input.now);
                draw_text_overlay();
                draw_resume_banner();
            }
            set_pick_camera(width, height, proj, iso_reveal());
        }
        if (input.modern && portable_zone_) {
            const float ambient = static_cast<float>(ambient_light_) / 100.0f;
            auto sky = render::daylight(sky_hour, input.outdoor, moon_phase_, blood_moon_, ambient,
                                        static_cast<float>(baked_lamp_light_) / 100.0f);
            const auto fog = render::linear_color(input.view.fog_color);
            auto grade = render::color_grade(sky, input.outdoor, fog, weather_look_.storm);
            render::apply_storm(sky, weather_look_.storm);
            auto scene_light = input.light;
            scene_light.special_ambient *= ambient;
            auto lighting = scene_lighting(scene_light, sky);
            if (in_game && assets::is_water_type(camera_region_))
                render::set_underwater(lighting, camera_.position, render::underwater_color(sky));
            else
                render::set_haze_linear(lighting, camera_.position, input.haze.length,
                    render::lightning_haze(input.haze.color * input.haze_scale, weather_look_.flash, weather_look_.storm));
            render::set_weather(lighting, weather_look_);
            ring_haze = lighting.haze;
            const auto& options = display_.scene_options();
            if (options.quality.world_light && options.color_grade) {
                auto probe_at = camera_.position;
                if (in_game) probe_at = feet_ + glm::vec3(0, 0, floor_offset_ + 3.0f);
                else if (pre_game_world_) {
                    const auto it = pre_game_world_->spawns.find(kModelPlayerId);
                    if (it != pre_game_world_->spawns.end()) probe_at = it->second.position + glm::vec3(0, 0, 3);
                }
                lighting.probe = probe_blend_.update(ambient_probe_.sample(probe_at), dt);
                world_detail_.update(lighting, ambient_probe_, camera_.position, options.quality, input.outdoor, dt);
                const auto mood = world_detail_.grade(glm::vec4(grade.tint, grade.saturation), fog);
                grade = {glm::vec3(mood), mood.w};
            }
            flora_lighting = lighting;
            render::PortableSkyFrame atmosphere;
            if (show_sky && portable_sky_ && !(zone_ && render::horizon_open_below(zone_->name))) {
                atmosphere = {portable_sky_->sky_index(), volumetric_clouds_, sky_hour,
                              opts_.aurora >= 0.0f ? opts_.aurora : sky_clock_.aurora(seconds),
                              weather_look_.flash, far_plane, input.haze.length, skyline};
                sky = render::daylight(sky_hour, true, moon_phase_, blood_moon_);
                render::apply_storm(sky, weather_look_.storm);
            }
            atmosphere.far_plane = far_plane;
            atmosphere.shafts = input.outdoor && show_sky;
            passes = portable_effects_.compose(draws, *portable_zone_, instances, camera_, projection, width, height, seconds,
                                               display_.scene_options(), lighting, grade, sky, weather_look_.storm,
                                               atmosphere);
        }
        // The module draws the rings as Vulkan does (render/target_ring.h). Modern lighting moved the draws: every
        // solid one first, so the rings go after them all, as Vulkan's go before its translucent pass.
        std::uint32_t world_end = static_cast<std::uint32_t>(actors_begin);
        std::uint32_t draw_at = static_cast<std::uint32_t>(actors_blended);
        if (passes) {
            draw_at = portable_effects_.blended_begin();
            world_end = std::min(portable_effects_.composed_index(actors_begin), draw_at);
        }
        target.rings = portable_target_rings(in_game, vp, far_plane, ring_haze, seconds, world_end, draw_at);
        if (grass_ && portable_flora_) {
            // The flora's lighting block as the Vulkan frame fills it (client_app_vulkan.cpp): the modern lighting
            // with its wind, clock, shadows and marks; in the classic lighting the scene's one light.
            if (input.modern) {
                flora_lighting.wind = render::wind_at(seconds, weather_look_.storm);
                render::set_screen(flora_lighting, camera_.near_plane, far_plane, size.width, size.height, seconds);
                portable_effects_.atlas_shadows(flora_lighting);
                if (in_game && display_.scene_options().quality.world_fx) write_world_marks(flora_lighting);
            } else {
                const float ambient = static_cast<float>(ambient_light_) / 100.0f;
                auto scene_light = input.light;
                scene_light.special_ambient *= ambient;
                flora_lighting = scene_lighting(scene_light, render::daylight(sky_hour, input.outdoor, moon_phase_,
                                                                              blood_moon_, ambient));
                flora_lighting.camera = glm::vec4(camera_.position, 1.0f);
            }
            const game::IsoReveal reveal = iso_reveal();
            flora_lighting.reveal_origin = reveal.origin;
            flora_lighting.reveal_axis = reveal.axis;
            flora_lighting.reveal_shape = reveal.shape;
            flora_lighting.reveal_roof = reveal.roof;
            update_flora_pushers(in_game);
            portable_flora_->set_pushers(flora_pushers_);
            const bool materials = input.modern && display_.scene_options().quality.materials;
            target.flora = portable_flora_->build(vp, camera_.position, seconds, flora_lighting, input.modern, materials);
            portable_flora_->set_draw_at(draw_at); // with the rings: after the opaque characters
        }
    }
    target.effects = passes;
    if (in_game || pre_game) {
        const auto color = input.view.fog_color;
        target.clear[0] = color.x;
        target.clear[1] = color.y;
        target.clear[2] = color.z;
    }
}

} // namespace hailstone::app::client_internal
