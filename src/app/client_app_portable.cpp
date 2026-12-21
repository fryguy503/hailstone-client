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
        ui_.end_frame_without_render();
        return;
    }
    if (automation_) automation_->world_unavailable();
    const auto width = static_cast<int>(size.width), height = static_cast<int>(size.height);
    if (in_game || pre_game) {
        const auto projection = render::scene_projection(camera_, width, height, far_plane);
        const auto vp = projection * camera_.view();
        if (show_sky && portable_sky_)
            portable_sky_->append(draws, projection, camera_.view(), sky_hour, seconds, weather_look_.storm);
        if (portable_zone_) portable_zone_->append(draws, vp, camera_.position, static_cast<std::uint64_t>(seconds * 1000.0));
        if (world_objects_) world_objects_->append(draws, vp, camera_.position, seconds);
        update_market_hidden(in_game);
        if (portable_actors_ && (in_game || pre_game_world_)) {
            const auto& world = pre_game ? *pre_game_world_ : conn_->world();
            portable_actors_->set_actor_clip(game::actor_clip_distance(actor_clip_plane_, far_plane));
            portable_actors_->set_hidden_spawns(&market_hidden_);
            portable_actors_->append(draws, vp, camera_.position, world,
                                     pre_game ? pre_game_hidden_id() : hidden_spawn(), seconds);
        }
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
    }
    if (draw_hud && in_game && ui_.visible()) draw_nameplate_personal(ui_host_);
    ui_.render(draws);
    if (draw_hud && lua_ui_ && ui_.visible()) lua_ui_->after_render();
    perf_ui_.mark(FramePhase::Record);
    const auto background = input.view.fog_color;
    const float clear[4]{background.x, background.y, background.z, 1.0f};
    const float black[4]{0.0f, 0.0f, 0.0f, 1.0f};
    const auto outcome = display_.present(draws, (in_game || pre_game) ? clear : black);
    perf_ui_.set_outcome(outcome);
    perf_ui_.mark(FramePhase::Present);
    settle_frame_.scene = in_game && outcome.presented;
    update_zone_settle();
}

} // namespace hailstone::app::client_internal
