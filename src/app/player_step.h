#pragma once

// The player's body and the rules each game step runs on it, shared by the window (ClientApp::update_player) and a
// box (app/box_app.h), which steps the same body with nothing drawn (docs/research/headless-boxes.md, step 1a-2).
// Moved here from ClientApp in stages: the body's state, /nav's frame and steering, fitting the body to the spawn,
// the zone-in placement, the step's report to the connection with its zone lines, and DoTeleport / DoTeleportB.
// What only a window has (the camera, sounds, the renderer's animations, the isometric view) stays in ClientApp.

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <random>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "app/actions_ui.h"
#include "app/navigator.h"
#include "app/player_movement.h"
#include "app/vehicle_hulls.h"
#include "game/doors.h"
#include "game/follow.h"
#include "game/mechanics/switches.h"
#include "game/mounts.h"
#include "game/npc_collision.h"
#include "game/zone_lines.h"
#include "game/zoning.h"

namespace hailstone::assets { class ZoneRegions; }
namespace hailstone::game { class CollisionMesh; struct Spawn; }
namespace hailstone::net { class GameConnection; }
namespace hailstone { class GameDir; }

namespace hailstone::app {

class PlayerStep;
class WorldObjects;

// game::MountQueries answered from the player's body: do_stand's room test (CanIFitHere at the player's position,
// then the room under the ceiling it found) and SPA 113's ceiling and floor. The mount point is a model's bone: a
// box has no models and answers yes, as the window does before its renderer is up; the window overrides it.
class BodyMountAnswers : public game::MountQueries {
public:
    PlayerStep* step = nullptr;
    const net::GameConnection* conn = nullptr;
    // The zone's MoveWorld for the room test, made for the call (null inside: no collision yet).
    std::function<void(const std::function<void(const MoveWorld*)>&)> with_world;
    std::function<std::uint32_t()> now_ms; // the movement's clock (as a step's now_ms)

    bool mount_point(const game::Spawn&, const game::Spawn&) override { return true; }
    bool can_i_fit_here() override;
    double room_above() override { return room; }
    bool ceiling_and_floor(float& ceiling, float& floor) override;
    double room = 1e30; // the room do_stand's CanIFitHere left (+0x11b4 - +0x1070)
};

class PlayerStep {
public:
    // The body. ClientApp names these as its own members (movement_, feet_, yaw_ ...), references to these.
    PlayerMovement movement;
    glm::vec3 feet{0.0f};
    float yaw = 0.0f, pitch = 0.0f;
    float floor_offset = 0.0f;             // AvatarHeight: the spawn's z is the feet plus this
    game::ZoneLineTrigger zone_line;
    // report() on the copy of a headless box the display moves (step 4d): the motion alone, no underworld recovery or
    // zone lines (the box runs those when it reports the same motion).
    bool motion_only = false;
    glm::vec3 last_velocity{0.0f};         // the last step's SpeedX/Y/Z (hide checks)
    float last_speed_run = 0.0f;           // the last step's SpeedRun (+0x7c, /follow's bands)
    std::uint8_t body_wet = 0, head_wet = 0; // the last step's BodyWet (+0xa2) and HeadWet
    // ... its turn (SpeedHeading +0x8c), the region at its feet and CollidingType (+0x24): with the above, what the
    // walk animation reads (a headless box sends them to its display, step 4d).
    float last_speed_heading = 0.0f;
    std::uint8_t feet_wet = 0;
    std::int32_t colliding_type = 0;
    // /follow's last steps (for the log, and the autorun bit an enhanced follow owns).
    bool follow_detour = false;          // the last step went round by the mesh
    bool follow_assist_strafed = false;  // this step's strafe was the mesh help's, not the player's
    bool follow_move = false, follow_run = false;
    bool enhanced_follow_motion = false; // only this controller owns the generated autorun bit
    std::uint32_t follow_logged = 0;
    // The spawn the controls drive while riding (the mount), 0 on foot; and the NPCs near enough to be walls.
    std::uint32_t riding_id = 0;
    std::chrono::steady_clock::time_point riding_logged{};
    std::vector<game::NpcBody> npc_bodies;
    // The switches the body touches (game/mechanics/touching_switch.h) and the doors that carry it (lifts).
    std::uint32_t touch_time = 0;                   // PlayerClient +0x3d8
    std::optional<std::uint8_t> last_damage_switch; // 0xe6418c
    std::minstd_rand touch_rng{std::random_device{}()};
    std::array<game::mechanics::SwitchSpawn, 1> rider_spawns{};
    game::DoorRiders door_riders;
    // The boats near the player (app/vehicle_hulls.h), and where a zone-in onto a boat holds the body until the
    // boat's hull is there.
    VehicleHulls vehicles;
    std::optional<glm::vec3> boat_hold;

    // The zone-in (CreatePlayerActor): the body placed at the player's spawn, moved into the world's regions as the
    // original's in-world test does, else to the zone's safe point. False when the player has no spawn yet.
    bool enter_zone(const net::GameConnection& conn, const assets::ZoneRegions* regions);

    // What /nav steers by this step (app/navigator.h): last step's place, water and breath.
    Navigator::Frame nav_frame(const net::GameConnection& conn, double now, bool player_input) const;
    // /nav's steering for this step into the keys and the heading. True when it set the look pitch (the window's
    // wheel camera then drops its pitch offset).
    bool apply_nav(net::GameConnection& conn, Navigator& nav, const Navigator::Frame& frame, MovementKeys& keys);

