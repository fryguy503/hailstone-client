// ClientApp: The player each frame: input, movement, camera.

#include "app/client_app_internal.h"
#include "app/box_view_input.h"

#include "game/boats.h"
#include "game/hit_landing.h"
#include "game/passage_of_time.h"

namespace hailstone::app::client_internal {

void ClientApp::update_mouse_look() {
    const auto& in = window_.input();
    const auto now = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_time_).count());
    // CDisplay::cameraType: this client's camera behind the player stands for the wheel-follow camera (6), its
    // first person for camera 0.
    const bool camera6 = game::is_wheel_camera(camera_type_);
    const game::MouseLookOptions options{conn_->client_option(game::ClientOption::MouseLook),
                                         conn_->client_option(game::ClientOption::MouseTurnZoom)};
    left_click_.reset();
    right_click_ = false;
    // __ProcessMouseEvents with the interface locked (/safelock, game/option_commands.h): nothing reaches the world
    // or the windows (ui::ImGuiLayer::set_mouse_locked) and the buttons are not read; while the left or right one was
    // down when they last were, 12095 every frame. A frozen player (StandState 0x66) returns before that check.
    // Behind the loading screen (zone_settle_) the same, without the message.
    if (zone_settling()) {
        if (automation_) automation_->world_placement_cancel();
        plate_gesture_.clear();
        mouse_look_.cancel();
        left_click_pending_.reset();
        window_.set_mouse_captured(false);
        return;
    }
    if (conn_->in_zone() && conn_->interface_locked()) {
        if (automation_) automation_->world_placement_cancel();
        plate_gesture_.clear();
        mouse_look_.cancel();
        left_click_pending_.reset();
        window_.set_mouse_captured(false);
        if ((mouse_left_held_ || mouse_right_held_) && conn_->player_status().stand_state != net::kStandFreeze)
            conn_->system_message(game::kStrInterfaceLocked, game::kLockedColor);
        return;
    }
    // The presses and releases as ProcessMouseInput swaps them (platform::Window::set_swap_mouse_buttons).
    const game::ButtonEdges left = game::button_edges(in.left_clicked, in.left_button, mouse_left_held_);
    const game::ButtonEdges right = game::button_edges(in.right_clicked, in.right_button, mouse_right_held_);
    const bool left_pressed = left.pressed, left_released = left.released;
    const bool right_pressed = right.pressed, right_released = right.released;
    if (right_pressed) world_placement_right_held_ = false;
    const bool placement_right_release = right_released && std::exchange(world_placement_right_held_, false);
    mouse_left_held_ = in.left_button;
    mouse_right_held_ = in.right_button;
    if (pings_.active() && ping_mouse(left_pressed, right_pressed)) {
        if (right_pressed) world_placement_right_held_ = in.right_button;
        plate_gesture_.clear();
        left_click_pending_.reset();
        iso_hold_ = false;
        return;
    }
    // A press in a window lets a plugin the player cancelled aim again (its own button, say); a plugin re-arming on
    // its own cannot keep the world's clicks (WorldPlacementHost::player_cancel). update_player runs before draw_ui,
    // so the window's own handler in this frame may already start one.
    if (automation_ && (left_pressed || right_pressed) && ui_.wants_mouse()) automation_->world_placement_player_input();
    if (automation_ && automation_->world_placement_aiming()) {
        if (right_pressed) world_placement_right_held_ = in.right_button;
        if (!world_placement_input_allowed()) {
            automation_->world_placement_cancel();
        } else if ((in.was_pressed(platform::Key::Escape) && !camp_prompt_.open() && !actions_ui_->diagnostic_capture_active()) ||
                   (right_pressed && !ui_.wants_mouse())) {
            automation_->world_placement_player_cancel();
        } else {
            automation_->world_placement_update(world_placement_point_at(in.mouse_x, in.mouse_y),
                                                left_pressed, left_released);
        }
        plate_gesture_.clear();
        left_click_pending_.reset();
        iso_hold_ = false;
        return;
    }
    // __ProcessMouseEvents: dead or knocked out, mouse look ends and only the windows get the mouse.
    const bool down = conn_->in_zone() && conn_->player_down();
    if (down) {
        plate_gesture_.clear();
        mouse_look_.cancel();
        left_click_pending_.reset();
    } else {
        // Nameplate selection consumes a complete real mouse gesture before ordinary world picking. Waiting for
        // release lets a drag, a modal UI or a right-button camera look cancel without targeting anything.
        const glm::vec2 plate_at(in.mouse_x, in.mouse_y);
        if (left_pressed && !chat_bubbles_.empty() && ui_host_.chat_bubble_settings.options().enabled && !plate_input_blocked() &&
            chat_bubble_renderer_.toggle_at(ImGui::GetIO().MousePos)) {
            chat_bubble_press_ = true;
            left_click_pending_.reset();
        }
        bool plate_left = plate_gesture_.id.has_value() || chat_bubble_press_;
        if (left_released) chat_bubble_press_ = false;
        if (!plate_left && left_pressed && !plate_input_blocked()) {
            if (auto hit = nameplate_at(plate_at)) {
                const auto observation = std::find_if(plate_hits_.begin(), plate_hits_.end(), [&](const NameplateHit& value) { return value.id == *hit; });
                if (observation != plate_hits_.end())
                    plate_gesture_.begin(*hit, plate_at, observation->owner, observation->incarnation, conn_.get(), conn_->zone_id());
                left_click_pending_.reset();
                plate_left = true;
            }
        }
        if (plate_gesture_.id) {
            if (right_pressed && in.left_button && !plate_gesture_.captured_elsewhere && !plate_input_blocked(true)) {
                // Replay the held left press before the ordinary right press below, preserving the normal
                // two-button camera/movement state while cancelling selection of the plate.
                mouse_look_.left_down(options, camera6, now);
                plate_gesture_.clear();
                left_click_pending_.reset();
            } else {
                const auto actor = conn_->world().spawns.find(*plate_gesture_.id);
                const bool live = actor != conn_->world().spawns.end() && automation_ &&
                    automation_->nameplates().owner_valid(plate_gesture_.owner) &&
                    plate_gesture_.identity_matches(plate_gesture_.owner, actor->second.incarnation, conn_.get(), conn_->zone_id());
                plate_gesture_.update(plate_at, plate_input_blocked() || !live);
            }
            if (plate_gesture_.transfer_drag(in.left_button, !iso())) {
                mouse_look_.left_down(options, camera6, now);
                left_click_pending_.reset(); // the transferred camera drag must never become a world click
            } else if (plate_gesture_.id && left_released) {
                const auto hit = nameplate_at(plate_at);
                const auto observation = std::find_if(plate_hits_.begin(), plate_hits_.end(), [&](const NameplateHit& value) { return hit && value.id == *hit; });
                const auto selected = plate_gesture_.release(plate_at, hit, plate_input_blocked(),
                    observation != plate_hits_.end() ? observation->owner : 0,
                    observation != plate_hits_.end() ? observation->incarnation : 0, conn_.get(), conn_->zone_id());
                if (selected) activate_nameplate(*selected);
            }
        }
        // A press goes to the world when the windows do not take it (or during mouse look); a release during mouse
        // look always, else when the windows do not take it.
        if (right_pressed && (mouse_look_.active || !ui_.wants_mouse())) {
            right_down_pos_ = {in.mouse_x, in.mouse_y};
            // CEverQuest::RMouseDown in the camera 6: the player takes the camera's heading.
            if (camera6 && !conn_->server_frozen()) {
                yaw_ += chase_heading_;
                chase_heading_ = 0.0f;
            }
            mouse_look_.right_down(options, now);
        }
        if (right_released && !placement_right_release && (mouse_look_.active || !ui_.wants_mouse())) {
            game::MouseLook::RightUp up = mouse_look_.right_up(now);
            // (up.center_cursor, CenterMouseCursor, sets only the game's copy of the cursor for the rest of the
            // frame: the cursor itself comes back where the look took it, platform/mouse_capture.h.)
            right_click_ = up.click;
        }
        if (!plate_left && left_pressed && iso() && !ui_.wants_mouse()) {
            // The isometric camera (Hailstone's own): the left button only clicks; it never starts a mouse look.
            if (!mouse_look_.active) left_click_ = glm::vec2(in.mouse_x, in.mouse_y);
        } else if (!plate_left && left_pressed && (mouse_look_.active || !ui_.wants_mouse())) {
            mouse_look_.left_down(options, camera6, now);
            // This client clicks at the press; during MouseTurnZoom's look the click waits for the release, as
            // CEverQuest::LMouseUp makes every click (held under 0x2ef ms, mouse look off by then).
            if (mouse_look_.active && !mouse_look_.by_right) left_click_pending_ = glm::vec2(in.mouse_x, in.mouse_y);
            else if (!mouse_look_.active) left_click_ = glm::vec2(in.mouse_x, in.mouse_y);
        }
        if (!plate_left && left_released && (mouse_look_.active || left_click_pending_ || !ui_.wants_mouse())) {
            bool click = mouse_look_.left_up(now);
            if (left_click_pending_ && click) left_click_ = left_click_pending_;
            left_click_pending_.reset();
        }
    }
    window_.set_mouse_captured(mouse_look_.active);
    // EQCamera_WheelFollow::UpdatePosition: after a right-button look the camera stays behind the player.
    if (mouse_look_.by_right) chase_heading_ = 0.0f;
    // ProcessControls calls HandleMouseLook @0x516d40 during mouse look in the camera 6, or standing or ducking in
    // first person. The mouse's sideways motion turns the player only when it can move (the move flag), or the
    // camera alone in the camera 6 during a left-button look; its up and down motion tilts the view.
    if (!mouse_look_.active) return;
    if (iso()) {
        // The isometric camera: the right button's look turns the camera about the player, never the player.
        game::iso_turn(iso_camera_, -in.mouse_dx * mouse_look_scale());
        last_mouse_look_ = Clock::now();
        return;
    }
    const bool can_move = can_turn_controlled_actor(*conn_);
    if (camera_type_ == game::kCameraFirstPerson && !can_move) return;
    const float k = mouse_look_scale();
    if (camera_type_ != game::kCameraFirstPerson && !camera6) {
        // HandleMouseLook in the cameras 1..5 (game::camera_mouse_look): the overhead and chase cameras' sideways
        // motion turns the player (with the move flag), the user and tether cameras' the camera. The motion is this
        // client's mouse scaling in heading units (the same turn as the player's); the height and distance take it
        // as the original's raw motion, clamped by the sensitivity.
        constexpr float kUnits = 256.0f / glm::pi<float>();
        const float dy = mouse_invert_y_ ? -in.mouse_dy : in.mouse_dy;
        const float rate = std::min(std::chrono::duration<float>(Clock::now() - last_mouse_look_).count(), 0.1f) * 20.0f;
        last_mouse_look_ = Clock::now();
        if (game::camera_mouse_look(camera_type_, cameras_[camera_type_], in.mouse_dx * k * kUnits, dy * k * kUnits, dy,
                                    static_cast<float>(mouse_sensitivity_), rate, motion_body_wet_ == 5) &&
            can_move)
            yaw_ -= in.mouse_dx * k;
        return;
    }
    last_mouse_look_ = Clock::now();
    if (mouse_look_.turns_camera(camera6)) chase_heading_ -= in.mouse_dx * k;
    else if (can_move) yaw_ -= in.mouse_dx * k;
    tilt_view(-(mouse_invert_y_ ? -in.mouse_dy : in.mouse_dy) * k);
}

