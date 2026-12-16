#pragma once

// --crowd N (the zone viewer): N NPCs in front of the camera, drawn through the client's own spawn path
// (render::ActorRenderer fed from a game::WorldState), to measure what a busy zone costs the client. Here, without a
// GPU: where they stand, which race each is, which way it faces and what it does, the same for the same N on every
// run. The viewer (main.cpp) puts them on the zone's floor and dresses them.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/vec2.hpp>

#include "game/world_state.h"

namespace hailstone::app {

inline constexpr int kMaxCrowd = 1000;
// Units between two NPCs' places, in a row and from row to row: wider than a human-sized model, so none overlap.
inline constexpr float kCrowdSpacing = 4.0f;
// Units from the camera to the first row: the nearest NPCs stand in full view, not across the lens.
inline constexpr float kCrowdFirstRow = 12.0f;
// The rows widen with their distance to fill this many degrees of the view either side of its middle.
inline constexpr float kCrowdHalfAngleDegrees = 30.0f;
// The first NPC's spawn id; the rest follow in order. The world has no player (player_id 0).
inline constexpr std::uint32_t kCrowdFirstId = 1;

// One step of the rotation the NPCs take their race and gender from. `player`: a player race, dressed in armour.
struct CrowdRace {
    std::uint16_t race = 0;
    std::uint8_t gender = 0;
    bool player = false;
};
// The fixed rotation: the player races (male and female), then some NPC races.
std::span<const CrowdRace> crowd_races();

// What an NPC does: stands idle, walks in place (its velocity set, its place held: the walk clip plays and the scene
// stays the same), or sits.
enum class CrowdPose : std::uint8_t { Stand, Walk, Sit };

struct CrowdMember {
    std::uint32_t id = 0;
    glm::vec2 place{0.0f}; // world x, y
    CrowdRace race;
    float heading = 0.0f;  // EQ heading units, 0..512
    CrowdPose pose = CrowdPose::Stand;
    std::uint8_t armor = 0; // a player race's armour material on slots 1-6 (0 cloth .. 3 plate)
    std::uint8_t face = 0;  // a player race's face
};

// `count` places in rows across the view of a camera at `camera` looking along `yaw` (radians, counterclockwise from
// +X): the first row kCrowdFirstRow ahead, each further one kCrowdSpacing behind it and wider, every place
// kCrowdSpacing from its neighbours. Each row's slots are centred on the view's middle and filled from the middle
// outward, so the last row, holding what is left, stays about centred and a bigger count starts with the same places.
std::vector<glm::vec2> crowd_places(int count, glm::vec2 camera, float yaw);
// The crowd on crowd_places: member i takes races[i % races.size()], faces the camera turned a little either way,
// and walks or sits by its index. Empty without races.
std::vector<CrowdMember> plan_crowd(int count, glm::vec2 camera, float yaw, std::span<const CrowdRace> races);
// The NPC spawn for `m`, its z `floor` (the caller adds heights.avatar_height once WorldState::set_heights and
// make_actors have run), drawn where it stands (display_valid).
game::Spawn crowd_spawn(const CrowdMember& m, float floor);

// Whether the crowd is dressed: the actor renderer prepared instances this frame, no spawn waits for its model or
// appearance, and no model lookup is pending (render::ActorRenderStats' instances, undressed and
// model_lookups.pending).
bool crowd_dressed(std::size_t instances, std::size_t undressed, std::size_t pending_lookups);

} // namespace hailstone::app