    // /follow for this step (ProcessControls' FollowPlayerAI, game/follow.h; with the mesh's help where `nav` is given
    // and its follow assist is on): the heading, autorun and the run mode, and the strafe and swim keys the help
    // presses. `nav_frame` is this step's. The enhanced follow profile in force is returned for the follow-off check
    // after the movement update.
    struct FollowResult {
        bool pitch_set = false; // it set the look pitch (the window's wheel camera drops its offset)
        std::optional<game::FollowProfile> enhanced_profile;
    };
    FollowResult follow(net::GameConnection& conn, Navigator* nav, const game::CollisionMesh* collision,
                        const assets::ZoneRegions* regions, const Navigator::Frame& nav_frame, MovementKeys& keys,
                        bool player_moved, bool player_autorun_pressed, float dt_step, double nav_now);

    // Melee (game/mechanics/melee.h), around the movement update: before it DoPassageOfTime's swing timers set the
    // ready flags the controls read; after it each attack ProcessControls asked for is DoAttack'd. Off without the
    // abilities (`actions`), a character sheet or before the zone-in; `view` is asked for only when on.
    struct Melee {
        bool on = false;
        AbilityView view;
    };
    Melee melee_before(net::GameConnection& conn, ActionsUi* actions, const game::mechanics::Character* ch,
                       bool ready, const std::function<AbilityView()>& view);
    void melee_after(net::GameConnection& conn, ActionsUi& actions, const game::mechanics::Character* ch,
                     const Melee& melee, const PlayerMovement::Frame& frame);
    // The view the abilities read for a body on foot: the spawn's point, heading, velocity, and the line of sight
    // from the eyes to the target over the zone's collision (a box's; the window has its own, mounts included).
    AbilityView ability_view(const net::GameConnection& conn, const game::CollisionMesh* collision) const;

    // Riding (game/mounts.h): the connection asks `answers` about mounting; the body follows the controlled spawn
    // (the mount while riding, whose physics go out under the rider's id).
    void update_riding(net::GameConnection& conn, game::MountQueries& answers);
    // Hailstone: live NPCs are walls to the player (game/npc_collision.h), never floors or ceilings, unless the
    // server's rules turn it off. `shown`: whether the player sees the spawn (the window: it is drawn).
    void update_npc_bodies(const net::GameConnection& conn,
                           const std::function<bool(std::uint32_t id, const game::Spawn& s)>& shown);

    // The movement touched switch `id` (TouchingSwitch: a trap's damage, a touch-activated door or portal used);
    // false when the movement is to keep the touch (as the original's return). `objects` gives the door's reach.
    bool touching_switch(net::GameConnection& conn, const GameDir& game, const WorldObjects* objects, std::uint8_t id);
    // The body as the doors' next ProcessSwitches frame's rider (net/game_connection: update_doors): a lift carries
    // it, a door swinging into it pushes it. The connection keeps `objects` until the next call: whoever frees them
    // first gives the connection no riders (GameConnection::set_door_riders(nullptr)).
    void set_door_riders(net::GameConnection& conn, const WorldObjects* objects);

    // Boats (game/boats.h). At the helm of a small boat (OP_ControlBoat, steer_boat) the movement keys sail it and
    // the body stands still on its deck: true when at the helm. Before the movement update.
    bool steer_at_helm(net::GameConnection& conn, const MovementKeys& keys, float dt_step,
                       const assets::ZoneRegions* regions, const ZoneMoveWorld& world);
    // After it, with `feet` holding the step's place: a zone-in onto a boat holds the body where it was put
    // (`feet_before`) for up to 5 s while the boat near it has no hull yet, instead of dropping it through the deck
    // into the sea; and swimming forward against a boat whose deck is at most 30 above the feet puts it on the deck.
    void hold_on_boat(const net::GameConnection& conn, float since_zone_in, const glm::vec3& feet_before);
    void climb_aboard(const net::GameConnection& conn, const PlayerMovement::Frame& frame, const MovementKeys& keys,
                      const ZoneMoveWorld& world);

    // AvatarHeight, the sweep radius and the race follow the controlled spawn (a size change, an illusion, a mount).
    void fit_body(const game::Spawn& controlled);

    // After the movement update: the step's result goes to the connection (the environment, what the body stands
    // on, the switch it touches, the position report), then underworld recovery and the zone lines (CheckRegionChange
    // -> DoTeleport). `feet` must hold the step's final place first (the window may hold it on a boat's deck).
    // `controlled` says another body is driven (a mount ridden, an Eye): its motion goes out under the rider's id.
    void report(net::GameConnection& conn, const PlayerMovement::Frame& frame, const assets::ZoneRegions* regions,
                const game::CollisionMesh* collision, bool controlled);

    // DoTeleportB on the player (game/zoning.h): within the zone the body is moved here and nothing is sent; to
    // another zone, MoveToZone. `zone_line_position` is where a zone line was crossed (its position goes to the
    // server). The window's own wrapper handles an Eye's body.
    bool teleport_b(net::GameConnection& conn, const game::CollisionMesh* collision, const game::TeleportBArgs& a,
                    const char* what, std::optional<glm::vec3> zone_line_position = std::nullopt);
    // DoTeleport for the zone line whose region text is `text`.
    void region_teleport(net::GameConnection& conn, const game::CollisionMesh* collision, const std::string& text);
};

} // namespace hailstone::app
