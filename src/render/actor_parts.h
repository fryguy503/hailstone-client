#pragma once

// The characters' meshes as both renderers draw them, without a GPU: the vertices as actor.vert reads them, each part's
// textures (what it names, before they have slots) and looks, the parts' order by pass, and the push block a part is
// drawn with (render/actor_constants.h). Vulkan's render::ActorRenderer puts them on the GPU with its own texture
// array; the Direct3D 12 path (render/portable_actors.h) hands the same to the module (rhi::Actors).

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "assets/character.h"
#include "assets/texture_overrides.h"
#include "render/actor_constants.h"
#include "render/actor_surface.h"
#include "render/camera_fade.h"
#include "render/culling.h"
#include "render/point_shadows.h"
#include "render/texture_use.h"

namespace hailstone::assets { class MaterialAnimation; }

namespace hailstone::render {

// One vertex as actor.vert, actor_shadow.vert and actor_mirror.vert take it (locations 0 to 6).
struct ActorVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    std::array<std::uint16_t, 4> bones;
    glm::vec4 weights;
    glm::vec2 uv2;
    std::uint32_t tangent; // assets/mesh_tangents.h, packed (R8G8B8A8_SNORM), in the vertex's skin space; 0: none
};
static_assert(sizeof(ActorVertex) == 68);
static_assert(offsetof(ActorVertex, normal) == 12 && offsetof(ActorVertex, uv) == 24 &&
              offsetof(ActorVertex, bones) == 32 && offsetof(ActorVertex, weights) == 40 &&
              offsetof(ActorVertex, uv2) == 56 && offsetof(ActorVertex, tangent) == 64);

// The mesh's vertices as the shaders take them, as bytes (for an upload).
std::vector<std::byte> actor_vertex_bytes(const assets::CharacterMesh& mesh);

// The pass a part is drawn in: its pipeline (depth written, blended, additive).
enum class ActorPass : std::uint8_t { Opaque, Blended, Additive };

// A part of a mesh as it is drawn: its index range, its textures' slots in the renderer's array (0: none, drawn white)
// and its look.
struct ActorPart {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t texture = 0;
    std::vector<std::uint32_t> frames;
    std::uint32_t frame_delay_ms = 0;
    ActorPass pass = ActorPass::Opaque;
    float alpha_ref = 0.0f;
    float opacity = 1.0f;
    std::uint32_t tint = 0; // 0xAARRGGBB, high byte 0 = none
    std::uint32_t texture2 = 0xffffffffu; // SkinMeshLuclin's tinted second layer, or none
    std::uint32_t normal_map = 0, rough_map = 0; // a texture pack's maps' slots (0 = none)
    ActorSurface surface; // native EQG armor maps and highlight; other materials keep the old path
    bool native_surface = false;
    // An M2 batch's colour, transparency and texture motion, sampled into its surface record each frame.
    std::shared_ptr<const assets::MaterialAnimation> animation;
    bool two_sided = false;
    bool fog = true;
    bool lit = true;
    bool armor = false; // assets::Material::armor: Armor Minimum Brightness and Dye Boost apply
    assets::AttachmentSlot slot = assets::AttachmentSlot::Body;
};

// Only the colour passes see a camera fade. Keep the original pose and material for shadows and reflections.
inline bool actor_gear_fades(const CameraFade& fade) {
    return fade.primary < 1.0f || fade.secondary < 1.0f || fade.head < 1.0f;
}

// A texture a part draws with, and how it is read (a colour texture, or a texture pack's map of `name`).
struct ActorTextureRef {
    std::string name;
    bool masked = false;
    TextureUse use = TextureUse::Color;
    std::optional<assets::TextureMap> map;
    bool environment = false; // a DDS cube converted to an octahedral 2D texture
    std::shared_ptr<const std::string> item_archive{};
    std::string key() const; // the texture's identity: two references with one key read the same image
};

// A part before its textures have slots: the part (all but its slots) and the textures it names.
struct ActorPartPlan {
    ActorPart part;
    bool packed_normal = false, glow = false;
    std::vector<ActorTextureRef> frames;
    ActorTextureRef normal, rough;
    std::optional<ActorTextureRef> texture2;
    std::optional<ActorTextureRef> native_normal, auxiliary_surface, coverage, secondary;
};

