// ClientApp: the login screen's 3D scene (characters behind the Modern pack's login card).
//
// The scene is character select's scene with the picked saved character, prepared on its threads (LoginScenePrep and
// ZoneAhead) and made into GPU objects on this thread. LoginSceneGate decides when it is wanted, loaded and shown;
// the option, the picked character's saved look, the script's free area and the graphics device are its inputs. A
// failed load leaves the login picture and is not tried again for that server and scene.

#include "app/client_app_internal.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <numbers>
#include <stdexcept>

#include "app/character_look_model.h"
#include "app/login_launch.h"
#include "core/frame_sections.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/server_profile.h"
#include "game/appearance.h"
#include "game/char_select_camera.h"
#include "game/login_scene_camera.h"
#include "render/actor_draw.h"
#include "render/actor_packs.h"
#include "render/fx_geometry.h"

namespace hailstone::app::client_internal {

namespace {

constexpr float kCollisionProbe = 1000.0f;
// The login cover's colours: an even, nearly black picture (#07090d), and its dimmed "Loading..." text.
constexpr int kCoverRed = 7, kCoverGreen = 9, kCoverBlue = 13;
constexpr int kLoadingRed = 139, kLoadingGreen = 147, kLoadingBlue = 163;

const char* login_cover_end_text(LoginCoverEnd why) {
    switch (why) {
    case LoginCoverEnd::NotWanted: return "not a normal start";
    case LoginCoverEnd::NoRoom: return "no room for the scene";
    case LoginCoverEnd::SceneShown: return "scene ready";
    case LoginCoverEnd::SceneFailed: return "scene failed";
    case LoginCoverEnd::DeviceLost: return "device lost";
    case LoginCoverEnd::Skipped: return "skipped";
    case LoginCoverEnd::Timeout: return "timeout";
    case LoginCoverEnd::LeftLogin: return "left the login screen";
    case LoginCoverEnd::None: break;
    }
    return "shown";
}

std::string row_key(const SavedCharacter& character, std::string_view look) {
    return character.name + "/" + std::to_string(character.level) + "/" + std::string(look);
}

} // namespace

void ClientApp::drop_login_scene() {
    const bool was_shown = login_scene_shown_;
    login_scene_shown_ = false;
    login_view_.scene = false;
    login_view_.scene_note = false;
    login_view_.scene_side = false;
    login_scene_preparing_ = false;
    login_scene_zone_pending_ = false;
    login_scene_prep_pending_ = false;
    login_scene_zones_.clear();
    login_scene_zone_ = 0;
    login_scene_overlay_.reset();
    if (login_scene_zone_ahead_) {
        zone_ahead_.drop("the login screen scene was dropped");
        login_scene_zone_ahead_ = false;
    }
    login_scene_prep_.drop();
    if (login_scene_loaded_ || login_scene_load_ != LoginSceneLoad::None) {
        login_scene_loading_ = true; // the login music stays: unload_zone does not cut it for this scene
        unload_zone();
        login_scene_loaded_ = false;
        login_scene_load_ = LoginSceneLoad::None;
    }
    login_scene_loading_ = false;
    login_scene_heights_.reset();
    login_scene_dressed_.clear();
    login_scene_reach_.reset();
    login_scene_reach_key_.clear();
    login_scene_reach_model_.reset();
    login_scene_gate_.gone();
    login_scene_early_job_ = false;
    login_startup_.early_prepared = false;
    login_scene_failed_ = false;
    if (was_shown) {
        update_screen_picture();
        redraw_screen_picture_ = true;
    }
}

void ClientApp::prepare_login_scene(const LoginSceneWish& wish) {
    if (login_scene_early_job_ && login_early_job_matches(login_startup_, wish, login_scene_look_text_)) {
        // The preparation started before the window is already running (and has its zones, overlay and look).
        login_scene_early_job_ = false;
        login_startup_.early_prepared = false;
        login_scene_failed_ = false;
        login_scene_preparing_ = true;
        return;
    }
    login_scene_early_job_ = false;
    login_startup_.early_prepared = false;
    login_scene_zones_ = pre_game_scene_zones();
    login_scene_zone_ = 0;
    login_scene_zone_pending_ = false; // once the server's files are there (take_login_scene_files)
    login_scene_zone_ahead_ = false;
    login_scene_overlay_.reset();
    if (!wish.server.empty()) login_scene_overlay_ = profile_assets_dir(wish.server, login_view_.servers_dir);
    login_scene_prep_pending_ = wish.has_look && login_scene_look_.has_value();
    login_scene_preparing_ = true;
    login_scene_failed_ = false;
    login_scene_prep_.drop(); // a device loss during an earlier preparation leaves its job behind
    advance_login_scene_prepare();
}

LoginSceneRequest ClientApp::login_scene_request() const {
    return login_scene_request_for(game_, login_scene_overlay_, login_scene_zones_, login_scene_look_, config_,
                                   world_objects_ && !world_objects_->has_object_index(),
                                   characters_.loaded() ? &characters_ : nullptr);
}

void ClientApp::take_login_scene_files(LoginSceneFiles files) {
    // The picked server's files, as apply_server_profile sets them: rules, links and overlay only, no profile, music
    // or UI art. What was read from another server's files goes, so the scene and models read this server's.
    if (files.changed) {
        game_.take_overlay(files.game);
        asset_only_ = std::move(files.only);
        models_ahead_.stop();
        characters_.clear();
        actor_kept_.reset();
        if (world_objects_) world_objects_->reset_game_files();
    }
    overlay_loaded_ = overlay_loaded_ || files.any;
    login_scene_zone_pending_ = !login_scene_zones_.empty();
}

void ClientApp::advance_login_scene_prepare() {
    if (!login_scene_preparing_) return;
    for (;;) {
        if (login_scene_prep_pending_ && !login_scene_prep_.started()) {
            try {
                if (login_scene_look_ && login_scene_prep_.start(login_scene_request()))
                    login_scene_prep_pending_ = false;
            } catch (const std::exception& e) {
                log::warn("login scene: preparation: {}", e.what());
                login_scene_prep_pending_ = false;
                login_scene_failed_ = true;
                if (login_scene_zone_ahead_) {
                    zone_ahead_.drop("the login scene could not start");
                    login_scene_zone_ahead_ = false;
                }
                login_scene_prep_.drop();
                login_scene_preparing_ = false;
                login_scene_zone_pending_ = false;
                login_scene_gate_.gone();
                return;
            }
        }
        if (auto files = login_scene_prep_.take_files()) take_login_scene_files(std::move(*files));
        if (login_scene_zone_pending_) {
            if (login_scene_zone_ < login_scene_zones_.size()) {
                try {
                    if (zone_ahead_.start(zone_inputs(login_scene_zones_[login_scene_zone_]), game_,
                                          display_.portable() ? nullptr : choice_.scene().services().prepare_zone,
                                          workers_.get())) {
                        login_scene_zone_ahead_ = true;
                        login_scene_zone_pending_ = false;
                    }
                } catch (const std::exception& e) {
                    log::warn("login scene: zone ahead: {}", e.what());
                    if (login_scene_zone_ + 1 < login_scene_zones_.size()) {
                        ++login_scene_zone_;
                        continue;
                    }
                    login_scene_failed_ = true;
                    login_scene_zone_pending_ = false;
                    login_scene_preparing_ = false;
                    if (login_scene_zone_ahead_) {
                        zone_ahead_.drop("the login scene could not start");
                        login_scene_zone_ahead_ = false;
                    }
                    login_scene_prep_.drop();
                    login_scene_prep_pending_ = false;
                    login_scene_gate_.gone();
                    return;
                }
            } else {
                login_scene_zone_pending_ = false;
            }
        }
        // A candidate that finished with an error makes room for the next one on the thread. The character
        // preparation stays; only the last failed candidate goes on to Load (which reports the failure).
        if (login_scene_zone_ahead_ && zone_ahead_.failed() && login_scene_zone_ + 1 < login_scene_zones_.size()) {
            ++login_scene_zone_;
            login_scene_zone_pending_ = true;
            login_scene_zone_ahead_ = false;
            continue;
        }
        break;
    }
}

void ClientApp::load_login_scene() {
    login_scene_preparing_ = false;
    login_scene_zone_pending_ = false;
    login_scene_prep_pending_ = false;
    login_scene_loading_ = true;
    login_scene_load_ = LoginSceneLoad::Zone;
    login_scene_load_ms_ = login_scene_load_worst_ms_ = 0.0f;
}

// The load's next part, one a frame: the login card goes on being drawn over the picture in between. Whatever ends the
// scene meanwhile (drop_login_scene, a lost device) finds it as far as it is.
void ClientApp::step_login_scene_load(const LoginSceneWish& wish) {
    if (login_scene_load_ == LoginSceneLoad::None || display_.device_lost()) return; // rebuild_device ends it
    core::frame_sections::Lap lap;
    const auto began = Clock::now();
    const auto built = [](bool ok) {
        if (!ok) throw std::runtime_error("the device was lost");
    };
    try {
        switch (login_scene_load_) {
        case LoginSceneLoad::None: return;
        case LoginSceneLoad::Zone: {
            LoginScenePrep::Result prepared = login_scene_prep_.take();
            if (!prepared.heights) throw std::runtime_error("no height tables");
            login_scene_heights_ = std::move(prepared.heights);
            if (prepared.characters) characters_ = std::move(*prepared.characters);
            if (prepared.objects && world_objects_) world_objects_->set_object_index(std::move(*prepared.objects));
            if (!characters_.loaded()) throw std::runtime_error("the character archives did not load");
            for (; login_scene_zone_ < login_scene_zones_.size(); ++login_scene_zone_) {
                const auto& scene = login_scene_zones_[login_scene_zone_];
                log::info("login scene: loading ({})", scene);
                built(load_zone_scenery(scene, false)); // takes zone_ahead_'s candidate
                if (zone_) break;
            }
            login_scene_zone_ahead_ = zone_ahead_.started(); // still there if the load left before taking it
            if (!zone_) throw std::runtime_error("no scene loaded");
            login_scene_load_ = LoginSceneLoad::Actors;
            lap.mark("login scene: zone");
            break;
        }
        case LoginSceneLoad::Actors:
            built(load_zone_actors(login_scene_zones_[login_scene_zone_]));
            login_scene_load_ = LoginSceneLoad::Look;
            lap.mark("login scene: actors");
            break;
        case LoginSceneLoad::Look:
            built(set_pre_game_look());
            login_scene_load_ = LoginSceneLoad::Character;
            lap.mark("login scene: sky");
            break;
        case LoginSceneLoad::Character: {
            make_pre_game_world(std::exchange(login_scene_heights_, nullptr));
            // The row may be another by now, or one with no look yet: that one is dressed once it has one.
            if (wish.picked && login_scene_look_) {
                const auto quick = ui::quick_characters(login_view_);
                dress_login_scene(quick[static_cast<std::size_t>(login_view_.quick_selected)].character);
                if (!login_scene_model()) throw std::runtime_error("the character model did not load");
            }
            login_scene_loading_ = false;
            login_scene_load_ = LoginSceneLoad::None;
            login_scene_gate_.loaded(true);
            login_scene_loaded_ = true;
            lap.mark("login scene: character");
            break;
        }
        }
    } catch (const std::exception& e) {
        if (display_.device_lost()) {
            // rebuild_device tells the gate (while_loading), which keeps this server failed, and lets go of the rest.
            log::warn("login scene: the device was lost while loading: {}", e.what());
            return;
        }
        log::warn("login scene: {}", e.what());
        login_scene_gate_.loaded(false); // before the drop, which turns the gate off
        drop_login_scene();
        login_scene_failed_ = true; // after the drop, which resets it: the login cover ends on this at once
        return;
    }
    const float ms = std::chrono::duration<float, std::milli>(Clock::now() - began).count();
    login_scene_load_ms_ += ms;
    login_scene_load_worst_ms_ = std::max(login_scene_load_worst_ms_, ms);
    if (login_scene_loaded_)
        log::info("login scene: {:.0f} ms on the main thread, {:.0f} ms of them in one frame at most",
                  login_scene_load_ms_, login_scene_load_worst_ms_);
}

void ClientApp::dress_login_scene(const SavedCharacter& character) {
    const std::string key = row_key(character, login_scene_look_text_);
    if (key == login_scene_dressed_) return;
    dress_model_player(*model_player(), *login_scene_look_, character.name, character.level);
    login_scene_dressed_ = key;
    switch_model_player();
}

std::shared_ptr<const assets::CharacterModel> ClientApp::login_scene_model() {
    game::Spawn* m = model_player();
    if (!m) return nullptr;
    if (actor_renderer_) return actor_renderer_->choose_model(*m).model;
    if (portable_actors_) return portable_actors_->inspect(*m).model;
    return nullptr;
}

void ClientApp::collect_login_scene_obstacles() {
    login_scene_obstacles_.clear();
    if (zone_particles_) login_scene_obstacles_ = zone_particles_->obstacles();
    for (const auto& fire : zone_mesh_fires_) {
        const float radius = 0.5f * std::max(fire.width, fire.height);
        if (!std::isfinite(fire.base.x) || !std::isfinite(fire.base.y) || !std::isfinite(fire.base.z) ||
            !std::isfinite(radius) || !(radius > 0.0f))
            continue;
        login_scene_obstacles_.push_back({fire.base + glm::vec3(0.0f, 0.0f, fire.height * 0.5f), radius});
    }
}

void ClientApp::update_login_camera() {
    game::Spawn* m = model_player();
    if (!m || !pre_game_world_) return;
    const auto& area = login_view_.scene_area;
    if (!area) return;
    const std::shared_ptr<const assets::CharacterModel> model = login_scene_model();
    if (!model) return;
    const float scale = m->heights.model_scale;
    if (!(scale > 0.0f)) return;
    const auto* tables = pre_game_world_->height_tables.get();
    const glm::vec3 offset{0.0f, 0.0f, render::actor_model_z_offset(*model, scale, tables)};
    const std::string reach_key = login_scene_dressed_;
    if (reach_key != login_scene_reach_key_ || login_scene_reach_model_.get() != model.get()) {
        login_scene_reach_key_ = reach_key;
        login_scene_reach_model_ = model;
        login_scene_reach_.reset();
        const assets::CharacterLibrary* library = actor_renderer_ ? &actor_renderer_->library() : actor_library_.get();
        if (library) {
            if (auto dressed = library->dress(*model, m->appearance)) {
                render::ActorDraw actor = render::actor_spawn_draw(*m, *model, tables);
                actor.holding = game::holds_item(m->appearance);
                actor.pack = render::spawn_pack_state(*m);
                login_scene_reach_ = login_scene_reach(actor, *dressed);
            }
        }
    }
    glm::vec3 lo = m->position + model->bounds_min * scale + offset;
    glm::vec3 hi = m->position + model->bounds_max * scale + offset;
    if (login_scene_reach_) {
        lo.x = login_scene_reach_->lo.x;
        lo.y = login_scene_reach_->lo.y;
        hi.x = login_scene_reach_->hi.x;
        hi.y = login_scene_reach_->hi.y;
    }
    const glm::vec3 center = (lo + hi) * 0.5f;
    // SetCCreateCamera(0)'s distance, a little further out at the nearest.
    game::set_ccreate_camera(pre_game_camera_, 0, ccreate_inputs());
    const float min_distance =
        pre_game_camera_.distance *
        std::clamp(login_view_.scene_min_distance, game::kSceneMinDistanceMin, game::kSceneMinDistanceMax);
    // The login camera looks along -x: from the model's centre toward it is the backward direction.
    const float pitch_deg = std::clamp(login_view_.scene_pitch, game::kScenePitchMin, game::kScenePitchMax);
    const float pitch = pitch_deg * std::numbers::pi_v<float> / 180.0f;
    const glm::vec3 forward{std::cos(pitch) * std::cos(std::numbers::pi_v<float>),
                            std::cos(pitch) * std::sin(std::numbers::pi_v<float>), std::sin(pitch)};
    const glm::vec3 toward_camera = -forward;
    float max_distance = kCollisionProbe;
    if (collision_)
        if (auto hit = collision_->first_hit(center, center + toward_camera * kCollisionProbe))
            max_distance = std::max(1.0f, hit->t * kCollisionProbe);
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (display.x < 1.0f || display.y < 1.0f) return;
    game::LoginCameraInput in;
    in.lo = lo;
    in.hi = hi;
    in.middle = glm::vec3(m->position.x, m->position.y, center.z);
    in.area = {(*area)[0], (*area)[1], (*area)[2], (*area)[3]};
    in.middle_x = login_view_.scene_middle;
    in.pitch = pitch_deg;
    in.width = static_cast<int>(display.x);
    in.height = static_cast<int>(display.y);
    in.min_distance = min_distance;
    in.max_distance = max_distance;
    in.emitter_gap = login_view_.scene_emitter_gap;
    const game::LoginCamera camera = game::login_scene_camera(in, login_scene_obstacles_);
    camera_.position = camera.position;
    camera_.yaw = camera.yaw;
    camera_.pitch = camera.pitch;
    camera_.fov_units = camera.fov_units;
    m->display_position = m->position;
    m->display_heading = m->heading;
}

void ClientApp::update_login_cover(const LoginSceneWish& wish) {
    const double now = login_cover_now();
    if (!login_cover_.holding() && login_cover_.cover_alpha(now) <= 0.0f) return;
    LoginCoverWish cover;
    cover.normal_start = login_startup_.cover;
    cover.option_on = wish.on;
    cover.has_look = wish.has_look;
    cover.setup = wish.setup;
    cover.area = login_view_.scene_area.has_value();
    cover.scene_shown = login_scene_complete(login_scene_in_ui_, login_scene_shown_);
    cover.scene_failed = login_scene_failed_ || login_scene_gate_.failed(wish);
    cover.device_lost = display_.device_lost();
    cover.skipped = window_.take_blocked_press();
    const bool was_holding = login_cover_.holding();
    login_cover_.update(cover, now);
    if (was_holding && !login_cover_.holding()) {
        window_.set_input_blocked(false);
        const double since_start = now - std::chrono::duration<double>(process_start().time_since_epoch()).count();
        log::info("login screen: showing ({}) after {:.2f} s", login_cover_end_text(login_cover_.end()), since_start);
    }
    const float alpha = login_cover_.cover_alpha(now);
    if (alpha <= 0.0f) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    list->AddRectFilled(vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                        IM_COL32(kCoverRed, kCoverGreen, kCoverBlue, static_cast<int>(alpha * 255.0f)));
    const float text_alpha = login_cover_.text_alpha(now);
    if (text_alpha <= 0.0f) return;
    const char* text = "Loading...";
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 pos(vp->Pos.x + (vp->Size.x - size.x) * 0.5f, vp->Pos.y + (vp->Size.y - size.y) * 0.5f);
    list->AddText(pos, IM_COL32(kLoadingRed, kLoadingGreen, kLoadingBlue, static_cast<int>(text_alpha * 255.0f)),
                  text);
}

void ClientApp::stop_login_cover(LoginCoverEnd why) {
    login_cover_.stop(why);
    window_.set_input_blocked(false);
}

void ClientApp::update_login_scene() {
    const double now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    const bool was_shown = login_scene_shown_;
    LoginSceneWish wish;
    wish.on = login_view_.show_character;
    if (!wish.on) {
        // The option is off: nothing is prepared, read or parsed, and a scene still up goes.
        login_scene_first_prepare_ = false;
        login_scene_gate_.step(wish, false, now);
        drop_login_scene();
        login_view_.scene = false;
        login_view_.scene_note = false;
        login_view_.scene_side = false;
        login_scene_look_row_ = -2;
        login_scene_look_text_.clear();
        login_scene_look_.reset();
        update_login_cover(wish);
        return;
    }
    wish.setup = login_view_.first_start || login_view_.transient;
    wish.idle = login_scene_idle({.login = login_ || conn_ || login_view_.busy,
                                  .setup = wish.setup,
                                  .box_launching = login_view_.box_launching,
                                  .box = opts_.box_child || showing_box() || (box_zone_kept_ && zone_)});
    wish.startup = login_scene_first_prepare_;
    wish.server = ui::selected_profile_id(login_view_);
    wish.scene = config_.get_string("display.select_scene", "");
    wish.base_files = game_.has_base() && display_.can_build_scene();
    const auto quick = ui::quick_characters(login_view_);
    const int row = login_view_.quick_selected;
    const LoginScenePick pick = login_scene_pick(login_view_, quick);
    wish.picked = pick.picked();
    if (wish.picked) {
        if (pick.row != login_scene_look_row_ || pick.text != login_scene_look_text_) {
            login_scene_look_row_ = pick.row;
            login_scene_look_text_ = pick.text;
            login_scene_look_ = parse_look(pick.text);
        }
        wish.has_look = login_scene_look_.has_value();
    } else {
        login_scene_look_row_ = -2;
        login_scene_look_text_.clear();
        login_scene_look_.reset();
        wish.has_look = false;
    }
    wish.area = login_view_.scene_area.has_value();

    // Asked before the advance, which takes the server's files the preparation found on its way: one that is done and
    // has begun no scene by then will not, and the load says why.
    const bool prepared = login_scene_prep_.ready();
    if (login_scene_preparing_) advance_login_scene_prepare();
    bool ready = prepared && (zone_ahead_.ready() || (!login_scene_zone_pending_ && !login_scene_zone_ahead_));
    if (login_scene_zone_ahead_ && zone_ahead_.failed() && login_scene_zone_ + 1 < login_scene_zones_.size())
        ready = false; // it failed since advance: the next candidate starts on the next frame
    const LoginSceneStep step = login_scene_gate_.step(wish, ready, now);
    if (step != LoginSceneStep::Prepare && login_scene_early_job_) {
        login_scene_prep_.drop();
        login_scene_early_job_ = false;
        login_startup_.early_prepared = false;
    }
    if (step == LoginSceneStep::Prepare) prepare_login_scene(wish);
    else if (step == LoginSceneStep::Load) load_login_scene();
    else if (step == LoginSceneStep::Drop) drop_login_scene();
    login_scene_first_prepare_ = false;
    step_login_scene_load(wish);

    login_scene_shown_ = pre_game_loaded_ && pre_game_world_ && login_scene_gate_.shown(wish);
    if (was_shown && !login_scene_shown_) {
        update_screen_picture();
        redraw_screen_picture_ = true;
    }
    login_view_.scene = login_scene_shown_;
    login_view_.scene_note = login_scene_gate_.note(wish);
    login_view_.scene_side = login_scene_gate_.side(wish);
    update_login_cover(wish);
    if (!login_scene_shown_ || !wish.picked || !login_scene_look_) return;
    if (!model_player()) return;
    dress_login_scene(quick[static_cast<std::size_t>(row)].character);
    pre_game_hidden_ = false;
    update_login_camera();
}

void ClientApp::update_play_launching() {
    if (!play_launching_) return;
    PlayLoadingState state;
    state.option = login_view_.show_character;
    state.launching = play_launching_;
    state.login_running = login_ != nullptr;
    state.on_login = screen_ == Screen::Login;
    state.on_servers = screen_ == Screen::Servers;
    state.kick_offered = login_ && login_->state() == net::LoginState::KickOffered;
    state.world_missing = play_world_missing_;
    state.refused = play_refused_;
    play_launching_ = play_loading_screen(state);
}

} // namespace hailstone::app::client_internal
