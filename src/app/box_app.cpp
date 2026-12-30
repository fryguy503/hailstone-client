#include "app/box_app.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <future>
#include <map>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/ability_bulk.h"
#include "app/addon_install.h"
#include "app/box_remote_input.h"
#include "app/box_stream_link.h"
#include "app/box_view_input.h"
#include "app/guide_path.h"
#include "app/box_console_stats.h"
#include "app/box_ui_call.h"
#include "app/connection_settings.h"
#include "app/spawn_interaction.h"
#include "app/world_click.h"
#include "app/world_geometry_queries.h"
#include "app/window_commands.h"
#include "app/box_windows.h"
#include "app/character_keys.h"
#include "app/chat_channel.h"
#include "app/close_camp.h"
#include "app/lua_ui_windows.h"
#include "app/navigator_env.h"
#include "app/player_commands.h"
#include "app/spell_ui.h"
#include "app/vehicle_hulls.h"
#include "app/zone_move_world.h"
#include "assets/character.h"
#include "assets/zone.h"
#include "app/login_launch.h"
#include "core/ascii_case.h"
#include "game/boats.h"
#include "game/chat_windows.h"
#include "game/hit_landing.h"
#include "game/interact.h"
#include "mq/chat_text_filter.h"
#include "mq/lua_mq.h"
#include "core/build_info.h"
#include "core/character_files.h"
#include "core/asset_folder.h"
#include "core/config.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/path_utf8.h"
#include "core/shared_file_cache.h"
#include "core/server_profile.h"
#include "core/wipe.h"
#include "game/client_options.h"
#include "game/bank.h"
#include "game/cameras.h"
#include "game/coords.h"
#include "game/hotbuttons.h"
#include "game/keymap.h"
#include "game/mechanics/controls.h"
#include "game/option_commands.h"
#include "game/spawn_heights.h"
#include "game/mounts.h"
#include "nav/zone_nav.h"
#include "net/box_link.h"
#include "net/item_packets.h"
#include "platform/crash_log.h"
#include "platform/credentials.h"
#include "platform/paths.h"
#include "platform/process.h"
#include "plugin/policy.h"
#include "ui/lua/lua_host.h"
#include "plugin/ui_bridge.h"
#include "ui/remote_frame.h"
#include "ui/ui_packs.h"
#include "ui/settings_revision.h"
#include "ui/texture_ids.h"
#include "ui/ui_textures.h"

namespace hailstone::app {

namespace {

using Clock = std::chrono::steady_clock;

// A box's loop passes box.fps times a second (hailstone.ini; 144, as a window rendering at 144 fps), never fewer than
// 30: OnPulse's floor, a minimized window's rate. Between passes it waits on its wake-up, so a packet or an actors'
// message is handled as soon as it is queued (docs/research/headless-boxes.md, step 1b). While the body moves, it
// passes at least at the game clock's 60 steps a second, so each step's position goes out on its own.
constexpr int kBoxDefaultFps = 144;
constexpr int kBoxMinFps = 30;
constexpr int kBoxMaxFps = 1000;
constexpr int kBoxMovingFps = 60;
constexpr auto kBoxCommandPoll = std::chrono::milliseconds(500); // as a box window looks for one

bool is_arg(std::string_view a, std::string_view name) { return a == name; }

} // namespace

int box_fps(const Config& config) {
    return std::clamp(config.get_int("box.fps", kBoxDefaultFps), kBoxMinFps, kBoxMaxFps);
}

const char* box_usage() {
    return "hailstone_box: plays one character without a window (docs/research/headless-boxes.md)\n"
           "  --server S         the saved server S (its id, the servers/<id> folder, or its name)\n"
           "  --account A        its saved account A, the password from the system keyring\n"
           "  --character C      enter C (default: the character A entered last)\n"
           "  --world W          play the world W (default: the one A played last)\n"
           "  --no-enter         stop at character select\n"
           "  --game-dir D       the asset folder (default: EQ_GAME_DIR, else the client's saved one)\n"
           "  --classic-dir D    the classic folder beside it\n"
           "  --box-child        started by a box set\n"
           "  --console          open a console window for log output\n";
}

BoxOptions parse_box_args(std::span<const std::string_view> args) {
    BoxOptions o;
    if (const char* env = std::getenv("EQ_GAME_DIR")) o.game_dir = env;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        auto value = [&](std::string& out) {
            if (i + 1 >= args.size() || args[i + 1].empty()) {
                o.error = std::string(a) + " needs a value.";
                return;
            }
            out = std::string(args[++i]);
        };
        std::string ignored;
        if (is_arg(a, "--server")) value(o.server);
        else if (is_arg(a, "--account")) value(o.account);
        else if (is_arg(a, "--character")) value(o.character);
        else if (is_arg(a, "--world")) value(o.world);
        else if (is_arg(a, "--game-dir")) value(o.game_dir);
        else if (is_arg(a, "--classic-dir")) value(o.classic_dir);
        else if (is_arg(a, "--no-enter")) o.no_enter = true;
        else if (is_arg(a, "--box-child")) o.box_child = true;
        else if (is_arg(a, "--console")) o.console = true;
        // A box window's own: nothing to show, so the box takes them and does nothing with them, and BoxLauncher
        // can start either with the same arguments.
        else if (is_arg(a, "--minimized")) {}
        else if (is_arg(a, "--background-fps")) value(ignored);
        else if (is_arg(a, "--help") || is_arg(a, "-h")) o.help = true;
        else o.error = "unknown argument " + std::string(a) + ".";
        if (!o.error.empty()) return o;
    }
    if (o.help) return o;
    if (o.server.empty()) o.error = "--server names the saved server to log in to.";
    else if (o.account.empty()) o.error = "--account names the saved account to play.";
    return o;
}

BoxBody::BoxBody(const GameDir& game, std::filesystem::path config_path) : game_(game), stats_(game) {
    if (!config_path.empty()) config_.load(config_path);
    // A display forwards UI events, but the physical scan codes for rebinding stay on that display.
    actions_ = std::make_unique<ActionsUi>(config_, std::move(config_path), false);
    // The mount answers' room test in the zone's collision and its doors (not the zone objects' moving parts).
    mount_answers_.step = &step_;
    mount_answers_.with_world = [this](const std::function<void(const MoveWorld*)>& fn) {
        if (!collision_) return fn(nullptr);
        ZoneMoveWorld world(&*collision_, objects_.get(), regions_.empty() ? nullptr : &regions_);
        fn(&world);
    };
    mount_answers_.now_ms = [this] { // (the steps' clock: milliseconds since its origin, as a step's now_ms)
        const double now_s = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return static_cast<std::uint32_t>((now_s - origin_s_) * 1000.0) + 1;
    };
}

BoxBody::~BoxBody() = default;

void BoxBody::reset() {
    ready_ = false;
    hooked_ = nullptr;
    stats_.forget(); // its player reads the last connection's spell table
}

void BoxBody::load(const std::string& short_name) {
    if (nav_) nav_->zone_unloaded(); // (it reads the collision and regions about to go)
    if (objects_) objects_->set_zone(nullptr, nullptr); // (its models read the zone's archives)
    objects_.reset();
    boat_models_.reset(); // (the zone's own character archives are the next zone's no more)
    boat_models_tried_ = false;
    step_.vehicles.clear();
    objects_zone_.reset();
    collision_.reset();
    regions_ = {};
    zone_ = short_name;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        // The whole zone is read to build its collision, as the window's load does (game/collision.h build: the
        // zone's own terrain and objects, not the smoothed ground drawn), then let go: a box keeps the collision and
        // the regions (zone lines, water, the in-world test) and nothing else. No revamped-zone test: a live folder's
        // revamped .eqg is a window's choice by the server's safe point, to come with it.
        assets::Zone zone = assets::load_zone(game_, short_name);
        collision_ = game::CollisionMesh::build(zone);
        regions_ = std::move(zone.regions);
        // The doors' models (WorldObjects) come from the zone's objects and archives: those stay, the rest goes.
        zone.terrain.clear();
        zone.placements.clear();
        zone.placement_collision_hulls.clear();
        zone.object_animations.clear();
        zone.draw_objects.clear();
        zone.draw_terrain.clear();
        zone.draw_terrain_source.clear();
        zone.lights.clear();
        zone.particle_definitions.clear();
        zone.particle_fixtures.clear();
        zone.flora = {};
        zone.generated_files.clear(); // (baked textures: geometry only here)
        objects_zone_ = std::move(zone);
        objects_ = std::make_unique<WorldObjects>(game_);
        objects_->set_zone(&*objects_zone_, nullptr); // (no item models: dropped items have no collision)
    } catch (const std::exception& e) {
        // Without the zone's files the body still stands where the server put it; it neither falls nor meets walls.
        log::warn("box: zone {} not loaded ({}): the body moves without collision", short_name, e.what());
        collision_.reset();
        regions_ = {};
        return;
    }
    step_.zone_line.set_buried(game::find_buried_zone_lines(regions_, *collision_));
    // The navigation mesh, from its cache when built before (nav/zone_nav.h), as the window's.
    if (nav_)
        nav_->zone_loaded(*collision_, regions_.empty() ? nullptr : &regions_,
                          navmesh_dir_ / nav::ZoneNav::cache_name(short_name));
    // Share the collision mesh across boxes via SharedFileCache (always on for boxes, independent of
    // assets.shared_memory, with per-item locks and a 10 s wait). Falls back to the private mesh on any failure.
    if (!colmesh_cache_) {
        SharedFileCache::Options opts;
        opts.directory = platform::cache_dir() / "box_colmesh";
        opts.budget_bytes = std::uint64_t{1} << 30; // 1 GiB
        opts.wait_timeout = std::chrono::seconds(10);
        opts.item_locks = true;
        colmesh_cache_ = std::make_shared<SharedFileCache>(std::move(opts));
    }
    if (colmesh_cache_) {
        auto flat = collision_->serialize_flat();
        if (!flat.empty()) {
            auto stored = colmesh_cache_->store(std::move(flat));
            if (stored.mapped()) {
                if (auto mapped = game::CollisionMesh::from_flat(std::move(stored))) {
                    collision_ = std::move(*mapped);
                    step_.zone_line.set_buried(game::find_buried_zone_lines(regions_, *collision_));
                }
            }
        }
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    log::info("box: zone {} collision loaded in {} ms ({} triangles{})", short_name, ms, collision_->triangle_count(),
              collision_->mapped() ? ", mapped" : "");
}

void BoxBody::update(net::GameConnection& conn, std::span<const core::StepClock::Step> steps, double origin_s) {
    origin_s_ = origin_s;
    using S = net::ConnectionState;
    if (auto z = conn.take_zone_to_load()) {
        ready_ = false;
        // A zone change, by any path (a zone line, a gate, the server's request): the body is the box's until it
        // stands in the next zone (own_state's box_moves), whoever moved it in the last.
        body_reset();
        key_events_.clear(); // (the zone-in lets go of the controls' keys: PlayerStep::enter_zone)
        key_releases_.clear();
        // The door riders' reach reads the zone's WorldObjects, which load frees; the new zone's doors are processed
        // (GameConnection::update_doors) before the first step here sets them again.
        conn.set_door_riders(nullptr);
        load(*z);
    }
    // From the request on (OP_ZoneChange sent, the answer awaited), as well: the display's motions stop counting.
    if (display_drives_ && conn.zone_change_pending()) body_reset();
    const bool in_zone = conn.state() == S::InZone || conn.state() == S::Camping;
    if (!in_zone) {
        ready_ = false;
        return;
    }
    if (!ready_) {
        ready_ = step_.enter_zone(conn, regions_.empty() ? nullptr : &regions_);
        if (!ready_) return;
        if (hooked_ != &conn) {
            // The hooks the window gives each new connection: a server move (a summon, #goto) within the zone moves
            // the body (DoTeleportB), and the find path's points go on the zone's floor.
            hooked_ = &conn;
            conn.set_teleport_handler([this, &conn](const game::TeleportBArgs& a) {
                step_.teleport_b(conn, collision_ ? &*collision_ : nullptr, a, "zone change request");
                // The new place on the connection at once, so the own state that tells the display the box took the
                // body carries it: the display starts again from there, not from where it was (and moved it back).
                conn.set_player_motion(step_.feet + glm::vec3(0, 0, step_.floor_offset),
                                       game::yaw_to_heading(step_.yaw), glm::vec3(0.0f), false);
                body_reset(); // (the server placed it: the display takes the box's place)
            });
            conn.set_path_floor([this](const glm::vec3& p, float step_up) -> std::optional<float> {
                return collision_ ? collision_->floor_below(p, step_up) : std::nullopt;
            });
            // The rest of the window's (ClientApp::update_player): the spells' and socials' sight line, Shadow Step's
            // world and the trader stall check, on the box's zone, doors and boats (it has no animated objects).
            conn.set_line_of_sight([this](const glm::vec3& a, const glm::vec3& b) {
                return world_geometry_line_of_sight(
                    collision(), nullptr,
                    [this](const glm::vec3& from, const glm::vec3& to, const auto& ignore_hit) {
                        return !objects_ || objects_->line_of_sight(from, to, ignore_hit);
                    },
                    a, b);
            });
            conn.set_shadow_step_world([this, &conn](game::ShadowStepWorld& world) {
                if (!ready_ || !collision_) return;
                world.mesh = &*collision_;
                world.regions = &regions_;
                world.sweep_actors = [this, &conn](game::SphereSweep& sweep) {
                    if (objects_) {
                        if (sweep.floor_only) objects_->sweep_floor_switches(sweep);
                        else objects_->sweep_sphere(sweep);
                    }
                    if (!sweep.floor_only) game::sweep_hulls(sweep, step_.vehicles.placed, sweep.radius, conn.standing_on());
                };
            });
            conn.set_trader_stall_probe([this, &conn] {
                // As the window's: standing still on the ground, on a stall's floor (WorldObjects::trader_stall_at).
                if (!ready_ || !collision_ || !objects_ || conn.eye_id() || step_.riding_id ||
                    step_.movement.standing_on())
                    return false;
                const auto& body = step_.movement.controller().body;
                const auto floor = step_.movement.floor_height();
                return floor && body.fly_mode == game::mechanics::FlyMode::Ground && body.body_wet == 0 &&
                       body.velocity.z == 0.0f && std::abs(body.feet.z - *floor) <= 0.125f &&
                       objects_->trader_stall_at(body.feet);
            });
        }
        zone_entered_ = std::chrono::steady_clock::now();
        log::info("box: in {} at ({:.1f}, {:.1f}, {:.1f})", zone_, step_.feet.x, step_.feet.y, step_.feet.z);
    }
    // Once a pass, as the window once a frame (ClientApp::update_in_game_ui): the character sheet, then the skill
    // timers, the hide-while-moving check and the server's answers. Their messages go to the log.
    // The doors and ground objects follow the connection's (their models loaded, this pass's transforms), as the
    // window's once a frame.
    if (objects_) objects_->update(conn, collision_ ? &*collision_ : nullptr);
    place_by_server(conn);
    apply_movement_keys(conn); // (before the movers' test below: a held key takes the body this pass)
    // The display's hold (step 4d): gone quiet, or the box's own movers started again (a script's /nav): the box
    // steps the body again.
    if (ladder_hold_ && box_moves(conn)) ladder_hold_ = false; // (a mover takes it off the ladder)
    if (display_drives_ && (std::chrono::steady_clock::now() - last_motion_ > kDisplayQuiet || box_moves(conn))) {
        if (box_moves(conn)) body_reset();
        else hand_back();
    }
    stats_.update(conn);
    actions_->update(conn, stats_.character(), step_.ability_view(conn, collision_ ? &*collision_ : nullptr));
    // What the hot buttons and abilities say (ActionsUi::take_messages): to the chat, as the window's (its chat view),
    // so the display shows it.
    for (auto& [text, color] : actions_->take_messages()) conn.show_chat(text, color);
    for (const auto& st : steps) run_step(conn, st, origin_s);
}

void BoxBody::movement_key(int command, bool down, bool tap) {
    if (!ready_) return; // (as the window's, whose zone_settling drops the key commands)
    key_events_.push_back({command, down, tap});
}

