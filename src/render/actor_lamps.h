#pragma once

// Character Lamp Light (display.actor_lamps; docs/graphics.md "Character lamp light"): the zone's lamps on a character
// worked out once per character instead of at every pixel where that changes little. A zone lamp several of a
// character's radii away lights it almost evenly, so per character and frame the CPU sums the lamps without a shadow
// that are far from it into the light they give each direction at the character's root: order-2 spherical harmonics
// (nine values a colour) of local_lamps' wrapped Lambert, which a pixel reads by its normal (within a few percent of a
// lamp's light; a six-direction ambient cube was three times further off). A lamp near the character stays on a
// short list the pixels still work out, faded between the two over kActorLampFadeRadii so nothing pops; a lamp with a
// shadow cube this frame always stays on the list, and the carried and other dynamic lights (the scene's lights)
// never enter the sum. The shader (shaders/actor.frag, kLampSum) reads the sum and loops over the list. Fast is the
// game's default (display.actor_lamps); Exact works every lamp out at every pixel as before.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/model.h"
#include "render/light_grid.h"

namespace hailstone::render {

struct SceneLighting;

// The setting (display.actor_lamps): Exact, every lamp at every pixel; Fast, the far lamps without a shadow once
// per character.
enum class ActorLampLight : std::uint8_t { Exact, Fast };

// The setting's words (display.actor_lamps; the viewer's --actor-lamps), in ActorLampLight's order; also the Options
// window's choices.
inline constexpr std::array<std::string_view, 2> kActorLampLightNames{"exact", "fast"};

inline std::string_view actor_lamp_light_name(ActorLampLight mode) {
    return kActorLampLightNames[static_cast<std::size_t>(mode)];
}

// The mode a word names; nullopt for any other word (case matters, as for the other display words).
inline std::optional<ActorLampLight> parse_actor_lamp_light(std::string_view text) {
    for (std::size_t i = 0; i < kActorLampLightNames.size(); ++i)
        if (text == kActorLampLightNames[i]) return static_cast<ActorLampLight>(i);
    return std::nullopt;
}

// The Options window's choice (both UI packs' "actor_lamps"): 0 Exact, 1 Fast; one out of range is the nearest.
inline int actor_lamp_choice(ActorLampLight mode) { return static_cast<int>(mode); }
inline ActorLampLight actor_lamp_from_choice(int choice) {
    return choice <= 0 ? ActorLampLight::Exact : ActorLampLight::Fast;
}

// Measured in the character's radius (the sphere round its root all its pixels lie in, wings and weapons included): a
// lamp nearer the root than kActorLampNearRadii stays on the per-pixel list whole; past it plus kActorLampFadeRadii
// it is in the sum whole; between, its share moves linearly from the list to the sum.
inline constexpr float kActorLampNearRadii = 3.0f;
inline constexpr float kActorLampFadeRadii = 1.0f;
// The per-pixel list's length (the shadowed lamps first, then the near ones by distance). A near lamp past it goes
// into the sum whole; a character whose shadowed lamps do not fit takes no record (every lamp per pixel).
inline constexpr std::uint32_t kActorLampListed = 16;
// The sum's values: order-2 spherical harmonics, in the order of actor_lamp_basis (shaders/actor_lamps.glsl).
inline constexpr std::size_t kActorLampHarmonics = 9;
// The wrap actor.frag lights the rounded bodies with (local_lamps(v_world, n, sn, 0.4)).
inline constexpr float kActorLampWrap = 0.4f;

// The real spherical harmonics of order 2 at unit direction `d` (the usual constants; shaders/actor_lamps.glsl
// actor_lamp_basis): Y00; Y1-1, Y10, Y11 (y, z, x); Y2-2, Y2-1, Y20, Y21, Y22.
std::array<float, kActorLampHarmonics> actor_lamp_basis(const glm::vec3& d);

// The zonal factors of local_lamps' facing, clamp((t + w) / (1 + w), 0, 1) of t = n . l with the wrap w, per order:
// 2 pi times its integral against the Legendre polynomial, so the facing is sum of factor x Y(n) x Y(l).
inline constexpr std::array<float, 3> actor_lamp_zonal(float w) {
    constexpr float kPi = std::numbers::pi_v<float>;
    return {kPi * (1.0f + w), 2.0f * kPi / (1.0f + w) * (1.0f / 3.0f + w / 2.0f - w * w * w / 6.0f),
            kPi * (1.0f - w) * (1.0f - w) * (1.0f + w) / 4.0f};
}

// One character's record (std430, shaders/actor_lamps.glsl ActorLampRecord): the frame's bone offset it was made
// for and how many lamps are listed; the summed lamps' harmonics, rgb (w unused), each already times its zonal factor
// so a pixel's light is their sum weighted by actor_lamp_basis of its normal; the listed lamps' zone light numbers and
// the share of each the pixel works out (1 whole; less while fading into the sum).
struct ActorLampRecord {
    glm::uvec4 header{0u}; // x: the instance's bone offset (ActorPush::bone_offset), y: listed lamps
    std::array<glm::vec4, kActorLampHarmonics> harmonics{};
    std::array<glm::uvec4, kActorLampListed / 4> lamps{};
    std::array<glm::vec4, kActorLampListed / 4> shares{};
};
static_assert(sizeof(ActorLampRecord) == 16 + 16 * kActorLampHarmonics + 8 * kActorLampListed);

// The frame's records buffer (binding 2 of the actors' set, shaders/actor_lamps.glsl ActorLamps): for each bone offset
// the record of the instance drawn from it (kNoActorLampRecord: none, every lamp per pixel), then the records.
inline constexpr std::uint32_t kActorLampSlots = 65536; // ActorRenderer::kMaxBones
inline constexpr std::uint32_t kMaxActorLampRecords = 2048;
inline constexpr std::uint32_t kNoActorLampRecord = 0xffffffffu;
inline constexpr std::size_t kActorLampTableBytes = sizeof(std::uint32_t) * kActorLampSlots;
inline constexpr std::size_t kActorLampBufferBytes =
    kActorLampTableBytes + sizeof(ActorLampRecord) * kMaxActorLampRecords;

// A lamp's colour as local_lamps adds it (zone_lamps.comp's `lit`: modern_light_linear of the colour at vision.w):
// baked_to_linear(color x strength) x 2.5, the shader's expression on the CPU.
glm::vec3 actor_lamp_linear(const glm::vec3& color, float strength);
// shaders/lighting.glsl lamp_flicker on the CPU: a warm light's waver at `seconds`, by its number.
float lamp_flicker(std::uint32_t index, const glm::vec3& color, float seconds);

// shaders/light_grid.glsl's LampConstants without zone_lamps.comp, for a renderer that does not run it (the Direct3D 12
// module): each scene light's colour as modern_light_linear gives it (kMaxSceneLights vec4s, rgb), then two vec4s per
// zone light: `zone`, zone.frag's lamp loop's (baked_to_linear of its colour, and its flicker at lighting.time.x,
// lamp_flicker; the characters do not read it), and `lit`, local_lamps' colour at vision.w (actor_lamp_linear) with
// its radius squared (0 without a radius). The expressions are the shader's on the
// CPU, so a value can differ from zone_lamps.comp's in its last bits.
std::vector<glm::vec4> actor_lamp_constants(std::span<const assets::PointLight> lights, const SceneLighting& lighting);

// shaders/lighting.glsl light_pool: a point light's falloff at squared distance `d2` inside its radius `r`.
float actor_lamp_pool(float d2, float r);

// What the lamps of the characters given a record came to, for the viewer's count (`crowd lamps:`).
struct ActorLampCounts {
    std::size_t characters = 0; // given a record
    std::size_t refused = 0;    // left to the exact path (the list could not hold their shadowed lamps)
    std::size_t summed = 0;     // lamps in the sum whole
    std::size_t faded = 0;      // lamps both in the sum and on the list
    std::size_t nearby = 0;     // lamps on the list whole without a shadow
    std::size_t shadowed = 0;   // lamps on the list with a shadow cube
    void add(const ActorLampCounts& o);
};

// The zone's lamps as one frame sees them.
struct ActorLampScene {
    const LightGrid* grid = nullptr;                // the zone's cells (ParticleLampGrid::grid)
    std::span<const assets::PointLight> lights;     // the zone's lights, by number
    std::span<const glm::vec3> linear;              // each light's colour as actor_lamp_linear gives it
    std::span<const std::uint32_t> shadowed;        // the lights with a shadow entry this frame (LampShadowEntries)
    glm::vec3 camera{0.0f};                         // local_lamps' reach is measured from it
    float camera_reach = 0.0f;                      // SceneLighting::carried.z
};

// The frame's scene for the zone's lamps: their cells, the lights and colours, the shadowed ones; the camera and
// reach local_lamps measures from (`lighting`'s camera and carried.z). The scene's own lights (carried and dynamic)
// are not part of it: they stay per pixel.
ActorLampScene actor_lamp_scene(const LightGrid& grid, std::span<const assets::PointLight> lights,
                                std::span<const glm::vec3> linear, std::span<const std::uint32_t> shadowed,
                                const SceneLighting& lighting);

// Builds records, one character at a time, with scratch kept from call to call (no allocation once it has grown to
// the zone's lamp count).
class ActorLampSum {
public:
    // `lights`' colours at `strength` (vision.w) as actor_lamp_linear gives them, kept while the strength and every
    // lamp's colour stay as they were.
    std::span<const glm::vec3> linear_colors(std::span<const assets::PointLight> lights, float strength);

