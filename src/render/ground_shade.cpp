#include "render/ground_shade.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include <glm/common.hpp>
#include <glm/exponential.hpp>

#include "game/spell_book.h"
#include "game/world_state.h"
#include "net/zone_packets.h"
#include "render/actor_renderer.h"
#include "render/corpse_pose.h"

namespace hailstone::render {

// The shade's reach and heights: the shaders' own.
namespace ground_shade_maths {
using glm::clamp;
using glm::inversesqrt;
using glm::max;
using glm::min;
using glm::smoothstep;
#include "../../shaders/ground_shade.glsl"
} // namespace ground_shade_maths

namespace {

// Bodies lower than this cast none: no model, or one without geometry.
constexpr float kLeastHeight = 0.5f;
// Very large models: the shade is held to this.
constexpr float kMostHeight = 30.0f;
constexpr float kMostRadius = 8.0f;
// The height while sitting and crouching, against standing.
constexpr float kSittingHeight = 0.6f;
constexpr float kCrouchingHeight = 0.7f;
// A character faded further than this casts none.
constexpr float kLeastAlpha = 0.5f;

} // namespace

void ground_shade_instances(const GroundShadeCamera& camera, std::span<const GroundShade> shades,
                            std::vector<GroundShadeInstance>& out) {
    out.clear();
    for (const GroundShade& s : shades) {
        const glm::vec3 feet = glm::vec3(camera.view * glm::vec4(s.feet, 1.0f));
        const float distance = glm::length(feet);
        const float near_share =
            1.0f - ground_shade_maths::smoothstep(kGroundShadeFadeStart, kGroundShadeFadeEnd, distance);
        if (near_share <= 0.0f || s.height < kLeastHeight) continue;
        // The box round the shade, in the world.
        const float reach =
            ground_shade_maths::kGroundShadeReachRadii * ground_shade_maths::ground_shade_radius(s.radius, s.height);
        glm::vec2 lo(1.0f), hi(-1.0f);
        int in_front = 0;
        bool behind = false;
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 corner = s.feet + glm::vec3((i & 1) ? reach : -reach, (i & 2) ? reach : -reach,
                                                        (i & 4) ? ground_shade_maths::kGroundShadeNoneAbove
                                                                : -ground_shade_maths::kGroundShadeNoneBelow);
            const glm::vec3 p = glm::vec3(camera.view * glm::vec4(corner, 1.0f));
            const float w = -p.z;
            if (w < camera.near_plane) {
                behind = true;
                continue;
            }
            const glm::vec2 clip(p.x / (camera.tan_half_x * w), p.y / (camera.tan_half_y * w));
            lo = in_front ? glm::min(lo, clip) : clip;
            hi = in_front ? glm::max(hi, clip) : clip;
            ++in_front;
        }
        if (in_front == 0) continue;
        if (behind) { // the box crosses the eye's plane: its corners bound nothing
            lo = glm::vec2(-1.0f);
            hi = glm::vec2(1.0f);
        }
        lo = glm::max(lo, glm::vec2(-1.0f));
        hi = glm::min(hi, glm::vec2(1.0f));
        if (lo.x >= hi.x || lo.y >= hi.y) continue;
        out.push_back({glm::vec4(lo, hi), glm::vec4(feet, s.radius),
                       glm::vec4(s.height, kGroundShadeStrength * near_share, 0.0f, 0.0f)});
    }
    const auto nearer = [](const GroundShadeInstance& a, const GroundShadeInstance& b) {
        return glm::dot(glm::vec3(a.feet), glm::vec3(a.feet)) < glm::dot(glm::vec3(b.feet), glm::vec3(b.feet));
    };
    const std::size_t keep = std::min(out.size(), kGroundShadeMost);
    std::partial_sort(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(keep), out.end(), nearer);
    out.resize(keep);
}

GroundShade ground_shade_of(const glm::vec3& feet, const glm::vec3& bounds_min, const glm::vec3& bounds_max,
                            float scale, float posture) {
    const glm::vec3 size = (bounds_max - bounds_min) * scale;
    // The narrower horizontal side: a rest pose with its arms out is still a body as wide as it is deep.
    return {feet, std::min(0.5f * std::min(size.x, size.y), kMostRadius), std::min(size.z * posture, kMostHeight)};
}

void spawn_ground_shades(const game::WorldState& world, const ActorRenderer& actors, std::vector<GroundShade>& out) {
    out.clear();
    for (const auto& [id, s] : world.spawns) {
        if (s.mount_id || spawn_dead(s.is_corpse, s.stand_state)) continue;
        const assets::CharacterModel* model = actors.drawn_model(id);
        if (!model || actors.drawn_alpha(id) < kLeastAlpha) continue;
        const glm::vec3 at = s.display_valid ? s.display_position : s.position;
        const float posture = s.stand_state == game::kStandSitting ? kSittingHeight
                              : s.stand_state == net::kStandCrouching   ? kCrouchingHeight
                                                                   : 1.0f;
        out.push_back(ground_shade_of(at - glm::vec3(0.0f, 0.0f, s.heights.avatar_height), model->bounds_min,
                                      model->bounds_max, s.heights.model_scale, posture));
    }
}

} // namespace hailstone::render