void ClientApp::tilt_view(float delta) {
    if (game::is_wheel_camera(camera_type_)) {
        wheel_follow_pitch_offset_ = std::clamp(pitch_ + wheel_follow_pitch_offset_ + delta, -1.5f, 1.5f) - pitch_;
    } else {
        pitch_ = std::clamp(pitch_ + delta, -1.5f, 1.5f);
    }
}

// Riding (game/mounts.h): the link asks the models and the room; a change of the controlled spawn moves the
// controls to the mount or back (the body keeps the spawn z: update_player's AvatarHeight follow-up).
bool ClientApp::MountAnswers::mount_point(const game::Spawn& rider, const game::Spawn& mount) {
    if (!app->actor_renderer_ && !app->portable_actors_) return true;
    auto model = [this](const game::Spawn& s) {
        return app->actor_renderer_ ? app->actor_renderer_->choose_model(s).model : app->portable_actors_->inspect(s).model;
    };
    auto r = model(rider);
    auto m = model(mount);
    return r && m && m->mount_point_bone(r->code) >= 0;
}

bool ClientApp::touching_switch(std::uint8_t id) {
    if (!conn_) return true;
    // A shown box's body walked into it (step 4d): the box clicks it (the copy's click goes nowhere).
    if (showing_box()) conn_->add_motion_event({net::box::MotionEventKind::TouchSwitch, id});
    return player_step_.touching_switch(*conn_, game_, world_objects_.get(), id); // (app/player_step.h)
}

// The vehicle spawns near the player (PlayerClient_IsVehicleRace: ships, boats, launches) where they are drawn this
// frame, for the floor test (CollsnCallbackForFloor's Vehicle) and the walls: their models' triangles in the vehicle's
// frame, taken from the drawn model, placed at the drawn pose (game/boats.h), which WorldState::smooth_vehicles has
// already moved this frame. They are taken again a few times a second, so a model's own animation (whatever its
// clip moves) is in its collision; between two takes the pose stands still.
void ClientApp::update_vehicles() {
    if (!conn_) return;
    if (!actor_renderer_ && !portable_actors_) {
        vehicles_.clear();
        return;
    }
    // The window takes a hull from the model it drew, and again every kVehicleRefresh (app/vehicle_hulls.h).
    constexpr auto kVehicleRefresh = std::chrono::milliseconds(200);
    const auto now = Clock::now();
    player_step_.vehicles.update(*conn_, feet_, [&](std::uint32_t id, const game::Spawn&, VehicleHull& m) {
        const void* drawn = actor_renderer_ ? actor_renderer_->drawn_model(id) : portable_actors_->drawn_model(id);
        if (!drawn || (drawn == m.model && now - m.taken < kVehicleRefresh)) return;
        std::vector<glm::vec3> triangles;
        const bool posed = actor_renderer_ ? actor_renderer_->spawn_local_triangles(id, triangles)
                                            : portable_actors_->spawn_local_triangles(id, triangles);
        if (!posed || triangles.empty()) return;
        VehicleHull fresh;
        fresh.set_triangles(std::move(triangles), now);
        fresh.model = drawn;
        m = std::move(fresh);
    });
}

void ClientApp::update_npc_bodies() {
    npc_bodies_.clear();
    if (!conn_) return;
    // An NPC that is not drawn (invisible to the player, an unseen marker, past the clip plane) is no wall.
    player_step_.update_npc_bodies(*conn_, [this](std::uint32_t id, const game::Spawn&) {
        return (!actor_renderer_ || actor_renderer_->drawn_model(id)) &&
               (!portable_actors_ || portable_actors_->drawn_model(id));
    });
}

void ClientApp::update_riding() {
    // The mount answers' room test runs in the zone's collision, its doors and moving parts (app/player_step.h).
    mount_answers_.app = this;
    mount_answers_.step = &player_step_;
    mount_answers_.conn = conn_.get();
    mount_answers_.with_world = [this](const std::function<void(const MoveWorld*)>& fn) {
        if (!collision_) return fn(nullptr);
        ZoneMoveWorld world(&*collision_, world_objects_.get(), zone_ ? &zone_->regions : nullptr);
        world.set_animated(animated_objects_ ? &*animated_objects_ : nullptr);
        fn(&world);
    };
    mount_answers_.now_ms = [this] {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_time_).count() + 1);
    };
    player_step_.update_riding(*conn_, mount_answers_);
}

void ClientApp::follow_box_player(float dt) {
    // A box shown (step 3d): view only. The body is the box's: where its own state puts the player's spawn and facing
    // its heading, never stepped here. The camera and the mouse's look are this window's (docs/research/
    // headless-boxes.md, "Commands"): the camera turns with the box and the mouse turns it further round. The keys
    // that touch only this window act; those that act on the character go to the box by their kind (step 4c,
    // box_key_home: docs/research/headless-boxes.md "Where a key acts"); a movement key makes this window move the
    // body (step 4d: update_player then steps it), and the pad's and the scripts' presses are not taken.
    script_keys_.clear();
    script_key_release_.clear();
    pad_events_.clear();
    const game::Spawn* me = conn_->world().player();
    if (!me) return;
    floor_offset_ = me->heights.avatar_height;
    feet_ = me->position - glm::vec3(0.0f, 0.0f, floor_offset_);
    const float box_yaw = game::heading_to_yaw(me->heading);
    yaw_ = box_yaw + box_look_yaw_;
    const float yaw_before = yaw_;
    update_mouse_look();
    box_look_yaw_ = yaw_ - box_yaw;
    // Mouse look turns the character, as in a window (HandleMouseLook): it takes the body (step 4d), keeping the turn.
    if (mouse_look_.active && yaw_ != yaw_before && conn_->player_status().stand_state != net::kStandFreeze &&
        !conn_->interface_locked()) {
        const float turned = yaw_;
        begin_box_drive(true);
        if (box_drive_) {
            yaw_ = turned;
            movement_.reset(feet_, yaw_);
        }
    }
    step_move_ = glm::vec3(0.0f);
    step_turn_ = step_pitch_ = 0.0f;
    // The walk animation from the box's last step (its own state), as from this window's own steps when it moves the
    // body: /nav, /follow and the scripts' moves walk, run, turn and swim on screen.
    {
        const net::box::OwnState& own = conn_->last_own_state();
        const render::PlayerMotion motion{true, conn_->player_velocity(), own.speed_run, own.feet_wet, own.body_wet,
                                          own.speed_heading, conn_->auto_attack(),
                                          camera_type_ == game::kCameraFirstPerson, own.colliding_type};
        if (actor_renderer_) actor_renderer_->set_player_motion(motion);
        if (portable_actors_) portable_actors_->set_player_motion(motion);
    }
    const bool keys = !ui_.wants_keyboard() && !zone_settling();
    key_events_ = actions_ui_->process_keys(window_.input(), keys);
    bool refused = false, acted = false;
    for (const auto& e : key_events_) route_box_key(e, true, refused, acted);
    key_events_.clear();
    // As update_player: a key command may change what a window shows (a window toggled), so a cached HUD's kept
    // windows draw again. Found live: without it the inventory came up late, or a second press hid it unseen.
    if (acted) core::ui_revision::bump(core::ui_revision::Source::Ui);
    if (refused) refuse_box_input();
    // A left click in the world (a spawn targeted, the ground's drop) goes to the box here too: it was taken only once
    // this window moved the body (update_player's own branch), so most clicks did nothing (found live).
    box_world_click();
    wheel_zoom(window_.input().wheel); // (the camera is this window's: its zoom too)
    place_camera(dt, box_drive_ ? std::nullopt : std::optional(box_yaw));
}

