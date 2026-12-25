#pragma once

// What the world objects draw in a frame, apart from any graphics API: which instances get a slot in the frame's
// matrices (by priority past the limit) and their matrices a frame ago (the temporal upscaler's motion), which are in
// view and the blended ones back to front, each part's push block (object.vert / object.frag's), and the casters a
// shadow layer or the reflection takes. The Vulkan renderer (ObjectRenderer::prepare and its passes) records from it;
// the draw-list modules' objects are to be planned by it too.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "render/caster_bounds.h"
#include "render/culling.h"
#include "render/object_build.h"
#include "render/scene_lighting.h"

namespace hailstone::game { struct ViewDistance; }

namespace hailstone::render {

// The first pass writes depth (including cutouts). Glass and glows must blend after every opaque occluder, including
// characters and grass.
enum class ObjectPhase { All, Opaque, Translucent };
constexpr bool object_pass_in_phase(int pass, ObjectPhase phase) {
    return phase == ObjectPhase::All || (phase == ObjectPhase::Opaque ? pass == 0 : pass != 0);
}

struct ObjectRenderStats {
    std::size_t prepared = 0;
    std::size_t dropped = 0; // drawable instances over the matrix limit, excluding unloaded models
    std::size_t dropped_visible = 0;
};

enum class ObjectPlacementPreview : std::uint8_t { None, Allowed, Blocked };

// An object to draw this frame: its model's handle and where it stands.
struct ObjectInstance {
    int model = -1;
    glm::mat4 transform{1.0f};
    // Who this is from frame to frame (a door, an object, a placed item; object_motion_key), for its motion under the
    // temporal upscaler: its transform a frame ago is drawn beside this one. 0: none kept (it moves with the camera
    // only).
    std::uint64_t motion_key = 0;
    ObjectPlacementPreview placement_preview = ObjectPlacementPreview::None;
    bool transient = false;
};
// A motion key for item `id` of a kind of thing (`kind` 1..15, the caller's own numbering).
constexpr std::uint64_t object_motion_key(std::uint32_t kind, std::uint64_t id) {
    return (std::uint64_t{kind} * 0x9e3779b97f4a7c15ull) ^ (id + 1);
}

// An instance as the plan left it: its model, its slot in the frame's matrices, its world bounding sphere.
struct ObjectPrepared {
    bool casts(bool cover = false) const {
        return placement_preview == ObjectPlacementPreview::None && (cover ? model->cover_id != 0 : model->casts);
    }
    const ObjectModel* model = nullptr;
    std::uint32_t instance = 0;
    BoundingSphere bounds; // world
    glm::mat4 transform{1.0f};
    ObjectPlacementPreview placement_preview = ObjectPlacementPreview::None;
    std::uint64_t motion_key = 0;
};

// The instances' transforms a frame ago, by motion key.
class ObjectMotion {
public:
    // A new frame (`frame`: a count that changes each frame) makes the transforms kept the frame before's.
    void begin(std::uint64_t frame);
    // `transform` kept for key `key`, and its transform the frame before (itself where none was kept, or key 0).
    glm::mat4 before(std::uint64_t key, const glm::mat4& transform);
    void clear();

private:
    std::unordered_map<std::uint64_t, glm::mat4> now_, before_;
    std::uint64_t frame_ = 0;
};

// The frame's instances (ObjectRenderer::prepare's): `model_for(handle)` is a drawable model or null. Past
// `max_instances` the instances are ranked (the previewed and transient in view, the rest in view, casters out of
// view, others) and each rank's share kept in input order, so opaque and additive draws keep their order across the
// limit; `view_proj` null: all in view. Each kept instance's transform goes to `now[slot]` and, with `motion`, its
// transform a frame ago to `before[slot]`.
struct ObjectFramePlan {
    static constexpr std::uint8_t kDropped = 255;
    std::vector<ObjectPrepared> prepared;
    std::vector<std::uint8_t> ranks; // by input, only past the limit; kDropped: over it
    ObjectRenderStats stats;
    bool dropped(std::size_t input) const { return input < ranks.size() && ranks[input] == kDropped; }
    void clear() {
        prepared.clear();
        ranks.clear();
        stats = {};
    }
};
void plan_object_instances(std::span<const ObjectInstance> instances,
                           const std::function<const ObjectModel*(int)>& model_for, const glm::mat4* view_proj,
                           std::uint32_t max_instances, ObjectMotion* motion, std::span<glm::mat4> now,
                           std::span<glm::mat4> before, ObjectFramePlan& out);

// An instance in view, with its depth for the blended ones.
struct ObjectVisible {
    const ObjectPrepared* prepared;
    float depth;
};
// The prepared instances in `view_proj`'s frustum into `visible`, and those of them with blended parts (unless
// `phase` is Opaque) into `blended`, farthest first by their centres' depth (reversed or conventional), ties by
// motion key then slot. A sphere whose centre is behind the eye goes at the near end.
void plan_object_visible(std::span<const ObjectPrepared> prepared, const glm::mat4& view_proj, ObjectPhase phase,
                         bool reversed_depth, std::vector<ObjectVisible>& visible, std::vector<ObjectVisible>& blended);

// object.frag's flags (ObjectPush::flags) that the frame sets; the surface's bits are render/object_surface.h's.
namespace object_flags {
inline constexpr std::uint32_t kUnlit = 1;
inline constexpr std::uint32_t kNoFog = 2;
inline constexpr std::uint32_t kPreviewShift = 2; // bits 2 and 3: the placement preview (ObjectPlacementPreview)
} // namespace object_flags

// The push block of object.vert / object.frag (object_shadow.*, object_mirror.vert, dynamic_mirror.frag too).
struct ObjectPush {
    glm::mat4 view_proj;
    glm::vec4 fog_color;  // a: the exp2 fog's density; the reflection: its sky colour and the water's height
    glm::vec4 fog;        // start, end, alpha_ref, opacity
    glm::vec4 camera_pos; // w: classic brightness or the modern surface's shininess and gloss
    std::uint32_t texture; // the frame's slot | the native normal map's << 16
    std::uint32_t instance;
    std::uint32_t maps;  // a texture pack's normal map slot | roughness map slot << 16 (0 = none)
    std::uint32_t flags; // object_flags, then ObjectSurface's
};
static_assert(sizeof(ObjectPush) == 128);

// Whether the scene's pass `pass` draws part `part` (the flames left out with `hide_flames`).
inline bool object_part_drawn(const ObjectPart& part, int pass, bool hide_flames) {
    return static_cast<int>(part.pass) == pass && !(part.flame && hide_flames);
}
// The scene's push block for every part (the camera, the fog's colour, the classic brightness).
ObjectPush object_scene_push(const glm::mat4& view_proj, const glm::vec3& camera_pos, const game::ViewDistance& view,
                             float brightness);
// `pc` filled in for part `part` of instance `p` at `time_ms` (`modern`: the modern lighting's shininess for w).
void object_part_push(ObjectPush& pc, const ObjectPart& part, const ObjectPrepared& p, const game::ViewDistance& view,
                      bool modern, float brightness, std::uint64_t time_ms);

// The shadow layers and the reflection (ObjectRenderer::draw_layer): layer `layer` is a sun cascade (below
// kShadowCascades) or the cover map (kCoverLayer); the water map takes none (object_layer_drawn). With `mirror`, the
// reflection's view over water at `height` (its sky colour from `lighting`).
inline bool object_layer_drawn(std::uint32_t layer) { return layer != kWaterLayer; }
ObjectPush object_layer_push(const SceneLighting& lighting, std::uint32_t layer, const glm::mat4* mirror, float height);
// The prepared instances that cast into the layer whose push block is `pc` (its clip volume, or the cover map's box),
// into `out` (cleared).
void plan_object_layer_casters(std::span<const ObjectPrepared> prepared, const SceneLighting& lighting,
                               std::uint32_t layer, const ObjectPush& pc, std::vector<const ObjectPrepared*>& out);
// `pc` filled in for caster part `part` of instance `p` at `time_ms` (an alpha-tested animated texture casts the frame
// it shows).
inline void object_caster_push(ObjectPush& pc, const ObjectPart& part, const ObjectPrepared& p, std::uint64_t time_ms) {
    pc.texture = object_frame_texture(part, time_ms);
    pc.instance = p.instance;
    pc.fog.z = part.alpha_ref;
}

// `seed` (what the instance is) with where it stands, mixed so that signatures can be added up: submission order is
// immaterial, but duplicates must still count and exchanging transforms between models must change the result.
std::uint64_t object_placement_hash(std::uint64_t seed, const glm::mat4& transform);

// What an instance of `model` at `transform` adds to a sun cascade's signature (what stands in its view: render/shadows.h
// ShadowCasters::still): the model, the frame each alpha-tested animated part shows at `time_ms`, where it stands.
std::uint64_t object_shadow_hash(const ObjectModel& model, const glm::mat4& transform, std::uint64_t time_ms);
// The casters among `prepared` in `view`, their object_shadow_hash added up.
std::uint64_t object_shadow_signature(std::span<const ObjectPrepared> prepared, const Frustum& view,
                                      std::uint64_t time_ms);

// What the casters draw into the cover map, as a number that changes when it does: the casters in the map's box, their
// models and where they stand.
std::uint64_t object_cover_signature(std::span<const ObjectPrepared> prepared, const SceneLighting& lighting);

} // namespace hailstone::render
