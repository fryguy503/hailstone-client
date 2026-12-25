#pragma once

// Shadows from the zone's own lights (lights.wld) for the modern lighting (docs/graphics.md, "Light shadows"): the
// lights that matter most near the camera each get a cube of six depth faces in the point shadow map
// (VkContext::begin_point_shadow), holding each caster's distance from the light over the light's radius.
//
// The zone's lights and geometry stay put, so each light's cube of the zone is drawn once, when the light gets its
// slot, then refreshed only for changing cutouts: a few faces a frame (kPointShadowFacesPerFrame). With characters in
// reach its cache is copied into the slot's live cube each frame and they are drawn over it.
//
// The lights that move (the one the player carries, the spells' brightest) have slots of their own, kept out of the
// zone lights' share (dynamic_shadow_slots). They have no cache: each frame their live cube is drawn whole, the zone
// round them and the characters, but the bodies they sit inside (set_dynamic). The shaders find them, as every
// shadowed light, by position, so set_dynamic takes them exactly as the scene's light list has them.
//
// A face is this client's mapping, the same in the shaders that draw and read it (shaders/lighting.glsl
// point_shadow_face): faces 0..5 look along +x, -x, +y, -y, +z, -z; the face's two other axes, in order, divided by
// the distance along its own, scaled by kPointShadowFaceScale, are its x and y.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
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
// A character beside a zone light casts from this near, so whoever stands by a campfire has a shadow.
inline constexpr float kActorShadowNear = 0.5f;
// The shares of its radius (ActorRenderer::inside_radius) a character's middle stands from the light, across the
// ground: up to the first the light is in its body and it keeps kPointShadowNear, or the body would black out all
// round it; from the second it takes kActorShadowNear; between them the distance slides, so nothing jumps.
inline constexpr float kActorShadowInside = 0.3f, kActorShadowBeside = 0.55f;
// The distance from the zone light at `light` within which a character about `center`, of `inside` radius, casts none.
float actor_shadow_near(const glm::vec3& light, const glm::vec3& center, float inside);
// How far from the camera (to the light's sphere) a light can have a shadow; it fades out over the last quarter.
inline constexpr float kPointShadowRange = 360.0f;
// Faces of a cached cube drawn a frame: a cube takes three frames, so a new lamp's cube or a refresh does not hold
// the main thread for six passes at once.
inline constexpr std::uint32_t kPointShadowFacesPerFrame = 2;

// Whether two lights are one to the shadows: the same place and reach, within a tenth of a unit and a hundredth
// (the zone shader matched by this before the lights carried their keys).
bool same_shadow_light(const glm::vec4& a, const glm::vec4& b);

// Each zone light's shadow key, which the zone renderer stores in its light (shaders/lighting.glsl PointLightGpu
// color.w) and PointShadows::apply in the light's shadow entry (slot.z), so the zone's shader finds a light's shadow
// by a number instead of searching by position: 1 + the first light that is the same to the shadows
// (same_shadow_light), so lights stacked in one spot share their cube as they did.
std::vector<float> point_shadow_keys(std::span<const assets::PointLight> lights);
float point_shadow_key(std::span<const assets::PointLight> lights, std::size_t light);

// A zone light without a shadowed entry this frame (shaders/light_grid.glsl lamp_shadows).
inline constexpr std::int32_t kNoLampShadow = -1;

// Each zone light's shadowed entry this frame, worked out on the CPU so no pixel searches the entries for it: the
// first of SceneLighting's point shadow entries (point_shadow_params.x of them) whose slot.z holds the light's shadow
// key (point_shadow_keys), so lights in one spot share a cube; kNoLampShadow for none, or for a key of 0.
class LampShadowEntries {
public:
    // `keys`: each light's shadow key, as the zone renderer stores it in the light (0 none).
    explicit LampShadowEntries(std::span<const float> keys = {});
    // Writes this frame's entries into `out` (one per light, kNoLampShadow where none), which holds the last fill's
    // with `written` naming the lights that had one: those are cleared first, then `written` names this fill's.
    void fill(const SceneLighting& lighting, std::span<std::int32_t> out, std::vector<std::uint32_t>& written) const;

private:
    std::vector<std::pair<float, std::uint32_t>> by_key_; // the lights with a key, sorted by it: key, light
};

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

// Units a light's sphere is grown by before the view test below, for rounding at the view's edges.
inline constexpr float kPointShadowViewPad = 1.0f;
// Whether a pixel of the image drawn through `view_proj` (the image's own: camera shake and temporal jitter included)
// can be lit by the light at `light` reaching `radius`, and so read its cube: false only when its sphere lies wholly
// outside one side of the view or past its near plane. The far plane is left out. Only the main view reads the cubes,
// so live casters can wait when this is false. True for a view or light that is not finite.
bool point_shadow_in_view(const glm::mat4& view_proj, const glm::vec3& light, float radius);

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