void BoxBody::apply_movement_keys(net::GameConnection& conn) {
    // A tap's release once the body has stepped with its key down (a pass may run no step: the loop passes more often
    // than the 60 steps a second), then this pass's presses and releases, in their order.
    std::vector<KeyEvent> events;
    if (stepped_since_keys_) events = std::exchange(key_releases_, {});
    events.insert(events.end(), key_events_.begin(), key_events_.end());
    key_events_.clear();
    if (events.empty()) return;
    // As the window's update_player: the move and turn keys are ignored while the player is frozen (StandState 102)
    // or the interface locked (/safelock); a release while the server holds the body still lets go.
    const bool accept = conn.player_status().stand_state != net::kStandFreeze && !conn.interface_locked();
    for (const auto& e : events) {
        // A tap joins the releases only once its press has reached the controls.
        if (step_.movement.command(e.command, e.down, accept || (conn.server_frozen() && !e.down)) && e.tap)
            key_releases_.push_back({e.command, false});
    }
    stepped_since_keys_ = false;
}

bool BoxBody::keys_held() const {
    if (!ready_) return false;
    const auto& ctl = step_.movement.controller();
    const auto& k = ctl.held_keys();
    // ProcessControls consumes jump_key; a standing jump then needs its crouch window on the box's own steps.
    return k.forward || k.backward || k.turn_left || k.turn_right || k.strafe_left || k.strafe_right ||
           ctl.autorun() != 0 || ctl.controls_state().jump_key != 0 || ctl.jump_pending();
}

void BoxBody::release_movement_keys() {
    // Not RoF2's (a window has one set of keys, the player's and the scripts' alike): the display steps the body with
    // its own keys, so a script's held key would keep the body the box's for good.
    namespace mech = game::mechanics;
    for (int c = mech::kCmdForward; c <= mech::kCmdStrafeRight; ++c) (void)step_.movement.command(c, false, true);
    step_.movement.set_autorun(0);
    key_releases_.clear();
}

void BoxBody::duck(net::GameConnection& conn) {
    if (step_.movement.controller().jump_pending()) return;
    const std::uint8_t st = conn.player_status().stand_state;
    if (st == net::kStandStanding) {
        conn.set_stand_state(net::kStandCrouching);
    } else if (st == net::kStandCrouching) {
        conn.set_stand_state(net::kStandStanding, room_to_stand());
    }
}

bool BoxBody::room_to_stand() const {
    // ClientApp::room_to_stand: a clear line from the feet to the body's top.
    return !collision_ || collision_->line_of_sight(step_.feet + glm::vec3(0, 0, 0.5f),
                                                    step_.feet + glm::vec3(0, 0, step_.floor_offset + 0.5f));
}

bool BoxBody::box_moves(const net::GameConnection& conn) const {
    return (nav_ && nav_->steering()) || conn.follow_target() != 0 || keys_held();
}

void BoxBody::hand_back() {
    if (!display_drives_) return;
    display_drives_ = false;
    // From where the display left it, at rest (its speed and contacts were the display's step's).
    step_.movement.correct_position(step_.feet);
    log::info("box: the display gave the body back at ({:.1f}, {:.1f}, {:.1f})", step_.feet.x, step_.feet.y,
              step_.feet.z);
}

void BoxBody::body_reset() {
    ++body_resets_;
    ladder_hold_ = false;
    if (display_drives_) {
        display_drives_ = false;
        log::info("box: the body taken back from the display");
    }
}

void BoxBody::face(net::GameConnection& conn, float heading) {
    step_.yaw = game::heading_to_yaw(heading);
    conn.set_player_motion(conn.player_position(), heading, conn.player_velocity(), conn.player_moving());
    if (display_drives_) body_reset();
}

void BoxBody::place_by_server(net::GameConnection& conn) {
    // The server's placements within the zone, as the window's update_player takes them: a respawn's new spawn
    // (a hover recovery) and a motion correction (EQEmu's position correction, a #goto's or summon's settle).
    if (auto respawn = conn.take_respawn_placement()) {
        if (const game::Spawn* me = conn.world().player()) {
            step_.floor_offset = me->heights.avatar_height;
            step_.feet = respawn->position - glm::vec3(0, 0, step_.floor_offset);
            step_.yaw = game::heading_to_yaw(respawn->heading);
            step_.pitch = 0.0f;
            step_.movement.reset(step_.feet, step_.yaw);
            conn.set_player_motion(respawn->position, respawn->heading, glm::vec3(0.0f), false); // (as a teleport's)
            conn.set_standing_on(0);
            conn.set_touching_switch(std::nullopt);
            if (nav_) nav_->stop("");
            if (conn.follow_target()) conn.stop_follow(false);
            step_.zone_line.reset();
            if (!regions_.empty()) (void)step_.zone_line.update(step_.feet, regions_);
            body_reset();
        }
    }
    if (auto correction = conn.take_server_motion_correction()) {
        if (correction->heading) step_.yaw = game::heading_to_yaw(*correction->heading);
        if (correction->position) {
            glm::vec3 center = *correction->position;
            if (correction->settle_on_ground && collision_)
                if (auto floor = collision_->floor_below(center, 1.0f)) center.z = *floor + step_.floor_offset;
            step_.feet = center - glm::vec3(0, 0, step_.floor_offset);
            step_.movement.correct_position(step_.feet);
            conn.set_player_motion(center, game::yaw_to_heading(step_.yaw), glm::vec3(0.0f), false);
            if (correction->settle_on_ground) {
                conn.record_position_sample(game::kPositionTeleport, &center);
                if (nav_) nav_->stop("");
                if (conn.follow_target()) conn.stop_follow(false);
            }
            conn.set_touching_switch(std::nullopt);
            step_.zone_line.reset();
            if (!regions_.empty()) (void)step_.zone_line.update(step_.feet, regions_);
        }
        body_reset();
    }
}

void BoxBody::apply_motion(net::GameConnection& conn, const net::box::Motion& m,
                           std::chrono::steady_clock::time_point now) {
    if (!ready_) return;
    // Sent before the box last took the body back: of the place before (the display had not seen the take-back).
    if (m.body_resets != body_resets_) return;
    last_motion_ = now;
    if (!m.drives) {
        hand_back();
        return;
    }
    // The player's own keys end the box's movers, as the window's end its own (/nav's frame, /follow's keys).
    if (m.player_moved) {
        if (nav_ && nav_->steering()) nav_->stop("");
        if (conn.follow_target()) conn.stop_follow(true);
        release_movement_keys();
    }
    // The box's movers still on (a script's, given after the keys): the body stays theirs, and the own state says so.
    if (!display_drives_ && (box_moves(conn) || conn.zone_change_pending())) return;
    if (!display_drives_) log::info("box: the display moves the body");
    display_drives_ = true;
    ladder_hold_ = m.colliding_type == 6; // (CollidingType 6: on a ladder, PlayerMovement's on_ladder)
    step_.feet = glm::vec3(m.x, m.y, m.z) - glm::vec3(0, 0, step_.floor_offset);
    step_.yaw = game::heading_to_yaw(m.heading);
    step_.movement.place(step_.feet); // (where the box's own steps go on from when the body comes back)
    step_.movement.set_contacts(m.standing_on, m.touching_switch, m.air_supply);
    // What the display's step did that only the box can tell the server, in its order, then the report (as the
    // window's: the movement's update, then PlayerStep::report).
    const game::CollisionMesh* collision = collision_ ? &*collision_ : nullptr;
    using K = net::box::MotionEventKind;
    for (const auto& e : m.events) {
        const glm::vec3 at(e.x, e.y, e.z);
        switch (e.kind) {
        case K::Jump: conn.report_jump(e.a); break;
        case K::MountJump: conn.report_mount_jump(); break;
        case K::EnvDamage:
            if (e.a > 0) conn.report_env_damage(static_cast<std::uint32_t>(e.a), static_cast<std::uint8_t>(e.b));
            break;
        case K::SafeFall: conn.report_safe_fall(); break;
        case K::FlingLanding: conn.report_fling_landing(); break;
        case K::PositionSample: conn.record_position_sample(static_cast<std::uint32_t>(e.a), &at); break;
        case K::PositionHistory: conn.send_position_history(e.a != 0); break;
        case K::StandState: conn.set_stand_state(static_cast<std::uint32_t>(e.a), e.b != 0); break;
        case K::SitToggle: conn.sit_toggle(); break;
        case K::CloseLoot: conn.end_loot(); break;
        case K::FollowOff:
            if (conn.follow_target()) conn.stop_follow(true);
            break;
        case K::TouchSwitch:
            if (e.a >= 0 && e.a <= 255) (void)step_.touching_switch(conn, game_, objects_.get(), static_cast<std::uint8_t>(e.a));
            break;
        case K::Attack:
            if (const game::mechanics::Character* ch = stats_.character())
                actions_->melee_attack(conn, ch, step_.ability_view(conn, collision), e.a);
            break;
        }
    }
    PlayerMovement::Frame f;
    f.feet = step_.feet;
    f.yaw = step_.yaw;
    f.velocity = {m.velocity_x, m.velocity_y, m.velocity_z};
    f.moving = m.moving;
    f.speed_run = m.speed_run;
    f.speed_heading = m.speed_heading;
    f.body_wet = m.body_wet;
    f.feet_wet = m.feet_wet;
    f.head_wet = m.head_wet;
    f.fly_mode = m.fly_mode;
    f.colliding_type = m.colliding_type;
    step_.report(conn, f, regions_.empty() ? nullptr : &regions_, collision, step_.riding_id || conn.eye_id());
}

void BoxBody::run_step(net::GameConnection& conn, const core::StepClock::Step& st, double origin_s) {
    // While the display moves the body its steps are the body's (apply_motion): only what lands on it is let go,
    // as the display's copy takes it too (a spell's push, its turn).
    if (display_drives_ || (ladder_hold_ && !box_moves(conn))) {
        (void)conn.take_landing_effects();
        return;
    }
    // The window's step (ClientApp::update_player's run_step) without what only a window has: no keys, camera or
    // sounds. Not yet: /nav (with the plugins and scripts, step 1a-3), mounts and boats.
    MovementKeys keys;
    const game::CollisionMesh* collision = collision_ ? &*collision_ : nullptr;
    const float dt_step = static_cast<float>(st.elapsed_ms) / 1000.0f;
    const double now_s = origin_s + static_cast<double>(st.ms) / 1000.0;
    // /follow, with the navigation mesh's help where it is on (nav.follow), as the window's.
    const Navigator::Frame nf = step_.nav_frame(conn, now_s, false);
    const auto followed = step_.follow(conn, nav_, collision, regions_.empty() ? nullptr : &regions_, nf, keys,
                                       false, false, dt_step, now_s);
    // /nav, /moveto, /stick and /afollow steer as /follow does (app/navigator.h).
    if (nav_ && !conn.eye_id()) step_.apply_nav(conn, *nav_, nf, keys);
    const game::mechanics::Character* ch = stats_.character();
    const auto melee = step_.melee_before(conn, actions_.get(), ch, ready_,
                                          [&] { return step_.ability_view(conn, collision); });
    if (conn.player_status().dead) keys = MovementKeys{}; // dead: no moving until the server moves us to the bind point
    mount_answers_.conn = &conn;
    step_.update_riding(conn, mount_answers_);
    if (const game::Spawn* me = game::controlled_spawn(conn.world())) {
        step_.fit_body(*me);
        // The switches the body walks into (a trap, a touch-activated door or portal), as the window's.
        step_.movement.set_touch_context(me->heights.height, static_cast<std::int32_t>(conn.zone_id()));
        step_.movement.set_touch_handler(
            [this, &conn](std::uint8_t id) { return step_.touching_switch(conn, game_, objects_.get(), id); });
    }
    step_.set_door_riders(conn, objects_.get());
    const assets::ZoneRegions* regions = regions_.empty() ? nullptr : &regions_;
    if (collision_) {
        const auto& rules = conn.server_rules();
        collision_->set_solid_ladders(!(rules && rules->configured && !rules->solid_ladders));
    }
    // The boats within reach, each hull taken once from its model at rest (the window takes them from what it drew).
    step_.vehicles.update(conn, step_.feet, [&](std::uint32_t, const game::Spawn& s, VehicleHull& hull) {
        if (hull.model) return; // (taken, or tried and none)
        if (!boat_models_ && !boat_models_tried_) {
            boat_models_tried_ = true;
            try {
                boat_models_ = std::make_shared<const assets::CharacterLibrary>(
                    assets::CharacterLibrary::load(game_, zone_));
            } catch (const std::exception& e) {
                log::warn("box: no character models for the boats in {} ({})", zone_, e.what());
            }
        }
        hull.model = &hull; // (tried: not again)
        if (!boat_models_) return;
        if (auto t = rest_pose_hull(*boat_models_, conn.world().height_tables.get(), s))
            hull.set_triangles(std::move(*t), std::chrono::steady_clock::now());
    });
    ZoneMoveWorld world(collision_ ? &*collision_ : nullptr, objects_.get(), regions);
    world.set_vehicles(&step_.vehicles.placed, conn.standing_on());
    // NPCs are walls when the player sees them: the window asks whether its renderer drew one; a box asks the
    // game's own rule (GameConnection::spawn_invisible), its see-invisible rank only when some spawn needs it.
    std::optional<std::int32_t> see_invisible;
    step_.update_npc_bodies(conn, [&](std::uint32_t, const game::Spawn& s) {
        if (!see_invisible) see_invisible = conn.see_invisible_rank();
        return !conn.spawn_invisible(s, *see_invisible);
    });
    world.set_npcs(&step_.npc_bodies);
    world.apply_rules(conn.server_rules(), conn.doors(), false);
    {
        // Spells that landed on us since the last step (EQ_Character::HitBySpell).
        auto landing = conn.take_landing_effects();
        if (landing.velocity_change != glm::vec3(0.0f)) step_.movement.push(landing.velocity_change);
        if (landing.heading) step_.yaw = game::heading_to_yaw(*landing.heading);
    }
    // At a small boat's helm the movement keys sail it (a box has none yet: its scripts' and the display's, later).
    step_.steer_at_helm(conn, keys, dt_step, regions, world);
    const auto now_ms = static_cast<std::uint32_t>(st.ms + 1); // the step's time, as the window's
    PlayerMovement::Frame frame =
        step_.movement.update(keys, step_.yaw, step_.pitch, static_cast<float>(st.elapsed_ms), now_ms, conn, regions,
                              step_.floor_offset, &world, ch, st.elapsed_ms);
    stepped_since_keys_ = true;
    step_.melee_after(conn, *actions_, ch, melee, frame);
    // What the step asks of the character, as the window's update_player: the standing jump's crouch, and the forward
    // key's standing up from a sit and closing the loot window.
    if (frame.stand_state) conn.set_stand_state(*frame.stand_state, room_to_stand());
    if (frame.sit_toggle) conn.sit_toggle();
    if (frame.close_loot) conn.end_loot();
    step_.pitch = std::clamp(frame.pitch, -1.5f, 1.5f);
    const glm::vec3 feet_before = step_.feet;
    step_.feet = frame.feet;
    // Boats: the deck hold after a zone-in, and climbing aboard from the water.
    step_.hold_on_boat(conn, std::chrono::duration<float>(std::chrono::steady_clock::now() - zone_entered_).count(),
                       feet_before);
    step_.climb_aboard(conn, frame, keys, world);
    // EQPlayer::TurnOffAutoFollow (no player keys in a box: only the follow's own strafe could end it, and does not).
    const auto& enhanced = followed.enhanced_profile;
    if (frame.follow_off && conn.follow_target() && !step_.follow_assist_strafed &&
        (!enhanced || (enhanced->flags & game::FollowCancelOnMove)))
        conn.stop_follow(true);
    step_.report(conn, frame, regions, collision_ ? &*collision_ : nullptr, step_.riding_id || conn.eye_id());
}

std::optional<bool> BoxBody::can_see(const net::GameConnection& conn, std::uint32_t id) const {
    if (!collision_ || !conn.world().spawns.contains(id)) return std::nullopt;
    // The abilities' view has the same line (PlayerStep::ability_view): the eyes on foot to a point over the spawn.
    const net::GameConnection& c = conn;
    const auto& world = c.world();
    const game::Spawn* me = world.player();
    if (!me) return std::nullopt;
    const game::Spawn& s = world.spawns.at(id);
    const float eye = game::eye_height(me->heights, me->race, false);
    const glm::vec3 from = step_.feet + glm::vec3(0, 0, game::on_foot_view_height(step_.floor_offset, eye, false));
    const glm::vec3 to = (s.display_valid ? s.display_position : s.position) + glm::vec3(0, 0, 1.0f);
    return collision_->line_of_sight(from, to);
}