// The drawn parts of `mesh` (its invisible ones and those without a texture left out), in the mesh's order.
std::vector<ActorPartPlan> plan_actor_parts(const assets::CharacterMesh& mesh);

// The part of `plan` with its textures' slots: `slot(ref)` gives a reference's (0: none).
template <class Slot>
ActorPart resolve_actor_part(const ActorPartPlan& plan, Slot&& slot) {
    ActorPart part = plan.part;
    for (const auto& frame : plan.frames) part.frames.push_back(slot(frame));
    part.texture = part.frames.front();
    if (plan.texture2) {
        const auto second = slot(*plan.texture2);
        if (second != 0 || (part.surface.slots.z & kActorSurfaceBanner) == 0) part.texture2 = second;
    }
    part.normal_map = slot(plan.normal);
    part.rough_map = slot(plan.rough);
    if (plan.native_normal) part.surface.slots.x = slot(*plan.native_normal);
    if (plan.auxiliary_surface) part.surface.slots.y = slot(*plan.auxiliary_surface);
    if (plan.coverage) {
        part.surface.slots.w = slot(*plan.coverage);
        if (part.surface.slots.w != 0) part.surface.slots.z |= kActorSurfaceCoverage;
    }
    if (plan.secondary) part.surface.slots.w = slot(*plan.secondary);
    if (part.surface.slots.x != 0) {
        if (plan.packed_normal) part.surface.slots.z |= kActorSurfacePackedNormal | kActorSurfaceSpecular;
        if (plan.glow) part.surface.slots.z |= kActorSurfaceGlow;
    }
    // A missing optional map keeps the pack normal / unreflected surface; slot zero is the white placeholder.
    if (plan.auxiliary_surface && plan.auxiliary_surface->environment && part.surface.slots.y != 0 &&
        part.surface.params.z > 0.0f)
        part.surface.slots.z |= kActorSurfaceReflective;
    return part;
}

// A model's part boundaries by pass (opaque, blended, additive) from its parts sorted by pass: the parts of pass p
// are [offsets[p], offsets[p + 1]).
template <class Parts>
std::array<std::size_t, 4> actor_pass_offsets(const Parts& parts) {
    std::array<std::size_t, 4> offsets{};
    for (const auto& part : parts) ++offsets[static_cast<std::size_t>(part.pass) + 1];
    for (std::size_t i = 1; i < offsets.size(); ++i) offsets[i] += offsets[i - 1];
    return offsets;
}

// A model's radius at rest about its origin, at scale 1: what of a light round it lies within its body (the lamps'
// shadows' near distance, render::actor_shadow_near; a moving light's cube leaving out who holds it).
float actor_rest_radius(const assets::CharacterModel& model);

// Pose for the camera (null: always) or a shadow within the shadow clip. Without the sun, an offscreen
// actor needs a GPU pose only for a light whose active sphere it reaches. Attachments pose on demand.
bool actor_needs_pose(const Frustum* view, const glm::vec3& center, float radius, bool sun,
                      const glm::vec3& shadow_from, float shadow_reach, const PointShadowReach& points = {},
                      bool* visible = nullptr);

// The parts drawn in `pass` (0 opaque, 1 blended, 2 additive): a faded actor draws its opaque parts in the blended
// pass, ahead of its blended ones and in the same order, and none in the opaque pass. `fading_parts`, an actor some of
// whose opaque parts may fade (animated or blocking the view): the blended pass runs over its opaque parts too, for
// actor_part_in_pass to pick them.
inline std::pair<std::size_t, std::size_t> actor_pass_part_range(const std::array<std::size_t, 4>& offsets, int pass,
                                                                 bool faded, bool fading_parts = false) {
    const auto p = static_cast<std::size_t>(pass);
    std::size_t first = offsets[p], end = offsets[p + 1];
    if (faded && pass == 0) end = first;
    if ((faded || fading_parts) && pass == 1) first = 0;
    return {first, end};
}

