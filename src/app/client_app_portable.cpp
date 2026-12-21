// Scene submission through the renderer module API.
#include "app/client_app_internal.h"

namespace hailstone::app::client_internal {

void ClientApp::draw_portable(const SceneFrame& input, bool draw_hud) {
    const bool in_game = input.in_game, pre_game = input.pre_game;
    const float dt = input.dt, sky_hour = input.sky_hour, far_plane = input.view.far_plane;
    const double seconds = input.seconds;
    const bool show_sky = input.show_sky;
    if (portable_zone_) portable_zone_->set_scene_light(input.light);
    auto& draws = portable_draws_;
    draws.clear();
    const auto size = display_.swapchain_extent();
    if (!size.width || !size.height) {
        update_scene_particles(dt, in_game, pre_game, camera_.position);
        ui_.end_frame_without_render();
        return;
    }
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
        if (in_game && input.modern && input.outdoor && horizon_hills_ && portable_horizon_ &&
            !assets::is_water_type(camera_region_))
            portable_horizon_->append(draws, vp, camera_.position, input.haze.length, weather_look_.storm);
        const auto instances = draws.size();
        if (input.modern && grass_ && portable_foliage_) {
            update_flora_cover();
            portable_foliage_->set_reach(flora_reach_);
            portable_foliage_->set_density(static_cast<float>(grass_density_) / 100.0f);
            portable_foliage_->append(draws, vp, camera_.position);
        }
        if (world_objects_) world_objects_->append(draws, vp, camera_.position, seconds, input.modern);
        moving_fires_.clear();
        if (input.modern && world_objects_) world_objects_->prepared_fires(moving_fires_);
        update_market_hidden(in_game);
        if (portable_actors_ && (in_game || pre_game_world_)) {
            const auto& world = pre_game ? *pre_game_world_ : conn_->world();
            portable_actors_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, far_plane));
            portable_actors_->set_hidden_spawns(&market_hidden_);
            portable_actors_->append(draws, vp, camera_.position, world,
                                     pre_game ? pre_game_hidden_id() : hidden_spawn(), seconds, input.modern);
        }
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
            const auto grade = render::color_grade(sky, input.outdoor, render::linear_color(input.view.fog_color),
                                                    weather_look_.storm);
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
            passes = portable_effects_.compose(draws, *portable_zone_, instances, camera_, projection, width, height, seconds,
                                               display_.scene_options(), lighting, grade, sky, weather_look_.storm);
        }
    }
    if (draw_hud && in_game && ui_.visible()) draw_nameplate_personal(ui_host_);
    ui_.render(draws);
    if (draw_hud && lua_ui_ && ui_.visible()) lua_ui_->after_render();
    perf_ui_.mark(FramePhase::Record);
    const auto background = input.view.fog_color;
    const float clear[4]{background.x, background.y, background.z, 1.0f};
    const float black[4]{0.0f, 0.0f, 0.0f, 1.0f};
    const auto outcome = display_.present(draws, (in_game || pre_game) ? clear : black, passes);
    perf_ui_.set_outcome(outcome);
    perf_ui_.mark(FramePhase::Present);
    settle_frame_.scene = in_game && outcome.presented;
    update_zone_settle();
}

} // namespace hailstone::app::client_internal
