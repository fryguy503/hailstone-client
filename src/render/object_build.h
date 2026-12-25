#pragma once

// The world objects' CPU build (doors, lifts, ground objects), apart from any graphics API: a model's vertices,
// bounds and flames (build_object_geometry), the textures it needs and their keys in the slot table
// (list_object_texture_sources, ObjectTextureSource::decode), and its parts by pass with their slots
// (build_object_parts). The Vulkan renderer (render/object_renderer.h) uploads and draws it; the draw-list modules'
// objects (render/rhi.h) are to be built from it too.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/texture.h"
#include "assets/zone_fires.h"
#include "render/caster_bounds.h"
#include "render/material_state.h"
#include "render/object_surface.h"
#include "render/texture_use.h"

namespace hailstone::assets { struct Mesh; }

namespace hailstone::render {

// A vertex of object.vert (locations 0, 1, 2 and 4).
struct ObjectVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    std::uint32_t tangent = 0; // assets/mesh_tangents.h, packed (R8G8B8A8_SNORM); 0: none, the per-pixel frame
};
static_assert(sizeof(ObjectVertex) == 36);

// A model's geometry: its packed vertices, its bounding sphere and its flames (model space).
struct ObjectGeometry {
    std::vector<ObjectVertex> vertices;
    BoundingSphere bounds;
    std::vector<assets::FlameBox> flames; // assets::mesh_flames
};
ObjectGeometry build_object_geometry(const assets::Mesh& mesh);

// The slot table: a texture's key to its slot. Slot 0 is plain white, for anything that fails to load; a key held at
// 0 while its texture is decoded is a reservation (list_object_texture_sources).
using ObjectTextureSlots = std::unordered_map<std::string, std::uint32_t>;

// A colour texture's key: its identity (assets::texture_identity) and how the material reads it.
std::string object_texture_key(const std::string& name, const MaterialState& state);

// A texture a model needs that the slot table lacks: its colour (key), a texture pack's normal and roughness maps
// (normal_key, roughness_key: the first frame only), or a surface's native normal or environment map.
struct ObjectTextureSource {
    std::string name, key, normal_key, roughness_key;
    bool color = false, maps = false, masked = false, environment = false;
    TextureUse use = TextureUse::Color;
    std::optional<std::vector<std::byte>> bytes;
    std::optional<assets::Image> image, normal, roughness;
    std::string error;
    // Decodes `bytes` (then drops them) into the images, ready to upload (`gpu_mips`: the device makes the sRGB mips).
    void decode(bool gpu_mips);
};
// The textures `mesh` needs that `slots` lacks, appended to `out`, each key reserved in `slots` (held at 0) as it is
// added: every diffuse frame first, then the surfaces' maps. The bytes are left to the caller to read.
void list_object_texture_sources(const assets::Mesh& mesh, ObjectTextureSlots& slots,
                                 std::vector<ObjectTextureSource>& out);
// Lets go of the reservations among `sources` that no upload filled (still 0), so a later model asks for them again.
// Allocates nothing.
void forget_unfilled_object_textures(std::span<const ObjectTextureSource> sources, ObjectTextureSlots& slots);

// How a part is drawn: the opaque pass writes depth (cutouts too); the blended and additive ones after.
enum class ObjectPass : std::uint8_t { Opaque, Blended, Additive };

struct ObjectPart {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t texture = 0; // the first frame's slot
    std::uint32_t maps = 0;    // a texture pack's normal map slot | roughness map slot << 16 (0 = none)
    ObjectSurface surface;
    // An animated texture's frames (assets::Material::frames, all uploaded, texture is frames[0]) and its delay; one
    // frame, or no delay, is a still texture (object_frame_texture).
    std::vector<std::uint32_t> frames;
    std::uint32_t frame_delay_ms = 0;
    ObjectPass pass = ObjectPass::Opaque;
    float alpha_ref = 0.0f;
    float opacity = 1.0f;
    bool two_sided = false;
    bool fog = true;
    bool lit = true;
    bool flame = false; // a flame mesh (assets::flame_material_hue): hidden where the modern lighting draws its own
    // A shadow caster: opaque and alpha-tested parts, not flames; for the cover map (`cover`) the solid ones alone.
    bool casts(bool cover) const { return pass == ObjectPass::Opaque && !flame && (!cover || alpha_ref <= 0.0f); }
};

// `mesh`'s drawn parts, in pass order (stable), each texture's slot from `slot_for(key)`.
std::vector<ObjectPart> build_object_parts(const assets::Mesh& mesh,
                                           const std::function<std::uint32_t(const std::string&)>& slot_for);
// Has opaque or alpha-tested parts (the shadow casters).
bool object_parts_cast(std::span<const ObjectPart> parts);
// Has parts that need back-to-front order.
bool object_parts_blend(std::span<const ObjectPart> parts);
// Has parts that shelter the cover map.
bool object_parts_cover(std::span<const ObjectPart> parts);

// The slot part `part` shows at `time_ms` (its animated texture's frame).
inline std::uint32_t object_frame_texture(const ObjectPart& part, std::uint64_t time_ms) {
    return animated_texture_slot(part.frames, part.texture, time_ms, part.frame_delay_ms);
}

// A model as built: its parts and what the frame's plan reads of it (render/object_plan.h). The Vulkan renderer's
// model adds its buffers.
struct ObjectModel {
    std::vector<ObjectPart> parts;
    std::uint64_t cover_id = 0; // a solid model's identity across reallocations, 0 for none (object_parts_cover)
    bool front_ccw = false;     // assets::Mesh::front_ccw
    bool casts = false;         // object_parts_cast
    bool blends = false;        // object_parts_blend
    BoundingSphere bounds;      // model space
    std::vector<assets::FlameBox> flames; // model space
    bool drawable() const { return !parts.empty(); }
};
// Fills `model`'s parts and what follows from them, a new cover identity where they shelter the cover map.
void set_object_parts(ObjectModel& model, std::vector<ObjectPart> parts);

} // namespace hailstone::render
