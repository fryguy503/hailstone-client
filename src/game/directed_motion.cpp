#include "game/directed_motion.h"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

namespace hailstone::game {

namespace {
constexpr float kFlingGravity = 160.0f;
constexpr float kTicksPerSecond = 20.0f;
}

std::optional<FlingMotion> fling_launch(const net::SpawnArc& request, const glm::vec3& start) {
    const auto delta = request.destination - start;
    const float vz = request.upward_speed * kTicksPerSecond;
    const float discriminant = vz * vz - 2.0f * kFlingGravity * delta.z;
    if (!std::isfinite(discriminant) || discriminant < 0.0f) return std::nullopt;
    const float seconds = (vz + std::sqrt(discriminant)) / kFlingGravity;
    if (!(seconds >= 0.01f && seconds <= 60.0f)) return std::nullopt;
    const glm::vec2 horizontal = glm::vec2(delta) / (seconds * kTicksPerSecond);
    if (!(glm::length(horizontal) <= 100.0f)) return std::nullopt;
    FlingMotion flight;
    flight.velocity = {horizontal.x, horizontal.y, request.upward_speed};
    flight.collision = request.collision;
    flight.no_fall_damage = request.no_fall_damage;
    if (!flight.collision) {
        flight.remaining_ms = request.travel_ms < 0 ? seconds * 1000.0f
            : static_cast<float>(request.travel_ms > 0 ? request.travel_ms : 1000);
    }
    return flight;
}

glm::vec3 step_fling(FlingMotion& motion, float elapsed_ms) {
    const float ms = std::clamp(elapsed_ms, 0.0f, std::min(motion.remaining_ms, 250.0f));
    const float seconds = ms * 0.001f;
    glm::vec3 displacement = motion.velocity * (seconds * kTicksPerSecond);
    displacement.z -= 0.5f * kFlingGravity * seconds * seconds;
    motion.velocity.z -= kFlingGravity * seconds / kTicksPerSecond;
    motion.remaining_ms -= ms;
    return displacement;
}

} // namespace hailstone::game