namespace {

// A key that opens or closes one of the box's windows (app/box_view_input.h box_window_key), as the window's
// key_command runs it with its Lua windows (ClientApp::key_command; the box has no C++ windows to fall back on).
bool window_key_command(UiApi& ui, int command) {
    using C = game::KeyCommand;
    if (!box_window_key(command)) return false;
    switch (static_cast<C>(command)) {
    case C::INVENTORY: ui.toggle("InventoryWindow"); return true;
    case C::OPEN_INV_BAGS: ui.open_all_bags(); return true;
    case C::CLOSE_INV_BAGS: ui.close_all_bags(); return true;
    case C::TOGGLE_INV_BAGS: ui.toggle_all_bags(); return true;
    case C::CMD_TOGGLE_BANK_BAGS: ui.toggle_all_bank_bags(); return true;
    case C::MAIN: ui.actions_key(0); return true;
    case C::ABILITIES: ui.actions_key(1); return true;
    case C::COMBAT: ui.actions_key(2); return true;
    case C::SOCIALS: ui.actions_key(3); return true;
    default: break;
    }
    // The Actions, AA and task windows' keys: the stock window shown or hidden (toggle_command_window's table).
    const char* screen = toggle_command_window(command);
    if (!screen) return false;
    ui.toggle(screen);
    return true;
}

// The box's ImGui context current while its automation and stock windows run, the caller's back after: a process with
// several boxes (the tests) or a context of its own keeps each apart.
struct BoxImGui {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit BoxImGui(void* box) {
        if (box) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(box));
    }
    ~BoxImGui() { ImGui::SetCurrentContext(previous); }
    BoxImGui(const BoxImGui&) = delete;
    BoxImGui& operator=(const BoxImGui&) = delete;
};

} // namespace

BoxLogin::BoxLogin(const GameDir& game, Setup setup)
    : game_(game), setup_(std::move(setup)), body_(game, setup_.config_path) {
    character_ = setup_.character;
    // The stream's taps (app/box_streamer.h): every packet both sessions receive, in the zone generation it came in.
    // The catch-up log takes the same packets, from the login on, with a display or not: a display that comes later
    // builds its copy from it.
    setup_.options.world_packet_tap = [this](const net::AppPacket& p) {
        if (!conn_) return;
        if (streamer_) streamer_->packet(net::box::Stream::World, p, zone_generation());
        catchup_.record(net::box::Stream::World, p, zone_generation());
    };
    setup_.options.zone_packet_tap = [this](const net::AppPacket& p) {
        if (!conn_) return;
        if (streamer_) streamer_->packet(net::box::Stream::Zone, p, zone_generation());
        catchup_.record(net::box::Stream::Zone, p, zone_generation());
    };
    // Its sessions wait on their sockets: a packet is read and the loop woken as it arrives, and a send leaves at once.
    setup_.options.session.wake = &wake_;
    setup_.options.session.event_driven = true;
    // Nothing is drawn: the sound, effect and missile cues go as they come (GameConnection::Presentation).
    setup_.options.presentation = false;
    clock_.set_fixed(true); // the game clock's 60 steps a second (the window's game.fixed_step default)
}

BoxLogin::~BoxLogin() {
    core::wipe(setup_.password);
    // As the window: the plugins unload and the scripts stop before the connection goes, then the navigator.
    if (automation_) automation_->shutdown();
    body_.set_navigator(nullptr, {});
    {
        const BoxImGui scope(imgui_);
        ui_encoder_.reset(); // (netImgui's frames are ImGui's allocations)
        lua_ui_.reset();
        ui_api_.reset();
    }
    ui_host_.conn = nullptr;
    conn_.reset();
    automation_.reset();
    nav_.reset();
    if (imgui_) {
        const BoxImGui scope(imgui_);
        if (ui_setup_) ui::clear_ui_fonts(); // (they point into this context's atlas)
    }
    if (imgui_) ImGui::DestroyContext(static_cast<ImGuiContext*>(imgui_));
}

void BoxLogin::start_automation() {
    Config& config = body_.config();
    // A CPU-only ImGui context, before the plugins load: one that keeps the context from its start (as MQ plugins do)
    // keeps this one. No frame runs in it until the display draws the box's windows (step 5).
    ImGuiContext* previous = ImGui::GetCurrentContext();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(imgui_));
    ImGui::GetIO().DisplaySize = ImVec2(1920.0f, 1080.0f);
    ImGui::GetIO().IniFilename = nullptr; // (none until its character is known: use_imgui_places)
    if (previous) ImGui::SetCurrentContext(previous);

    // The navigator, as the window builds it (app/navigator_env.h).
    NavigatorSources nsrc;
    nsrc.connection = [this] { return conn_.get(); };
    nsrc.collision = [this] { return body_.collision(); };
    nsrc.objects = [this] { return body_.objects(); };
    nsrc.character = [this] { return body_.character(); };
    nsrc.navigator = [this] { return nav_.get(); };
    nav_ = std::make_unique<Navigator>(navigator_env(std::move(nsrc), config));
    body_.set_navigator(nav_.get(), platform::cache_dir() / "navmesh" /
                                        (setup_.profile_id.empty() ? std::string("default") : setup_.profile_id));

    // The stock windows' state without a Lua UI or renderer: UiApi over the box's UiHost (update_ui_host each pass).
    // What a window's hooks do with the hot buttons and abilities, the box's do with its body's ActionsUi.
    ui_host_.run_button = [this](const game::HotButton& b) {
        if (conn_) body_.actions().run_button(*conn_, body_.character(), body_.ability_view(*conn_), b);
    };
    ui_host_.press_hot_button = [this](int bar, int button, bool mouse) {
        if (conn_) body_.actions().hot_button(*conn_, body_.character(), body_.ability_view(*conn_), bar, button, mouse);
    };
    ui_host_.autoskill_held = [this] { return automation_ && automation_->autoskill_held(); };
    ui_host_.target_in_melee_range = [this] {
        const game::mechanics::Character* ch = body_.character();
        return conn_ && ch && body_.actions().target_in_melee_range(*conn_, *ch, body_.ability_view(*conn_));
    };
    ui_host_.tlo_context = [this]() -> const mq::Context& { return automation_->context(); };
    // The UI's pictures by name (ui/texture_names.h): the box has no GPU; the display loads what each id names.
    textures_ = std::make_unique<ui::UiTextures>(game_, texture_names_);
    ui_host_.textures = textures_.get();
    {
        const BoxImGui scope(imgui_);
        ui_api_ = std::make_unique<UiApi>(ui_host_);
    }

    // The plugins and scripts, with what the window gives them that a box has (app/automation.h). Left unset, so their
    // commands and TLOs answer "unavailable": the camera's zoom limit, the in-game browser and a script's links (the
    // display's), and the world placement scene (no scene drawn here).
    AutomationEnv aenv;
    aenv.nav = [this]() -> nav::NavControl* { return nav_.get(); };
    aenv.imgui_context = [this] { return imgui_; }; // (its own, current only for its frames: BoxImGui)
    aenv.install_dir = setup_.install_dir.empty() ? platform::install_dir() : setup_.install_dir;
    aenv.data_dir = setup_.data_dir.empty() ? platform::data_dir() : setup_.data_dir;
    aenv.config = &config;
    aenv.autoload = setup_.plugin_autoload.value_or(config.get("plugins.autoload").value_or("*"));
    aenv.script_autoload = setup_.script_autoload.value_or(config.get("scripts.autoload").value_or(""));
    aenv.connection = [this] { return conn_.get(); };
    // ${EverQuest.Server}: the world played, as the login server lists it. Automations key real state on it (a
    // plugin's per-server folder, a broker's scope): never empty in the world.
    aenv.server_name = [this] { return world_name_; };
    aenv.wake = &wake_;
    aenv.actors_network = setup_.actors_network.value_or(config.get("actors.network").value_or("local") != "off");
    aenv.account_name = [this] { return setup_.username; };
    aenv.server_profile = [this] { return setup_.profile_id; };
    aenv.profile_name = [this] { return setup_.profile_name; };
    aenv.server_dir = [this]() -> std::filesystem::path {
        if (setup_.profile_id.empty()) return {};
        return profile_dir(setup_.profile_id);
    };
    aenv.character_dir = [this]() -> std::filesystem::path {
        const auto files = character_files_now();
        return files ? files->dir : std::filesystem::path();
    };
    aenv.face = [this](double degrees, bool) {
        // MQ's degrees are clockwise from north (game/coords.h); NaN or an infinity leaves the facing as it is.
        if (auto h = game::mq_degrees_to_heading(degrees); h && conn_) body_.face(*conn_, *h);
    };
    // /keypress (E3's /rtz: "/nomodkey /keypress forward hold"): the body's controls, or the key's command.
    aenv.keypress = [this](std::string_view command, int mode) { return script_keypress(command, mode); };
    // The plugins' and scripts' drawing (in the box's UI frame, for its display): EverQuest's fonts are the chat
    // windows' (built from the display's setup), the stock icons and a script's pictures names the display loads
    // (ui/texture_names.h), as the window's are its own textures.
    aenv.ui_font = [](plugin::UiFontKind kind, std::int32_t index) -> void* {
        return kind == plugin::UiFontKind::Eq ? static_cast<void*>(ui::chat_font(index)) : nullptr;
    };
    aenv.ui_icon = [this](plugin::UiIconKind kind, std::int32_t icon) -> std::optional<plugin::UiIconImage> {
        if (!textures_) return std::nullopt;
        const auto cell = kind == plugin::UiIconKind::Gem    ? textures_->gem_icon(icon)
                          : kind == plugin::UiIconKind::Item ? textures_->item_icon(static_cast<std::uint32_t>(icon))
                                                             : textures_->spell_icon(icon);
        if (!cell || !ui::texture_id_live(cell->id)) return std::nullopt;
        return plugin::UiIconImage{reinterpret_cast<std::uintptr_t>(cell->id), cell->u0, cell->v0, cell->u1, cell->v1};
    };
    aenv.script_texture = [this](const std::filesystem::path& file,
                                 std::string_view game_relative) -> std::optional<mq::ScriptTexture> {
        if (!textures_) return std::nullopt;
        const ui::UiTextures::Texture* t = nullptr;
        if (!file.empty()) t = textures_->interface_file(file);
        else if (const auto path = ui::ui_image_path(game_relative)) t = textures_->game_file(*path);
        if (!t || !ui::texture_id_live(t->id)) return std::nullopt;
        return mq::ScriptTexture{t->id, t->width, t->height};
    };
    // CameraAngle's units are 256 to a half turn; the body's look pitch takes it (the window's look too).
    aenv.look = [this](float angle) {
        body_.step_for_automation().pitch = std::clamp(angle * std::numbers::pi_v<float> / 256.0f, -1.5f, 1.5f);
    };
    aenv.hot_button = [this](int bar, int page, int button) {
        return body_.actions().hot_button_spec(bar, page, button);
    };
    aenv.set_hot_button = [this](int bar, int page, int button, const std::string& spec) {
        return body_.actions().set_hot_button_spec(bar, page, button, spec);
    };
    aenv.hot_bar_page = [this](int bar) { return body_.actions().hot_bar_page(bar); };
    aenv.set_hot_bar_page = [this](int bar, int page) { body_.actions().set_hot_bar_page(bar, page); };
    // A box is in the foreground while the display is attached to it (docs/research/headless-boxes.md "Switching
    // with /foreground"), as a window is while it has the focus.
    aenv.foreground = [this] { return attached(); };
    aenv.can_see = [this](std::uint32_t id) -> std::optional<bool> {
        return conn_ ? body_.can_see(*conn_, id) : std::nullopt;
    };
    // The stock windows, the cursor and the Ability Book, as the window's (UiApi and UiHost, nothing drawn).
    aenv.window_open = [this](std::string_view w) { return ui_api_ && ui_api_->window_shown(w); };
    aenv.window_child = [this](std::string_view w, std::string_view c, bool rows) -> std::optional<mq::WindowChild> {
        if (!ui_api_) return std::nullopt;
        return ui_api_->window_child(w, c, rows);
    };
    aenv.window_act = [this](std::string_view w, std::string_view c, std::string_view action) {
        return run_window_act(ui_host_, ui_api_.get(), w, c, action);
    };
    aenv.cursor_attachment = [this] { return cursor_hold(ui_host_); };
    aenv.ability = [this](mq::AbilityKind kind, std::string_view name) { return ability_state(ui_host_, kind, name); };
    aenv.autoskill_list = [this] { return autoskill_list(ui_host_); };
    aenv.use_ability = [this](mq::AbilityKind kind, std::string_view name) { return use_ability(ui_host_, kind, name); };
    aenv.ability_bulk = [this] { return ability_bulk_rows(ui_host_); };
    aenv.spell_description = [this](const game::SpellData& s) {
        return conn_ ? spell_description(s, conn_->strings(), description_player(*conn_, body_.character()))
                     : std::string();
    };
    aenv.line_of_sight = [this](const std::array<float, 3>& a, const std::array<float, 3>& b) -> std::optional<bool> {
        const game::CollisionMesh* c = body_.collision();
        if (!c) return std::nullopt;
        return c->line_of_sight(glm::vec3(a[0], a[1], a[2]), glm::vec3(b[0], b[1], b[2]));
    };
    const std::filesystem::path data = aenv.data_dir;
    automation_ = std::make_unique<Automation>(std::move(aenv));
    // As the window does at its start (ClientApp::start_addons), so a box obeys the switches, the dependencies and the
    // permissions the player accepted. Both calls, in this order: the refresh starts the autoload scripts, which must
    // not run without their ceilings.
    automation_->set_addon_ceilings(addon_ceilings(data));
    automation_->refresh_managed_addons();
    // MQ's /foreground: a window raises itself with the focus; a box has none, so it asks the display to attach to it.
    // It takes no arguments and needs no permission, as the window's.
    automation_->hooks().add_command(plugin::Hooks::kClient, "/foreground",
                                     [this](std::string_view) { request_foreground(); });
    // MacroQuest's commands that act for the player (/removebuff, /memspell, /itemnotify, /nomodkey ...), the window's
    // own (app/player_commands.h). A box holds no keys of its own: only /shiftkey and /ctrlkey force them.
    player_commands_ = std::make_unique<PlayerCommands>(PlayerCommandEnv{
        [this] { return conn_.get(); }, [this] { return ui_api_.get(); }, &ui_host_, {},
        [this](std::uint32_t id) {
            if (conn_) left_click_spawn(*conn_, ui_api_.get(), id, nullptr);
        },
        [this](std::uint32_t id) {
            if (conn_) (void)right_click_spawn(*conn_, id, false);
        },
        [this] { return &body_.actions(); }});
    player_commands_->add_to(automation_->hooks());
    // The connection takes their hooks and server extensions, as the window's (ClientApp::start_game).
    setup_.options.hooks = &automation_->hooks();
    setup_.options.waiting_for_consent = [this] { return automation_ && automation_->plugin_consent().has_value(); };
    setup_.options.plugins = automation_->extensions();
}

void BoxLogin::start() {
    if (setup_.automation && !automation_) start_automation();
    net::LoginClient::Options login_options;
    login_options.session.wake = &wake_;
    login_options.session.event_driven = true;
    login_ = std::make_unique<net::LoginClient>(std::move(login_options));
    login_->start(setup_.host, setup_.port, setup_.username, setup_.password);
    core::wipe(setup_.password);
}

std::optional<CharacterFiles> BoxLogin::character_files_now() const {
    if (!conn_ || conn_->character_name().empty() || world_name_.empty() || setup_.profile_id.empty())
        return std::nullopt;
    if (setup_.servers_dir.empty()) return character_files(setup_.profile_id, world_name_, conn_->character_name());
    return character_files(setup_.profile_id, world_name_, conn_->character_name(), setup_.servers_dir);
}

void BoxLogin::finish(int code, std::string note) {
    if (done_) return;
    done_ = true;
    exit_code_ = code;
    note_ = std::move(note);
    body_.actions().save_character(); // the hot buttons' last changes (ActionsUi::save_if_due's wait)
    save_ui_layout();
    if (login_) login_->close();
    login_.reset();
}

void BoxLogin::quit() {
    if (done_ || quitting_) return;
    quitting_ = true;
    // In the world, /exit (decided 2026-12-19: a box window's close camps to the desktop, app/close_camp.h, which
    // kept the launcher's Close waiting half a minute): its position history sent, the connection closed at the next
    // pass, after the update has sent it (update_connection). Where /exit is refused (the interface locked, a
    // player who may not leave) the camp to the desktop stays. Anywhere else there is nothing to wait for.
    if (conn_ && conn_->state() == net::ConnectionState::InZone) {
        conn_->send_command("/exit");
        if (conn_->take_quit_request() != net::GameConnection::QuitRequest::None) exit_pending_ = true;
        else conn_->camp_command("desktop");
        return;
    }
    finish(0, {});
}