void ClientApp::route_box_key(const game::KeyMap::Event& e, bool take_body, bool& refused, bool& acted) {
    if (e.command == static_cast<int>(game::KeyCommand::DUCK)) {
        // While this window moves the body it ducks here (key_command: the jump check and the room to stand are its
        // steps'), and the box takes the stand state with the next motion; else the box ducks (BoxBody::duck).
        if (!e.down || (conn_->interface_locked() && game::key_command_needs_control(e.command))) return;
        if (box_drive_) {
            const std::uint8_t was = conn_->player_status().stand_state;
            key_command(e);
            const std::uint8_t now = conn_->player_status().stand_state;
            if (now != was)
                conn_->add_motion_event({net::box::MotionEventKind::StandState, now, room_to_stand() ? 1 : 0});
        } else {
            refused |= !send_box_key({net::box::CommandKind::Key, {}, {e.command, 0, 0}});
        }
        return;
    }
    if (game::mechanics::is_movement_command(e.command)) {
        // Step 4d: the first movement key takes the body, and goes to the movement as in a window. (While this window
        // moves the body, update_player gave its keys to the movement already.)
        if (!take_body) return;
        if (!e.down) return;
        if (conn_->player_status().stand_state == net::kStandFreeze || conn_->interface_locked()) return;
        begin_box_drive(true);
        movement_command(e.command, true, true);
        return;
    }
    if (!e.down) return;
    if (conn_->interface_locked() && game::key_command_needs_control(e.command)) return; // (as key_command)
    using H = BoxKeyHome;
    switch (box_key_home(e.command)) {
    case H::Display:
        // A key for one of the box's windows, while the display draws them, opens or closes the box's (piece 4 of
        // the remote windows); the display's own of that name is hidden.
        if (box_windows_hidden_in_ && box_window_key(e.command)) {
            refused |= !send_box_key({net::box::CommandKind::Key, {}, {e.command, 0, 0}});
            break;
        }
        key_command(e);
        acted = true;
        break;
    case H::Character:
        refused |= !send_box_key({net::box::CommandKind::Key, {}, {e.command, 0, 0}});
        break;
    case H::Target: {
        // Picked here, from this window's view (on screen, in sight, the cycle's order), as key_command picks.
        prepare_target_cycle();
        if (conn_->player_status().stand_state == net::kStandFreeze) break;
        if (auto id = game::target_key_command(target_manager_, e.command, conn_->world(), eye_position()))
            refused |= !send_box_key({net::box::CommandKind::Target, {}, {static_cast<std::int32_t>(*id), 0, 0}});
        else
            log::debug("box: target key {} picked nothing here", e.command);
        break;
    }
    case H::HotButton: {
        const int i = e.command - static_cast<int>(game::KeyCommand::HOT1_1);
        refused |= !send_box_hot_button(i / 12, i % 12);
        break;
    }
    case H::Movement: // (is_movement_command above)
    case H::Refused: refused = true; break;
    }
}

