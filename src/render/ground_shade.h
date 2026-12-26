#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::game { struct WorldState; }

namespace hailstone::render {

// One character's soft shade on the ground, in world units.
struct GroundShade {
    glm::vec3 feet{0.0f};
    float radius = 1.0f; // the body's, seen from above
    float height = 6.0f;
};

class ActorRenderer;

// The most shades drawn in a frame (the nearest), and the camera distance they fade out over.
inline constexpr std::size_t kGroundShadeMost = 128;
inline constexpr float kGroundShadeFadeStart = 120.0f;
inline constexpr float kGroundShadeFadeEnd = 150.0f;
// How much of its occlusion a shade takes: the whole of it, the two spheres being no darker than a body is.
inline constexpr float kGroundShadeStrength = 1.0f;

// One shade as the shaders take it (shaders/ground_shade.vert).
struct GroundShadeInstance {
    glm::vec4 rect{0.0f};  // clip x, y from (xy) to (zw)
    glm::vec4 feet{0.0f};  // view space, w the radius
    glm::vec4 shape{0.0f}; // x the height, y the strength
};

// The camera the depth was drawn with (AoView), and the view matrix (world to eye).
struct GroundShadeCamera {
    glm::mat4 view{1.0f};
    float tan_half_x = 1.0f;
    float tan_half_y = 1.0f;
    float near_plane = 1.0f;
};

// The instances to draw for `shades`, into `out` (cleared first): those in view within kGroundShadeFadeEnd, at most
// kGroundShadeMost, the nearest first.
void ground_shade_instances(const GroundShadeCamera& camera, std::span<const GroundShade> shades,
                            std::vector<GroundShadeInstance>& out);

// The shade of one character of `feet` with a model whose rest box is `bounds_min` .. `bounds_max` (model space, Z
// up) drawn at `scale`; `posture` scales the height (sitting, crouching).
GroundShade ground_shade_of(const glm::vec3& feet, const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                            float scale, float posture);

// The shades of the characters `actors` draws this frame (after animate_spawns), into `out` (cleared first): none
// for the dead and for riders (their mount has one).
void spawn_ground_shades(const game::WorldState& world, const ActorRenderer& actors, std::vector<GroundShade>& out);

} // namespace hailstone::render
