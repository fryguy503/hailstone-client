#pragma once

// The vehicle spawns near the player (PlayerClient_IsVehicleRace: ships, boats, launches) as collision, for the floor
// test (CollsnCallbackForFloor's Vehicle) and the walls: each one's triangles in its own frame (x along its heading),
// placed at its pose each step (game/boats.h), which WorldState::smooth_vehicles has already moved. Shared by the
// window and a box (app/player_step.h); only where the triangles come from differs. The window takes them from the
// model it drew, a few times a second, so a model's own animation is in its collision; a box has no renderer and
// takes them once from the model at rest (rest_pose_hull).

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "app/zone_move_world.h"
#include "game/boats.h"

namespace hailstone::assets { class CharacterLibrary; }
namespace hailstone::game { struct Spawn; struct HeightTables; }
namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

struct VehicleHull {
    const void* model = nullptr; // the model they came from (the window: a drawn model; an illusion takes them again)
    std::vector<glm::vec3> triangles; // in the vehicle's frame, 3 vertices each
    glm::vec3 center{0.0f};
    float radius = 0.0f;
    std::vector<glm::vec3> probes; // the helm's (game::hull_probes)
    std::chrono::steady_clock::time_point taken{};
    // The take and pose its placed entry was last placed with: the same again reuses it as it is.
    std::chrono::steady_clock::time_point placed_taken{};
    game::BoatPose placed_pose{};

    // New triangles: their bounds, radius and the helm's probes with them.
    void set_triangles(std::vector<glm::vec3> t, std::chrono::steady_clock::time_point now);
};

class VehicleHulls {
public:
    // A vehicle within reach of the player: `take` gives its hull new triangles when it has some to give (it may
    // leave the hull as it is).
    using Take = std::function<void(std::uint32_t id, const game::Spawn& s, VehicleHull& hull)>;
    // Each step: the vehicles within reach placed at their poses (placed). A hull whose take and pose have not
    // changed is the last step's, and the others reuse its storage, so a boat at the dock costs no allocation and no
    // transform per step.
    void update(const net::GameConnection& conn, const glm::vec3& feet, const Take& take);
    void clear();

    std::unordered_map<std::uint32_t, VehicleHull> hulls;
    std::vector<ZoneMoveWorld::Vehicle> placed;
    std::vector<ZoneMoveWorld::Vehicle> spare; // the last step's placed, their storage reused
};

// A vehicle's triangles in its own frame from its model at rest: the race's model (as the renderer chooses it, without
// an extension's or a swapped look), its undressed mesh skinned in its rest pose, at the spawn's model scale and the
// model's height offset, as the renderer's instance matrix places it. Nullopt without a model or triangles.
std::optional<std::vector<glm::vec3>> rest_pose_hull(const assets::CharacterLibrary& library,
                                                     const game::HeightTables* tables, const game::Spawn& s);

} // namespace hailstone::app