void ClientApp::update_player(float dt) {
    auto set_actor_motion = [this](const render::PlayerMotion& motion) {
        if (actor_renderer_) actor_renderer_->set_player_motion(motion);
        if (portable_actors_) portable_actors_->set_player_motion(motion);
    };
    using platform::Key;
    // SendTeleportIndexRequestAndWait @0x506560: the original sleeps in a loop that only delivers the network's
    // packets until the server's 0xcadf ends the wait (+0x1f05), so nothing else of the game runs. Here the window
    // keeps drawing and the packets are handled, but the player neither acts nor moves until then. The keys, the
    // scripts' /keypress and the pad are still read so that what is let go during the wait is let go: only the
    // movement releases reach the controls, the presses are dropped.
    if (conn_ && conn_->waiting_for_port()) {
        std::vector<game::KeyMap::Event> released =
            actions_ui_->process_keys(window_.input(), !ui_.wants_keyboard() && !zone_settling());
        released.insert(released.end(), script_keys_.begin(), script_keys_.end());
        script_keys_ = std::exchange(script_key_release_, {});
        released.insert(released.end(), pad_events_.begin(), pad_events_.end());
        pad_events_.clear();
        movement_.apply_releases(released);
        return;
    }
    player_step_.motion_only = conn_ && showing_box(); // (the box reports the zone lines and the underworld)
    if (conn_ && showing_box()) {
        // A box shown: what the server places of the body is the box's to do (its body_resets tell this window).
        (void)conn_->take_respawn_placement();
        (void)conn_->take_server_motion_correction();
        if (box_drive_ && conn_->box_body_resets() != box_resets_seen_) end_box_drive(false); // (the box took it)
        box_resets_seen_ = conn_->box_body_resets();
        // This window moves the body unless the box has a reason to (app/box_view_input.h display_moves_body).
        if (!box_drive_ && display_moves_body({player_ready_ && conn_->world().player() != nullptr, zone_settling(),
                                               conn_->player_status().dead, conn_->box_moves()}))
            begin_box_drive(false);
        if (!box_drive_) {
            follow_box_player(dt);
            return;
        }
        // Step 4d: this window moves the body: the window's own frame below, its steps' result to the box. The pad's
        // and the scripts' presses are not taken, as when the box moves it.
        script_keys_.clear();
        script_key_release_.clear();
        pad_events_.clear();
    }
    if (conn_ && driven_eye_ != conn_->eye_id()) {
        // An Eye takes only the controls and view. Keep the local physics body alive at its own position, with
        // gravity, air and environment damage, then return to that body on a fade, death or depop.
        if (local_body_movement_) {
            movement_ = std::move(*local_body_movement_);
            local_body_movement_.reset();
            feet_ = movement_.controller().body.feet;
            floor_offset_ = local_body_height_;
            yaw_ = local_body_yaw_;
            pitch_ = local_body_pitch_;
            wheel_follow_pitch_offset_ = game::is_wheel_camera(camera_type_) ? local_body_wheel_pitch_offset_ : 0.0f;
        }
        driven_eye_ = conn_->eye_id();
        if (auto eye = conn_->world().spawns.find(driven_eye_); driven_eye_ && eye != conn_->world().spawns.end()) {
            local_body_height_ = floor_offset_;
            local_body_yaw_ = yaw_;
            local_body_pitch_ = pitch_;
            local_body_wheel_pitch_offset_ = wheel_follow_pitch_offset_;
            local_body_movement_.emplace(std::move(movement_));
            movement_ = PlayerMovement{};
            floor_offset_ = eye->second.heights.avatar_height;
            feet_ = eye->second.position - glm::vec3(0, 0, floor_offset_);
            yaw_ = game::heading_to_yaw(eye->second.heading);
            pitch_ = wheel_follow_pitch_offset_ = 0.0f;
            movement_.reset(feet_, yaw_);
            movement_.controls_state().local.pitch = local_body_pitch_ * 256.0f / glm::pi<float>();
            movement_.push(eye->second.velocity);
        }
        step_move_ = glm::vec3(0.0f);
        step_turn_ = step_pitch_ = 0.0f;
    }
    if (conn_) {
        if (auto respawn = conn_->take_respawn_placement()) {
            // Same-zone hover recovery publishes a new local spawn without enter_zone(). Its physics and
            // interpolation must start at that spawn too, or the next step sends the corpse's old position back.
            if (const game::Spawn* me = conn_->world().player()) {
                floor_offset_ = me->heights.avatar_height;
                feet_ = respawn->position - glm::vec3(0, 0, floor_offset_);
                yaw_ = game::heading_to_yaw(respawn->heading);
                pitch_ = chase_heading_ = wheel_follow_pitch_offset_ = 0.0f;
                mouse_look_.cancel();
                left_click_pending_.reset();
                window_.set_mouse_captured(false);
                movement_.reset(feet_, yaw_);
                step_move_ = last_velocity_ = glm::vec3(0.0f);
                step_turn_ = step_pitch_ = last_speed_run_ = 0.0f;
                motion_ = {};
                set_actor_motion({true, glm::vec3(0.0f), 0.0f, 0, 0, 0.0f, false,
                                  camera_type_ == game::kCameraFirstPerson, 0});
                motion_body_wet_ = motion_head_wet_ = head_wet_ = 0;
                listener_ceiling_.reset();
                boat_hold_.reset();
                riding_id_ = 0;
                conn_->set_standing_on(0);
                conn_->set_touching_switch(std::nullopt);
                if (nav_) nav_->stop("");
                // A stopped click walk must not run its pending interaction at the respawn destination.
                cancel_iso_clicks();
                if (conn_->follow_target()) conn_->stop_follow(false);
                follow_move_ = follow_run_ = follow_detour_ = follow_assist_strafed_ = false;
                // Prime the new spawn's region state without treating the placement itself as walking into a line.
                zone_line_.reset();
                if (zone_) (void)zone_line_.update(feet_, zone_->regions);
                if (audio_ && music_dead_) audio_->music_selection(audio::kMusicDeath, false);
                music_dead_ = false;
                if (audio_ && special_room_) audio_->set_special_room(std::nullopt);
                special_room_ = stun_room_ = false;
            }
        }
    }
    if (conn_) {
        if (auto correction = conn_->take_server_motion_correction()) {
            const bool passive = local_body_movement_.has_value();
            auto& mover = passive ? *local_body_movement_ : movement_;
            auto& yaw = passive ? local_body_yaw_ : yaw_;
            const float height = passive ? local_body_height_ : floor_offset_;
            if (correction->heading) {
                yaw = game::heading_to_yaw(*correction->heading);
                if (!passive) step_turn_ = 0.0f;
            }
            if (correction->position) {
                auto center = *correction->position;
                if (correction->settle_on_ground && collision_) {
                    if (auto floor = collision_->floor_below(center, 1.0f)) center.z = *floor + height;
                }
                const auto feet = center - glm::vec3(0, 0, height);
                mover.correct_position(feet);
                conn_->set_player_motion(center, game::yaw_to_heading(yaw), glm::vec3(0.0f), false);
                if (correction->settle_on_ground) conn_->record_position_sample(game::kPositionTeleport, &center);
                if (!passive) {
                    feet_ = feet;
                    step_move_ = last_velocity_ = glm::vec3(0.0f);
                    step_turn_ = step_pitch_ = last_speed_run_ = 0.0f;
                    boat_hold_.reset();
                    conn_->set_touching_switch(std::nullopt);
                    cancel_iso_clicks();
                    if (correction->settle_on_ground) {
                        if (nav_) nav_->stop("");
                        if (conn_->follow_target()) conn_->stop_follow(false);
                    }
                    follow_move_ = follow_run_ = follow_detour_ = follow_assist_strafed_ = false;
                    zone_line_.reset();
                    if (zone_) (void)zone_line_.update(feet_, zone_->regions);
                }
            }
        }
    }
    // KnockedOut saves the current camera and selects overhead once. GetConscious restores it; a new zone's
    // active status also clears the saved unconscious view when the connection's status is reset.
    if (conn_ && conn_->consciousness_changes() != consciousness_changes_) {
        consciousness_changes_ = conn_->consciousness_changes();
        if (conn_->player_status().owner_status == 3) {
            if (!unconscious_camera_) unconscious_camera_ = camera_type_;
            set_camera_type(game::kCameraOverhead);
        }
    }
    if (conn_ && conn_->player_status().owner_status == 0 && unconscious_camera_) {
        set_camera_type(*unconscious_camera_);
        unconscious_camera_.reset();
    }
    if (conn_ && conn_->drunkenness_updates() != drunkenness_updates_) {
        drunkenness_updates_ = conn_->drunkenness_updates();
        drunk_fov_offset_ = game::drunkenness_fov_offset(conn_->drunkenness());
        if (conn_->drunkenness() >= 70) set_camera_type(game::kCameraFirstPerson);
    }
    // The widening follows the ticks, but a value below 70 (a sudden reset too) drops it at once.
    if (!conn_ || game::drunkenness_fov_offset(conn_->drunkenness()) == 0.0f) drunk_fov_offset_ = 0.0f;
    // Hailstone's Screen Effects (game/accessibility.h) tones the warp down; the first-person switch at 70 stays.
    camera_.fov_offset_units = drunk_fov_offset_ * game::screen_effect_scale(accessibility_.screen_effects);
    // Behind the loading screen (zone_settle_) the keys and the pad do not reach the world.
    bool keys = !ui_.wants_keyboard() && !zone_settling();
    const auto& in = window_.input();
    // Escape answers the camp question before it can cancel placement or reach the world keys.
    const bool placement_escape = in.was_pressed(platform::Key::Escape) && !actions_ui_->diagnostic_capture_active() &&
                                  (pings_.active() || (automation_ && automation_->world_placement_aiming()));
    const bool consume_escape = placement_escape || (camp_prompt_.open() && in.was_pressed(platform::Key::Escape));
    update_mouse_look();

    // The original's movement commands (default keys: CMD_FORWARD W, CMD_BACK
    // S, Ctrl+R CMD_RUN_WALK; here A/D strafe and Q/E turn, see README).
    MovementKeys mk;
    if (opts_.auto_walk_seconds > 0.0f) {
        opts_.auto_walk_seconds -= dt;
        mk.forward = true;
    }
    drive_auto_door(mk);
    drive_auto_board();
    drive_pick_test(mk);
    // The key map's commands (KeypressHandler::HandleKeyDown / HandleKeyUp): movement is held while its key is
    // down; the rest acts once (key_command).
    if (consume_escape) {
        auto input = in;
        std::erase_if(input.key_events, [](const auto& event) { return event.down && event.code == 0x01; });
        key_events_ = actions_ui_->process_keys(input, keys, ui_.wants_mouse());
    } else {
        key_events_ = actions_ui_->process_keys(in, keys, ui_.wants_mouse());
    }
    const std::size_t player_keys = key_events_.size(); // the player's own, before the scripts' and the gamepad's
    // /keypress from scripts and plugins: this frame's presses, then a tap's release on the next.
    key_events_.insert(key_events_.end(), script_keys_.begin(), script_keys_.end());
    script_keys_ = std::exchange(script_key_release_, {});
    // The gamepad's key commands this frame (app/client_app_gamepad.cpp): the same paths as the keys'.
    const std::size_t pad_first = key_events_.size();
    key_events_.insert(key_events_.end(), pad_events_.begin(), pad_events_.end());
    pad_events_.clear();
    if (zone_settling()) key_events_.clear();
    // __ExecuteCmd's movement commands (AUTORUN, JUMP, FORWARD, BACK, RIGHT, LEFT, STRAFE_LEFT/RIGHT, the look,
    // zoom and camera keys, CENTERVIEW) on each press and release (game/mechanics/controls.h): they hold the keys,
    // autorun and the ramps. The move and turn keys and CENTERVIEW are ignored while the player is frozen
    // (StandState 102) or the interface locked (/safelock); the look, zoom and camera keys are not.
    bool accept = conn_->player_status().stand_state != net::kStandFreeze && !conn_->interface_locked();
    for (const auto& e : key_events_) {
        if (game::mechanics::is_movement_command(e.command))
            movement_command(e.command, e.down, accept || (conn_->server_frozen() && !e.down));
    }
    // A key command but movement may change what any window shows (a window toggled, a target, a hot button's
    // press): a cached HUD's kept windows draw again, as on this frame's repaint before the windows draw. A key's
    // repaint keeps them otherwise (ui::detail::InputRefresh::Keys); movement shows through the Motion revision.
    if (std::ranges::any_of(key_events_, [](const game::KeyMap::Event& e) {
            return !game::mechanics::is_movement_command(e.command);
        }))
        core::ui_revision::bump(core::ui_revision::Source::Ui);
    mk.move_down = actions_ui_->keymap().held(game::KeyCommand::CMD_MOVE_DOWN);
    // Spell sight lines test the current scene, including doors and moving objects.
    // Each new connection is given its hooks once. (Not a test on the connection's address: a new connection can be
    // allocated where the freed one was, after /camp or a return to character select.)
    if (!conn_->has_line_of_sight()) {
        conn_->set_line_of_sight([this](const glm::vec3& a, const glm::vec3& b) {
            return world_line_of_sight(a, b);
        });
        conn_->set_shadow_step_world([this](game::ShadowStepWorld& world) {
            if (!zone_ || !collision_ || zone_settling()) return;
            world.mesh = &*collision_;
            world.regions = &zone_->regions;
            world.sweep_actors = [this](game::SphereSweep& sweep) {
                if (world_objects_) {
                    if (sweep.floor_only) world_objects_->sweep_floor_switches(sweep);
                    else world_objects_->sweep_sphere(sweep);
                }
                if (!sweep.floor_only && animated_objects_) animated_objects_->sweep_sphere(sweep);
                game::sweep_hulls(sweep, vehicles_, sweep.radius, conn_->standing_on());
            };
        });
        // OP_RequestClientZoneChange: DoTeleportB on the player (a #goto in this zone moves without zoning).
        conn_->set_teleport_handler([this](const game::TeleportBArgs& a) { teleport_b(a, "zone change request"); });
        // The slash commands whose original works on the Actions window's state (net::GameConnection::
        // set_app_commands).
        conn_->set_app_commands([this](std::string_view handler, const std::string& args) {
            if (handler == "Cmd_stopsocial") { // Cmd_stopsocial @0x4e8a80: Social_Stop(-1, 0)
                if (actions_ui_) actions_ui_->stop_social();
                return true;
            }
            if (handler == "Cmd_bodytint") { // Cmd_bodytint @0x4ebca0: toggles CBodyTintWnd
                if (ui_api_) ui_api_->toggle("BodyTintWnd");
                return true;
            }
            if (handler == "Cmd_facepick") { // Cmd_facepick @0x4ebc80: __ExecuteCmd(0x1ec, 1, 0)
                player_customization_key();
                return true;
            }
            if (handler != "Cmd_doability" || !actions_ui_) return false;
            actions_ui_->doability_command(*conn_, stats_ui_ ? stats_ui_->character() : nullptr, ability_view(), args,
                                           [this](std::string_view name) { return use_ability_named(ui_host_, name); });
            return true;
        });
    }
    // The player's own move, turn or strafe keys this frame (not a script's /keypress): they end /nav's walk, and
    // they alone end /follow when its mesh help strafed (below).
    bool player_moved = false;
    bool player_autorun_pressed = false;
    for (std::size_t i = 0; !conn_->server_frozen() && i < key_events_.size(); ++i) {
        const auto& e = key_events_[i];
        if ((i < player_keys || i >= pad_first) && e.down && e.command == 0) player_autorun_pressed = true;
        if ((i < player_keys || i >= pad_first) && e.down && e.command >= game::mechanics::kCmdForward &&
            e.command <= game::mechanics::kCmdStrafeRight)
            player_moved = true;
    }
    // The keys and clicks act once a drawn frame: the key map's own commands, placing, the item clicks, the test
    // drivers. (Before the movement, as they ran before; ahead of /follow and /nav now, since those run per step.)
    if (showing_box()) {
        // (step 4d, this window moving the body: the movement keys went to the movement above; the rest by home)
        bool refused = false, acted = false;
        for (const auto& e : key_events_) route_box_key(e, false, refused, acted);
        if (refused) refuse_box_input();
        box_world_click();
    } else {
        // A window taking the keyboard still leaves the scripts' /keypress and the pad to act.
        for (std::size_t i = 0; i < key_events_.size(); ++i) {
            if (!keys && i < player_keys && key_events_[i].command != static_cast<int>(game::KeyCommand::FULLSCREEN)) continue;
            automated_input_ = i >= player_keys && i < pad_first;
            key_command(key_events_[i]);
        }
        automated_input_ = false;
        if (keys) update_combat_input();
        else update_placement();
    }
    if (!showing_box()) { // (a shown box's clicks in the world and on items are not taken yet)
        update_item_input();
        update_iso_clicks(player_moved);
        update_iso_hover();
    }
    // --auto-keys: one key command pressed and released every 2 s, 6 s after zoning in.
    if (!showing_box() && !opts_.auto_keys.empty() && std::chrono::duration<float>(Clock::now() - zone_entered_).count() > 6.0f &&
        Clock::now() - auto_key_time_ > std::chrono::seconds(2)) {
        auto_key_time_ = Clock::now();
        std::size_t comma = opts_.auto_keys.find(',');
        std::string name = opts_.auto_keys.substr(0, comma);
        opts_.auto_keys = comma == std::string::npos ? std::string() : opts_.auto_keys.substr(comma + 1);
        // "UI:<screen>:<child>" clicks a stock window's child, "LIST:<screen>:<child>:<row>[:<column>]" a list row
        // (the Lua windows' clicks, as a mouse click there makes them); MENU / MENUROW a context menu.
        auto parts = [](const std::string& v) {
            std::vector<std::string> out;
            for (std::size_t at = 0;;) {
                std::size_t c = v.find(':', at);
                out.push_back(v.substr(at, c == std::string::npos ? std::string::npos : c - at));
                if (c == std::string::npos) break;
                at = c + 1;
            }
            return out;
        };
        if (auto p = parts(name); ui_api_ && p.size() >= 4 && p[0] == "MENU") {
            // "MENU:<screen>:<x>:<y>" right-clicks a stock window there (its context menu)
            bool ok = ui_api_->context_menu(p[1], static_cast<float>(std::atof(p[2].c_str())),
                                            static_cast<float>(std::atof(p[3].c_str())));
            log::info("auto key {}: {}", name, ok ? "menu open" : "no menu");
        } else if (p.size() >= 2 && ui_api_ && p[0] == "INSPECT") {
            // "INSPECT:<slot>[:<bag index>]" right-clicks a possessions slot (an item's display, a bag's window)
            ui_api_->right_click_item(net::ItemSlot::possessions(static_cast<std::int16_t>(std::atoi(p[1].c_str())),
                                                                 static_cast<std::int16_t>(p.size() >= 3 ? std::atoi(p[2].c_str()) : -1)));
            log::info("auto key {}: inspected", name);
        } else if (p.size() >= 2 && conn_ && p[0] == "PREVIEW") {
            // "PREVIEW:<slot>[:<bag index>]" Alt + right-clicks a possessions slot (the item preview)
            conn_->right_click_item(net::ItemSlot::possessions(static_cast<std::int16_t>(std::atoi(p[1].c_str())),
                                                               static_cast<std::int16_t>(p.size() >= 3 ? std::atoi(p[2].c_str()) : -1)),
                                    {false, false, true});
            log::info("auto key {}: preview asked", name);
        } else if (ui_api_ && p[0] == "CORPSE") {
            // "CORPSE[:<name>]" targets the nearest corpse (whose name starts with <name>)
            std::uint32_t best = 0;
            float best_d = 1e9f;
            for (const auto& [id, sp] : conn_->world().spawns) {
                float d = glm::distance(sp.position, feet_);
                if (sp.is_corpse && (p.size() < 2 || sp.name.rfind(p[1], 0) == 0) && d < best_d) best = id, best_d = d;
            }
            if (best) conn_->set_target(best);
            log::info("auto key {}: target {}", name, best);
        } else if (p[0] == "OBJECT") {
            // "OBJECT[:<name>]" clicks the nearest ground object (whose name starts with <name>): a world container
            std::uint32_t best = 0;
            float best_d = 1e9f;
            for (const auto& o : conn_->ground_objects()) {
                float d = glm::distance(o.position, feet_);
                if ((p.size() < 2 || o.name.rfind(p[1], 0) == 0) && d < best_d) best = o.drop_id, best_d = d;
            }
            bool ok = best && conn_->click_object(best);
            log::info("auto key {}: object {} {:.1f} away{}", name, best, best_d, ok ? "" : ", not clicked");
        } else if (p.size() >= 2 && (p[0] == "PICK" || p[0] == "WORLDSLOT")) {
            // "PICK:<slot>[:<bag index>]" left-clicks a possessions slot, "WORLDSLOT:<n>" an open world container's
            net::ItemSlot s = p[0] == "PICK" ? net::ItemSlot::possessions(static_cast<std::int16_t>(std::atoi(p[1].c_str())),
                                                                         static_cast<std::int16_t>(p.size() >= 3 ? std::atoi(p[2].c_str()) : -1))
                                             : net::ItemSlot{net::kInvWorld, static_cast<std::int16_t>(std::atoi(p[1].c_str())), -1, -1, 0, 0};
            // a fourth part holds the keys held: s Shift, c Ctrl ("PICK:28:-1:c" a Ctrl+click on slot 28)
            const std::string held = p.size() >= 4 ? p[3] : std::string();
            conn_->click_slot(s, held.find('s') != std::string::npos, held.find('c') != std::string::npos);
            log::info("auto key {}: clicked", name);
        } else if (p.size() >= 2 && p[0] == "RPICK") {
            // "RPICK:<slot>[:<bag index>[:<keys>]]" right-clicks a possessions slot with the keys held (s, c, a)
            const std::string held = p.size() >= 4 ? p[3] : std::string();
            auto r = conn_->right_click_item(
                net::ItemSlot::possessions(static_cast<std::int16_t>(std::atoi(p[1].c_str())),
                                           static_cast<std::int16_t>(p.size() >= 3 ? std::atoi(p[2].c_str()) : -1)),
                {held.find('s') != std::string::npos, held.find('c') != std::string::npos, held.find('a') != std::string::npos});
            log::info("auto key {}: right-clicked ({})", name, static_cast<int>(r));
        } else if (p[0] == "WORLDCOMBINE") {
            // "WORLDCOMBINE" presses the open world container's Combine
            conn_->combine_world_container();
            log::info("auto key {}: combine", name);
        } else if (p[0] == "GIVE") {
            // "GIVE" drops the cursor's item or coin on the target, as a left click on it does (a trade's request)
            conn_->give_to(conn_->world().target_id);
            log::info("auto key {}: give to {}", name, conn_->world().target_id);
        } else if (p[0] == "LOOT") {
            // "LOOT" loots the target, as a right click on the corpse does (a server's client may take /loot over)
            conn_->loot(conn_->world().target_id);
            log::info("auto key {}: loot {}", name, conn_->world().target_id);
        } else if (p.size() >= 3 && ui_api_ && p[0] == "MENUROW") {
            // "MENUROW:<menu>:<row>" chooses a row of an open context menu (0-based)
            bool ok = ui_api_->menu_click(std::atoi(p[1].c_str()), std::atoi(p[2].c_str()));
            log::info("auto key {}: {}", name, ok ? "chosen" : "no such row");
        } else if (ui_api_ && p.size() >= 3 && p[0] == "HOTBTN") {
            // "HOTBTN:<screen>:<child>[:right|rightheld]" clicks a hot bar's button (places the cursor's hot button,
            // else presses it; an empty one's click and a held right button open its menu)
            bool ok = ui_api_->click_hot_button(p[1], p[2], p.size() >= 4 ? std::string_view(p[3]) : "left");
            log::info("auto key {}: {}", name, ok ? "clicked" : "no such button");
        } else if (p[0] == "RCLICK") {
            // "RCLICK" right-clicks the target (its window: a merchant, a buyer, ...)
            bool ok = right_click_spawn(conn_->world().target_id);
            log::info("auto key {}: {}", name, ok ? "right-clicked" : "nothing");
        } else if (ui_api_ && p.size() >= 4 && p[0] == "TEXT") {
            // "TEXT:<screen>:<child>:<text>" sets an edit box's text as typing it would
            bool ok = ui_api_->set_child_text(p[1], p[2], p[3]);
            log::info("auto key {}: {}", name, ok ? "typed" : "no such edit");
        } else if (ui_api_ && p.size() >= 4 && p[0] == "DLIST") {
            // "DLIST:<screen>:<list>:<row>" double-clicks a list row
            bool ok = ui_api_->double_click_list(p[1], p[2], std::atoi(p[3].c_str()));
            log::info("auto key {}: {}", name, ok ? "double-clicked" : "no such list");
        } else if (ui_api_ && p.size() >= 4 && p[0] == "COMBO") {
            // "COMBO:<screen>:<child>:<index>" picks a combo box choice (the child may hold ':', a list cell's box)
            std::string child = p[2];
            for (std::size_t i = 3; i + 1 < p.size(); ++i) child += ":" + p[i];
            bool ok = ui_api_->select_combo(p[1], child, std::atoi(p.back().c_str()));
            log::info("auto key {}: {}", name, ok ? "picked" : "no such combo box");
        } else if (ui_api_ && p.size() >= 3 && (p[0] == "UI" || p[0] == "LIST")) {
            // "UI:<screen>:<child>:<button>" another button phase ("rightup": a quick right click)
            bool ok = p[0] == "UI" ? ui_api_->click_child(p[1], p[2], p.size() >= 4 ? p[3] : std::string("left"))
                                   : p.size() >= 4 && ui_api_->click_list(p[1], p[2], std::atoi(p[3].c_str()),
                                                                          p.size() >= 5 ? std::atoi(p[4].c_str()) : 0);
            log::info("auto key {}: {}", name, ok ? "clicked" : "no such child");
        } else if (auto cmd = game::command_by_name(name)) {
            log::info("auto key {} ({}): target {} stand state {}", name, *cmd, conn_->world().target_id,
                      conn_->player_status().stand_state);
            for (bool down : {true, false}) {
                game::KeyMap::Event e{*cmd, down};
                if (game::mechanics::is_movement_command(*cmd))
                    movement_command(*cmd, down, conn_->player_status().stand_state != net::kStandFreeze);
                else
                    key_command(e);
            }
            log::info("auto key {} done: target {} stand state {}", name, conn_->world().target_id,
                      conn_->player_status().stand_state);
        } else {
            log::warn("auto key {}: no such command", name);
        }
    }
    if (!showing_box() && opts_.auto_target && conn_->world().target_id == 0) {
        opts_.auto_target = false;
        auto id = game::nearest_npc(conn_->world(), feet_, yaw_, 1e6f, 0);
        if (!id) id = game::nearest_npc(conn_->world(), feet_, yaw_ + glm::pi<float>(), 1e6f, 0);
        if (id) {
            yaw_ = game::heading_to_yaw(game::heading_to(feet_, conn_->world().spawns.at(id).position));
            conn_->set_target(id);
            conn_->consider();
        }
    }
    // The game rules run once per step of the game clock (core/step_clock.h, docs/mechanics.md "Frame rate"): none,
    // one or several per drawn frame. A step is ProcessControls, /follow and /nav steering, the physics, the collision
    // pass and the position report, as the original ran them once per frame at 60 frames a second.
    const MovementKeys frame_keys = mk;
    motion_.jumped = motion_.land_sound = false; // this frame's events, gathered over its steps
    motion_.water_sounds.clear();
    motion_.fall_damage.reset();
    auto run_step = [&](const core::StepClock::Step& st) {
        // Query extensions before retaining any pointers into the received actor set.
        movement_.set_instant_mount_acceleration(conn_->instant_mount_acceleration());
        mk = frame_keys;
        const glm::vec3 step_from_feet = feet_;
        const float step_from_yaw = yaw_, step_from_pitch = pitch_;
        const float dt_step = st.elapsed_ms ? static_cast<float>(st.elapsed_ms) / 1000.0f : dt;
        const double nav_now = std::chrono::duration<double>(start_time_.time_since_epoch()).count() +
                               static_cast<double>(st.ms) / 1000.0;
        // What the navigation steers by (app/navigator.h): last frame's place, water and breath.
        const Navigator::Frame nf = player_step_.nav_frame(*conn_, nav_now, player_moved);
        // /follow (app/player_step.h): the heading, autorun and run mode, with the mesh's help where it is on.
        const auto followed = player_step_.follow(*conn_, nav_.get(), collision_ ? &*collision_ : nullptr,
                                                  zone_ ? &zone_->regions : nullptr, nf, mk, player_moved,
                                                  player_autorun_pressed, dt_step, nav_now);
        if (followed.pitch_set) wheel_follow_pitch_offset_ = 0.0f;
        const auto& enhanced_profile = followed.enhanced_profile;
        // Navigation (app/navigator.h): /nav and /moveto steer as /follow does, by the heading and the movement keys,
        // so the walk keeps the movement rules. The player's own turn, move or strafe keys end it, as they end /follow.
        if (nav_ && !conn_->eye_id())
            if (player_step_.apply_nav(*conn_, *nav_, nf, mk)) wheel_follow_pitch_offset_ = 0.0f;
        abilities_test(mk);
        melee_test(mk);
        // The isometric camera's mouse look turns the camera alone: to the controls it is the camera behind the
        // player (6) with no look, so the turn keys turn and the buttons do not run.
        mk.mouse_look = mouse_look_.active && !iso();
        mk.both_buttons = mouse_look_.both_buttons && !iso();
        mk.camera_index = iso() || game::is_shoulder_camera(camera_type_) ? game::kCameraWheelFollow : camera_type_;
        mk.wheel_follow_pitch_offset = game::is_wheel_camera(camera_type_) ? wheel_follow_pitch_offset_ : 0.0f;
        if (camera_type_ > game::kCameraFirstPerson && camera_type_ < game::kCameraWheelFollow) {
            const game::UserCamera& f = cameras_[camera_type_].f;
            mk.camera = {f.height, f.pitch, f.distance, f.heading};
            mk.camera_active = game::camera_active(camera_type_);
        } else {
            mk.camera = {};
            mk.camera_active = false;
        }
        float since_zone_in = std::chrono::duration<float>(Clock::now() - zone_entered_).count();
        ZoneMoveWorld world(collision_ ? &*collision_ : nullptr, world_objects_.get(), zone_ ? &zone_->regions : nullptr);
        world.set_animated(animated_objects_ ? &*animated_objects_ : nullptr);
        update_vehicles();
        world.set_vehicles(&vehicles_, conn_->standing_on());
        update_npc_bodies();
        world.set_npcs(&npc_bodies_);
        {
            const auto& rules = conn_->server_rules();
            if (collision_) collision_->set_solid_ladders(!(rules && rules->configured && !rules->solid_ladders));
        }
        // The passable ladders, and while /nav or /stick moves the player, the doors not shut do not block it
        // (Navigator::passes_open_doors). The other spawns' contact probes follow the same rules (update()).
        world.apply_rules(conn_->server_rules(), conn_->doors(), nav_ && nav_->passes_open_doors());
        move_test_.drive(since_zone_in, mk, yaw_, pitch_, movement_, *conn_, zone_ ? &*zone_ : nullptr, &world, feet_);
        // Dead: no moving until the server moves us to the bind point.
        if (conn_->player_status().dead) mk = MovementKeys{};
        // Walls and floors: the original's swept sphere (game/swept_sphere.h)
        // against the zone's mesh and the doors, through DoCollisionMovement
        // (app/player_movement.cpp).
        update_riding();
        if (const game::Spawn* me = game::controlled_spawn(conn_->world())) {
            // AvatarHeight, the sweep radius and the race follow the controlled spawn (app/player_step.h): the player,
            // or the mount it rides.
            player_step_.fit_body(*me);
            // 0x406740: the duck track's length (L08, or CRCH_BA_1 on an EQG skeleton: the actor's vtable +0xbc, as
            // the bone groups ask it) caps the jump's crouch window.
            const assets::AnimationClip* duck_clip = nullptr;
            std::shared_ptr<const assets::CharacterModel> body_model;
            if (actor_renderer_) body_model = actor_renderer_->model_for(*me);
            else if (portable_actors_) {
                if (auto choice = portable_actors_->request_model(*me, core::JobPriority::Highest))
                    body_model = choice->model;
            }
            if (body_model) duck_clip = body_model->clip(game::mechanics::jump_duck_clip(body_model->eqg));
            movement_.set_crouch_window(game::mechanics::jump_crouch_window(duck_clip));
            movement_.set_jump_animation(actor_renderer_ ? actor_renderer_->jump_animation_playing(me->id) :
                                         portable_actors_ ? portable_actors_->jump_animation_playing(me->id) : std::nullopt);
            movement_.set_touch_context(me->heights.height, static_cast<std::int32_t>(conn_->zone_id()));
            movement_.set_touch_handler([this](std::uint8_t id) { return touching_switch(id); });
        }
        // The player as a rider for the doors' next ProcessSwitches frame (app/player_step.h).
        player_step_.set_door_riders(*conn_, world_objects_.get());
        // The find path's points go on the zone's floor (PlayerPath's floor probes).
        conn_->set_path_floor([this](const glm::vec3& p, float step_up) -> std::optional<float> {
            return collision_ ? collision_->floor_below(p, step_up) : std::nullopt;
        });
        {
            // Spells that landed on us since the last frame (EQ_Character::HitBySpell).
            auto landing = conn_->take_landing_effects();
            auto& body = local_body_movement_ ? *local_body_movement_ : movement_;
            if (landing.velocity_change != glm::vec3(0.0f)) body.push(landing.velocity_change);
            if (landing.heading) {
                if (local_body_movement_) local_body_yaw_ = game::heading_to_yaw(*landing.heading);
                else yaw_ = game::heading_to_yaw(*landing.heading);
            }
        }
        const auto now_ms = static_cast<std::uint32_t>(st.ms + 1); // the step's time (as Clock::now() - start_time_ + 1)
        // The zone objects' moving parts where their animation has them at this step.
        if (animated_objects_) animated_objects_->set_time(zone_animation_ms(st.ms));
        {
            // Hailstone keeps combat active on a target change by default. The optional guard follows
            // DoPassageOfTime (0x45dc59): warn about a red-con target outside the group and stop combat.
            const auto& w = conn_->world();
            if (w.target_id != frame_target_ && !showing_box()) { // (a shown box's guard is the box's)
                frame_target_ = w.target_id;
                const game::Spawn* me = w.player();
                auto t = w.spawns.find(w.target_id);
                if (me && t != w.spawns.end() && conn_->auto_attack() &&
                    config_.get_bool("combat.red_con_attack_guard", false)) {
                    const auto& g = conn_->group();
                    const std::string& name = t->second.name;
                    bool grouped = g.active && (g.has_member(game::display_name(name)) || g.has_member(name));
                    if (!grouped && game::red_con_tip_due(target_manager_, t->first, me->level, t->second.level)) {
                        if (ui_api_) ui_api_->activate_tip(0x20);
                        conn_->set_auto_attack(false);
                        conn_->set_auto_fire(false);
                    }
                }
            }
        }
        // Melee's swing timers before the movement update (app/player_step.h).
        const game::mechanics::Character* melee_ch = stats_ui_ ? stats_ui_->character() : nullptr;
        const auto melee = player_step_.melee_before(*conn_, actions_ui_.get(), melee_ch, player_ready_,
                                                     [this] { return ability_view(); });
        // At the helm of a small boat (OP_ControlBoat, game/boats.h steer_boat): the movement keys sail it; the player
        // stands still on its deck and is carried.
        const bool at_helm =
            player_step_.steer_at_helm(*conn_, mk, dt_step, zone_ ? &zone_->regions : nullptr, world);
        // The isometric camera: the movement keys point relative to the camera (game::iso_move).
        movement_.set_key_override(at_helm ? std::nullopt : iso_key_override());
        conn_->capture_motion(showing_box()); // (step 4d: what the step tells the server goes to the box)
        PlayerMovement::Frame frame = movement_.update(mk, yaw_, pitch_, dt_step * 1000.0f, now_ms, *conn_,
                                                       zone_ ? &zone_->regions : nullptr, floor_offset_, &world, melee_ch,
                                                       st.elapsed_ms);
        conn_->capture_motion(false);
        if (local_body_movement_) {
            local_body_pitch_ = movement_.controls_state().local.pitch * glm::pi<float>() / 256.0f;
            auto body = local_body_movement_->update({}, local_body_yaw_, local_body_pitch_, dt_step * 1000.0f,
                now_ms, *conn_, zone_ ? &zone_->regions : nullptr, local_body_height_, &world, melee_ch,
                st.elapsed_ms, true);
            conn_->set_player_motion(body.feet + glm::vec3(0, 0, local_body_height_),
                                     game::yaw_to_heading(local_body_yaw_), body.velocity, body.moving);
            if (const auto recovery = conn_->report_underworld_crossing())
                teleport_b(*recovery, "underworld recovery");
            conn_->set_air_supply(local_body_movement_->air_supply());
            conn_->set_player_environment(body.feet_wet, body.body_wet, body.fly_mode);
            conn_->set_standing_on(local_body_movement_->standing_on());
            set_actor_motion({true, body.velocity, body.speed_run, body.feet_wet, body.body_wet,
                              body.speed_heading, conn_->auto_attack(), false, body.colliding_type});
        }
        if (showing_box()) {
            // Step 4d: what the step asks of the character, the box does (its melee, its stand state, its loot).
            using K = net::box::MotionEventKind;
            for (const std::int32_t slot : frame.attacks) conn_->add_motion_event({K::Attack, slot});
            if (frame.stand_state)
                conn_->add_motion_event({K::StandState, static_cast<std::int32_t>(*frame.stand_state),
                                         room_to_stand() ? 1 : 0});
            if (frame.sit_toggle) conn_->add_motion_event({K::SitToggle});
            if (frame.close_loot) conn_->add_motion_event({K::CloseLoot});
            if (frame.stand_state) conn_->set_stand_state(*frame.stand_state, room_to_stand()); // (the copy's, at once)
            box_drive_frame_ = {frame.speed_heading, frame.feet_wet, frame.fly_mode,
                                static_cast<std::uint8_t>(frame.colliding_type), frame.moving};
        } else {
            if (actions_ui_) player_step_.melee_after(*conn_, *actions_ui_, melee_ch, melee, frame);
        }
        for (const auto& line : frame.messages) game_view_.chat.add(ui::ChatChannel::System, line);
        conn_->set_speed_run(frame.speed_run); // the spell book refuses to open while it is above 0
        if (!showing_box()) {
            if (frame.stand_state && !local_body_movement_) conn_->set_stand_state(*frame.stand_state, room_to_stand());
            // ProcessControls' forward key while unable to move, with AllowAutoStand: CEverQuest::Sit stands a sitting
            // player up; a looting one has the loot window closed.
            if (frame.sit_toggle) conn_->sit_toggle();
            if (frame.close_loot) conn_->end_loot();
        }
        pitch_ = std::clamp(frame.pitch, -1.5f, 1.5f); // LookSpring, the look keys
        // The camera keys moved the active camera (cameras 1..5; the camera behind the player is this client's and
        // takes none: its pan and pitch keys do nothing here).
        if (frame.camera && camera_type_ > game::kCameraFirstPerson && camera_type_ < game::kCameraWheelFollow) {
            game::GameCamera& cam = cameras_[camera_type_];
            cam.f.height = frame.camera->pan;
            cam.f.distance = frame.camera->distance;
            cam.f.heading = frame.camera->heading;
            if (frame.camera_pitch_set) game::set_camera_pitch(camera_type_, cam, frame.camera->pitch);
        }
        move_test_.observe(since_zone_in, frame, movement_, *conn_);
        const glm::vec3 feet_before = feet_;
        feet_ = frame.feet;
        // Boats (app/player_step.h): the deck hold after a zone-in, and climbing aboard from the water.
        player_step_.hold_on_boat(*conn_, since_zone_in, feet_before);
        player_step_.climb_aboard(*conn_, frame, mk, world);
        // EQPlayer::TurnOffAutoFollow; not for the strafe /follow's mesh help pressed itself (the player's own keys still).
        if (frame.follow_off && conn_->follow_target() && (!follow_assist_strafed_ || player_moved) &&
            (!enhanced_profile || (enhanced_profile->flags & game::FollowCancelOnMove))) {
            if (showing_box()) conn_->add_motion_event({net::box::MotionEventKind::FollowOff});
            else conn_->stop_follow(true);
        }
        if (!local_body_movement_)
            set_actor_motion({true, frame.velocity, frame.speed_run, frame.feet_wet, frame.body_wet,
                              frame.speed_heading, conn_->auto_attack(), camera_type_ == game::kCameraFirstPerson,
                              frame.colliding_type});
        motion_.moving = frame.moving;
        motion_.running = frame.running;
        motion_.wet = frame.wet;
        motion_.flying = frame.flying;
        motion_.jumped = motion_.jumped || frame.jumped;
        motion_.land_sound = motion_.land_sound || frame.land_sound;
        motion_.water_sounds.insert(motion_.water_sounds.end(), frame.water_sounds.begin(), frame.water_sounds.end());
        if (frame.fall_damage && !motion_.fall_damage) motion_.fall_damage = frame.fall_damage;
        if (!local_body_movement_) {
            // The step's result to the connection, then underworld recovery and the zone lines (app/player_step.h).
            player_step_.report(*conn_, frame, zone_ ? &zone_->regions : nullptr, collision_ ? &*collision_ : nullptr,
                                riding_id_ || conn_->eye_id());
        } else {
            // An Eye has the controls: its motion goes out under the player's id; the player's own body reports
            // itself (local_body_movement_ above).
            last_velocity_ = frame.velocity;
            last_speed_run_ = frame.speed_run;
            motion_body_wet_ = frame.body_wet;
            motion_head_wet_ = frame.head_wet;
            yaw_ = frame.yaw;
            if (riding_id_ || conn_->eye_id())
                conn_->set_controlled_motion(feet_ + glm::vec3(0, 0, floor_offset_), game::yaw_to_heading(yaw_),
                                             frame.velocity, frame.speed_run, frame.body_wet, frame.feet_wet,
                                             frame.colliding_type, frame.speed_heading);
            // +0x2d4 (the movement's pTouchingSwitch, game/mechanics/touching_switch.h): the trader stall check.
            if (std::int32_t ts = movement_.touching_switch(); ts >= 0)
                conn_->set_touching_switch(static_cast<std::uint8_t>(ts));
            else conn_->set_touching_switch(std::nullopt);
        }
        // What this step moved and turned, for the drawing between it and the next (below).
        step_move_ = feet_ - step_from_feet;
        if (glm::length(step_move_) > 20.0f) step_move_ = glm::vec3(0.0f); // a placement or a teleport: not drawn across
        step_turn_ = std::remainder(yaw_ - step_from_yaw, glm::two_pi<float>());
        step_pitch_ = pitch_ - step_from_pitch;
    };
    for (const auto& st : frame_steps_) run_step(st);
    if (showing_box() && box_drive_) send_box_motion(player_moved); // (step 4d: the steps' result to the box)
    iso_turn_keys(dt);
    wheel_zoom(in.wheel);
    place_camera(dt);
}