void BoxLogin::update() {
    if (done_) return;
    if (login_) update_login();
    else if (conn_) update_connection();
    if (done_) return;
    // The zone-in's hot buttons (the character's hotbuttons.ini: its hot bars, socials and the Actions window's
    // buttons) and scripts (its scripts.ini autorun list), once a zone, as the window's enter_zone.
    if (body_.ready() && !zone_announced_) {
        zone_announced_ = true;
        if (const auto files = character_files_now()) {
            body_.actions().enter_zone(files->hot_buttons());
            if (automation_) automation_->set_zone_autorun_file(files->scripts_ini());
            // The character ini (its hotbuttons.ini) for what the connection keeps there, as the window's zone-in:
            // the name change reminders, and the blocked buff lists, read and sent to the server (EQEmu keeps them
            // for the session only; ProcessLocalPCIni sends them at each zone-in) and saved at each change.
            ActionsUi& actions = body_.actions();
            conn_->set_character_ini(
                [&actions](std::string_view section, std::string_view key, int fallback) {
                    return actions.char_ini_int(section, key, fallback);
                },
                [&actions](std::string_view section, std::string_view key, const std::string& value) {
                    actions.write_char_ini(section, key, value);
                });
            conn_->load_name_change_flags();
            conn_->restore_blocked_buffs();
        }
    }
    if (!body_.ready()) zone_announced_ = false;
    // The log goes on in the character's own file, <YYYYMMDD-HHMMSS>-<pid>_<character>_<server>.log, as the window's
    // at its zone-in (ClientApp's enter_zone): the box's start-up lines copied in, so a box's log is named as a
    // window's for the same character. Once the chat server names the server, which may come after the body is ready.
    if (!log_named_ && conn_ && body_.ready()) {
        if (const std::string server = conn_->mail_server(); !conn_->character_name().empty() && !server.empty()) {
            log_named_ = true;
            const std::string log_name = sanitize_file_name(conn_->character_name() + "_" + server);
            const std::filesystem::path log_was = log::file_path();
            if (!log::switch_run_log(log_name))
                log::warn("could not create the log file for {}: the log stays in {}", log_name, path_utf8(log_was));
            else if (log::file_path() != log_was) {
                platform::update_crash_log_path();
                log::info("log: {} from now on (was {})", path_utf8(log::file_path()), path_utf8(log_was));
            }
        }
    }
    // Once a pass after the connection's update, in the box's ImGui context: UiHost's state and the stock windows'
    // frame (UiApi::begin_frame with no UI frame: nothing reads the mouse), then the server's rules, OnPulse and the
    // scripts, as the window's frame.
    const BoxImGui scope(imgui_);
    if (ui_api_) {
        update_ui_host();
        load_ui_layout();
        use_imgui_places();
        // A UI frame only when the display asked for one and is attached; else the stock windows' state alone.
        if (lua_ui_ && std::exchange(ui_frame_wanted_, false) && attached()) {
            frame_ui();
            send_ui_frame();
        } else {
            ui_api_->begin_frame(false);
        }
        // The display's options the windows read this frame and never had: asked for together (app/box_options.h).
        // The boxes the display can attach to (its "box_attachable"), watched from the start: the group and raid
        // windows read them only at a double click or a menu, which must not be the first ask.
        if (attached()) display_options_.choices("box_attachable");
        display_options_.ask([this](const net::box::DisplayRequest& r) { return send_display_request(r); });
        send_chat_layout();
        send_ui_settings();
        // An item preview asked here (Alt + right click, the bazaar's, a link's): the window is the display's (it
        // renders the item), the server's reply forwarded to its copy fills it.
        if (conn_ && std::exchange(preview_requests_, conn_->item_preview().requests) != conn_->item_preview().requests &&
            conn_->item_preview().open)
            (void)send_display_request({net::box::DisplayRequestKind::ShowWindow, 0, "ObjectPreviewWnd"});
    }
    if (automation_) automation_->frame();
    if (streamer_) {
        const auto now = BoxStreamer::Clock::now();
        const net::box::OwnState own = own_state(); // (once a pass)
        if (std::exchange(resync_pending_, false)) {
            // The catch-up: the log, then what only the live state gives right (app/box_streamer.h).
            std::vector<net::box::StreamPacket> packets = catchup_.packets();
            if (conn_) {
                const auto unix_now = std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::system_clock::now().time_since_epoch()).count();
                for (auto& p : live_catchup_packets(*conn_, unix_now, net::GameConnection::now_ms()))
                    packets.push_back(std::move(p));
            }
            streamer_->send_catchup(now, own, packets, conn_ ? zone_generation() : 0);
        }
        // The possessions, built again when they changed (the encoding of a whole inventory is not for every pass).
        if (conn_) {
            const PossessionsKey key = possessions_key();
            if (possessions_key_ != key) {
                possessions_key_ = key;
                streamer_->set_possessions(possessions());
            }
        }
        streamer_->flush(now, own);
    }
}

void BoxLogin::set_ui(std::optional<BoxUi> ui) {
    if (ui == ui_setup_) return;
    save_ui_layout(); // (the last UI's windows, before they go)
    const BoxImGui scope(imgui_);
    lua_ui_.reset(); // its settings saved
    ui_setup_ = std::move(ui);
    layout_for_.clear();
    plugin_ui_pack_.clear();
    plugin_ui_sources_.clear();
    plugin_ui_rescan_ = {};
    if (!ui_setup_) {
        ui::clear_ui_fonts();
        return;
    }
    if (!ui_api_ || !imgui_) {
        log::warn("box: no UI without the plugins and scripts (the UiApi)");
        return;
    }
    const BoxUi& u = *ui_setup_;
    // The context as the display's: its style at its scale, its fonts. The box plays the renderer's part for ImGui's
    // own textures (frame_ui), so the atlas is built by NewFrame as with a renderer.
    ImGui::GetStyle() = ImGuiStyle();
    ui::configure_ui_context(u.fonts.scale);
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ui::build_ui_fonts(u.fonts);
    ui::lua::LuaUi::DataRoots data{u.data_root, {u.pack_id}};
    data.ids.insert(data.ids.end(), u.base_ids.begin(), u.base_ids.end());
    lua_ui_ = std::make_unique<ui::lua::LuaUi>(u.pack_dir, u.settings_file, u.base_dirs, std::move(data));
    lua_ui_->add_ui_api([this](lua_State* L) { ui_api_->register_functions(L); });
    lua_ui_->set_paint_listener([this](std::string_view window, bool kept) {
        if (ui_api_) ui_api_->window_painted(window, kept);
    });
    lua_ui_->set_window_filter(
        [](std::string_view name, std::string_view tag) { return box_window(name, tag) || box_also_window(name); });
    // The pack's settings are the display's (it saves them): what a window here sets of them goes to it; the
    // character's are the box's.
    lua_ui_->send_shared_settings([this](std::string_view key, std::string_view value) {
        std::string text(key);
        text += '\n';
        text += value;
        return send_display_request({net::box::DisplayRequestKind::SetPackSetting, 0, std::move(text)});
    });
    // As the window's: a plugin folder's code runs under its plugin's capabilities; the clipboard is only for one
    // with all of them.
    lua_ui_->set_caller_scope([this](std::string_view tag) -> std::shared_ptr<void> {
        const std::uint32_t caps = automation_ ? automation_->plugin_caps(tag) : 0u;
        return std::make_shared<plugin::CallerScope>(caps, tag);
    });
    lua_ui_->set_clipboard_check(
        [this](std::string_view tag) { return automation_ && automation_->plugin_caps(tag) == plugin::kCapAll; });
    textures_->set_all_art(u.game_art);
    ui_api_->reload_game_files(); // (as the window's on a new pack)
    ui_api_->reset_bags();
    sync_plugin_windows();
    log::info("box: user interface {} for the display", u.pack_id);
}

void BoxLogin::sync_plugin_windows() {
    if (!lua_ui_ || !ui_setup_) return;
    plugin::UiBridge* bridge = automation_ ? &automation_->plugin_ui() : nullptr;
    ui_host_.plugin_ui = bridge;
    const BoxUi& u = *ui_setup_;
    const auto now = std::chrono::steady_clock::now();
    if (plugin_ui_resolving_.valid() &&
        plugin_ui_resolving_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto resolved = plugin_ui_resolving_.get();
        const bool current = plugin_ui_resolving_pack_ == u.pack_id &&
                             (bridge ? bridge->folders() == plugin_ui_resolving_sources_
                                     : plugin_ui_resolving_sources_.empty());
        if (current) {
            std::vector<ui::lua::LuaUi::Folder> folders;
            folders.reserve(resolved.size());
            for (auto& [name, path] : resolved) folders.push_back({std::move(name), std::move(path)});
            lua_ui_->set_folders(std::move(folders));
        }
    }
    const bool same_sources = bridge ? bridge->folders() == plugin_ui_sources_ : plugin_ui_sources_.empty();
    if (plugin_ui_pack_ == u.pack_id && same_sources && now < plugin_ui_rescan_) return;
    if (plugin_ui_resolving_.valid()) return;
    plugin_ui_pack_ = u.pack_id;
    plugin_ui_sources_ = bridge ? bridge->folders() : decltype(plugin_ui_sources_){};
    plugin_ui_rescan_ = now + std::chrono::seconds(1);
    if (!bridge || plugin_ui_sources_.empty()) {
        lua_ui_->set_folders({});
        return;
    }
    ui::UiPack pack;
    pack.id = u.pack_id;
    pack.dir = u.pack_dir;
    pack.base_dirs = u.base_dirs;
    pack.base_ids = u.base_ids;
    plugin_ui_resolving_pack_ = u.pack_id;
    plugin_ui_resolving_sources_ = plugin_ui_sources_;
    plugin_ui_resolving_ = core::file_writer().read([sources = plugin_ui_sources_, pack = std::move(pack)] {
        std::vector<std::pair<std::string, std::filesystem::path>> folders;
        for (const auto& [name, folder] : sources) {
            auto path = ui::plugin_ui_folder(folder, pack);
            if (!path.empty()) folders.emplace_back(name, std::move(path));
        }
        return folders;
    });
}

void BoxLogin::load_ui_layout() {
    if (!lua_ui_) return;
    const auto files = character_files_now();
    if (!files || files->empty()) return;
    const std::string file = generic_path_utf8(files->ui_ini());
    if (file == layout_for_) return;
    layout_for_ = file;
    // As the window's at a zone-in: the character's UI.ini over the game's defaults.ini. The box keeps the places
    // (docs/research/headless-boxes.md): its character's own, as a window playing it would.
    const auto defaults = game_.find("defaults.ini");
    ui_api_->load_layout(defaults ? *defaults : std::filesystem::path(), files->ui_ini(), {});
    lua_ui_->set_character_settings(files->ui_settings(ui_setup_->pack_id));
}

void BoxLogin::save_ui_layout() {
    // As the window's when it leaves the world or exits (ClientApp::back_to_login, its exit): the character's
    // UI.ini, the windows shown or hidden and their places. A box never saved it, so a window closed in a box (the
    // group window) was open again at its next login.
    if (!ui_api_ || layout_for_.empty()) return;
    const BoxImGui scope(imgui_);
    if (!ui_api_->save_layout()) log::warn("box: the character's window layout not saved ({})", layout_for_);
}

void BoxLogin::right_click_spawn_from_display(std::uint32_t id, std::int32_t options, const std::string& where) {
    // As the window's right click (ClientApp::update_item_input) with the display's mouse options: Hailstone's menu over
    // another player where it opens one (game::opens_player_menu; at the display's mouse, in the box's windows), else
    // the original's right click (app::right_click_spawn: a merchant, banker or trainer, a corpse's loot, a consider).
    const auto& spawns = conn_->world().spawns;
    const auto it = spawns.find(id);
    if (it == spawns.end()) return;
    if ((options & net::box::kRightClickPlayerMenu) && ui_api_ &&
        game::opens_player_menu(it->second, id == conn_->world().player_id)) {
        int x = 0, y = 0;
        const auto space = where.find(' ');
        const bool placed = space != std::string::npos &&
                            std::from_chars(where.data(), where.data() + space, x).ec == std::errc{} &&
                            std::from_chars(where.data() + space + 1, where.data() + where.size(), y).ec == std::errc{};
        if (placed && ui_api_->open_player_menu(id, static_cast<float>(x), static_cast<float>(y))) {
            conn_->set_target(id);
            return;
        }
    }
    (void)right_click_spawn(*conn_, id, (options & net::box::kRightClickConsiderNpc) != 0,
                            (options & net::box::kRightClickConsiderCorpse) != 0);
}

void BoxLogin::use_imgui_places() {
    // (in the box's ImGui context) As the window's (ClientApp::use_character_settings): the plugins' and scripts' ImGui
    // windows keep their places and sizes in the character's hailstone-windows.ini, read at the next frame (the box
    // draws them only for a display) and saved by ImGui as they change and when the context goes (the box's end).
    // Another character: the last one's saved first (detail::switch_ini_settings).
    const auto files = character_files_now();
    if (!files || files->empty()) return;
    ui::detail::switch_ini_settings(imgui_ini_, generic_path_utf8(files->imgui_ini()));
}

void BoxLogin::frame_ui() {
    // (in the box's ImGui context)
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(ui_setup_->width, ui_setup_->height);
    const auto now = std::chrono::steady_clock::now();
    const float dt = last_ui_frame_ == std::chrono::steady_clock::time_point{}
                         ? 1.0f / 60.0f
                         : std::chrono::duration<float>(now - last_ui_frame_).count();
    io.DeltaTime = std::clamp(dt, 0.0001f, 0.5f);
    last_ui_frame_ = now;
    const int keyboard_request = GImGui->WantCaptureKeyboardNextFrame; // (NewFrame applies it, then clears it)
    ImGui::NewFrame();
    sync_plugin_windows();
    ui_api_->begin_frame(true);
    lua_ui_->frame(true);
    // The scripts' and plugins' own ImGui windows (mq.imgui, OnUpdateImGui: E3's), as the window draws them after its
    // UI pack's: in this frame, so the display draws them and its mouse and keys work them as any box window. Only
    // while a display asks for frames; a callback that does more than draw runs only then (as a hidden window's).
    if (automation_) automation_->imgui(false);
    ui_host_.close_top_window = false; // (an Escape no window took this frame is not kept)
    ImGui::Render();
    // Whether the display's keys are its windows' now (a field typed in): told with the frame (step 4).
    ui_keyboard_ = ui::keyboard_for_ui(keyboard_request);
    // Its windows up, said on the box's console as they open and close (what the display's clicks and keys did here).
    std::vector<std::string> up;
    for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
        const ImGuiWindow* w = list->_OwnerName ? ImGui::FindWindowByName(list->_OwnerName) : nullptr;
        if (!w || w->RootWindow != w) continue;
        const std::string_view name = std::string_view(w->Name).substr(0, std::string_view(w->Name).find("##"));
        if (!name.empty()) up.emplace_back(name); // (a menu's, a tooltip's: "##..." alone, left out)
    }
    std::ranges::sort(up);
    up.erase(std::unique(up.begin(), up.end()), up.end());
    for (const std::string& name : up)
        if (!std::ranges::binary_search(ui_windows_up_, name)) log::info("box: window {} opened", name);
    for (const std::string& name : ui_windows_up_)
        if (!std::ranges::binary_search(up, name)) log::info("box: window {} closed", name);
    ui_windows_up_ = std::move(up);
    // The renderer's part for ImGui's own textures, with no GPU: each is "made" under an id of its own, its pixels
    // kept in its ImTextureData for the display (step 5's draw data message).
    // What changed goes to the display with the frame (send_ui_frame).
    ui_texture_changes_.clear();
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) {
        switch (t->Status) {
        case ImTextureStatus_WantCreate:
            t->SetTexID(static_cast<ImTextureID>(ui::TextureNames::font_id(t->UniqueID)));
            t->SetStatus(ImTextureStatus_OK);
            ui_texture_changes_.push_back({t->UniqueID, net::box::UiTextureOp::Create, t, {}});
            break;
        case ImTextureStatus_WantUpdates: {
            UiTextureChange c{t->UniqueID, net::box::UiTextureOp::Update, t, {}};
            for (const ImTextureRect& r : t->Updates) c.rects.push_back({r.x, r.y, r.w, r.h});
            if (c.rects.empty())
                c.rects.push_back({t->UpdateRect.x, t->UpdateRect.y, t->UpdateRect.w, t->UpdateRect.h});
            t->SetStatus(ImTextureStatus_OK);
            ui_texture_changes_.push_back(std::move(c));
            break;
        }
        case ImTextureStatus_WantDestroy:
            ui_texture_changes_.push_back({t->UniqueID, net::box::UiTextureOp::Destroy, nullptr, {}});
            t->SetTexID(ImTextureID_Invalid);
            t->SetStatus(ImTextureStatus_Destroyed);
            break;
        default:
            break;
        }
    }
    ++ui_frames_;
}

