#pragma once

#include <optional>

#include "net/directed_motion_packets.h"

namespace hailstone::game {

struct FlingMotion {
    static constexpr float kCollisionTimeMs = 12000.0f;
    glm::vec3 velocity{0.0f}; // world units per 50 ms
    float remaining_ms = kCollisionTimeMs;
    bool collision = true;
    bool no_fall_damage = false;
};

// Compute a reachable launch and use the descending crossing of the requested height.
std::optional<FlingMotion> fling_launch(const net::SpawnArc& request, const glm::vec3& start);

// Use the same ballistic step for local and remote bodies.
glm::vec3 step_fling(FlingMotion& motion, float elapsed_ms);

} // namespace hailstone::game
