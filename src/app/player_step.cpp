#include "app/player_step.h"

#include <algorithm>
#include <array>
#include <bit>
#include <format>

#include "app/world_objects.h"
#include "assets/regions.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "game/collision.h"
#include "game/cameras.h"
#include "game/coords.h"
#include "game/distance.h"
#include "game/follow.h"
#include "game/mechanics/character.h"
#include "game/mechanics/collision_movement.h"
#include "game/boats.h"
#include "game/clicks.h"
#include "game/race_models.h"
#include "game/mechanics/touching_switch.h"
#include "game/zone_names.h"
#include "game/spawn_heights.h"
#include "net/game_connection.h"

namespace hailstone::app {

bool PlayerStep::enter_zone(const net::GameConnection& conn, const assets::ZoneRegions* regions) {
    const game::Spawn* me = conn.world().player();
    if (!me) return false;
    // AvatarHeight (+0x138): EQPlayer::SetHeights' moddat.ini ROffset (3.125 for the player races, which have
    // none) times the classic model scale (size x 0.2); the spawn's z is the feet plus this. (Measuring it from
    // the server's z over the floor kept any offset a saved position carried, and the collision sphere sits on it.)
    // CreatePlayerActor's in-world test: the spawn's position (its own OP_ZoneEntry record), raised by 2 up to four
    // times while it is outside the world's regions, else the zone's safe point; no horizontal push-out. The
    // feet are AvatarHeight below it (game/spawn_heights.h); the first landing check stands it on the floor.
    glm::vec3 position = me->position;
    if (regions && !regions->empty()) {
        std::array<float, 3> safe{position.x, position.y, position.z};
        if (const auto& nz = conn.zone_info()) {
            glm::vec3 sp = game::server_to_world({nz->safe_x, nz->safe_y, nz->safe_z});
            safe = {sp.x, sp.y, sp.z};
        }
        auto placed = game::place_in_world({position.x, position.y, position.z}, safe, [&](const std::array<float, 3>& p) {
            return regions->in_world(glm::vec3(p[0], p[1], p[2]));
        });
        if (placed[2] != position.z || placed[0] != position.x)
            log::info("zone-in: ({:.2f} {:.2f} {:.2f}) is outside the world; placed at ({:.2f} {:.2f} {:.2f})", position.x,
                      position.y, position.z, placed[0], placed[1], placed[2]);
        position = glm::vec3(placed[0], placed[1], placed[2]);
    }
    floor_offset = me->heights.avatar_height;
    feet = position - glm::vec3(0, 0, floor_offset);
    yaw = game::heading_to_yaw(me->heading);
    pitch = 0.0f;
    movement.reset(feet, yaw);
    zone_line.reset();
    return true;
}

Navigator::Frame PlayerStep::nav_frame(const net::GameConnection& conn, double now, bool player_input) const {
    Navigator::Frame nf;
    const std::uint8_t stand = conn.player_status().stand_state;
    nf.feet = feet;
    nf.now = now;
    nf.can_move = !conn.interface_locked() && !conn.player_status().dead &&
                  (stand == net::kStandStanding || stand == net::kStandCrouching);
    nf.sitting = !conn.interface_locked() && !conn.player_status().dead && stand == net::kStandSitting;
    nf.player_input = player_input;
    nf.height = floor_offset;
    nf.swimming = body_wet >= 5;
    if (const game::Spawn* me = conn.world().player())
        nf.levitating = me->local_fly_mode == 2 || me->local_fly_mode == 5; // (its own movement's mode)
    nf.head_under = assets::is_water_type(head_wet);
    nf.velocity = last_velocity;
    nf.air = movement.max_air_supply() > 0
                 ? std::clamp(static_cast<float>(movement.air_supply()) / static_cast<float>(movement.max_air_supply()),
                              0.0f, 1.0f)
                 : 1.0f;
    return nf;
}

bool PlayerStep::apply_nav(net::GameConnection& conn, Navigator& nav, const Navigator::Frame& frame,
                           MovementKeys& keys) {
    // Navigation (app/navigator.h): /nav and /moveto steer as /follow does, by the heading and the movement keys,
    // so the walk keeps the movement rules. The player's own turn, move or strafe keys end it, as they end /follow.
    bool pitch_set = false;
    nav::SteerOutput steer = nav.frame(frame);
    if (steer.stand) conn.sit_toggle(); // (only ever asked while sitting: it stands up)
    if (steer.active) {
        yaw = steer.yaw;
        keys.forward = steer.forward;
        keys.jump = keys.jump || steer.jump;
        keys.strafe_left = steer.strafe < 0;
        keys.strafe_right = steer.strafe > 0;
        if (steer.pitch) {
            pitch = *steer.pitch;
            pitch_set = true;
        }
        if (steer.vertical_only && steer.pitch)
            keys.follow_swim = game::mechanics::SwimSteering{*steer.pitch * 256.0f / glm::pi<float>(), true};
    }
    if (steer.move_down) keys.move_down = true;
    return pitch_set;
}

PlayerStep::FollowResult PlayerStep::follow(net::GameConnection& conn, Navigator* nav,
                                             const game::CollisionMesh* collision, const assets::ZoneRegions* regions,
                                             const Navigator::Frame& nf, MovementKeys& keys, bool player_moved,
                                             bool player_autorun_pressed, float dt_step, double nav_now) {
    FollowResult out;
    follow_assist_strafed = false;
    const bool was_enhanced = conn.enhanced_follow_active();
    auto enhanced_profile = conn.active_follow_profile();
    if (enhanced_profile && (enhanced_profile->flags & game::FollowCancelOnMove) &&
        (player_moved || player_autorun_pressed)) {
        conn.stop_follow(true);
        enhanced_profile.reset();
    }
    if ((was_enhanced || enhanced_follow_motion) && !enhanced_profile) {
        movement.set_autorun(0);
        follow_logged = 0;
        follow_move = false;
    }
    enhanced_follow_motion = enhanced_profile.has_value();
    // /follow: ProcessControls runs PlayerClient::FollowPlayerAI (game/follow.h) while the player can move
    // (standing or ducking, not frozen); it turns the heading, sets autorun (0xddf720) and the run mode
    // (0xddf670). Turn, strafe and back keys end it (TurnOffAutoFollow, after the movement update).
    // ProcessControls does nothing while the interface is locked (/safelock).
    // A Hailstone change, switchable (nav.follow, /nav option follow): the navigation mesh helps where the straight
    // line fails (app/navigator.h assist_follow): round walls and corners, unstuck, and on up to the navigator's
    // leash instead of the original's 200.
    if (std::uint32_t follow = conn.interface_locked() || conn.eye_id() ? 0 : conn.follow_target()) {
        auto it = conn.world().spawns.find(follow);
        std::uint8_t stand = conn.player_status().stand_state;
        if (nav && nav->status().active) nav->stop(""); // a /follow replaces a /nav walk
        if (it == conn.world().spawns.end()) {
            conn.stop_follow(false);
        } else if (stand == net::kStandStanding || stand == net::kStandCrouching) {
            const game::Spawn& t = it->second;
            const glm::vec3 body = feet + glm::vec3(0, 0, floor_offset);
            glm::vec3 me = game::world_to_server(body);
            glm::vec3 to = game::world_to_server(t.position);
            game::FollowInput fi;
            fi.y = me.y;
            fi.x = me.x;
            fi.z = me.z;
            fi.heading = game::yaw_to_heading(yaw);
            fi.height = floor_offset;
            fi.speed = last_speed_run;
            fi.target_y = to.y;
            fi.target_x = to.x;
            fi.target_z = to.z;
            fi.target_height = t.heights.avatar_height;
            fi.target_speed = t.speed_run;
            fi.target_animation = t.is_corpse ? game::kFollowDeadAnimation : t.stand_state;
            fi.distance = game::true_distance(me, to, 0.0f); // CDisplay::TrueDistance(..., 0): flat
            // __CastRay(target, player): the line between them is clear.
            fi.clear_line = !collision || collision->line_of_sight(t.position, body);
            const bool assist = !enhanced_profile && nav && nav->follow_assist_on();
            // At entry into the water the previous movement step can still report dry.
            const bool swimming = !player_moved && regions && (regions->lookup(body).flags & 0xff) >= 5;
            const bool target_wet = t.body_wet >= 5 || t.feet_wet >= 5;
            const glm::vec3 target_feet = t.position - glm::vec3(0, 0, t.heights.avatar_height);
            const float distance = fi.distance;
            // With the mesh's help the follow keeps on past the original's 200, to the navigator's leash.
            if (assist && fi.distance > game::kFollowTooFar && fi.distance <= Navigator::kFollowLeash)
                fi.distance = game::kFollowTooFar;
            game::FollowStep step;
            if (enhanced_profile) {
                const auto direct = game::profiled_follow_step(fi, *enhanced_profile,
                    follow_logged == follow && follow_move, pitch * 256.0f / glm::pi<float>(), dt_step);
                step.heading = direct.heading;
                step.move = direct.move;
                step.run = (enhanced_profile->flags & game::FollowPreserveRun) ? conn.running() : game::follow_step(fi).run;
                if (enhanced_profile->flags & game::FollowLookPitch) {
                    pitch = direct.pitch * glm::pi<float>() / 256.0f;
                    out.pitch_set = true;
                }
            } else {
                step = game::follow_step(fi);
            }
            if (step.stop_message) {
                conn.stop_follow_with(*step.stop_message);
                if (nav) nav->end_follow();
            } else {
                Navigator::FollowAssist help;
                if (assist) {
                    // A clear route between swimmers can be taken directly at the leader's depth.
                    if (swimming && target_wet && fi.clear_line) nav->end_follow();
                    else help = nav->assist_follow(feet, target_feet, fi.clear_line, nav_now);
                }
                if (help.detour) {
                    // The original's bands (stop inside 15 + both heights, walk inside 30 + both when the target is
                    // slower), measured along the path.
                    yaw = help.steer.yaw;
                    float heights = fi.target_height + fi.height;
                    step.move = help.remaining >= 15.0f + heights;
                    step.run = !(help.remaining < heights + 30.0f && (fi.target_speed < fi.speed || fi.speed == 0.0f));
                    if (help.steer.jump) keys.jump = true;
                    keys.strafe_left = help.steer.strafe < 0;
                    keys.strafe_right = help.steer.strafe > 0;
                    follow_assist_strafed = help.steer.strafe != 0;
                } else {
                    yaw = game::heading_to_yaw(step.heading);
                }
                if (swimming) {
                    auto swim_frame = nf;
                    swim_frame.swimming = true;
                    if (assist && (help.detour || !target_wet || Navigator::swim_needs_air(swim_frame))) {
                        // The mesh still steers detours and keeps its shore and breathing rules.
                        const glm::vec3 aim = help.detour ? help.aim : target_feet;
                        const auto along = help.detour ? std::optional<glm::vec3>(help.along) : std::nullopt;
                        if (step.move) {
                            if (auto p = nav->swim_pitch(swim_frame, aim, along, help.detour && help.shore)) {
                                pitch = *p;
                                out.pitch_set = true;
                                keys.follow_swim = game::mechanics::SwimSteering{*p * 256.0f / glm::pi<float>(), false};
                            }
                        }
                    } else {
                        const auto swim = game::follow_swim_step(fi, step.move);
                        keys.follow_swim = game::mechanics::SwimSteering{swim.pitch, swim.vertical_only};
                    }
                }
                if (follow_logged != follow || step.move != follow_move || (step.move && step.run != follow_run) ||
                    help.detour != follow_detour)
                    log::debug("follow: {} at distance {:.1f} (heading {:.1f}){}", step.move ? (step.run ? "run" : "walk") : "stop",
                               distance, step.heading, help.detour ? std::format(", round by the mesh ({:.0f} to go)", help.remaining) : "");
                follow_logged = follow;
                follow_move = step.move;
                follow_run = step.run;
                follow_detour = help.detour;
                movement.set_autorun(step.move ? 1 : 0);
                if (step.move && conn.running() != step.run) conn.set_running(step.run);
            }
        }
    } else if (nav) {
        nav->end_follow();
    }
    out.enhanced_profile = std::move(enhanced_profile);
    return out;
}

PlayerStep::Melee PlayerStep::melee_before(net::GameConnection& conn, ActionsUi* actions,
                                           const game::mechanics::Character* ch, bool ready,
                                           const std::function<AbilityView()>& view) {
    // Melee (game/mechanics/melee.h): DoPassageOfTime's swing timers set the ready flags, ProcessControls (in the
    // movement update) turns a set flag into DoAttack(13 / 14) while auto attack is on.
    Melee m;
    m.on = actions && ready && ch;
    auto& cs = movement.controls_state();
    if (m.on) {
        m.view = view();
        actions->melee_timers(conn, ch, m.view);
        cs.primary_ready = actions->attack_state().primary_ready;
        cs.secondary_ready = actions->attack_state().secondary_ready;
    }
    cs.attack_on = m.on && conn.auto_attack(); // __Attack
    cs.local_null = conn.world().player() == nullptr;
    return m;
}

void PlayerStep::melee_after(net::GameConnection& conn, ActionsUi& actions, const game::mechanics::Character* ch,
                             const Melee& melee, const PlayerMovement::Frame& frame) {
    if (!melee.on) return;
    const auto& cs = movement.controls_state();
    actions.attack_state().primary_ready = cs.primary_ready;
    actions.attack_state().secondary_ready = cs.secondary_ready;
    for (std::int32_t slot : frame.attacks) actions.melee_attack(conn, ch, melee.view, slot);
}

AbilityView PlayerStep::ability_view(const net::GameConnection& conn, const game::CollisionMesh* collision) const {
    AbilityView v;
    v.position = feet + glm::vec3(0, 0, floor_offset);
    v.heading = game::yaw_to_heading(yaw);
    v.velocity = last_velocity;
    const auto& world = conn.world();
    const game::Spawn* me = world.player();
    auto it = world.spawns.find(world.target_id);
    if (collision && me && it != world.spawns.end()) {
        // The window's can_see_spawn, from an eye on foot (ClientApp::eye_position without a mount).
        const float eye = game::eye_height(me->heights, me->race, false);
        const glm::vec3 from = feet + glm::vec3(0, 0, game::on_foot_view_height(floor_offset, eye, false));
        const glm::vec3 to =
            (it->second.display_valid ? it->second.display_position : it->second.position) + glm::vec3(0, 0, 1.0f);
        v.can_see_target = collision->line_of_sight(from, to);
    }
    return v;
}

// do_stand's own CanIFitHere(+0x64, 0) at the player's position, then the room between +0x11b4 and +0x1070.
bool BodyMountAnswers::can_i_fit_here() {
    if (!step || !conn) return true;
    const game::Spawn* me = conn->world().player();
    PlayerMovement::RoomCheck r{};
    const std::uint32_t now = now_ms ? now_ms() : 0;
    auto test = [&](const MoveWorld* world) {
        r = step->movement.can_i_fit_here_now(world, step->floor_offset, me ? me->heights.length : 0.0f, now);
    };
    if (with_world) with_world(test);
    else test(nullptr);
    room = r.room;
    return r.fits;
}

bool BodyMountAnswers::ceiling_and_floor(float& ceiling, float& floor) {
    if (!step) return false;
    auto c = step->movement.player_ceiling();
    auto f = step->movement.floor_height();
    if (!c || !f) return false;
    ceiling = *c;
    floor = *f;
    return true;
}

void PlayerStep::update_riding(net::GameConnection& conn, game::MountQueries& answers) {
    conn.set_mount_queries(&answers);
    std::uint32_t cid = conn.eye_id() ? 0 : conn.controlled_id();
    if (cid && cid == riding_id && std::chrono::steady_clock::now() - riding_logged > std::chrono::seconds(1)) {
        riding_logged = std::chrono::steady_clock::now();
        log::debug("riding: feet ({:.1f}, {:.1f}, {:.1f}) speed {:.3f}", feet.x, feet.y, feet.z, last_speed_run);
    }
    if (cid == riding_id) return;
    if (cid) {
        // do_stand: the mount took the player's physics block and spawn z; the player's speeds are 0.
        log::debug("riding: mounted spawn {} (feet {:.2f} {:.2f} {:.2f})", cid, feet.x, feet.y, feet.z);
    } else {
        // The dismount: the rider took the mount's position (AttachRiderToMount on its own mount).
        log::debug("riding: dismounted spawn {}", riding_id);
    }
    riding_id = cid;
}

void PlayerStep::update_npc_bodies(const net::GameConnection& conn,
                                   const std::function<bool(std::uint32_t id, const game::Spawn& s)>& shown) {
    npc_bodies.clear();
    const auto& rules = conn.server_rules();
    if (rules && rules->configured && !rules->npc_collision) return;
    // Farther than this an NPC cannot meet the player's sweep in one frame.
    constexpr float kNpcReach = 100.0f;
    const std::uint32_t controlled = conn.controlled_id();
    for (const auto& [id, s] : conn.world().spawns) {
        if (!game::npc_blocks_player(s, controlled)) continue;
        const glm::vec3 at = s.display_valid ? s.display_position : s.position;
        if (glm::distance(at, feet) > kNpcReach) continue;
        // An NPC the player does not see (invisible to them, an unseen marker, past the clip plane) is no wall.
        if (shown && !shown(id, s)) continue;
        npc_bodies.push_back(game::npc_body(s, at));
    }
}

bool PlayerStep::touching_switch(net::GameConnection& conn, const GameDir& game, const WorldObjects* objects,
                                 std::uint8_t id) {
    const game::Door* d = conn.door(id);
    if (!d) return true;
    namespace mech = game::mechanics;
    mech::TouchedSwitch sw;
    sw.id = d->id;
    sw.type = d->type;
    sw.state = d->state;
    sw.param = d->param;
    sw.adventure_id = d->adventure_id;
    sw.dyn_id = d->dyn_door_id;
    sw.has_script = d->has_script;
    sw.repop_ms = game::repop_frequency(*d);
    sw.damage = static_cast<std::int32_t>(game::switch_damage(d->type));
    mech::TouchSpawn me;
    me.spawn_id = static_cast<std::uint16_t>(conn.world().player_id);
    me.last_touch_ms = touch_time;
    if (const net::Item* held = conn.inventory().cursor()) me.cursor_item_id = static_cast<std::int32_t>(held->id);
    mech::TouchHooks h;
    h.random_percent = [this] { return 1 + static_cast<std::int32_t>(touch_rng() % 100); };
    h.zone_point_zone = [&conn](std::int32_t param) {
        for (const auto& row : conn.zone_point_rows())
            if (row.number == param) return row.zone;
        return -1;
    };
    // EQWorldData::GetGeometryNameFromIndex: indices above 1000 lose their instance bits; 1..1000 have a name.
    auto zone_file = [&game](std::int32_t zone, const char* ext) {
        std::int32_t index = zone > 1000 ? (zone & 0x7fff) : zone;
        if (index <= 0 || index > 1000) return false;
        std::string name = game::zone_short_name(static_cast<std::uint32_t>(index));
        return !name.empty() && game.find(name + ext).has_value();
    };
    h.zone_s3d_exists = [zone_file](std::int32_t z) { return zone_file(z, ".s3d"); };
    h.zone_eqg_exists = [zone_file](std::int32_t z) { return zone_file(z, ".eqg"); };
    auto now = static_cast<std::uint32_t>(net::GameConnection::now_ms());
    mech::TouchResult r = mech::touching_switch(sw, me, now, last_damage_switch, h);
    touch_time = me.last_touch_ms;
    if (r.damage) {
        log::debug("touching switch {} ({}, type {}): {} trap damage", d->id, d->name, d->type, *r.damage);
        conn.report_env_damage(static_cast<std::uint32_t>(*r.damage), mech::kTrapDamageType);
    }
    if (r.use) {
        log::debug("touching switch {} ({}, type {}): used by {} with key {}", d->id, d->name, d->type, r.use->user,
                   r.use->key);
        conn.use_switch(id, r.use->user, objects ? objects->door_radius(id) : 0.0f, r.use->key);
    }
    if (r.close_now) conn.set_door_state_now(id, game::kSwitchClosed);
    return r.clear;
}

void PlayerStep::set_door_riders(net::GameConnection& conn, const WorldObjects* objects) {
    rider_spawns[0] = movement.rider();
    door_riders.spawns = rider_spawns;
    door_riders.reset_collision_counter = [this](std::size_t) { movement.reset_collision_counter(); };
    door_riders.actor_radius = [objects](const game::Door& d) {
        return objects ? static_cast<double>(objects->door_radius(d.id)) : 0.0;
    };
    conn.set_door_riders(&door_riders);
}

bool PlayerStep::steer_at_helm(net::GameConnection& conn, const MovementKeys& keys, float dt_step,
                               const assets::ZoneRegions* regions, const ZoneMoveWorld& world) {
    const bool at_helm = !conn.eye_id() && conn.controlled_boat() && conn.controlled_boat() == conn.standing_on();
    movement.set_at_helm(at_helm);
    if (at_helm && !conn.server_frozen()) {
        const auto& held = movement.controller().held_keys();
        const std::uint8_t autorun = movement.controller().autorun();
        const std::uint32_t boat = conn.controlled_boat();
        const auto model = vehicles.hulls.find(boat);
        conn.steer_boat(keys.forward || held.forward || (autorun & 1) || keys.both_buttons, keys.back || held.backward,
                        keys.turn_left || held.turn_left, keys.turn_right || held.turn_right, dt_step,
                        [&](const game::BoatPose& from, const game::BoatPose& to) {
                            // In the water: the region a little under the boat's waterline.
                            if (regions && !regions->empty() &&
                                !regions->lookup(to.position - glm::vec3(0, 0, 1.0f)).is_water())
                                return false;
                            // Clear of docks, the zone's walls and other boats: the hull's probes swept along the
                            // step (game/boats.h hull_probes; without a model yet, only the water counts).
                            if (model == vehicles.hulls.end()) return true;
                            return game::hull_clear(from, to, model->second.probes,
                                                    [&](const glm::vec3& a, const glm::vec3& b, float r) {
                                                        return world.hull_blocked(a, b, r, boat);
                                                    });
                        });
    }
    return at_helm;
}

void PlayerStep::hold_on_boat(const net::GameConnection& conn, float since_zone_in, const glm::vec3& feet_before) {
    // Zoning onto a boat (game/boats.h): while a vehicle near where the player was put has no collision model yet
    // (the window's model is drawn a frame or two after it spawns), the player is held there for up to
    // kBoatHoldSeconds after the zone-in instead of dropping through its deck into the sea.
    constexpr float kBoatHoldSeconds = 5.0f;
    const bool hold = since_zone_in < kBoatHoldSeconds && !conn.standing_on() &&
                      std::any_of(conn.world().spawns.begin(), conn.world().spawns.end(), [&](const auto& kv) {
                          const game::Spawn& s = kv.second;
                          if (kv.first == conn.world().player_id || !game::is_vehicle_race(s.race, s.gender))
                              return false;
                          if (glm::length(glm::vec2(game::drawn_pose(s).position - feet)) > 80.0f) return false;
                          auto m = vehicles.hulls.find(kv.first);
                          return m == vehicles.hulls.end() || m->second.triangles.empty();
                      });
    if (hold && !boat_hold) {
        boat_hold = feet_before; // where the zone-in put it, before this step's fall
        log::debug("vehicle: holding the player at ({:.1f} {:.1f} {:.1f}) until the boat near it is ready",
                   boat_hold->x, boat_hold->y, boat_hold->z);
    }
    if (!hold) boat_hold.reset();
    if (boat_hold) {
        feet = *boat_hold;
        movement.place(feet);
    }
}

void PlayerStep::climb_aboard(const net::GameConnection& conn, const PlayerMovement::Frame& frame,
                              const MovementKeys& keys, const ZoneMoveWorld& world) {
    // Climbing aboard from the water (game/boats.h): swimming forward against a boat whose deck is at most
    // kClimbAboardHeight above the feet, just past the hull, puts the player on that deck.
    if (frame.wet && !boat_hold && !conn.server_frozen() && !vehicles.placed.empty() &&
        (keys.forward || movement.moving_keys())) {
        constexpr float kClimbAboardHeight = 30.0f;
        const glm::vec3 ahead = feet + glm::vec3(std::cos(yaw), std::sin(yaw), 0.0f) * (movement.collision_radius() + 3.0f);
        std::uint32_t boat = 0;
        const float top =
            world.floor_sweep(ahead + glm::vec3(0, 0, kClimbAboardHeight + 1.0f), ahead, 0.5f, &boat) - 0.5f;
        if (boat && top > feet.z && top - feet.z <= kClimbAboardHeight) {
            feet = glm::vec3(ahead.x, ahead.y, top + 0.1f);
            movement.place(feet);
            log::debug("vehicle: climbed aboard {} at ({:.1f} {:.1f} {:.1f})", boat, feet.x, feet.y, feet.z);
        }
    }
}

void PlayerStep::fit_body(const game::Spawn& me) {
    // AvatarHeight follows the spawn's heights (OP_ChangeSize, an illusion, CreatePlayerActor's fix-up): the
    // spawn's z stays, so the feet move by the difference. The body is the controlled spawn: the player, or
    // the mount it rides (whose z it took when mounting, and gives back when getting off).
    if (me.heights.avatar_height != floor_offset) {
        movement.lift(floor_offset - me.heights.avatar_height);
        feet.z += floor_offset - me.heights.avatar_height;
        floor_offset = me.heights.avatar_height;
    }
    // The actor's sweep radius (game/mechanics/collision_movement.h: sweep_radius, a stand-in until the
    // model definition's +0x38 is read).
    float radius = game::mechanics::sweep_radius(game::mechanics::SweepRadiusSpawn{floor_offset, me.race});
    movement.set_collision_radius(radius);
    movement.set_race(me.race);
}

void PlayerStep::report(net::GameConnection& conn, const PlayerMovement::Frame& frame,
                        const assets::ZoneRegions* regions, const game::CollisionMesh* collision, bool controlled) {
    last_velocity = frame.velocity;
    last_speed_run = frame.speed_run;
    body_wet = frame.body_wet;
    head_wet = frame.head_wet;
    last_speed_heading = frame.speed_heading;
    feet_wet = frame.feet_wet;
    colliding_type = frame.colliding_type;
    conn.set_player_environment(frame.feet_wet, frame.body_wet, frame.fly_mode);
    // SpeedRun, which the position update sends as its animation field: other clients play the walk or run from it.
    // Without it a box moved (its /afollow, /nav, or the display's steps) went out as standing, and was drawn sliding
    // from one update to the next. (The spell book also refuses to open while it is above 0.)
    conn.set_speed_run(frame.speed_run);
    yaw = frame.yaw;
    // Riding: the body is the mount (pinstControlledPlayer), and the rider sits where it is (PhysicsObject::vf8);
    // DoMainLoop sends the mount's physics under the rider's id (@0x53e28b), which set_player_motion does.
    if (controlled)
        conn.set_controlled_motion(feet + glm::vec3(0, 0, floor_offset), game::yaw_to_heading(yaw), frame.velocity,
                                   frame.speed_run, frame.body_wet, frame.feet_wet, frame.colliding_type,
                                   frame.speed_heading);
    // +0x150: the vehicle the floor test stood on; the position goes out in its frame
    // (PackPlayerPositionUpdateOnVehicle).
    if (movement.standing_on() != conn.standing_on())
        log::debug("vehicle: standing on {} (was {})", movement.standing_on(), conn.standing_on());
    conn.set_standing_on(movement.standing_on());
    // +0x2d4 (the movement's pTouchingSwitch, game/mechanics/touching_switch.h): the trader stall check reads it.
    if (std::int32_t t = movement.touching_switch(); t >= 0) conn.set_touching_switch(static_cast<std::uint8_t>(t));
    else conn.set_touching_switch(std::nullopt);
    conn.set_player_motion(feet + glm::vec3(0, 0, floor_offset), game::yaw_to_heading(yaw), frame.velocity,
                           frame.moving);
    // A headless box's copy (motion_only): the box reports the underworld and the zone lines from the same motion.
    if (motion_only) {
        conn.set_air_supply(movement.air_supply());
        return;
    }
    if (const auto recovery = conn.report_underworld_crossing()) teleport_b(conn, collision, *recovery,
                                                                            "underworld recovery");
    conn.set_air_supply(movement.air_supply());
    // Zone lines (game/zone_lines.h): CheckRegionChange -> DoTeleport (game/zoning.h).
    if (regions)
        if (auto text = zone_line.update(feet, *regions)) region_teleport(conn, collision, *text);
}

bool PlayerStep::teleport_b(net::GameConnection& conn, const game::CollisionMesh* collision,
                            const game::TeleportBArgs& a, const char* what,
                            std::optional<glm::vec3> zone_line_position) {
    const glm::vec3 pos = zone_line_position.value_or(feet + glm::vec3(0, 0, floor_offset)); // the player's +0x64..
    game::TeleportBPlayer p;
    p.x = pos.x;
    p.y = pos.y;
    p.z = pos.z;
    p.heading = game::yaw_to_heading(yaw);
    p.stand_state = conn.player_status().stand_state;
    p.zone = static_cast<std::int32_t>(conn.current_zone_dword());
    if (const game::Spawn* me = conn.world().player()) p.race = me->race;
    bool local = false;
    game::TeleportBHooks b;
    b.send_client_update = [&] {
        if (zone_line_position) conn.send_zone_line_position(*zone_line_position);
        else conn.send_position_now();
    };
    // Sample 2 goes with the OP_ClientUpdate send_client_update makes (GameConnection::send_position records it).
    b.position_sample = [&](int kind) {
        if (kind != game::kPositionUpdate) conn.record_position_sample(static_cast<std::uint32_t>(kind));
    };
    b.save_physics = [] {};
    b.floor_height = [&](float fx, float fy, float fz, int) -> double {
        local = true;
        auto f = collision ? collision->floor_below({fx, fy, fz}, 0.0f) : std::nullopt;
        return f ? static_cast<double>(*f) : static_cast<double>(game::kNoFloor);
    };
    b.update_actor = [] {};
    b.find_person_request = [&] { conn.find_person_request(); };
    b.rewind_reset = [] {};
    b.move_to_zone = [&](const game::MoveToZoneCall& m) { conn.move_to_zone(m); };
    bool ok = game::do_teleport_b(p, a, 5, b);
    if (ok && local) {
        // The same zone: the player is moved here; nothing is sent.
        feet = glm::vec3(p.x, p.y, p.z - floor_offset);
        yaw = game::heading_to_yaw(p.heading);
        movement.place(feet); // the body moves with it (else the next movement step puts the player back)
        log::info("{}: moved within the zone to ({:.1f}, {:.1f}, {:.1f})", what, p.x, p.y, p.z);
    }
    return ok;
}

void PlayerStep::region_teleport(net::GameConnection& conn, const game::CollisionMesh* collision,
                                 const std::string& text) {
    glm::vec3 pos = feet + glm::vec3(0, 0, floor_offset); // the player's +0x64.. (world x, y, z)
    const auto rows = conn.zone_point_rows();
    const std::uint32_t zone = conn.current_zone_dword();
    game::DoTeleportInput in;
    in.index = -1;
    in.point[0] = pos.x;
    in.point[1] = pos.y;
    in.point[2] = pos.z;
    in.waiting_for_port = conn.waiting_for_port() ? 1 : 0;
    game::DoTeleportHooks h;
    h.resolve = [&](std::int32_t index, bool& has_description) {
        has_description = true;
        float loc[3] = {pos.x, pos.y, pos.z};
        auto t = game::resolve_teleport_index(text, index, static_cast<std::int32_t>(zone), loc, rows);
        // A few zone pairs (34 <-> 10, 3 -> 4) translate the position into the destination's coordinates; it goes
        // to the server in the OP_ClientUpdate before the zone change. Change to a RoF2 rule: the original writes the
        // offset into the player's own position (+0x64), so a refused request left the player displaced in the old
        // zone (1044 units on 10 <-> 34); here the player stays where it crossed.
        pos = glm::vec3(loc[0], loc[1], loc[2]);
        log::info("zone line {}: {} zone {:#x} zone point {} index request {} ({:.1f}, {:.1f}, {:.1f}) heading {:.1f}", text,
                  t.ok ? "to" : "unresolved", t.found, t.zone_point, t.index_request, t.x, t.y, t.z, t.heading);
        return t;
    };
    h.teleport_b = [&](std::int32_t to_zone, std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint32_t heading) {
        game::TeleportBArgs a;
        a.zone = to_zone;
        a.x = std::bit_cast<float>(x);
        a.y = std::bit_cast<float>(y);
        a.z = std::bit_cast<float>(z);
        a.heading = std::bit_cast<float>(heading);
        a.reason = 0;
        a.arg8 = -1;
        a.arg9 = 0;
        return teleport_b(conn, collision, a, ("zone line " + text).c_str(), pos);
    };
    h.send_index_request = [&](std::int32_t zp) { conn.send_teleport_index_request(zp); };
    h.position_sample = [&](int kind, const float* point) {
        const glm::vec3 at = point ? glm::vec3(point[0], point[1], point[2]) : pos;
        conn.record_position_sample(static_cast<std::uint32_t>(kind), &at);
    };
    h.free_description = [] {};
    h.get_spell_affect = [](std::int32_t) { return 0; };
    h.remove_affect = [](std::int32_t, std::int32_t) {};
    game::do_teleport(in, h);
    if (in.waiting_for_port == 0 && conn.waiting_for_port()) conn.clear_waiting_for_port();
}

} // namespace hailstone::app