bool BoxLogin::script_keypress(std::string_view name, int mode) {
    const auto command = game::command_by_key_name(name);
    if (!command) return false;
    // The movement keys on the body's controls, as the window's movement_command (a box has no camera: the look,
    // zoom and camera keys only change the controls' state, CENTERVIEW's camera reset is the display's).
    if (game::mechanics::is_movement_command(*command)) {
        body_.movement_key(*command, mode != 2, mode == 0);
        return true;
    }
    // Any other acts on its press, as the window's key_command (a hold is a press; a release does nothing).
    if (mode != 2 && conn_ && body_.ready()) script_key_command(*command);
    return true;
}

void BoxLogin::script_key_command(int command) {
    using C = game::KeyCommand;
    // __ExecuteCmd with the interface locked (/safelock): the commands that need control of the player do nothing.
    if (conn_->interface_locked() && game::key_command_needs_control(command)) return;
    if (command == static_cast<int>(C::DUCK)) { // (the body's: as a key from the display)
        body_.duck(*conn_);
        return;
    }
    // __ExecuteCmd case 32: HOT1_1 .. HOT10_12, CHotButtonWnd::DoHotButton on bar (command - 37) / 12.
    if (command >= static_cast<int>(C::HOT1_1) && command <= static_cast<int>(C::HOT10_12)) {
        const int i = command - static_cast<int>(C::HOT1_1);
        body_.actions().hot_button(*conn_, body_.character(), body_.ability_view(*conn_), i / game::kHotButtons,
                                   i % game::kHotButtons);
        return;
    }
    // Case 33: HOTPAGE1_1 .. HOTPAGE10_10, bar (command - 157) / 10's page.
    if (const int page_key = command - static_cast<int>(C::HOTPAGE1_1);
        page_key >= 0 && page_key < game::kHotBars * game::kHotPages) {
        body_.actions().set_hot_bar_page(page_key / game::kHotPages, page_key % game::kHotPages);
        return;
    }
    // The rest as the EQ menu's keys: the display's own asked of it, the box's windows', a character key.
    if (ui_host_.run_command) ui_host_.run_command(command);
}

bool BoxLogin::client_command(std::string_view h, const std::string& args) {
    if (!conn_) return false;
    if (h == "Hailstone_petitionqueue") {
        // The staff's petition queue is a C++ window of the display's, over its own connection: not a box's yet
        // (docs/research/headless-boxes.md).
        conn_->show_chat("The petition queue is not available on a box yet.", 0xd);
        return true;
    }
    // The windows' commands: its own (/finditem, /chatmanager, /note, /copylayout ...).
    WindowCommandContext ctx{*conn_, ui_api_.get(), ui_host_,
                             automation_ ? &automation_->chat_text_filters() : nullptr, world_name_, &body_.actions()};
    if (run_window_command(ctx, h, args)) return true;
    // The display's (a script's /viewport, /loadskin, /camera ...): asked of it; with no display, nothing to do.
    if (display_client_handler(h)) {
        if (!send_display_request({net::box::DisplayRequestKind::ClientCommand, 0, std::string(h) + '\n' + args}))
            log::info("box: {} is the display's, and no display is attached", h);
        return true;
    }
    return false;
}

bool BoxLogin::app_command(std::string_view h, const std::string& args) {
    // The slash commands whose original works on the Actions window's or a window's own state (the window's
    // set_app_commands in ClientApp::update_player): here on the box's ActionsUi and its stock windows.
    if (!conn_) return false;
    if (h == "Cmd_stopsocial") { // Cmd_stopsocial @0x4e8a80: Social_Stop(-1, 0)
        body_.actions().stop_social();
        return true;
    }
    if (h == "Cmd_bodytint") { // Cmd_bodytint @0x4ebca0: toggles CBodyTintWnd
        if (ui_api_) ui_api_->toggle("BodyTintWnd");
        return true;
    }
    if (h == "Cmd_facepick") { // Cmd_facepick @0x4ebc80: __ExecuteCmd(0x1ec, 1, 0), as ClientApp::player_customization_key
        // With Luclin or Planes of Power (bits 0x4 / 0x8). The window's further check, a model neither Luclin nor
        // new-style refused with 12377, needs the loaded model, which only the display has: not made here
        // (docs/research/headless-boxes.md, the previews).
        const std::uint32_t expansions = conn_->profile() ? conn_->profile()->expansions : 0;
        if (ui_api_ && conn_->world().player() && (expansions & 0xc)) ui_api_->show("PlayerCustomizationWnd", true);
        return true;
    }
    if (h != "Cmd_doability") return false;
    body_.actions().doability_command(*conn_, body_.character(), body_.ability_view(*conn_), args,
                                      [this](std::string_view name) { return use_ability_named(ui_host_, name); });
    return true;
}

bool BoxLogin::send_display_request(const net::box::DisplayRequest& request) {
    // Only to an attached display that draws the box's windows (they asked); else nobody shows it.
    if (!streamer_ || !streamer_->attached() || !ui_setup_) return false;
    if (streamer_->send_ui([&](net::box::Header h) { return net::box::encode_display_request(h, request); }))
        return true;
    log::info("box: a request to the display not sent (the stream is full)");
    return false;
}

void BoxLogin::send_chat_layout() {
    // The chat windows' layout, the box's to keep (it saves the character's): to the attached display when it changes,
    // and whole to one that holds none (forget_display_ui). Only once the character's layout is loaded.
    if (!streamer_ || !streamer_->attached() || !ui_api_ || layout_for_.empty()) return;
    const std::uint64_t revision = ui_api_->chat_layout_revision();
    if (revision == chat_layout_sent_) return;
    const auto entries = ui_api_->chat_layout();
    if (streamer_->send_ui([&](net::box::Header h) { return net::box::encode_chat_layout(h, entries); }))
        chat_layout_sent_ = revision;
}

void BoxLogin::send_ui_settings() {
    // The character's UI settings (its windows' places and the like), the box's to keep: all of them to a display that
    // holds none, then what changed since (an empty value: gone). Only once the character's are loaded.
    if (!streamer_ || !streamer_->attached() || !lua_ui_ || layout_for_.empty()) return;
    const std::uint64_t revision = ui::settings_revision();
    if (!ui_settings_whole_ && revision == ui_settings_revision_) return;
    ui_settings_revision_ = revision;
    std::map<std::string, std::string, std::less<>> now;
    for (auto& [k, v] : lua_ui_->character_settings()) now.emplace(std::move(k), std::move(v));
    std::vector<std::pair<std::string, std::string>> out;
    if (ui_settings_whole_) {
        out.assign(now.begin(), now.end());
    } else {
        for (const auto& [k, v] : now)
            if (auto it = ui_settings_sent_.find(k); it == ui_settings_sent_.end() || it->second != v) out.emplace_back(k, v);
        for (const auto& [k, v] : ui_settings_sent_)
            if (!now.contains(k)) out.emplace_back(k, std::string());
        if (out.empty()) return;
    }
    bool whole = ui_settings_whole_;
    for (std::size_t at = 0; at < out.size() || whole; at += net::box::kMaxChatLayoutEntries) {
        const auto part = std::span(out).subspan(at, std::min(net::box::kMaxChatLayoutEntries, out.size() - at));
        if (!streamer_->send_ui([&](net::box::Header h) { return net::box::encode_ui_settings(h, whole, part); }))
            return; // (sent again whole at the next attach)
        whole = false;
    }
    ui_settings_whole_ = false;
    ui_settings_sent_ = std::move(now);
}

void BoxLogin::forget_display_ui() {
    display_options_.reset(); // (the display's options asked again: another display, or this one again)
    ui_settings_whole_ = true;
    chat_layout_sent_ = 0;
    ui_whole_ = true;
    ui_have_ = 0;
    if (ui_encoder_) ui_encoder_->reset();
}

void BoxLogin::send_ui_frame() {
    // (in the box's ImGui context, after frame_ui)
    if (!streamer_ || !streamer_->attached()) return;
    const ImDrawData* data = ImGui::GetDrawData();
    if (!data || !data->Valid) return;
    if (!ui_encoder_) {
        ui_encoder_ = std::make_unique<ui::RemoteFrameEncoder>();
        ui_encoder_->set_top_windows(box_top_window);
    }
    const bool whole = std::exchange(ui_whole_, false);
    // The names first: all of them to a display that holds none, else those new since.
    auto fresh = texture_names_.take_new();
    if (whole) fresh = texture_names_.all();
    std::vector<net::box::UiName> names;
    names.reserve(fresh.size());
    for (auto& [id, name] : fresh) names.push_back({id, std::move(name)});
    for (std::size_t at = 0; at < names.size(); at += net::box::kMaxUiNames) {
        const auto part = std::span(names).subspan(at, std::min(net::box::kMaxUiNames, names.size() - at));
        streamer_->send_ui([&](net::box::Header h) { return net::box::encode_ui_names(h, part); });
    }
    // ImGui's textures: every one made, to a display that holds none; else what this frame changed.
    const auto send_texture = [&](const ImTextureData& t, net::box::UiTextureOp op, std::uint32_t x, std::uint32_t y,
                                  std::uint32_t w, std::uint32_t h) {
        net::box::UiTexture tex;
        tex.id = static_cast<std::uint32_t>(t.UniqueID);
        tex.op = op;
        tex.format = t.Format == ImTextureFormat_Alpha8 ? net::box::UiTextureFormat::Alpha8
                                                         : net::box::UiTextureFormat::Rgba32;
        tex.width = static_cast<std::uint32_t>(t.Width);
        tex.height = static_cast<std::uint32_t>(t.Height);
        tex.x = x;
        tex.y = y;
        tex.w = w;
        tex.h = h;
        const auto texel = static_cast<std::size_t>(t.BytesPerPixel);
        const auto pitch = static_cast<std::size_t>(t.Width) * texel;
        const auto* pixels = static_cast<const std::byte*>(static_cast<const void*>(t.Pixels));
        const auto* first = pixels + y * pitch + x * texel;
        const auto* end = pixels + pitch * static_cast<std::size_t>(t.Height);
        for (auto& part : net::box::ui_texture_parts(tex, {first, end}, pitch))
            streamer_->send_ui([&](net::box::Header hd) { return net::box::encode_ui_texture(hd, part); });
    };
    const auto whole_texture = [&](const ImTextureData& t) {
        send_texture(t, net::box::UiTextureOp::Create, 0, 0, static_cast<std::uint32_t>(t.Width),
                     static_cast<std::uint32_t>(t.Height));
    };
    if (whole) {
        for (const ImTextureData* t : ImGui::GetPlatformIO().Textures)
            if (t->Status == ImTextureStatus_OK && t->Pixels) whole_texture(*t);
    } else {
        for (const UiTextureChange& c : ui_texture_changes_) {
            if (c.op == net::box::UiTextureOp::Destroy) {
                net::box::UiTexture tex;
                tex.id = static_cast<std::uint32_t>(c.id);
                tex.op = net::box::UiTextureOp::Destroy;
                streamer_->send_ui([&](net::box::Header h) { return net::box::encode_ui_texture(h, tex); });
                continue;
            }
            const auto& t = *static_cast<const ImTextureData*>(c.texture);
            if (!t.Pixels) continue;
            if (c.op == net::box::UiTextureOp::Create) whole_texture(t);
            else
                for (const auto& r : c.rects) send_texture(t, net::box::UiTextureOp::Update, r[0], r[1], r[2], r[3]);
        }
    }
    // Then the frame: a change from the one the display holds when that is the last sent, else whole.
    const std::uint64_t base = !whole && ui_have_ != 0 && ui_have_ == ui_encoder_->last() ? ui_have_ : 0;
    net::box::UiFrame frame = ui_encoder_->encode(*data, ++ui_number_, base);
    if (frame.draw.size() + 64 * 1024 > net::box::kMaxMessage) {
        log::warn("box: a UI frame of {} bytes is too large to send", frame.draw.size());
        forget_display_ui();
        return;
    }
    frame.keyboard = ui_keyboard_;
    frame.cursor = cursor_attachment();
    streamer_->send_ui([&](net::box::Header h) { return net::box::encode_ui_frame(h, frame); });
}

std::optional<net::box::UiCursor> BoxLogin::cursor_attachment() {
    // What its windows put on the cursor that the display does not know (an item or money it knows: its copy's
    // cursor), named for the display to draw at its mouse (hs.CursorAttachment there): a hot button's face, else a
    // book spell's icon and name.
    if (!ui_host_.in_game || !conn_) return std::nullopt;
    using I = net::box::UiCursorIcon;
    if (const auto& b = ui_host_.cursor_button) {
        const HotButtonInfo info =
            hot_button_info(ui_host_, *b, ui_host_.button_label ? ui_host_.button_label(*b) : b->label);
        net::box::UiCursor c;
        c.kind = net::box::UiCursorKind::HotButton;
        c.icon = info.icon_kind == 1 ? I::Gem : info.icon_kind == 2 ? I::Item : I::None;
        c.icon_number = info.icon_number;
        c.label = info.label;
        return c;
    }
    if (const auto& slot = ui_host_.cursor_spell; slot && *slot >= 0 && *slot < game::kSpellBookSize) {
        const std::uint32_t id = conn_->spell_state().book[static_cast<std::size_t>(*slot)];
        const game::SpellData* spell = id == game::kNoSpell ? nullptr : conn_->spell_table().get(id);
        if (!spell) return std::nullopt;
        return net::box::UiCursor{net::box::UiCursorKind::BookSpell, I::Spell,
                                  static_cast<std::uint32_t>(spell->spell_icon), spell->name};
    }
    return std::nullopt;
}

BoxUi BoxLogin::box_ui(const net::box::UiSetup& u) {
    BoxUi b;
    b.pack_id = u.pack_id;
    b.pack_dir = path_from_utf8(u.pack_dir);
    for (const auto& d : u.base_dirs) b.base_dirs.push_back(path_from_utf8(d));
    b.base_ids = u.base_ids;
    b.game_art = u.game_art;
    b.trusted = u.trusted;
    b.settings_file = path_from_utf8(u.settings_file);
    b.data_root = path_from_utf8(u.data_root);
    b.fonts.font_size = u.font_size;
    b.fonts.scale = u.scale;
    b.fonts.font_path = path_from_utf8(u.font_path);
    b.fonts.face = path_from_utf8(u.face);
    b.fonts.face_bold = path_from_utf8(u.face_bold);
    b.fonts.bundled_fonts_dir = path_from_utf8(u.bundled_fonts_dir);
    for (const auto& f : u.chat_faces)
        b.fonts.chat_faces.push_back({f.family, path_from_utf8(f.regular), path_from_utf8(f.bold)});
    b.fonts.plate_face = path_from_utf8(u.plate_face);
    b.fonts.plate_face_bold = path_from_utf8(u.plate_face_bold);
    b.fonts.plate_size = u.plate_size;
    b.fonts.plate_bold = u.plate_bold;
    b.fonts.min_text_points = u.min_text_points;
    b.fonts.text_scale = u.text_scale;
    b.width = u.width;
    b.height = u.height;
    return b;
}

const ImDrawData* BoxLogin::ui_draw_data() const {
    if (!imgui_ || ui_frames_ == 0) return nullptr;
    const BoxImGui scope(imgui_);
    const ImDrawData* d = ImGui::GetDrawData();
    return d && d->Valid ? d : nullptr;
}