// A cached cube as an occluder for the casters drawn over it (docs/graphics.md, "Light shadows"): each face cut
// into kPointShadowOccluderCells x kPointShadowOccluderCells cells, each holding the farthest depth any of its texels
// holds (the face's rows and columns as drawn: a texel at (x, y) lies in cell (x, y) * cells / size). A caster
// whose nearest point lies past that in every cell it can touch fails the depth test (LESS_OR_EQUAL) on every texel,
// so drawing it changes nothing in the live cube.
inline constexpr std::uint32_t kPointShadowOccluderCells = 32;
inline constexpr std::size_t kPointShadowOccluderSize =
    std::size_t{kPointShadowFaces} * kPointShadowOccluderCells * kPointShadowOccluderCells;
// The test's margins: the caster's sphere grows by this many units (the shaders' rounding of the distance), its depth
// must lie this far past the cells' (two steps of a 16-bit map, which rounds both sides), and it touches the cells
// one further each way than its projection (the rasteriser's texel centres).
inline constexpr float kPointShadowOccluderPad = 0.5f;
inline constexpr float kPointShadowOccluderDepthMargin = 2.0f / 65535.0f;
inline constexpr int kPointShadowOccluderCellPad = 1;

// The occluder of a cube read back from the map (VkContext::read_point_shadow): `texels` the six faces in order,
// rows of `size` 32-bit floats, or 16-bit unorm with `d16`. Empty when `size` is not a whole number of cells or the
// texels are short.
std::vector<float> point_shadow_occluder(std::span<const std::byte> texels, std::uint32_t size, bool d16);

// Whether the caster at `center` (bounding `radius`) is hidden from the light at `light` (reaching `light_radius`)
// by `occluder` (point_shadow_occluder): behind its farthest depth in every cell of every face its padded box can
// reach. An empty occluder hides nothing.
bool point_shadow_hidden(std::span<const float> occluder, const glm::vec3& light, float light_radius,
                         const glm::vec3& center, float radius);

// A rectangle of a cube face's texels, columns x0..x1 and rows y0..y1, the ends excluded; empty when either is.
struct PointShadowRect {
    std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x0 >= x1 || y0 >= y1; }
    // Grows to hold `other` too.
    void merge(const PointShadowRect& other);
};

// The texels a point in the box `lo`..`hi` (from the light) can be drawn on in face `face`, `size` texels a side: its
// projection, one texel more each way (the rasteriser's texel centres and rounding); the whole face when the box
// reaches the face's near plane.
inline constexpr int kPointShadowTouchPad = 1;
PointShadowRect point_shadow_face_rect(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi,
                                       std::uint32_t size);

// What the draws over a live cube's copy of its cache touched, a rectangle a face (docs/graphics.md, "Light shadows"):
// outside them the live cube still holds the cache, so the next frame copies back only these (VkContext::
// copy_point_shadow). `whole` when that is not known: the whole cube is copied.
struct PointShadowTouched {
    std::array<PointShadowRect, kPointShadowFaces> faces{};
    std::uint32_t size = 0; // texels a face side
    bool whole = true;
    // Nothing touched yet, in faces of `size` texels a side.
    static PointShadowTouched none(std::uint32_t size);
    // A caster in the box `lo`..`hi` (from the light) drawn into face `face`.
    void add(std::uint32_t face, const glm::vec3& lo, const glm::vec3& hi);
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
        std::uint64_t build = 0;              // which drawing of the cache (mark_built), 0 none
        std::vector<float> occluder;          // that cache's point_shadow_occluder once read back; empty until then
        PointShadowTouched touched;           // what the last drawing over its live cube touched; whole when unknown

        bool live_in_view(std::span<const assets::PointLight> lights, const std::optional<glm::mat4>& view_proj) const;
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
    // The map the cubes go into: `slots` as resize takes them, `made` a number that changes whenever the map is made
    // anew (VkContext::point_shadow_generation; a module's map, render/lamp_shadow_plan.h). Either changed: every
    // slot starts empty at that size. Before update.
    void sync(std::uint32_t slots, std::uint32_t made) {
        if (total_ == std::min(slots, kMaxPointShadows) && map == made) return;
        resize(slots);
        map = made;
    }
    // A new zone: every slot empty.
    void reset();
    // Keep the cached cubes of unchanged lamps when moving an environmental fire.
    void refresh_lamps(std::span<const assets::PointLight> lights, std::size_t first_changed);

    // This frame's moving lights into their slots: the carried light into its own, the brightest spells round
    // `camera` (as update scores the zone's) into theirs; each within kPointShadowRange and large enough to shadow.
    // Before apply (plan_point_shadows).
    void set_dynamic(const DynamicShadowLights& lights, const glm::vec3& camera);

