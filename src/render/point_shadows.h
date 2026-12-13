#pragma once

// Shadows from the zone's own lights (lights.wld) for the modern lighting (docs/graphics.md, "Light shadows"): the
// lights that matter most near the camera each get a cube of six depth faces in the point shadow map
// (VkContext::begin_point_shadow), holding each caster's distance from the light over the light's radius.
//
// The zone's lights and geometry stay put, so each light's cube of the zone is drawn once, when the light gets its
// slot, then refreshed only for changing cutouts (one cube a frame). With characters in reach its cache is copied into the
// slot's live cube each frame and they are drawn over it.
//
// The lights that move (the one the player carries, the spells' brightest) have slots of their own, kept out of the
// zone lights' share (dynamic_shadow_slots). They have no cache: each frame their live cube is drawn whole, the zone
// round them and the characters, but the bodies they sit inside (set_dynamic). The shaders find them, as every
// shadowed light, by position, so set_dynamic takes them exactly as the scene's light list has them.
//
// A face is this client's mapping, the same in the shaders that draw and read it (shaders/lighting.glsl
// point_shadow_face): faces 0..5 look along +x, -x, +y, -y, +z, -z; the face's two other axes, in order, divided by
// the distance along its own, scaled by kPointShadowFaceScale, are its x and y.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "game/light_list.h"

namespace hailstone::assets {
struct Image;
struct PointLight;
}

namespace hailstone::render {

struct SceneLighting;
struct Daylight;

inline constexpr std::uint32_t kMaxPointShadows = 8;
inline constexpr std::uint32_t kPointShadowFaces = 6;
// Each face covers a little more than its 90 degrees, so the filter's taps near an edge stay on the face.
inline constexpr float kPointShadowFaceScale = 0.97f;
// Casters nearer the light than this are left out: the lamp's own glass, the torch's head.
inline constexpr float kPointShadowNear = 3.0f;
// How far from the camera (to the light's sphere) a light can have a shadow; it fades out over the last quarter.
inline constexpr float kPointShadowRange = 360.0f;
// New cubes of the zone drawn a frame at most: each is six passes over the zone round the light, the frame's longest
// part when one came into range (two a frame before; a cube now waits a frame longer behind the one before it, under
// the quarter-second fade-in).
inline constexpr std::uint32_t kPointShadowBuildsPerFrame = 1;

// Whether two lights are one to the shadows: the same place and reach, within a tenth of a unit and a hundredth
// (the zone shader matched by this before the lights carried their keys).
bool same_shadow_light(const glm::vec4& a, const glm::vec4& b);

// Each zone light's shadow key, which the zone renderer stores in its light (shaders/lighting.glsl PointLightGpu
// color.w) and PointShadows::apply in the light's shadow entry (slot.z), so the zone's shader finds a light's shadow
// by a number instead of searching by position: 1 + the first light that is the same to the shadows
// (same_shadow_light), so lights stacked in one spot share their cube as they did.
std::vector<float> point_shadow_keys(std::span<const assets::PointLight> lights);
float point_shadow_key(std::span<const assets::PointLight> lights, std::size_t light);

// The face a direction from the light falls on, and the point on the face (-1..1 each way).
struct PointShadowTexel {
    std::uint32_t face = 0;
    glm::vec2 ndc{0.0f};
};
PointShadowTexel point_shadow_face(const glm::vec3& d);

// Faces whose padded projection can contain a point in the box. Bit n is set for face n.
std::uint32_t point_shadow_faces(const glm::vec3& light, const glm::vec3& box_min, const glm::vec3& box_max);
bool box_reaches_face(const glm::vec3& light, std::uint32_t face, const glm::vec3& box_min, const glm::vec3& box_max);

// Faces reached by a caster's enclosing box, including the overlap at the edges of the cube.
std::uint32_t point_shadow_faces(const glm::vec3& light, const glm::vec3& center, float radius);

// draw_point_shadows visits all six faces of a light in order. Build the lists on face zero and retain
// their storage for the next light. Each caster needs just one range test, even where the faces overlap.
class PointCasterLists {
public:
    void clear() {
        for (auto& list : lists_) list.clear();
    }
    void add(std::size_t index, std::uint32_t faces) {
        for (std::uint32_t face = 0; face < kPointShadowFaces; ++face)
            if (faces & (1u << face)) lists_[face].push_back(index);
    }
    std::span<const std::size_t> operator[](std::uint32_t face) const { return lists_[face]; }

private:
    std::array<std::vector<std::size_t>, kPointShadowFaces> lists_;
};

// How many of `slots` (display.light_shadows) go to the lights that move: one for the light the player carries from
// 3 slots up, and one for the spells' brightest light from 5, two from 7 (so the default 8 keeps 5 for the zone).
// Below that the zone's lights, which are everywhere, have them all. A slot for a light that moves costs a whole cube
// drawn every frame, where a zone light's is drawn once; so few, and kept even when no such light shines, so the zone
// lights' caches do not churn as a spell comes and goes.
struct DynamicShadowSlots {
    std::uint32_t carried = 0;
    std::uint32_t spells = 0;
};
DynamicShadowSlots dynamic_shadow_slots(std::uint32_t slots);
inline std::uint32_t point_shadow_cubes(std::uint32_t slots) {
    const auto moving = dynamic_shadow_slots(slots);
    return 2 * slots - moving.carried - moving.spells;
}

// The lights that move this frame, exactly as the scene's light list was given them (the shaders match by position).
struct DynamicShadowLights {
    std::optional<game::LightSource> carried; // the player's torch or lightstone
    std::uint32_t carrier = 0;                // its spawn, left out of its cube (its body surrounds the light); 0 none
    std::vector<game::LightSource> spells;    // the glowing spell effects' (game::particle_lights)
};

// The light spheres that can actually take casters this frame, known before the actors' GPU poses are built.
struct PointShadowReach {
    std::array<glm::vec4, kMaxPointShadows> spheres{};
    std::size_t count = 0;
    bool reaches(const glm::vec3& center, float radius) const;
};

// Can a color animation keep the same shadow? Only compare decoded, single-level cutouts.
bool same_shadow_alpha(const assets::Image& a, const assets::Image& b);

// An alpha-tested texture can change the silhouette of fixed geometry. Each cached cube only needs the clocks
// of the cutouts within that light's reach, without pointers into the zone renderer.
struct ShadowCutout {
    std::uint32_t delay_ms = 0;
    std::size_t frames = 0;
    bool changed(std::uint64_t before_ms, std::uint64_t now_ms) const;
};

// A zone chunk and the faces of a lamp's cube its full motion bounds overlap.
struct PointShadowChunk {
    std::uint32_t chunk, faces;
};

// The slots of the point shadow map from frame to frame.
class PointShadows {
public:
    struct Slot {
        int light = -1;         // the zone light's number; -1 empty
        bool built = false;     // its cache cube holds the zone
        bool live = false;      // this frame the lamp also needs moving casters
        float strength = 0.0f;  // fades in once built, out with the distance
        std::uint64_t texture_ms = 0;
        std::vector<ShadowCutout> cutouts;
        std::vector<PointShadowChunk> moving; // omitted from the cache, redrawn at the current pose
    };
    // A slot for a light that moves: drawn whole into its live cube each frame it is used.
    struct DynamicSlot {
        bool used = false;
        glm::vec3 position{0.0f};
        float radius = 0.0f;
        std::uint32_t skip_spawn = 0; // a character left out of the cube (the carrier); 0 none
        bool skip_around = false;     // leave out the characters the light lies within (a spell's caster or target)
        float strength = 0.0f;        // out with the distance
    };