void BoxLogin::stream_request(std::span<const std::byte> bytes) {
    console_stats_.received(bytes);
    const auto m = net::box::parse_box_message(bytes);
    if (!m || !streamer_) return;
    const net::box::Watch was = streamer_->watch();
    if (m->header.kind == net::box::Kind::Resync) {
        log::info("box: the display asks for a resync (after {})", m->header.sequence);
        // A copy asked for is a copy kept: its stream follows the catch-up.
        if (was == net::box::Watch::None) streamer_->set_watch(net::box::Watch::Copy);
        resync_pending_ = true;
    } else if (m->header.kind == net::box::Kind::Watch) {
        // The display repeats its watch (net::box::DisplayLink::kWatchRepeat): each is answered with the own state,
        // which keeps its list of boxes current and is the first thing a display that has just come hears.
        streamer_->resend_own();
        if (m->watch == was) return;
        log::info("box: the display's watch {} (was {})", static_cast<int>(m->watch), static_cast<int>(was));
        streamer_->set_watch(m->watch);
        if (m->watch != net::box::Watch::Attached) {
            body_.release_display(); // (a detach: the body is the box's again)
            forget_display_ui();     // (an attach again starts whole)
            if (imgui_) {
                // The display's keys and buttons held on the box's windows let go, its mouse gone.
                const BoxImGui scope(imgui_);
                release_box_input();
            }
        }
        // From no copy to one: it is built from the catch-up, sent without waiting for the display to ask.
        if (was == net::box::Watch::None) resync_pending_ = true;
    } else if (m->header.kind == net::box::Kind::UiSetup && m->ui_setup) {
        // The display's UI (attach, or a change): the windows made with it; everything goes whole again.
        set_ui(box_ui(*m->ui_setup));
        forget_display_ui();
    } else if (m->header.kind == net::box::Kind::UiFrameRequest && m->ui_request) {
        // A frame of the box's windows, attached: built at the next pass, a change from the one the display holds.
        if (!attached()) return;
        if (m->ui_request->have == 0) forget_display_ui();
        else ui_have_ = m->ui_request->have;
        request_ui_frame();
    } else if (m->header.kind == net::box::Kind::DisplayOptions) {
        // The display's options its windows read (app/box_options.h): attached only.
        if (!attached()) return;
        display_options_.take(m->display_options);
        // The connection's own switches among them (emu_stacking, cast_put_down ...): this box's connection plays by
        // them too, as the window's does once its Options window sets one (app/connection_settings.h).
        for (const auto& o : m->display_options)
            if (o.value) (void)take_connection_option(body_.config(), conn_.get(), o.name, *o.value);
        core::ui_revision::bump(core::ui_revision::Source::Ui);
    } else if (m->header.kind == net::box::Kind::UiInput) {
        // The display's mouse and keys on the box's windows (step 4), for the next frame: attached only.
        if (!attached() || !lua_ui_ || !imgui_) return;
        const BoxImGui scope(imgui_);
        if (const std::size_t left_out = apply_box_input(m->ui_input))
            log::debug("box: {} of the display's input events were not ImGui's", left_out);
    } else if (m->header.kind == net::box::Kind::Command && m->command) {
        run_display_command(m->header, *m->command);
    } else if (m->header.kind == net::box::Kind::Motion && m->motion) {
        // The display moving the body (4d): attached, in this zone, each once and in order (its own count).
        if (m->header.sequence <= last_motion_ || !attached() || !conn_ ||
            m->header.zone_generation != zone_generation())
            return;
        last_motion_ = m->header.sequence;
        body_.apply_motion(*conn_, *m->motion, std::chrono::steady_clock::now());
    }
}

bool BoxLogin::launcher_command(std::string_view command) {
    if (command == "quit") {
        quit();
        return true;
    }
    if (command == "camp") {
        run_management_command({net::box::CommandKind::Camp, {}});
        return true;
    }
    if (command.starts_with("enter ") && command.size() > 6) {
        run_management_command({net::box::CommandKind::EnterCharacter, std::string(command.substr(6))});
        return true;
    }
    return false; // ("focus" raises a window: a box has none)
}

void BoxLogin::run_management_command(const net::box::Command& c) {
    using S = net::ConnectionState;
    const S state = conn_ ? conn_->state() : S::Disconnected;
    switch (c.kind) {
    case net::box::CommandKind::Quit:
        log::info("box: the display asks it to quit");
        quit();
        break;
    case net::box::CommandKind::Camp:
        log::info("box: the display asks it to camp to character select");
        next_character_.clear();
        if (state == S::InZone) conn_->camp_command(""); // (character select's kind)
        break;
    case net::box::CommandKind::EnterCharacter:
        if (c.text.empty() || quitting_) break;
        log::info("box: the display asks it to enter {}", c.text);
        if (state == S::CharacterSelect) {
            character_ = c.text;
            note_.clear();
            enter_sent_ = false; // (entered at the next update)
        } else if (state == S::InZone || state == S::Camping) {
            if (state == S::InZone && iequals(c.text, conn_->character_name())) break; // (played already)
            next_character_ = c.text;
            if (state == S::InZone) conn_->camp_command("");
        }
        break;
    case net::box::CommandKind::Line:
    case net::box::CommandKind::Key:
    case net::box::CommandKind::Target:
    case net::box::CommandKind::HotButton:
    case net::box::CommandKind::ChatMenu:
    case net::box::CommandKind::ChatLink:
    case net::box::CommandKind::UiCall:
    case net::box::CommandKind::WorldClick:
        break; // (gameplay commands: run_display_command's)
    }
}

void BoxLogin::run_display_command(const net::box::Header& h, const net::box::Command& c) {
    // A repeat (the link resends nothing today, but a command must never run twice) or one older than the last.
    if (h.sequence <= last_command_) return;
    last_command_ = h.sequence;
    // Management commands (4b): attached or not, in any zone.
    if (net::box::management_command(c.kind)) {
        run_management_command(c);
        return;
    }
    // Gameplay commands go to the attached box only (docs/research/headless-boxes.md "Commands"), and only in the
    // zone they were typed in: a line typed against the last zone's spawns may name what is gone.
    if (!attached()) {
        log::info("box: a command from the display dropped: not attached");
        return;
    }
    if (!conn_ || h.zone_generation != zone_generation()) {
        log::info("box: a command from the display dropped: typed in another zone");
        return;
    }
    switch (c.kind) {
    case net::box::CommandKind::Line:
        // Every line typed on the display comes here. One of the display's own (its camera, its settings, its
        // /debug_ and /perf hooks: app/box_view_input.h box_line_home) goes back to it; the rest runs as the window
        // runs a typed line (its submit_chat): the plugins' and scripts' commands first (the hooks), then the game's.
        // What it says comes back as the box's chat lines (3c).
        if (box_line_home(c.text, conn_->player_is_gm(), &conn_->strings()) == BoxLineHome::Display) {
            if (!send_display_request({net::box::DisplayRequestKind::RunLine, 0, c.text}))
                log::info("box: a line of the display's not sent back to it: {}", c.text);
            break;
        }
        conn_->send_command(c.text);
        break;
    case net::box::CommandKind::Key:
        // Duck, the body's (step 4d): as the window's key_command, with the box's own jump check and room.
        if (c.values[0] == static_cast<int>(game::KeyCommand::DUCK)) {
            body_.duck(*conn_);
            break;
        }
        // Escape: the top window closed, as the window's key_command leaves it to the UI pack when no window of its own
        // took it (UiHost::close_top_window, for the next UI frame).
        if (c.values[0] == static_cast<int>(game::KeyCommand::CLOSE_TOP_WINDOW)) {
            ui_host_.close_top_window = true;
            break;
        }
        // A hot bar's page turned (its hot bars are the box's windows): bar (command - HOTPAGE1_1) / 10's page.
        if (const int page_key = c.values[0] - static_cast<int>(game::KeyCommand::HOTPAGE1_1);
            page_key >= 0 && page_key < game::kHotBars * game::kHotPages) {
            body_.actions().set_hot_bar_page(page_key / game::kHotPages, page_key % game::kHotPages);
            break;
        }
        // A key for one of the box's windows (app/box_view_input.h box_window_key): on its own windows, which the
        // display draws.
        if (box_window_key(c.values[0])) {
            if (!ui_api_ || !lua_ui_ || !window_key_command(*ui_api_, c.values[0]))
                log::info("box: a window key from the display dropped: {} (no windows of the display's)", c.values[0]);
            break;
        }
        // A key the box runs as a window does (app/character_keys.h); any other is not the box's to run.
        if (!character_key_command(*conn_, body_.actions(), c.values[0]))
            log::info("box: a key from the display dropped: {} is not a character key", c.values[0]);
        break;
    case net::box::CommandKind::Target: {
        // The spawn a target cycle key picked on the display, from its view; gone meanwhile, nothing.
        const auto id = static_cast<std::uint32_t>(c.values[0]);
        if (conn_->world().spawns.count(id)) conn_->set_target(id);
        else log::info("box: a target from the display dropped: no spawn {} here", id);
        break;
    }
    case net::box::CommandKind::HotButton: {
        // The button the display pressed, as a window's key or click (CHotButtonWnd::DoHotButton: a social runs here,
        // its lines and pauses the box's). Page -1: the box's own page and button (its hot bars are its windows, drawn
        // on the display); else the bar's page as the display showed it, with the button as it was there.
        const int bar = c.values[0], page = c.values[1], button = c.values[2];
        if (bar < 0 || bar >= game::kHotBars || page < -1 || page >= game::kHotPages || button < 0 ||
            button >= game::kHotButtons)
            break;
        if (page >= 0) {
            // The button as the display showed it, kept first (one made there is new to this store; the same one
            // changes and saves nothing).
            body_.actions().set_hot_button_spec(bar, page, button, c.text);
            body_.actions().set_hot_bar_page(bar, page);
        }
        body_.actions().hot_button(*conn_, body_.character(), body_.ability_view(*conn_), bar, button);
        break;
    }
    case net::box::CommandKind::ChatMenu:
        // A chat tab's menu, opened here where the chat settings are (its rows change them; the box's Game Menus window
        // draws it on the display).
        if (!ui_api_ || !lua_ui_) break;
        ui_api_->open_chat_menu(c.values[0], c.text == "modern", static_cast<float>(c.values[1]),
                                static_cast<float>(c.values[2]));
        break;
    case net::box::CommandKind::UiCall: {
        // A call of the display's own windows that acts on the character (app/box_ui_call.h): run on the box's, its
        // mouse where the display's was (a menu it opens opens there; the next input moves it again).
        const auto call = decode_ui_call(c.text);
        if (!call || !box_forwarded_call(call->name, call->args)) {
            log::info("box: a call from the display dropped: not one the box runs");
            break;
        }
        if (call->name == "SetSetting") {
            // One of the character's settings set on the display (a HUD window moved): kept here, and sent back.
            if (lua_ui_) (void)lua_ui_->set_setting(call->args[0].text, call->args[1].text);
            break;
        }
        if (const auto f = face_change_of(*call)) {
            // Set Appearance's Accept on the display (its model tried the features): OP_FaceChange from here.
            conn_->set_player_features(*f);
            conn_->accept_face_change();
            break;
        }
        if (const auto colors = dye_armor_of(*call)) {
            // Body Tint's Save on the display: the dye, with this character's vials.
            if (!conn_->dye_armor(*colors)) log::info("box: the display's dye not made (no vials, or one pending)");
            break;
        }
        if (call->name == "WalkTo" || call->name == "WalkToPoint") {
            const auto& a = call->args;
            const std::string why =
                call->name == "WalkTo"
                    ? (ui_host_.walk_to ? ui_host_.walk_to(static_cast<std::uint32_t>(a[0].number)) : "no walking")
                    : (ui_host_.walk_to_point ? ui_host_.walk_to_point(glm::vec3(static_cast<float>(a[0].number),
                                                                                 static_cast<float>(a[1].number),
                                                                                 static_cast<float>(a[2].number)))
                                              : "no walking");
            if (!why.empty()) log::info("box: the display's walk: {}", why);
            break;
        }
        if (!lua_ui_ || !imgui_) break;
        const BoxImGui scope(imgui_);
        ImGui::GetIO().MousePos = ImVec2(static_cast<float>(c.values[0]), static_cast<float>(c.values[1]));
        (void)run_ui_call(lua_ui_->state(), *call);
        break;
    }
    case net::box::CommandKind::WorldClick:
        // A left click in the display's world (4e), picked from its view.
        if (c.values[0] == net::box::kWorldClickGround) {
            // The ground with an item on the cursor (CEverQuest::LMouseUp): dropped, refused or asked first; the
            // question is the box's confirmation (its window, drawn on the display), whose yes drops it.
            if (conn_->request_drop_cursor()) drop_confirm_ = true;
        } else if (c.values[0] == net::box::kWorldClickSpawn) {
            left_click_spawn(*conn_, ui_api_.get(), static_cast<std::uint32_t>(c.values[1]), nullptr);
        } else if (c.values[0] == net::box::kWorldClickSpawnRight) {
            right_click_spawn_from_display(static_cast<std::uint32_t>(c.values[1]), c.values[2], c.text);
        } else if (c.values[0] == net::box::kWorldClickDoor || c.values[0] == net::box::kWorldClickObject) {
            // A door or ground object, as the window's click_world: what the box's cursor holds decides (a key used
            // on the door, another item dropped on the ground after asking, as the window's click).
            bool taken = false;
            if (c.values[0] == net::box::kWorldClickObject) {
                taken = left_click_object(*conn_, static_cast<std::uint32_t>(c.values[1]));
            } else if (body_.objects() && c.values[1] >= 0 && c.values[1] <= 255) {
                taken = left_click_door(*conn_, *body_.objects(), body_.character(),
                                        static_cast<std::uint8_t>(c.values[1]),
                                        c.values[2] == 1 ? world_click_point(c.text) : std::nullopt);
            }
            if (!taken && conn_->inventory().cursor() && conn_->request_drop_cursor()) drop_confirm_ = true;
        }
        break;
    case net::box::CommandKind::ChatLink:
        // A chat link that asks the server (an item's, an achievement's): the answer shows in the box's windows.
        if (ui_api_) ui_api_->chat_link(c.values[0], c.text);
        break;
    case net::box::CommandKind::Quit:
    case net::box::CommandKind::Camp:
    case net::box::CommandKind::EnterCharacter:
        break; // (run_management_command's, above)
    }
}

void BoxLogin::set_stream_sink(std::function<void(std::vector<std::byte>)> send,
                               std::optional<net::box::Epoch> epoch) {
    if (!send) {
        streamer_.reset();
        return;
    }
    BoxStreamer::Options o;
    // The epoch: this run's, so a display tells a restarted box's stream from the last one's.
    o.epoch = epoch.value_or(net::box::new_epoch());
    // (each message counted for the console's status line, app/box_console_stats.h)
    o.send = [this, send = std::move(send)](std::vector<std::byte> bytes) {
        console_stats_.sent(bytes);
        send(std::move(bytes));
    };
    streamer_ = std::make_unique<BoxStreamer>(std::move(o));
}

void BoxLogin::request_foreground() {
    if (!streamer_ || !display_present_) {
        if (!std::exchange(no_display_said_, true)) log::info("box: /foreground: no display runs to attach to this box");
        return;
    }
    no_display_said_ = false;
    log::info("box: /foreground: asking the display to attach");
    streamer_->request_attach();
}

void BoxLogin::display_changed() {
    if (!streamer_) return;
    streamer_->set_watch(net::box::Watch::None);
    resync_pending_ = false;
    last_command_ = 0; // (another display counts its commands from 1)
    last_motion_ = 0;
    body_.release_display();
    forget_display_ui();
}

BoxLogin::PossessionsKey BoxLogin::possessions_key() const {
    PossessionsKey k;
    if (!conn_) return k;
    const net::box::Possessions coins = possession_coins();
    k.conn = conn_.get();
    k.revision = conn_->inventory().revision();
    k.carried = coins.carried;
    k.cursor = coins.cursor;
    k.bank = coins.bank;
    k.shared_platinum = coins.shared_platinum;
    return k;
}

net::box::Possessions BoxLogin::possession_coins() const {
    net::box::Possessions p;
    if (!conn_) return p;
    const net::Coins& c = conn_->coins();
    p.carried = {c.platinum, c.gold, c.silver, c.copper};
    const auto& cursor = conn_->cursor_coins(); // by wire coin type, 0 copper .. 3 platinum
    p.cursor = {cursor[3], cursor[2], cursor[1], cursor[0]};
    const game::BankCoins& bank = conn_->bank_coins();
    p.bank = {bank.platinum, bank.gold, bank.silver, bank.copper};
    p.shared_platinum = bank.shared_platinum;
    return p;
}

net::box::Possessions BoxLogin::possessions() const {
    net::box::Possessions p = possession_coins();
    if (!conn_) return p;
    std::vector<net::Item> items;
    items.reserve(conn_->inventory().items().size());
    for (const auto& [key, item] : conn_->inventory().items()) items.push_back(item);
    p.inventory = net::encode_char_inventory(items).data;
    return p;
}