// Whether a part in actor_pass_part_range's range for `pass` is drawn there: an opaque part fading on its own
// (`part_faded`: an M2 batch's alpha under kActorSurfaceFadedAlpha) in the blended pass alone, ahead of the blended
// parts as a faded actor's opaque parts are; any other in its range.
inline bool actor_part_in_pass(int pass, bool opaque_part, bool actor_faded, bool part_faded) {
    return actor_faded || !opaque_part || part_faded == (pass != 0);
}

// The opaque pass is swept once per rasteriser state, each sweep in actor_opaque_order, instead of setting the cull
// mode and front face part by part: on AMD each change rolls the GPU context, and hundreds of rolls a frame stalled the
// pass. The groups, in drawing order: one-sided parts of EQ-wound meshes, one-sided parts of EQG (mirrored) meshes,
// then all two-sided parts, whose front face nothing reads (no culling; the actor shaders read no gl_FrontFacing, the
// pipelines have no stencil or depth bias). Only depth ties between a part of one group and a part of another can tell
// this order from the per-character one.
inline constexpr int kActorOpaqueStateGroups = 3;
inline int actor_opaque_state_group(bool two_sided, bool eqg) { return two_sided ? 2 : eqg ? 1 : 0; }
// With the solid parts' pipeline (actor_solid.frag): they are swept first, then the parts with an alpha test in groups
// of their own, after which a GPU with tile memory has to shade what they are tested over.
inline int actor_opaque_state_group(bool two_sided, bool eqg, float alpha_ref) {
    return actor_opaque_state_group(two_sided, eqg) + (alpha_ref > 0.0f ? kActorOpaqueStateGroups : 0);
}

// The order the opaque pass is drawn in: the instances' indexes by their centres' distance from `camera`, nearest
// first, so a character in front fills the depth first and the ones behind it are not shaded where it covers them.
// Ties go by spawn id (`ids`, one per centre; empty: none), then by index: the same every frame and every run. A
// centre whose distance is not finite goes last. Only the opaque pass: the blended and additive ones keep the
// instances' order, which the picture depends on.
void actor_opaque_order(std::span<const glm::vec3> centers, std::span<const std::uint32_t> ids,
                        const glm::vec3& camera, std::vector<std::size_t>& order);

// A shadow pass's draws for a mesh: one per opaque part, but consecutive parts that read no texture there and whose
// index ranges join are one draw. The shadow shaders read the texture only for alpha_ref above 0 (actor_shadow.frag,
// actor_point_shadow.frag); nothing else they read differs between parts (the bone offset is the instance's, the
// pipeline has no culling), so a joined draw rasterises the same triangles in the same order. Made once per mesh, in
// its parts' order.
struct ActorShadowPart {
    std::uint32_t first_index = 0, index_count = 0;
    bool opaque = false; // in the opaque pass: the shadows draw no other
    float alpha_ref = 0.0f;
};
struct ActorShadowDraw {
    std::uint32_t first_index = 0, index_count = 0;
    std::uint32_t part = 0; // its first part: the texture and alpha test it is pushed with
};
std::vector<ActorShadowDraw> actor_shadow_draws(std::span<const ActorShadowPart> parts);
// The same of a mesh's parts.
std::vector<ActorShadowDraw> actor_shadow_draws(std::span<const ActorPart> parts);

// The colour passes' push block for a part of an instance drawn from `bone_offset`: its texture at `time_ms` with a
// texture pack's maps, its tint (an armour piece's with Dye Boost, `dye_boost` percent), its second layer, and its
// material: the alpha test, its opacity times the instance's `alpha`, its record in the frame's surface table
// (`surface`, 0: the plain material) with its lit and fog flags, and its part flags.
ActorPush actor_part_push(const ActorPart& part, std::uint32_t bone_offset, std::uint32_t surface, float alpha,
                          std::uint64_t time_ms, int dye_boost, float camera_opacity = 1.0f);
// The shadow and reflection passes' push block for a part (actor_shadow.frag, actor_point_shadow.frag,
// actor_mirror.frag): its texture at `time_ms`, its alpha test, its surface record (`surface`, 0: none) and opacity 1.
ActorPush actor_shadow_push(const ActorPart& part, std::uint32_t bone_offset, std::uint32_t surface,
                            std::uint64_t time_ms);

} // namespace hailstone::render
