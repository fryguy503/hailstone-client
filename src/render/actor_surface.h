#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <glm/glm.hpp>

#include "assets/model.h"
#include "core/ascii_case.h"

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

// A visual hint for modern lighting only, in slots.z bits 11..13.
// Match separate words so e.g. "chair" and "surface" stay matte.
enum class ActorMaterial : unsigned { Plain, Cloth, Leather, Metal, Skin, Fur };
inline ActorMaterial actor_material(std::string_view name) {
    // Classic body textures use CODE + part + four digits (character_dress.cpp).
    // Limit these visual presets to the bear and human sets. NPC body
    // texture numbers are not generally armour materials.
    if (name.size() == 13 && iends_with(name, ".bmp") &&
        name.substr(5, 4).find_first_not_of("0123456789") == name.npos) {
        auto part = name.substr(3, 2);
        const bool body = iequals(part, "ch") || iequals(part, "ua") || iequals(part, "fa") ||
                          iequals(part, "hn") || iequals(part, "lg") || iequals(part, "ft");
        if (istarts_with(name, "bea") && (body || iequals(part, "he"))) return ActorMaterial::Fur;
        if (istarts_with(name, "hum") || istarts_with(name, "huf")) {
            auto variation = name.substr(5, 2);
            if (body && variation == "03") return ActorMaterial::Metal;
            if (body && variation == "01") return ActorMaterial::Leather;
            if (iequals(part, "he") && variation == "00") return ActorMaterial::Skin;
        }
    }
    while (!name.empty()) {
        auto end = name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
        auto word = name.substr(0, end);
        if (iequals(word, "cloth") || iequals(word, "fabric") || iequals(word, "robe")) return ActorMaterial::Cloth;
        if (iequals(word, "leather") || iequals(word, "hide")) return ActorMaterial::Leather;
        if (iequals(word, "plate") || iequals(word, "steel") || iequals(word, "chain") || iequals(word, "metal"))
            return ActorMaterial::Metal;
        if (iequals(word, "skin") || iequals(word, "face")) return ActorMaterial::Skin;
        if (iequals(word, "hair") || iequals(word, "fur")) return ActorMaterial::Fur;
        if (end == name.npos) break;
        name.remove_prefix(end + 1);
    }
    return ActorMaterial::Plain;
}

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

// ActorPush::material.w: bit 0 the part takes the view's fog range (shaders/actor_view.glsl), bit 1 an armour piece
// (assets::Material::armor; shaders/actor.frag's Armor Minimum Brightness).
constexpr std::uint32_t kActorPartFog = 1;
constexpr std::uint32_t kActorPartArmor = 2;
inline float actor_part_flags(bool fog, bool armor) {
    return static_cast<float>((fog ? kActorPartFog : 0u) | (armor ? kActorPartArmor : 0u));
}

// Armor Minimum Brightness's gain (display.armor_min_brightness; shaders/actor.frag armor_brightness_gain, line for
// line): how many times the light on armour grows for `shown`, its blurred colour times its light, to reach `level` in
// luminance. 1 when it already does; at most kArmorBrightnessMaxGain, so a nearly black piece is not blown up.
constexpr float kArmorBrightnessMaxGain = 32.0f;
constexpr int kMaxArmorMinBrightness = 50; // display.armor_min_brightness, percent
inline float armor_brightness_gain(const glm::vec3& shown, float level) {
    const float luminance = glm::dot(shown, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    return glm::clamp(level / glm::max(luminance, 1e-4f), 1.0f, kArmorBrightnessMaxGain);
}

// Dye Boost (display.dye_boost, Hailstone's own; the modern look): an armour tint `argb` (0xAARRGGBB, high byte 0 =
// none) darker than `percent` % of mid grey (128) in luminance is scaled up to it, its hue kept: the original's
// darkest dyes read nearly black under the modern lighting's darker places. At most 4 times, and no channel past
// 255. 0 leaves every tint as it is.
inline std::uint32_t boosted_dye(std::uint32_t argb, int percent) {
    if (percent <= 0 || (argb >> 24) == 0) return argb;
    const float r = static_cast<float>((argb >> 16) & 0xffu), g = static_cast<float>((argb >> 8) & 0xffu),
                b = static_cast<float>(argb & 0xffu);
    const float luminance = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    const float target = 1.28f * static_cast<float>(std::min(percent, 100));
    const float brightest = std::max({r, g, b});
    if (!(luminance > 0.0f) || luminance >= target) return argb;
    const float scale = std::min({target / luminance, 4.0f, 255.0f / brightest});
    const auto channel = [scale](float c) {
        return static_cast<std::uint32_t>(std::clamp(std::lround(c * scale), 0L, 255L));
    };
    return (argb & 0xff000000u) | channel(r) << 16 | channel(g) << 8 | channel(b);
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