net::box::OwnState BoxLogin::own_state() const {
    net::box::OwnState o;
    if (!conn_) return o;
    o.character = conn_->character_name();
    // What the step last gave the connection (set_player_motion: the feet raised by the model's floor offset), so the
    // copy's player stands where the box's connection has it.
    const glm::vec3& at = conn_->player_position();
    o.x = at.x;
    o.y = at.y;
    o.z = at.z;
    o.heading = conn_->player_heading();
    const glm::vec3& v = conn_->player_velocity();
    o.velocity_x = v.x;
    o.velocity_y = v.y;
    o.velocity_z = v.z;
    o.moving = conn_->player_moving();
    o.target = conn_->world().target_id;
    const auto& st = conn_->player_status();
    o.stand_state = st.stand_state;
    o.owner_status = st.owner_status;
    o.dead = st.dead;
    o.auto_attack = conn_->auto_attack();
    o.auto_fire = conn_->auto_fire();
    o.running = conn_->running();
    o.hp = st.hp;
    o.max_hp = st.max_hp;
    o.hp_items = conn_->own_hp_items().cur;
    o.max_hp_items = conn_->own_hp_items().max;
    o.mana = st.mana;
    o.max_mana = st.max_mana;
    o.endurance = st.endurance;
    o.max_endurance = st.max_endurance;
    // The cast and the spell timers CastSpell keeps (4c): the display's cast bar and gems.
    const auto& spells = conn_->spell_state();
    o.cast_spell = spells.casting.spell;
    o.cast_slot = spells.casting.slot;
    o.cast_target = spells.casting.target;
    o.cast_time = spells.casting.cast_time;
    o.cast_eta_ms = spells.casting.eta_ms;
    for (std::size_t g = 0; g < o.gem_ready.size(); ++g) o.gem_ready[g] = spells.gems[g].ready;
    o.recovery_ready = spells.recovery_ready;
    // A zone change is the box's too: from the request (a zone line, a gate) until its body stands in the next zone,
    // the display does not take the body, or it went on from where it was in the last zone and put the box there.
    o.box_moves = body_.box_moves(*conn_) || conn_->zone_change_pending() || !body_.ready() || !conn_->in_zone();
    o.body_resets = body_.body_resets();
    const PlayerStep& step = body_.step();
    o.speed_run = step.last_speed_run;
    o.speed_heading = step.last_speed_heading;
    o.feet_wet = step.feet_wet;
    o.body_wet = step.body_wet;
    o.colliding_type = static_cast<std::uint8_t>(std::clamp(step.colliding_type, 0, 255));
    return o;
}

void BoxLogin::update_ui_host() {
    // The parts of ClientApp::update_ui_host a box has: the connection, the session's state, the character and the
    // hot buttons, the zone and where the body stands. The rest (the screens before the world, the previews, the
    // browser, the camera's) stays at UiHost's "none".
    UiHost& h = ui_host_;
    h.conn = conn_.get();
    const bool connected = conn_ && conn_->state() != net::ConnectionState::Disconnected;
    h.in_game = connected && conn_->state() == net::ConnectionState::InZone && body_.ready();
    const bool at_select = connected && conn_->state() == net::ConnectionState::CharacterSelect;
    h.ui_ready = h.in_game || at_select;
    h.game_state = h.in_game ? 5 : at_select ? 1 : 0;
    h.scripts = automation_ ? &automation_->scripts() : nullptr;
    h.registry = automation_ ? &automation_->registry() : nullptr;
    h.character = body_.character();
    h.hot_buttons = &body_.actions().hot_buttons();
    h.actions = &body_.actions();
    h.chat = &chat_view_; // (no lines: there for the chat windows' settings, the Chat Window Manager's)
    h.drop_confirm = &drop_confirm_; // (a ground click from the display asks first: WorldClick)
    if (ui_setup_) h.trusted_ui = ui_setup_->trusted; // (the display's pack: one Hailstone ships, or not)
    h.plugin_ui = automation_ ? &automation_->plugin_ui() : nullptr; // (its plugins' menu entries and windows)
    h.air = body_.step().movement.air_supply(); // (the breath gauge: the body's, as the window's movement's)
    h.max_air = body_.step().movement.max_air_supply();
    h.zone_short_name = conn_ ? conn_->world().zone_short_name : std::string();
    h.zone_long_name = conn_ ? conn_->zone_display_name() : std::string();
    h.heading = game::yaw_to_heading(body_.step().yaw);
    h.feet_valid = h.in_game;
    for (int i = 0; i < 3; ++i) h.feet[i] = body_.step().feet[i];
    // The items the server sent to show (a link clicked in a box window, an item preview), as the window's ItemUi
    // takes them each frame.
    if (conn_) {
        while (auto item = conn_->take_item_display()) ui::show_item_info(item_windows_, std::move(*item));
        while (auto item = conn_->take_item_refresh()) ui::refresh_item_info(item_windows_, *item);
    }
    if (!h.inspect_item) set_ui_host_hooks();
}

void BoxLogin::set_ui_host_hooks() {
    // What the box's windows call on the client, as ClientApp::update_ui_host sets them for a window's, against the
    // box's own connection, hot buttons and navigator (docs/research/headless-boxes.md "Which windows are the box's").
    // Left unset (the window's own, or not a box's): the screens before the world, the previews, the browser, the
    // camera, the options and the chat view (the display's), the spell book's open state (its key is refused while a
    // box is shown), the drop confirmation (a drop on the ground is the display's world click).
    UiHost& h = ui_host_;
    // DoHotButton's reach outside the actions code (game/hot_button_press.h), as the window's (ClientApp::
    // update_ui_host): an item button's click (use_item: it did nothing on a box, its socials alone worked), the
    // windows a button opens, the keys it runs, the pet's buttons, the AA window, a gem's right click and the Lua
    // socials. Not CDisplay::ToggleView: the camera is the display's.
    {
        HotButtonHooks hooks;
        auto screen = [](game::HotButtonWindow w) {
            return w == game::HotButtonWindow::Options ? "OptionsWindow"
                   : w == game::HotButtonWindow::Inventory ? "InventoryWindow" : "SpellBookWnd";
        };
        hooks.window_active = [this, screen](game::HotButtonWindow w) { return ui_api_ && ui_api_->shown(screen(w)); };
        hooks.window_show = [this, screen](game::HotButtonWindow w, bool show) {
            if (ui_api_) ui_api_->show(screen(w), show);
        };
        hooks.execute_cmd = [this](std::uint32_t command) {
            // As a key from the display: one of the box's windows, else a character key; a view key is the display's.
            const int key = static_cast<int>(command);
            if (box_window_key(key)) {
                if (ui_api_) (void)window_key_command(*ui_api_, key);
            } else if (conn_ && !character_key_command(*conn_, body_.actions(), key)) {
                log::info("box: a hot button's key {} is not the box's to run", key);
            }
        };
        hooks.pet_button = [this](int button) {
            return ui_api_ && ui_api_->click_child("PetInfoWindow", "Pet" + std::to_string(button) + "_Button");
        };
        hooks.use_item = [this](std::int32_t slot, std::int32_t bag) {
            if (ui_api_)
                ui_api_->right_click_item(
                    net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(bag)));
        };
        hooks.open_social_editor = [this](std::int32_t social) {
            if (ui_host_.open_social_editor) ui_host_.open_social_editor(social);
        };
        hooks.show_aa_ability = [this](std::int32_t group) {
            if (ui_api_) ui_api_->activate_window("AAWindow", group);
        };
        hooks.spell_gem_right_click = [this](std::int32_t gem) {
            if (ui_api_) ui_api_->click_gem(gem, true);
        };
        hooks.press_lua_social = [this](std::int32_t social, int bar, int button) {
            if (!automation_) return;
            const game::Social& s = body_.actions().hot_buttons().social(social);
            mq::ButtonPress p;
            p.social = social;
            p.name = s.name;
            p.lua = s.lua;
            p.bar = bar;
            p.button = button; // (no keys held: a box has none of its own)
            automation_->scripts().press_button(p);
        };
        hooks.stop_lua_social = [this](std::int32_t social) {
            return automation_ && automation_->scripts().stop_button(social);
        };
        hooks.edit_lua_social = [this](std::int32_t social) { ui_host_.lua_social_edit = social; };
        hooks.forget_lua_social = [this](std::int32_t social) {
            if (automation_) automation_->scripts().forget_button(social);
        };
        body_.actions().set_hooks(std::move(hooks));
    }
    h.game = &game_;
    // The item displays (a right button held on an item, Alt + left click: inspect_held), the box's own as the
    // window's ItemUi keeps them; the display draws them from the box's frames (box_also_window).
    h.inspect_item = [this](const net::Item& item) { ui::show_item_info(item_windows_, item); };
    h.item_displays = &item_windows_.info;
    h.item_display_ids = &item_windows_.info_ids;
    h.close_item_display = [this](int index) {
        if (index < 0 || index >= static_cast<int>(item_windows_.info.size())) return;
        item_windows_.info.erase(item_windows_.info.begin() + index);
        item_windows_.info_ids.erase(item_windows_.info_ids.begin() + index);
    };
    h.click_link = [this](const game::ItemLink& link) {
        if (conn_) conn_->request_item(link); // (the reply is shown above)
    };
    h.preview_item = [this](std::uint32_t item_id) {
        if (conn_) conn_->preview_item_id(item_id);
    };
    // The hot buttons: the box's own (the Actions window, the Hotbar Manager).
    h.press_hot_button = [this](int bar, int button, bool mouse) {
        if (conn_) body_.actions().hot_button(*conn_, body_.character(), body_.ability_view(*conn_), bar, button, mouse);
    };
    h.hot_button_menu = [this](int bar, int button) {
        if (conn_) body_.actions().hot_button_right_click(*conn_, bar, button);
    };
    h.hot_button_label = [this](int bar, int button) {
        if (!conn_) return std::string();
        return body_.actions().button_label(*conn_, body_.actions().hot_buttons().current(bar, button));
    };
    h.set_hot_button = [this](int bar, int button, const game::HotButton& b) {
        body_.actions().set_hot_button(bar, button, b);
    };
    h.button_label = [this](const game::HotButton& b) { return conn_ ? body_.actions().button_label(*conn_, b) : b.label; };
    h.run_button = [this](const game::HotButton& b) {
        if (conn_) body_.actions().run_button(*conn_, body_.character(), body_.ability_view(*conn_), b);
    };
    h.skill_name = [this](std::uint32_t skill) {
        if (!conn_) return std::string();
        game::HotButton b;
        b.type = game::HotButtonType::Skill;
        b.slot = static_cast<std::int32_t>(skill);
        return body_.actions().button_label(*conn_, b);
    };
    h.target_in_melee_range = [this] {
        const auto* ch = body_.character();
        return conn_ && ch && body_.actions().target_in_melee_range(*conn_, *ch, body_.ability_view(*conn_));
    };
    h.autoskill_held = [this] { return automation_ && automation_->autoskill_held(); };
    h.plugin_caps = [this](std::string_view name) { return automation_ ? automation_->plugin_caps(name) : 0u; };
    // A line a box window submits (a social's, a script window's): run here, as a line the display sends (4a).
    h.submit_chat = [this](const std::string& line) {
        if (conn_) conn_->send_command(line);
    };
    // The EQ menu's and the windows' key commands: a box window's key on its windows, a character's as its key.
    h.run_command = [this](int command) {
        // A key of the display's (its windows' toggles, the map's, a camera's: the EQ menu's Map or Options row):
        // asked of the display it draws for.
        if (box_view_command(command) && !box_window_key(command)) {
            if (ui_host_.display_key) ui_host_.display_key(command);
            return;
        }
        if (command == static_cast<int>(game::KeyCommand::CLOSE_TOP_WINDOW)) { // (as the display's Escape: below)
            ui_host_.close_top_window = true;
            return;
        }
        if (ui_api_ && window_key_command(*ui_api_, command)) return;
        if (conn_) (void)character_key_command(*conn_, body_.actions(), command);
    };
    // The display's few windows (app/box_windows.h kDisplayScreens): counted as drawn, so the box's menus offer them
    // (the EQ menu's Map, Options, Box Set rows), and shown there, asked of the display, as its keys are.
    h.display_presents = [this](std::string_view screen) { return ui_setup_.has_value() && display_screen(screen); };
    h.display_show = [this](std::string_view screen) {
        send_display_request({net::box::DisplayRequestKind::ShowWindow, 0, std::string(screen)});
    };
    h.display_key = [this](int command) {
        send_display_request({net::box::DisplayRequestKind::Key, command, {}});
    };
    // Its own Lua UI's settings (the Hotbar Manager's, the chat settings'), as the window's are its Lua UI's.
    h.layout_setting = [this](std::string_view key) { return lua_ui_ ? lua_ui_->setting(key) : std::string(); };
    h.set_layout_setting = [this](std::string_view key, std::string_view value) {
        if (lua_ui_) (void)lua_ui_->set_setting(key, value);
    };
    // The spell book: CSpellBookWnd's rules are the connection's (game/spell_book.h: opening may be refused, it sits
    // the player down, standing, moving or zoning close it), as the window's SpellUi applies them.
    h.spell_book_open = [this] { return conn_ && conn_->spell_book_open(); };
    h.toggle_spell_book = [this] {
        if (!conn_) return;
        if (conn_->spell_book_open()) conn_->close_spell_book();
        else conn_->open_spell_book();
    };
    // The options its windows read and set (app/box_options.h): the character's from its own connection, as the
    // window's ClientApp::option_value answers them; the machine's the display's, as it last sent them.
    const auto send = [this](const net::box::DisplayRequest& r) { return send_display_request(r); };
    h.find_option = [this](std::string_view o) -> std::optional<int> {
        if (o.starts_with("speech_")) return std::nullopt;
        if (auto id = game::find_client_option(o))
            return conn_ ? std::optional<int>(conn_->client_options().get(*id)) : std::nullopt;
        if (o == "pet_window_popup") return ui_api_ ? ui_api_->window_setting("PetInfoWindow", "popup") : std::nullopt;
        if (conn_)
            if (auto v = conn_->character_setting(o)) return v;
        return display_options_.value(o);
    };
    h.get_option = [this](std::string_view o) {
        return ui_host_.find_option ? ui_host_.find_option(o).value_or(0) : 0;
    };
    h.set_option = [this, send](std::string_view o, int v) {
        if (auto id = game::find_client_option(o)) {
            if (conn_) conn_->change_client_option(*id, v);
            return;
        }
        if (conn_ && conn_->set_character_setting(o, v)) return;
        if (o == "pet_window_popup") {
            if (ui_api_) ui_api_->set_window_setting("PetInfoWindow", "popup", v);
            return;
        }
        display_options_.set(o, v, send);
    };
    h.option_choices = [this](std::string_view o) { return display_options_.choices(o); };
    // The Individual Sounds' test, the chat windows' fonts: the display's speakers and chat.
    h.play_sound_test = [this](std::string_view o) {
        return send_display_request({net::box::DisplayRequestKind::SoundTest, 0, std::string(o)});
    };
    h.chat_font_faces = [this](const std::vector<std::string>& families) {
        std::string text;
        for (const std::string& f : families) text += f + '\n';
        send_display_request({net::box::DisplayRequestKind::ChatFaces, 0, std::move(text)});
    };
    // A walk a window asks for (a task's, the map's or the find window's), the box's navigator's.
    h.walk_to = [this](std::uint32_t id) -> std::string {
        if (!nav_ || !conn_) return "walking is not available";
        return nav_->go_to_spawn_guarded(id, 10.0f,
                                         find_walk_eligibility([this] { return conn_.get(); }, *conn_, id));
    };
    h.walk_to_point = [this](const glm::vec3& world) -> std::string {
        if (!nav_) return "walking is not available";
        return nav_->go_to_point(world, 4.0f, "the spot on the map", false, true);
    };
}

void BoxLogin::update_login() {
    login_->update();
    switch (login_->state()) {
    case net::LoginState::LoggedIn:
        if (!play_sent_ && login_->servers_serial() == 0) login_->request_server_list();
        break;
    case net::LoginState::ServerList: {
        if (play_sent_) break;
        const auto pick = auto_play_world(login_->servers(), setup_.world, setup_.saved_world, setup_.last_world,
                                          true);
        if (pick.wait) break;
        if (!pick.world) {
            finish(1, "The world " + (setup_.world.empty() ? setup_.saved_world : setup_.world) +
                          " is missing or ambiguous on the login server's list.");
            break;
        }
        play_sent_ = true;
        login_->request_play(pick.world->id);
        break;
    }
    case net::LoginState::KickOffered:
        // A window asks the player whether to remove the account's character still in the world (302, or 114 for
        // an offline trader). A box has no one to ask, and was started to play this account: it answers yes, and the
        // login plays again once the character is gone (a box crashed and left link dead is the usual case).
        log::info("box: {} Removing it.", net::login_error_text(login_->play_result().error_id));
        login_->answer_kick(true);
        break;
    case net::LoginState::PlayAccepted: {
        auto ticket = *login_->ticket();
        // A world other than the one named is never entered by a box login's character (as the window).
        const std::string& wanted_name = setup_.world.empty() ? setup_.saved_world : setup_.world;
        if (!wanted_name.empty()) {
            const auto* wanted = !setup_.world.empty() ? launcher_world(login_->servers(), setup_.world)
                                                       : saved_character_world(login_->servers(), setup_.saved_world);
            if (!wanted || wanted->id != ticket.server_id) character_.clear();
        }
        world_name_ = ticket.server_name;
        login_->close();
        login_.reset();
        if (setup_.adjust_ticket) setup_.adjust_ticket(ticket);
        start_connection(ticket);
        break;
    }
    case net::LoginState::Failed:
        finish(1, login_->error());
        break;
    default:
        break;
    }
}