    // `slots` (at most kMaxPointShadows): how many lights may have a shadow, the zone's and the moving ones
    // (dynamic_shadow_slots); 0 none.
    explicit PointShadows(std::uint32_t slots = 0) { resize(slots); }
    void resize(std::uint32_t slots);
    // A new zone: every slot empty.
    void reset();
    // Keep the cached cubes of unchanged lamps when moving an environmental fire.
    void refresh_lamps(std::span<const assets::PointLight> lights, std::size_t first_changed);

    // This frame's moving lights into their slots: the carried light into its own, the brightest spells round
    // `camera` (as update scores the zone's) into theirs; each within kPointShadowRange and large enough to shadow.
    // Before apply (plan_point_shadows).
    void set_dynamic(const DynamicShadowLights& lights, const glm::vec3& camera);

    // Picks the lights near `camera` (kPointShadowRange) that light the most around it: brighter, larger and nearer
    // first; a light keeps its slot while it is still among the first. Returns the slots whose cache cube is to be
    // drawn this frame (unbuilt slots, nearest first, at most kPointShadowBuildsPerFrame); mark_built them after.
    std::vector<std::uint32_t> update(std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt,
                                      const Daylight& sky);
    std::vector<std::uint32_t> update(std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt);
    void mark_built(std::uint32_t slot, std::uint64_t texture_ms = 0, std::span<const ShadowCutout> cutouts = {},
                    std::span<const PointShadowChunk> moving = {});
    // Fill spare build capacity in turn. Keep the previous cube and its fade until its replacement is ready.
    std::optional<std::uint32_t> cutout_refresh(std::uint64_t texture_ms, std::size_t scheduled);
    void set_live(std::uint32_t slot, bool actors_or_objects) {
        slots_[slot].live = actors_or_objects || !slots_[slot].moving.empty();
    }
    PointShadowReach caster_reach(std::span<const assets::PointLight> lights) const;

    std::span<const Slot> slots() const { return slots_; }
    std::span<const DynamicSlot> dynamic_slots() const { return dynamic_; }
    // The point shadow map the cubes were drawn into (VkContext::point_shadow_generation); a new one starts empty.
    std::uint32_t map = 0;
    // The zone lights' slots; and all of them, the size of the map (VkContext::point_shadow_slots).
    std::uint32_t slot_count() const { return static_cast<std::uint32_t>(slots_.size()); }
    std::uint32_t total() const { return total_; }

    // The cube a slot's lookups read: its cache (slot), or its live cube (slot_count() + slot).
    std::uint32_t cube_of(std::uint32_t slot) const { return slots_[slot].live ? slot_count() + slot : slot; }
    // Moving lights only have live cubes, following the stationary lights' live cubes.
    std::uint32_t dynamic_cube(std::uint32_t k) const { return 2 * slot_count() + k; }

    // Fills SceneLighting's point shadow fields (`size` texels per face side) from the built slots and the used
    // moving ones, fading each out over the last quarter of kPointShadowRange from `camera`; a zone light's entry
    // holds its shadow key (point_shadow_keys) in slot.z. Then tags the scene's lights (tag_shadowed_lights).
    void apply(SceneLighting& lighting, std::span<const assets::PointLight> lights, const glm::vec3& camera,
               std::uint32_t size) const;

private:
    std::vector<float> keys_; // immutable zone lights, dropped at reset
    std::vector<Slot> slots_;
    std::vector<DynamicSlot> dynamic_; // DynamicShadowSlots::carried first, then the spells'
    std::uint32_t refresh_from_ = 0;
    std::uint32_t carried_slots_ = 0;
    std::uint32_t total_ = 0;
};

} // namespace hailstone::render
