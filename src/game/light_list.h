#pragma once

// The point lights the modern lighting mode (render/scene_lighting.h) gives the shaders each frame: the light the
// player carries and the glowing spell effects, then the zone's own lights nearest the camera. None of this is the original client's: it draws
// characters and objects with the scene's ambient only. The classic mode does not use it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <span>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

namespace hailstone::assets {
struct EmitterDefinition;
struct PointLight;
} // namespace hailstone::assets
namespace hailstone::game {
class Inventory;
class ParticleSystem;
struct Spawn;
} // namespace hailstone::game

namespace hailstone::game {

struct LightSource {
    glm::vec3 position{0.0f}; // world coordinates (game/coords.h)
    glm::vec3 color{1.0f};    // 0..1 per channel, can exceed 1 for bright sources
    float radius = 0.0f;      // no light at or beyond it
};

// Carriers occupy a contiguous prefix for stacking. Keep the player, the effects and up to eight nearby lamps.
std::vector<LightSource> select_carried_lights(std::span<const LightSource> others,
                                               const std::optional<LightSource>& player, const glm::vec3& center,
                                               float range, std::size_t budget, std::size_t effects, std::size_t lamps);

// The lights to draw with: `dynamic` first (nearest to `center` first), then the zone's lights whose sphere reaches
// within `range` of `center`, nearest first; at most `max` in all. Lights with no radius are skipped.
// When the zone's lamp strength is zero, omit those entries before sorting and reserving carried slots.
std::vector<LightSource> select_lights(std::span<const assets::PointLight> zone_lights,
                                       std::span<const LightSource> dynamic, const glm::vec3& center, float range,
                                       std::size_t max, float lamp_strength = 1.0f);

// The player's inventory light type after EQEmu's slot eligibility and light level comparison. Zero means unlit.
std::uint8_t carried_light_value(const Inventory& inventory);

// The light a carried light source gives off at `position` (a torch's warm orange, a lightstone's white ...); nullopt
// for 0 or an unknown value. The colours and radii are this client's choice for the modern mode.
std::optional<LightSource> carried_light(std::uint8_t light_value, const glm::vec3& position);
// The light value a spawn carries. The local player's (`player_id`) is its own inventory's (carried_light_value), as
// before: EQEmu sets a client's spawn light only when it builds the spawn packet (Client::FillSpawnStruct), ignores the
// client's own SpawnAppearance 5 (Handle_OP_SpawnAppearance) and sends AppearanceType::Light only for NPCs, corpses,
// bots and mercenaries, so the record would not follow the player's equipment. Every other spawn uses its record's
// light, changed by SpawnAppearance 5.
std::uint8_t carrier_light_value(const Spawn& spawn, std::uint32_t player_id, const Inventory& inventory);
// Where a carried light sits over its carrier's place (its z, AvatarHeight above the feet): just over the head
// (ViewHeight, the eye above the feet, plus 3 units), and never lower than kCarriedLightInside. Inside the body, where
// it sat before, every sway of the head over it flipped which side faced it, and the hair flickered as the character
// ran. /debug_light_carriedlight even and old put it back inside, to compare.
inline constexpr float kCarriedLightInside = 4.0f;
float carried_light_lift(const Spawn& spawn);
// The controlled position includes the standing or mounted offset. While driving an Eye the
// player's own motion continues to update its spawn separately. `lift`: how far over the place (none:
// carried_light_lift).
std::optional<LightSource> player_carried_light(const Spawn& player, const Inventory& inventory,
                                                const glm::vec3& controlled_position, bool driving_eye,
                                                std::optional<float> lift = std::nullopt);
// Server-selected active light at the carrier's displayed position, using
// the same modern palette and lift as the local player's light.
std::optional<LightSource> spawn_carried_light(const Spawn& spawn, std::optional<float> lift = std::nullopt);

// Hailstone's Carried Light controls (display.carried_light, display.carried_light_reach; 1 as above): a carried
// light's colour x `strength` (0..kMaxCarriedLight) and its radius x `reach` (kMinCarriedReach..kMaxCarriedReach), for
// the player's light and every other carrier's alike; nullopt at strength 0 (no light at all, not a black one).
inline constexpr float kMaxCarriedLight = 3.0f;
inline constexpr float kMinCarriedReach = 0.25f;
inline constexpr float kMaxCarriedReach = 2.0f;
std::optional<LightSource> scaled_carried_light(const LightSource& light, float strength, float reach);

// Character select and creation (modern lighting): a soft key light on the model from the camera's side, above and to
// its left, so the character reads in clz's tree shade. `feet` is the model's position, `height` its height and
// `camera` the camera's position; the light reaches past the model whatever the race's camera distance. Not the
// original's: it lights the model with the zone's sun alone.
LightSource char_select_key_light(const glm::vec3& feet, float height, const glm::vec3& camera);

// Whether an emitter's particles give off light: the additive ones but smoke, dust, rock, cloud, water and darkness;
// and the alpha-blended fire and energy (flame, fire, flare, explosion, electric, spark, glow ... by the texture's
// name).
bool particle_glows(const assets::EmitterDefinition& definition);

// Brightness and reach near the camera, including sources outside the view that can light what is in it.
inline float effect_light_score(const LightSource& light, const glm::vec3& camera) {
    const float luma = glm::dot(light.color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
    const float gap = std::max(glm::distance(light.position, camera) - light.radius, 0.0f);
    return luma * light.radius / (gap + 40.0f); // same falloff as the point shadow picker
}

// The renderer supplies the colour of each sprite, nullopt when unavailable. Without a callback use white.
using ParticleTextureColor = std::function<std::optional<glm::vec3>(const std::string& texture)>;

// Each glowing emitter's drawable particles as one light at their centre, including those outside the view.
// Weighted by opacity and size (sparks under 3 units count less), coloured by their tint times the current sprite's
// colour, as bright as there are particles to see (full at 6 particles' weight), reaching
// 40 to 100 units as they spread. Emitters within 12 units of each other merge (an effect is several emitters). The
// `max` strongest near the camera, or brightest when no camera is supplied.
std::vector<LightSource> particle_lights(const ParticleSystem& particles,
                                         const ParticleTextureColor& texture_color,
                                         std::size_t max, std::optional<glm::vec3> camera = std::nullopt);

// Hailstone: the effect lights drawn from frame to frame. Picking the `max` strongest afresh each frame made a light at
// the edge of that set (a weapon's glow among a crowd's) drop in and out as the scores jittered. A light keeps its
// place over a newcomer up to kEffectLightKeep times as strong, and a light that joins or leaves fades over
// kEffectLightFadeSeconds. Lights have no identity of their own: one is the same as last frame's within
// kEffectLightMatch units (particle_lights' merge distance).
inline constexpr float kEffectLightKeep = 1.5f;
inline constexpr float kEffectLightFadeSeconds = 0.25f;
inline constexpr float kEffectLightMatch = 12.0f;
// At most this many lights fading out are drawn beside the picked ones.
inline constexpr std::size_t kEffectLightLeavingMax = 8;
// How many lights the characters' own effects (their models' and held items' emitters) give, each of the EDD's and
// the WLD clouds' (display.character_effect_lights, Character Effect Lights). Hailstone's own: the original lights
// nothing with them. Kept so both sets with their fading lights, the spells', bolts' and moving fires' stay well
// inside render::kMaxSceneLights.
inline constexpr int kDefaultCharacterEffectLights = 32;
inline constexpr int kMaxCharacterEffectLights = 32;

class EffectLightPicker {
public:
    // `lights`: this frame's candidates (particle_lights without a cap that matters). Returns the `max` picked, each at
    // its fade, then up to min(`max`, kEffectLightLeavingMax) more fading out. `now`: seconds on any steady clock; a
    // second call at the same time fades nothing further.
    std::vector<LightSource> pick(std::span<const LightSource> lights, std::size_t max, const glm::vec3& camera,
                                  double now);
    void clear() {
        tracks_.clear();
        last_.reset();
    }

private:
    struct Track {
        LightSource light;
        float fade = 0.0f;
        bool picked = false;
        bool seen = false;
    };
    std::vector<Track> tracks_;
    std::optional<double> last_;
};

} // namespace hailstone::game