    // The record of a character at `root` whose pixels all lie within `radius` of it (what a lamp must reach to count,
    // and the near lamps' measure), drawn from bone offset `bone_offset`. False, and `out` not to be used (every lamp
    // per pixel), when its shadowed lamps do not fit the list or the radius makes no sense.
    bool build(const ActorLampScene& scene, const glm::vec3& root, float radius, std::uint32_t bone_offset,
               ActorLampRecord& out, ActorLampCounts& counts);

private:
    struct Listed {
        std::uint32_t lamp = 0;
        float share = 1.0f;
        float order = 0.0f; // shadowed first (negative), then the nearest
    };
    std::vector<std::uint32_t> seen_; // per lamp, the call that saw it last (each lamp once per character)
    std::uint32_t call_ = 0;
    std::vector<Listed> listed_;
    std::vector<glm::vec3> linear_;
    std::vector<glm::vec3> colors_; // the colours linear_ was made of
    float linear_strength_ = -1.0f;
};

// Whether a frame's characters take records (Fast) under `lighting` (render/scene_lighting.h): the setting is Fast,
// the zone's grid is there, the lighting is modern and the lamps are lit (vision.w). Otherwise no records are written
// and the draws take the exact pipelines.
bool actor_lamp_records_apply(ActorLampLight mode, bool grid, const SceneLighting& lighting);

// The frame's records buffer (shaders/actor_lamps.glsl ActorLamps), written for the instances drawn this frame:
// `instances(visit)` calls visit(root, radius, bone_offset) for each, with a bone offset under kActorLampSlots. Each
// one's entry of `table` (kActorLampSlots of them) is set, to its record's number or kNoActorLampRecord; the records
// go one after another to `records` (room for kMaxActorLampRecords), each built in `scratch` and copied whole, so
// `records` may be write-only memory. Returns how many records were written. The table is read only at the bone
// offsets drawn this frame, each written here.
template <class Instances>
std::uint32_t write_actor_lamp_records(ActorLampSum& sum, const ActorLampScene& scene, std::uint32_t* table,
                                       std::byte* records, ActorLampRecord& scratch, ActorLampCounts& counts,
                                       Instances&& instances) {
    std::uint32_t used = 0;
    instances([&](const glm::vec3& root, float radius, std::uint32_t bone_offset) {
        std::uint32_t record = kNoActorLampRecord;
        if (used < kMaxActorLampRecords && sum.build(scene, root, radius, bone_offset, scratch, counts)) {
            std::memcpy(records + sizeof(ActorLampRecord) * used, &scratch, sizeof(ActorLampRecord));
            record = used++;
        }
        table[bone_offset] = record;
    });
    return used;
}

// The share of a lamp `distance` from a character's root (radius `radius`) the pixels work out; the sum takes the
// rest. 1 within kActorLampNearRadii, 0 past kActorLampNearRadii + kActorLampFadeRadii, linear between.
float actor_lamp_listed_share(float distance, float radius);

// The summed lamps' light for a surface of normal `n` (unit length), as the shader reads it (never below 0; for the
// tests).
glm::vec3 actor_lamp_far_at(const ActorLampRecord& record, const glm::vec3& n);

} // namespace hailstone::render