void BoxLogin::start_connection(const net::WorldTicket& ticket) {
    if (conn_) {
        // A camp to character select (as the window's camp_finished): what was built over the last connection goes
        // with it. Found live: entering again after a camp crashed in the stock windows' frame, which still held the
        // last session's state.
        generation_base_ = zone_generation() + 1; // (the stream's generations go on rising)
        body_.actions().save_character(); // (the next character's hot buttons load at its zone-in)
        body_.reset(); // its hooks and its player (which reads the connection's spell table)
        ui_host_.drop_session_dialogs();
        ui_host_.character = nullptr;
        ui_host_.conn = nullptr;
        save_ui_layout(); // (the windows shown and their places, before they go)
        if (ui_api_) {
            // The stock windows' state is a session's (the window reloads its UI at character select): made anew.
            const BoxImGui scope(imgui_);
            ui_api_ = std::make_unique<UiApi>(ui_host_);
        }
        layout_for_.clear(); // (the new windows take the character's layout at the next zone-in, the same one too)
        zone_announced_ = false;
        log_named_ = false; // (another character may be entered: its own file)
    }
    conn_ = std::make_unique<net::GameConnection>(game_, setup_.options);
    catchup_.clear(); // a new connection: nothing of the last one's
    possessions_key_.reset();
    enter_sent_ = false;
    // As the window's (ClientApp::apply_connection_settings): hailstone.ini's switches, with those the display has
    // told it since this run started (take_connection_option).
    apply_connection_settings(body_.config(), *conn_);
    // The client's own commands (the window's ClientApp::client_command): the windows' here (app/window_commands.h),
    // the display's asked of the display it draws for.
    conn_->set_client_commands([this](std::string_view h, const std::string& args) { return client_command(h, args); });
    conn_->set_app_commands([this](std::string_view h, const std::string& args) { return app_command(h, args); });
    conn_->set_visible_chat_text([] { return chat_visible_text(); }); // (/report: the box's chat windows' lines)
    conn_->start(ticket);
}

void BoxLogin::update_connection() {
    // The game clock's steps due now, on the connection's clock too (as the window: its once-a-frame timers run
    // once per step).
    const auto now = std::chrono::steady_clock::now();
    const auto steps = clock_.advance(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now - started_).count()));
    {
        const std::int64_t conn_now = net::GameConnection::now_ms();
        const auto real_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - started_).count();
        std::vector<std::int64_t> at;
        for (const auto& st : steps)
            at.push_back(conn_now - std::max<std::int64_t>(0, real_ms - static_cast<std::int64_t>(st.ms)));
        conn_->set_game_steps(std::move(at));
    }
    conn_->update();
    // /exit or /quit (quit() above, a line from the display or a script): the connection closed, as a window closes
    // it (ClientApp's connection_frontend), once the update has sent the position history.
    if (exit_pending_ || conn_->take_quit_request() != net::GameConnection::QuitRequest::None) {
        log::info("box: exiting");
        exit_pending_ = false;
        conn_->disconnect();
        finish(0, {});
        return;
    }
    // The chat goes to the stream (its ring, and the display while attached: step 3c); the plugins' hooks had it as
    // it was made. Without a stream it is let go so it does not pile up.
    while (auto c = conn_->poll_chat()) {
        // The lines worth a glance in the console too (box.console_chat): tells, yells, the camp's countdown ...
        if (setup_.console && setup_.console_chat.shows(*c)) setup_.console(box_console_line(*c));
        // The UI host's view keeps the last lines, routed by the box's chat windows, for /report (chat_visible_text),
        // as the window's view has them: those its /filter names hide left out.
        if (!(automation_ &&
              automation_->chat_text_filters().hides_game_line(c->text, c->from_code, c->unfiltered, !c->group.empty()))) {
            if (c->group.empty())
                chat_view_.add(chat_channel(c->kind), c->text, c->rgb, c->color, c->peer, c->from_code,
                               game::chat_channel_of_message(static_cast<std::int32_t>(c->color), c->string_id),
                               c->presentation);
            else
                chat_view_.add_chat_group(c->text, c->group, c->from_code);
        }
        if (streamer_) streamer_->chat(std::move(*c));
    }
    body_.update(*conn_, steps,
                 std::chrono::duration<double>(started_.time_since_epoch()).count());
    using S = net::ConnectionState;
    switch (conn_->state()) {
    case S::CharacterSelect:
        if (quitting_) {
            finish(0, {});
            break;
        }
        if (!enter_sent_ && !character_.empty()) {
            enter_sent_ = true;
            const auto& chars = conn_->characters();
            const bool here = std::any_of(chars.begin(), chars.end(), [&](const auto& c) { return c.name == character_; });
            if (here) conn_->enter_world(character_);
            else note_ = character_ + " is not on this account.";
        }
        break;
    case S::Disconnected:
        if (const auto kind = conn_->camped_out(); kind && *kind == 0 && !quitting_) {
            // Camped to character select (a Camp or EnterCharacter from the display, or /camp typed): a new
            // connection on the same ticket, as the window's camp_finished. It stays there unless a character waits
            // to be entered; the one it played is not entered again by itself.
            log::info("box: camped out: back to character select{}",
                      next_character_.empty() ? std::string() : ", to enter " + next_character_);
            character_ = std::exchange(next_character_, {});
            const net::WorldTicket ticket = conn_->ticket();
            start_connection(ticket);
        } else if (conn_->camped_out()) {
            finish(0, {});
        } else {
            finish(quitting_ ? 0 : 3, conn_->error());
        }
        break;
    default:
        break;
    }
}

BoxStatus BoxLogin::status() const {
    BoxStatus s;
    s.beat = box_now_seconds();
    s.character = conn_ && !conn_->character_name().empty() ? conn_->character_name() : character_;
    s.note = note_;
    if (done_) {
        s.state = BoxWindowState::AtLogin;
        return s;
    }
    if (login_) {
        switch (login_->state()) {
        case net::LoginState::ServerList:
        case net::LoginState::RequestingPlay:
        case net::LoginState::KickOffered:
        case net::LoginState::Kicking:
        case net::LoginState::PlayAccepted:
            s.state = BoxWindowState::ServerSelect;
            break;
        default:
            s.state = BoxWindowState::LoggingIn;
            break;
        }
        return s;
    }
    if (!conn_) {
        s.state = BoxWindowState::LoggingIn;
        return s;
    }
    using S = net::ConnectionState;
    switch (conn_->state()) {
    case S::CharacterSelect:
    case S::Creating:
        // its character still to be entered: loading as far as the launcher's queue is concerned (as a window)
        // (a character not on the account stops here, with the reason in the note)
        s.state = !character_.empty() && note_.empty() ? BoxWindowState::Entering : BoxWindowState::CharacterSelect;
        break;
    case S::InZone:
        s.state = BoxWindowState::InWorld;
        break;
    case S::Camping:
        s.state = BoxWindowState::Camping;
        break;
    case S::Disconnected:
        s.state = BoxWindowState::AtLogin;
        if (s.note.empty()) s.note = conn_->error();
        break;
    default:
        s.state = BoxWindowState::Entering;
        break;
    }
    return s;
}

namespace {

// --server: a saved server by id (its servers/<id> folder), else by its whole name, any case (as the window's).
const ServerProfile* named_profile(const std::vector<ServerProfile>& profiles, std::string_view id_or_name) {
    if (const ServerProfile* p = find_profile(profiles, id_or_name)) return p;
    for (const auto& p : profiles)
        if (iequals(p.name, id_or_name)) return &p;
    return nullptr;
}

// What the box connection needs that the window sets for its own (ClientApp::start_game), minus the audio, the UI
// and the windows: the character's files under the saved server's folder, and the server's client files.
net::ConnectionOptions box_connection_options(const ServerProfile& profile, const GameDir& game,
                                              const Config& config) {
    net::ConnectionOptions copts;
    copts.profile_id = profile.id;
    copts.bank_snapshot_file = true;
    copts.server_files_dir = profile_dir(profile.id);
    copts.server_files_asset_folder = [&game](std::string_view name) { return game.find_below_overlay(name); };
    copts.server_files_hash_cache = platform::cache_dir() / "asset_folder_hashes.txt";
    auto mb = [&](std::string_view key, std::uint64_t fallback) {
        const int v = config.get_int(key, 0);
        return v > 0 ? static_cast<std::uint64_t>(v) << 20 : fallback;
    };
    copts.server_files_limits.max_file = mb("assets.server_files_max_file_mb", copts.server_files_limits.max_file);
    copts.server_files_limits.max_total = mb("assets.server_files_max_total_mb", copts.server_files_limits.max_total);
    return copts;
}

} // namespace

int run_box(const BoxOptions& options) {
    if (std::string problem = platform::data_dir_problem(); !problem.empty()) {
        log::error("{}", problem);
        return 1;
    }
    if (!log::open_run_log(platform::logs_dir(), "box"))
        log::warn("could not create a log file in {}", path_utf8(platform::logs_dir()));
    core::profile::log_start();
    platform::install_crash_handler(platform::logs_dir());

    Config config;
    config.load(default_config_path());
    std::string game_dir = options.game_dir, classic_dir = options.classic_dir;
    if (game_dir.empty()) {
        // As the viewers: the asset folder the client's picker saved.
        game_dir = config.get_string("assets.path");
        if (classic_dir.empty()) classic_dir = config.get_string("assets.classic", "");
    }
    std::error_code ec;
    if (game_dir.empty() || !std::filesystem::is_directory(game_dir, ec)) {
        log::error("box: no asset folder (--game-dir, EQ_GAME_DIR, or one chosen in the client).");
        return 1;
    }
    const GameDir game = open_game_dir(game_dir, classic_dir);

    const auto profiles = list_profiles();
    const ServerProfile* profile = named_profile(profiles, options.server);
    if (!profile) {
        log::error("box: no saved server {}.", options.server);
        return 1;
    }
    const SavedAccount* account = find_account(*profile, options.account);
    if (!account) {
        log::error("box: no saved account {} on {}.", options.account, profile->name);
        return 1;
    }

    BoxLogin::Setup setup;
    setup.host = profile->host;
    setup.port = static_cast<std::uint16_t>(profile->port);
    setup.username = account->username;
    if (auto pw = platform::system_credentials().load(platform::credential_server(profile->host, profile->port),
                                                      account->username))
        setup.password = std::move(*pw);
    if (setup.password.empty()) {
        log::error("box: no saved password for {} on {} in the system keyring.", account->username, profile->name);
        return 1;
    }
    setup.world = options.world;
    setup.saved_world = account->world;
    setup.last_world = config.get_string("login.last_world." + profile->id);
    setup.character = box_login_character(account->character, options.character, options.no_enter);
    setup.options = box_connection_options(*profile, game, config);
    setup.config_path = default_config_path();
    setup.profile_id = profile->id;
    setup.profile_name = profile->name;
    setup.console_chat = box_console_chat(config.get_string("box.console_chat", kBoxConsoleChatDefault));
    setup.console = [](const std::string& line) { log::console_line(line); };
    for (const auto& word : setup.console_chat.unknown)
        log::warn("box: box.console_chat: \"{}\" is not a chat channel (tell, group, raid, guild, shout, system, say, "
                  "auction, ooc, emote, combat, spell, other, scripts or none)", word);

    // The account's box files (core/box_status.h): its lock for as long as the box runs, its status when it
    // changes, its commands taken every half second, all off the loop's thread but the lock.
    const auto box_dir = box_status_dir(profile->id);
    std::filesystem::create_directories(box_dir, ec);
    platform::HeldLock lock;
    if (std::string error; !lock.take(box_lock_file(box_dir, account->username), error)) {
        log::error("box: {} is already played here ({}).", account->username, error);
        return 1;
    }

    log::info("box: {} on {}, {}", account->username, profile->name,
              setup.character.empty() ? std::string("stopping at character select") : "entering " + setup.character);
    BoxLogin box(game, std::move(setup));
    // The stream link to the display (app/box_stream_link.h): its port and epoch go in the status file, and the
    // display's port is read from display.stream with the commands. Without it the box plays on unseen.
    std::string link_error;
    auto link = BoxStreamLink::open(box, link_error);
    if (!link) log::warn("box: no stream link to the display: {}", link_error);
    box.start();

    const int fps = box_fps(config);
    const auto tick = std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) / fps;
    const auto moving_tick = std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(1)) / kBoxMovingFps;
    log::info("box: {} passes a second at the least", fps);

    // The console's last two rows: the link's and the game's traffic, once a second (app/box_console_stats.h); off with
    // box.console_stats = false, and where stdout is no console (a file, a pipe).
    const bool console_stats = config.get_bool("box.console_stats", true);
    std::optional<platform::ConsoleSize> status_size;
    bool status_told = false; // (whether the line is shown, said once in the log)

    BoxStatus written;
    written.state = BoxWindowState::Starting;
    std::future<std::optional<std::string>> command;
    std::future<std::optional<std::uint16_t>> display;
    auto command_at = Clock::now();
    auto next = Clock::now();
    bool status_written = false;
    while (!box.done()) {
        const auto pass_start = std::chrono::steady_clock::now();
        if (link) link->update();
        box.update();
        box.console_stats().pass(std::chrono::steady_clock::now() - pass_start);
        if (console_stats) {
            BoxConsoleStats::Now state;
            state.linked = link && link->display().has_value();
            state.attached = box.attached();
            state.ui_frames = box.ui_frames();
            if (box.connection()) state.zone = box.connection()->zone_session_stats();
            if (auto lines = box.console_stats().lines(std::chrono::steady_clock::now(), state)) {
                status_size = platform::console_size();
                if (status_size) log::console_status(*lines, status_size->columns, status_size->rows);
                if (!std::exchange(status_told, true)) {
                    if (status_size)
                        log::info("box: the console's status lines on ({}x{})", status_size->columns, status_size->rows);
                    else
                        log::info("box: no console status lines (the output is no console, or it takes no VT)");
                }
            }
        }
        BoxStatus s = box.status();
        if (link) {
            s.stream_port = link->port();
            s.epoch = net::box::epoch_hex(link->epoch());
            s.build = build_version();
            if (box.connection()) s.world = box.connection()->ticket().server_name;
        }
        if (!status_written || s.state != written.state || s.character != written.character || s.note != written.note ||
            s.world != written.world) {
            const bool first = !status_written;
            status_written = true;
            save_box_status_later(box_dir, account->username, s);
            // The console (and the run's log) says what the launcher's panel shows from the status file.
            log::info("box: {}{}{}", box_state_name(s.state), s.character.empty() ? "" : " as " + s.character,
                      s.note.empty() ? "" : ": " + s.note);
            // The console's title names the character, so a row of box consoles tells them apart.
            if (first || s.character != written.character)
                platform::set_console_title(s.character.empty() ? "Hailstone box: " + account->username
                                                                : s.character + " - Hailstone box");
            written = s;
        }
        if (command.valid() && command.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (auto cmd = command.get()) {
                log::info("box: the launcher asks: {}", *cmd);
                box.launcher_command(*cmd);
            }
        }
        if (display.valid() && display.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            link->set_display(display.get());
        const auto now = Clock::now();
        if (!command.valid() && now >= command_at) {
            command_at = now + kBoxCommandPoll;
            command = core::file_writer().read(
                [box_dir, username = account->username] { return take_box_command(box_dir, username); });
            if (link && !display.valid())
                display = core::file_writer().read([box_dir] { return read_display_stream(box_dir); });
        }
        // The next pass: at the tick, at the next command look, or once a packet or message is queued.
        next += box.body().moving() ? std::min(tick, moving_tick) : tick;
        if (next < now) next = now;
        const auto deadline = command.valid() ? next : std::min(next, command_at);
        if (box.wake().wait_until(deadline)) next = Clock::now(); // (a woken pass restarts the tick)
    }
    if (status_size) log::console_status({}, status_size->columns, status_size->rows); // (the console as it was)
    if (const BoxStatus s = box.status(); !s.note.empty()) log::info("box: ended: {}", s.note);
    if (command.valid()) command.wait();
    if (display.valid()) display.wait();
    link.reset(); // (before the box)
    remove_box_status_later(box_dir, account->username);
    core::file_writer().flush();
    return box.exit_code();
}

} // namespace hailstone::app