    // Picks the lights near `camera` (kPointShadowRange) that light the most around it: brighter, larger and nearer
    // first; a light keeps its slot while it is still among the first. Starts a new cube when none is under way and
    // returns the slot of the cube under way (nearest unbuilt first, or a refresh) until its sixth face is drawn.
    std::vector<std::uint32_t> update(std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt,
                                      const Daylight& sky);
    std::vector<std::uint32_t> update(std::span<const assets::PointLight> lights, const glm::vec3& camera, float dt);
    // Faces of the cube under way to draw this frame, at most kPointShadowFacesPerFrame (all six while the loading
    // screen covers the game); records the zone's shadow clock when the cube starts.
    struct CubeFaces {
        std::uint32_t slot = 0;
        std::uint32_t first_face = 0;
        std::uint32_t count = 0;
        bool refresh = false; // redrawing a built slot's cache; the slot stays in use meanwhile
    };
    std::optional<CubeFaces> next_cube_faces(std::uint64_t texture_ms);
    // After drawing those faces: advances the cube, and on its sixth face marks the slot built once, with the clock
    // of its start and the last frame's cutouts and moving chunks.
    void finish_cube_faces(std::uint32_t faces, std::span<const ShadowCutout> cutouts = {},
                           std::span<const PointShadowChunk> moving = {});
    // While the loading cover hides the game, all six faces a frame so the settle does not wait longer for cubes.
    void set_all_faces_per_frame(bool all) { all_faces_ = all; }
    void mark_built(std::uint32_t slot, std::uint64_t texture_ms = 0, std::span<const ShadowCutout> cutouts = {},
                    std::span<const PointShadowChunk> moving = {});
    // Starts a refresh of a built cube whose cutouts changed, when no cube is under way and none new is scheduled.
    // Returns the slot (its faces follow from next_cube_faces), else none.
    std::optional<std::uint32_t> cutout_refresh(std::uint64_t texture_ms, std::size_t scheduled);
    void set_live(std::uint32_t slot, bool actors_or_objects) {
        slots_[slot].live = actors_or_objects || !slots_[slot].moving.empty();
    }
    PointShadowReach caster_reach(std::span<const assets::PointLight> lights) const;
    // What this frame's drawing over a slot's live cube touched (draw_point_shadows), for the next frame's copy.
    void set_touched(std::uint32_t slot, const PointShadowTouched& touched) { slots_[slot].touched = touched; }
    // The live cubes' contents unknown (a recorded frame was never run): each is copied whole next.
    void forget_touched() {
        for (Slot& s : slots_) s.touched = PointShadowTouched{};
    }
    // Between frames, with VkContext::abandoned_frames: a changed count means the last recorded frame never ran, so
    // the live cubes are unknown and a cube it drew starts again at face 0 (a refresh too).
    void sync_frames(std::uint64_t abandoned_frames);
    // A new point shadow map (VkContext::point_shadow_generation): it holds no cubes, so every slot starts anew.
    void new_map(std::uint32_t generation);

    // The occluder casters may be tested against (point_shadow_hidden) for a slot's cube this frame, `texture_ms` the
    // zone's shadow clock: none until read back, and none while a cutout in reach has changed since the cache was
    // drawn (cutout_refresh may redraw it after the casters were chosen).
    std::span<const float> occluder(std::uint32_t slot, std::uint64_t texture_ms) const;
    // A built slot whose cache has no occluder yet, to read back; and the occluder read from drawing `build` of a
    // cache, dropped when that slot has been redrawn or emptied since.
    std::optional<std::uint32_t> unread_slot() const;
    void set_occluder(std::uint64_t build, std::vector<float> occluder);

    std::span<const Slot> slots() const { return slots_; }
    std::span<const DynamicSlot> dynamic_slots() const { return dynamic_; }
    // The point shadow map the cubes were drawn into (VkContext::point_shadow_generation); a new one starts empty.
    std::uint32_t map = 0;
    // The frames abandoned after recording when the live cubes were last drawn (VkContext::abandoned_frames).
    std::uint64_t abandoned = 0;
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
    struct CubeBuild {
        std::uint32_t slot = 0;
        std::uint32_t next_face = 0; // faces before it are drawn, below kPointShadowFaces
        std::uint64_t texture_ms = 0; // the zone's shadow clock when its first face was drawn
        bool refresh = false;         // redrawing a built slot's cube; else a new lamp's
        bool started = false;         // texture_ms is the start clock
    };
    struct CompletedBuild {
        std::uint32_t slot = 0;
        bool refresh = false;
    };
    bool refreshing(std::uint32_t slot) const {
        return build_ && build_->refresh && build_->slot == slot;
    }

    std::vector<float> keys_; // immutable zone lights, dropped at reset
    std::vector<Slot> slots_;
    std::vector<DynamicSlot> dynamic_; // DynamicShadowSlots::carried first, then the spells'
    std::optional<CubeBuild> build_;            // the one cube under way
    std::optional<CompletedBuild> last_completed_; // its frame may still have been abandoned
    std::uint32_t refresh_from_ = 0;
    std::uint64_t builds_ = 0; // the caches drawn so far (Slot::build)
    std::uint32_t carried_slots_ = 0;
    std::uint32_t total_ = 0;
    bool all_faces_ = false;
};

} // namespace hailstone::render
