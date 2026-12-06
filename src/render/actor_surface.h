#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <glm/glm.hpp>

#include "assets/model.h"

namespace hailstone::render {

// Appended to the actor's existing SceneLighting buffer, leaving its push constants and texture descriptors intact.
// Slot zero is the plain material path. EQG armor, held models and Lava2 bodies carry these surface properties.
struct ActorSurface {
    glm::vec4 params{40.0f, 0.2f, 0.0f, 0.0f}; // shininess, gloss, environment strength, coverage UV scale
    glm::uvec4 slots{}; // native normal, environment/Lava2 normal, flags, coverage/second diffuse/banner cloth tint
    glm::vec4 slide{0.0f}; // authored colour and alpha UV velocities
    // kActorSurfaceAnimated: this frame's colour and alpha the texels are multiplied by, and the texture coordinates'
    // transform, its rows (u' = dot(uv_u.xyz, (u, v, 1)), v' likewise): an M2 batch's (assets::MaterialAnimation).
    glm::vec4 tint{1.0f};
    glm::vec4 uv_u{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 uv_v{0.0f, 1.0f, 0.0f, 0.0f};
};
static_assert(sizeof(ActorSurface) == 96);
static_assert(offsetof(ActorSurface, slots) == 16);
static_assert(offsetof(ActorSurface, slide) == 32);
static_assert(offsetof(ActorSurface, tint) == 48);

constexpr std::uint32_t kActorSurfaceSpecular = 1;
constexpr std::uint32_t kActorSurfaceReflective = 2;
constexpr std::uint32_t kActorSurfacePackedNormal = 4;
constexpr std::uint32_t kActorSurfaceGlow = 8;
constexpr std::uint32_t kActorSurfaceCoverage = 16;
constexpr std::uint32_t kActorSurfaceWaterFall = 32;
constexpr std::uint32_t kActorSurfaceLava = 64;
constexpr std::uint32_t kActorSurfaceBanner = 128;
constexpr std::uint32_t kActorSurfaceAnimated = 256; // tint and uv_u / uv_v apply
constexpr std::uint32_t kActorSurfaceAlphaAdd = 512; // added scaled by its alpha (the additive pass adds whole)
constexpr std::uint32_t kActorSurfaceLava2 = 1024;

// An animated part's record for this frame: `animation` sampled at `time_ms` into `surface`.
// An animated part's colour and alpha, and its texture coordinates' transform.
inline void set_actor_surface_look(ActorSurface& surface, const glm::vec4& color, const glm::mat3& uv) {
    surface.tint = color;
    // glm::vec2(uv * glm::vec3(u, v, 1)): its rows.
    surface.uv_u = glm::vec4(uv[0][0], uv[1][0], uv[2][0], 0.0f);
    surface.uv_v = glm::vec4(uv[0][1], uv[1][1], uv[2][1], 0.0f);
}
inline void animate_actor_surface(ActorSurface& surface, const assets::MaterialAnimation& animation,
                                  std::uint64_t time_ms) {
    glm::vec4 color(1.0f);
    glm::mat3 uv(1.0f);
    animation.sample(time_ms, color, uv);
    set_actor_surface_look(surface, color, uv);
}

// Both lava classes use the secondary diffuse slot and retain the alpha in their primary texture.
inline bool actor_lava_surface(assets::EqgShader shader) {
    return shader == assets::EqgShader::Lava || shader == assets::EqgShader::Lava2;
}
// Whether a part takes its material's MPL coverage map: the coverage map and lava's second layer share slots.w, and
// lava keeps its layer.
inline bool actor_takes_coverage(const assets::Material& m) {
    return !m.effect.coverage_map.empty() && !actor_lava_surface(m.eqg_shader);
}
// An animated part (an M2 batch) whose alpha is under this is not drawn this frame, in any pass: CM2Scene::Animate
// @0x00821A20 skips such a batch.
constexpr float kActorSurfaceUnseenAlpha = 0.0001f;
// An animated opaque part whose alpha is under this is drawn blended, in the blended pass: CM2Scene::Animate puts a
// batch below it with the transparent ones, and their passes blend an opaque material by its alpha (s_blendModes).
constexpr float kActorSurfaceFadedAlpha = 0.99999f;

// Table entries per frame in flight (48 bytes each, host-visible: 192 KiB). A drawn look with any surface takes one
// entry per part, so this holds dozens of distinct armored looks a frame; past it a look keeps plain lighting.
constexpr std::uint32_t kMaxActorSurfaces = 4096;
// camera_pos.w carries this exact integer as a float: a 12-bit surface index and independent material flags.
// Material lighting must still work when the optional armor surface table is full.
constexpr std::uint32_t kActorMaterialUnlit = kMaxActorSurfaces;
constexpr std::uint32_t kActorMaterialNoFog = kMaxActorSurfaces * 2;
inline float actor_surface_token(std::uint32_t index, bool lit, bool fog) {
    return static_cast<float>(index | (lit ? 0u : kActorMaterialUnlit) | (fog ? 0u : kActorMaterialNoFog));
}

inline bool has_actor_surface(const assets::EffectParams& effect) {
    return !effect.normal_map.empty() || !effect.coverage_map.empty() || effect.specular || effect.reflective;
}

inline ActorSurface actor_surface(const assets::EffectParams& effect, std::uint32_t normal,
                                   std::uint32_t environment) {
    const auto finite = [](float value, float fallback, float minimum, float maximum) {
        return std::clamp(std::isfinite(value) ? value : fallback, minimum, maximum);
    };
    ActorSurface surface;
    surface.params = {finite(effect.shininess, 40.0f, 1.0f, 4096.0f),
                      finite(effect.gloss, 0.2f, 0.0f, 16.0f),
                      finite(effect.env_strength, 0.0f, 0.0f, 16.0f),
                      effect.coverage_map.empty() ? 0.0f : finite(effect.coverage_scale, 1.0f, 0.0f, 65536.0f)};
    for (int i = 0; i < 4; ++i)
        surface.slide[i] = std::isfinite(effect.slide[i]) ? effect.slide[i] : 0.0f;
    surface.slots = {normal, environment,
                     (effect.specular ? kActorSurfaceSpecular : 0u) |
                         (effect.reflective && environment != 0 && surface.params.z > 0.0f ? kActorSurfaceReflective : 0u) |
                         (normal != 0 && effect.packed_normal ? kActorSurfacePackedNormal | kActorSurfaceSpecular : 0u) |
                         (normal != 0 && effect.glow ? kActorSurfaceGlow : 0u),
                     0u};
    return surface;
}

// A complete model's table fits or uses the old material path. No partial model can index beyond the frame buffer.
inline std::optional<std::uint32_t> actor_surface_range(std::size_t used, std::size_t count) {
    if (used == 0 || used >= kMaxActorSurfaces || count == 0 || count > kMaxActorSurfaces - used) return std::nullopt;
    return static_cast<std::uint32_t>(used);
}

} // namespace hailstone::render