void ClientApp::wheel_zoom(float wheel) {
    if (wheel == 0.0f) return;
    // The wheel (CEverQuest::MouseWheelHandler) is __ProcessMouseEvents', which stops at a locked interface. It
    // zooms between first person and the camera behind the player; in the cameras 1..5 it does nothing.
    const bool wheel_zooms = !conn_->placement().active() && !ui_.wants_mouse() && mouse_wheel_zoom_ &&
                             !conn_->interface_locked();
    if (wheel_zooms && iso()) {
        game::iso_zoom(iso_camera_, wheel, iso_settings_);
    } else if (wheel_zooms && (camera_type_ == game::kCameraFirstPerson || game::is_wheel_camera(camera_type_))) {
        const float distance = game::wheel_zoom_target(camera_distance_, wheel, max_camera_distance_);
        if (game::is_wheel_camera(camera_type_)) {
            camera_selection_.set_zoom(distance); // place_camera glides there, and into first person at 0
        } else if (distance > 0.0f) {
            set_camera_type(game::kCameraWheelFollow);
            camera_selection_.set_zoom(distance);
            drawn_camera_distance_ = std::min(game::kWheelFirstPerson, distance);
        }
    }
}

void ClientApp::place_camera(float dt, std::optional<float> body_yaw) {
    if (game::is_wheel_camera(camera_type_)) {
        drawn_camera_distance_ = game::ease_wheel_distance(drawn_camera_distance_, camera_distance_, dt);
        if (camera_distance_ <= 0.0f && drawn_camera_distance_ <= game::kWheelFirstPerson)
            set_camera_type(game::kCameraFirstPerson);
    }
    // Drawn between the last two steps (core/step_clock.h): the camera is where the player was a share of a step ago
    // (1 - alpha of what the last step moved and turned); the mouse's turn since then is in yaw_ already. In
    // per-frame mode alpha is 1: where the step left it.
    const float behind = 1.0f - step_clock_.alpha();
    const bool seated = conn_->world().player() && conn_->world().player()->mount_id; // the eye follows the mount
    // The body (and the mount it rides) is drawn there too, not eased toward it as other spawns are: eased, it trailed
    // the camera by a twelfth of a second, which showed most when strafing in the camera behind the player.
    conn_->set_player_drawn(feet_ + glm::vec3(0.0f, 0.0f, floor_offset_) - behind * step_move_,
                            game::yaw_to_heading(body_yaw.value_or(yaw_ - behind * step_turn_)));
    const bool wheel_follow = game::is_wheel_camera(camera_type_);
    camera_.yaw = yaw_ - behind * step_turn_ + (wheel_follow ? chase_heading_ : 0.0f);
    const float orbit_pitch = wheel_follow ? wheel_follow_pitch_offset_ : 0.0f;
    camera_.pitch = std::clamp(pitch_ - behind * step_pitch_ + orbit_pitch, -1.5f, 1.5f);
    const glm::vec3 eye = eye_position(camera_type_ == game::kCameraFirstPerson) -
                          (seated ? glm::vec3(0.0f) : behind * step_move_);
    camera_focus_eye_ = eye;
    camera_.position = first_person_sit_position(dt).value_or(eye);
    if (iso()) {
        update_iso_camera(feet_ - behind * step_move_, dt);
    } else if (camera_type_ > game::kCameraFirstPerson && camera_type_ < game::kCameraWheelFollow) {
        update_game_camera(feet_ - behind * step_move_);
    } else if (wheel_follow) {
        // Behind and above the player; stopped where scenery is in the way, as the cameras 1..5 are.
        camera_.position = game::wheel_follow_position(eye, -camera_.forward(), drawn_camera_distance_, camera_sweep(),
                                                      camera_type_, shoulder_offset_);
    }
    if (opts_.watch.starts_with("object:")) {
        // Testing: look at ground object N from --camera-distance.
        auto id = static_cast<std::uint32_t>(std::strtoul(opts_.watch.c_str() + 7, nullptr, 10));
        for (const auto& o : conn_->ground_objects()) {
            if (o.drop_id != id) continue;
            float face = game::heading_to_yaw(o.heading) + glm::radians(opts_.watch_turn);
            float dist = camera_distance_ > 0.0f ? camera_distance_ : 15.0f;
            camera_.position = o.position + glm::vec3(std::cos(face) * dist, std::sin(face) * dist, dist * 0.5f);
            glm::vec3 to = o.position - camera_.position;
            camera_.yaw = std::atan2(to.y, to.x);
            camera_.pitch = std::atan2(to.z, glm::length(glm::vec2(to.x, to.y)));
        }
    } else if (opts_.watch.starts_with("door")) {
        // Testing: "door" looks at the --auto-door door, "door:N" at door N,
        // from --camera-distance along the door's heading, a little above it.
        std::uint8_t id = opts_.watch.size() > 5 ? static_cast<std::uint8_t>(std::atoi(opts_.watch.c_str() + 5)) : auto_door_id_;
        if (const game::Door* d = conn_->door(id)) {
            glm::vec3 at = d->world_position() + glm::vec3(0, 0, 4.0f);
            float face = game::heading_to_yaw(d->default_heading) + glm::radians(opts_.watch_turn);
            float dist = camera_distance_ > 0.0f ? camera_distance_ : 25.0f;
            camera_.position = at + glm::vec3(std::cos(face) * dist, std::sin(face) * dist, 6.0f);
            glm::vec3 to = at - camera_.position;
            camera_.yaw = std::atan2(to.y, to.x);
            camera_.pitch = std::atan2(to.z, glm::length(glm::vec2(to.x, to.y)));
        }
    } else if (!opts_.watch.empty()) {
        // Testing: look at the nearest spawn whose name contains opts_.watch.
        const game::Spawn* best = nullptr;
        float best_d = 0.0f;
        for (const auto& [id, sp] : conn_->world().spawns) {
            if (id == conn_->world().player_id || sp.name.find(opts_.watch) == std::string::npos) continue;
            float d = glm::distance(sp.position, feet_);
            if (!best || d < best_d) {
                best = &sp;
                best_d = d;
            }
        }
        if (best) {
            glm::vec3 at = best->display_valid ? best->display_position : best->position;
            // In front of it, pulled in when scenery is in the way.
            float face = game::heading_to_yaw(best->display_valid ? best->display_heading : best->heading);
            glm::vec3 dir(std::cos(face), std::sin(face), 0.0f);
            float dist = camera_distance_ > 0.0f ? camera_distance_ : 15.0f;
            glm::vec3 eye_at = at + glm::vec3(0, 0, 2.0f);
            if (collision_)
                for (; dist > 2.0f && !collision_->line_of_sight(eye_at, eye_at + dir * (dist + 1.0f)); dist *= 0.8f) {}
            camera_.position = eye_at + dir * dist;
            glm::vec3 to_spawn = at - camera_.position;
            camera_.yaw = std::atan2(to_spawn.y, to_spawn.x);
            camera_.pitch = std::atan2(to_spawn.z, glm::length(glm::vec2(to_spawn.x, to_spawn.y)));
        }
    }
    const game::Spawn* me = conn_->world().player();
    if (ui_host_.customization_shown && me) {
        // The player customization window in game: AboutToShow's SetCameraType(7) puts the view on Cameras[7], the
        // EQCamera_User of character creation, placed by the window's calls as there (its face camera from the
        // player's heading, CharSelect_PositionCameraForModel when a step zooms; game/char_select_camera.h) and
        // updated by EQCamera_User::vf2 with GameState 5's clamps (distance 2..200, height 0..30). The player is
        // drawn (hidden_spawn). AboutToHide's RestoreSavedCameraType gives the client's camera back below.
        if (!customization_camera_on_) {
            customization_camera_on_ = true;
            customization_saved_fov_ = camera_.fov_units;
            customization_camera_ = {};
        }
        game::CCreateInputs cc_in = ccreate_inputs_for(*me, conn_->world().height_tables.get());
        cc_in.heading = game::yaw_to_heading(yaw_); // PlayerBase +0x80
        for (const auto& call : std::exchange(ui_host_.customization_camera, {}))
            if (auto fov = game::customization_camera(customization_camera_, call, cc_in).fov) camera_.fov_units = *fov;
        game::UserCameraTarget target;
        target.position = feet_ + glm::vec3(0, 0, floor_offset_);
        target.eye_height = game::eye_height(me->heights, me->race, me->mount_id != 0);
        game::UserCameraPose pose = game::user_camera_update(customization_camera_, target, true);
        camera_.position = pose.position;
        camera_.yaw = game::heading_to_yaw(pose.heading);
        camera_.pitch = pose.pitch * glm::pi<float>() / 256.0f;
    } else if (customization_camera_on_) {
        customization_camera_on_ = false;
        camera_.fov_units = customization_saved_fov_;
    }
}

} // namespace hailstone::app::client_internal
