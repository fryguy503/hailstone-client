#pragma once

// Renderer-independent geometry produced by the asset loaders (WLD now, EQG
// later). Coordinates are EQ world units in the files' own Z-up frame; the
// renderer converts to its own frame.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets {

enum class BlendMode : std::uint8_t {
    Opaque,
    Masked,        // alpha test: palette index 0 (BMP) or BC1/alpha < 0.5 is cut out
    Transparent25, // blended at 25/50/75% opacity
    Transparent50,
    Transparent75,
    Additive,
    Invisible,     // not drawn, but still solid for collision
};

// The EQG shader classes that decide render state (CMaterial::InitFromShaderName
// @0x10014660 -> CRender::SelectRenderEffectForMaterial @0x1008f0d0). EQG
// materials of these classes keep BlendMode Masked (Alpha, Chroma) or Additive
// (AddAlpha) for collision; the renderers draw them by this class.
enum class EqgShader : std::uint8_t {
    None,
    Alpha,     // Alpha_*: SRCALPHA/INVSRCALPHA, alpha test >= 16/255, no z-write
    Chroma,    // Chroma_*: alpha test >= 192/255, opaque, z-write
    AddAlpha,  // *AddAlpha*: ONE/ONE, alpha test >= 16/255, no z-write, fog off
    Water,     // SPL/RegionWater: SRCALPHA blend, alpha test, no z-write
    WaterFall, // SPL/RegionWaterFall: SRCALPHA blend, alpha test, no z-write; scrolling
    Terrain,   // SPL/RegionTerrain: opaque; two details weighted by the second UV set
    Lava,      // SPL/RegionLava: opaque; two scrolling layers
    Lava2,     // SPL Lava2: opaque; separate normal maps for crust and flow
    LavaH,     // SPL/RegionLavaH: harbingers.eqg water (formula not settled; drawn as Water)
    // A heightmap terrain tile (SPL/Terrain_NoDetail, _1Detail .. _3Detail and
    // their Bump variants; CRender::CreateTerrainTileNode @0x1008ff80): frames
    // hold the tile's ColorMap, EffectParams::textures {DetailMaskMap,
    // DetailColorMap0..2}, EffectParams::detail_scale the DetailScales and the
    // detail layer count.
    TerrainTile,
    // A zone-mesh class SelectRenderEffectForMaterial has no case for (Alpha
    // CG1/CB1/CBS1, opaque VSB and CBS_2UV): the batch fails and nothing draws.
    Unmapped,
    // Not an EQG class: a classic region's detail pass (SPL/RegionOldDetailSingle
    // and RegionOldDetailPalette), which the zone renderer makes from
    // Material::detail_layers (assets/wld_detail.h).
    WldDetail,
};

// The e_* material properties the EQG material shaders read.
struct EffectParams {
    glm::vec4 slide{0.0f}; // e_fSlide1X, e_fSlide1Y, e_fSlide2X, e_fSlide2Y: texture units per second
    // Extra textures by class: Water/LavaH {Normal0, Environment0};
    // Lava and zone Lava2 {Diffuse1, Normal0}; actor Lava2 {Diffuse1, Normal0, Normal1};
    // Terrain {Detail2, Coverage} (frames hold Detail1).
    std::vector<std::string> textures;
    glm::vec4 water_color1{1.0f}, water_color2{1.0f}, reflection_color{1.0f};
    float fresnel_bias = 0.0f, fresnel_power = 1.0f, reflection_amount = 0.0f;
    float uv_scale = 1.0f;       // e_fUVScale (water)
    float coverage_scale = 1.0f; // e_fCoverageScale (Terrain), e_fCoverageScale0 (MPL model surfaces)
    std::string coverage_map;   // MPL e_TextureCoverage0, sampled separately from the diffuse/normal map
    glm::vec4 detail_scale{1.0f, 1.0f, 1.0f, 0.0f}; // TerrainTile: DetailScale0..2, detail layer count
    // TerrainTile of a tile's second or later ecosystem: drawn over the first
    // with the ColorMap alpha (the DAT layer mask) as its opacity.
    bool overlay = false;
    bool empty_overlay = false; // the generated ColorMap has zero alpha everywhere, before any pack override
    // The opaque, Alpha and Chroma classes' surface maps (the modern lighting draws them; the original binds a
    // Normal map only with bump mapping on, InitFromShaderName): e_TextureNormal0 (a tangent-space normal map),
    // e_fShininess0 and e_fGloss0 (the scene's 40 and 0.2 when the material sets none), and e_fEnvMapStrength0
    // (stored doubled). `specular` / `reflective`: the shader name asks for a specular term (CBS*, MPL*SB, *GB,
    // *Full) or an environment reflection (CE1, CBSGE1).
    std::string normal_map;
    float shininess = 40.0f, gloss = 0.2f, env_strength = 0.0f;
    bool specular = false, reflective = false;
    // The packed CBGG1 / CBSG1 / CBSGE1 surface map: RG tangent normal, B self-illumination, A gloss. Other classes retain
    // their existing RGB normal interpretation; a missing map supplies neither the packed normal nor the glow.
    bool packed_normal = false, glow = false;
};

// A classic material's detail texture (assets/wld_detail.h): the file and the
// factor its pass multiplies the material's UVs by.
struct DetailLayer {
    std::string texture;
    float uv_scale = 1.0f;
};

// A material whose colour and texture coordinates change over time (an M2 batch's tracks), sampled as it is drawn.
// The sequence an M2 model blends out of (CM2Model::SetPrimaryBoneSequence @0x00826C40): `sequence` at `ms` into it,
// weighing `weight` (1 all of it, 0 none) against the sequence playing. A track on a global sequence does not blend.
struct SequenceBlend {
    std::size_t sequence = 0;
    std::uint32_t ms = 0;
    float weight = 0.0f;
};

class MaterialAnimation {
public:
    virtual ~MaterialAnimation() = default;
    // At `time_ms` on the scene's clock: the colour and alpha its texels are multiplied by, and the transform of its
    // texture coordinates (applied as glm::vec2(uv * glm::vec3(u, v, 1))).
    virtual void sample(std::uint64_t time_ms, glm::vec4& color, glm::mat3& uv) const = 0;
    // The same on M2 sequence `sequence` at `sequence_ms` into it, its global sequences at `time_ms` on the scene's
    // clock, blended from `from` when given: an M2 creature's part as a spawn's clip plays it (AnimationClip::
    // part_looks). False, leaving the outputs alone, for an animation that is not an M2 batch's.
    virtual bool sample_in(std::size_t sequence, std::uint32_t sequence_ms, std::uint64_t time_ms,
                           const SequenceBlend* from, glm::vec4& color, glm::mat3& uv) const {
        (void)sequence;
        (void)sequence_ms;
        (void)time_ms;
        (void)from;
        (void)color;
        (void)uv;
        return false;
    }
};

// Whether a Luclin model's body-slot material is an armour piece (Material::armor). An armour variant on (its name's
// material digits not 00: plate, Velious armour, a helm) is one, with or without a tint layer: without one the piece
// is a single armour texture, which shaders/actor.frag takes whole. Variant 00 is one only off the head and with a tint
// layer, whose alpha marks the clothing over the skin; without one it is bare skin, and the head's layers are the face.
inline bool luclin_armor_piece(bool head, bool has_tint_layer, bool armor_variant) {
    return armor_variant || (!head && has_tint_layer);
}

// Whether a part attached to a character (a helm, a Luclin body's plate and chain pieces, shoulder pads, bracers: the
// IT<number> models apply_armor_texture and the helms attach) is armour for Material::armor; hair, beards and facial
// attachments (<code>_HAIR_.., _FACIALHAIR_.., _FACIALATT_..) are not. The classic Luclin hair and beards are
// IT<number> models too: they come through game::ActorEnv::attach_feature, which never marks armour. `name` in upper
// case.
inline bool armor_attachment(std::string_view name) {
    if (name.size() < 3 || name.substr(0, 2) != "IT") return false;
    for (char c : name.substr(2))
        if (c < '0' || c > '9') return false;
    return true;
}

// Where a ground picture is moss or grass, by the zone's own ground map: kGrass, kMoss, kRock (a cliff's detail) or 0 for
// anything else, `width` x `height`, the picture's top row first.
struct GrassMap {
    static constexpr std::uint8_t kGrass = 1, kRock = 2, kMoss = 3;
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> grass;
    // `x`, `y` in [0, 1): across and down the picture.
    std::uint8_t at(float x, float y) const {
        if (width == 0 || height == 0 || grass.size() < std::size_t{width} * height) return 0;
        const auto cell = [](float f, std::uint32_t n) {
            return f > 0.0f ? std::min(static_cast<std::uint32_t>(f * static_cast<float>(n)), n - 1) : 0u;
        };
        return grass[std::size_t{cell(y, height)} * width + cell(x, width)];
    }
};

struct Material {
    std::string name;
    BlendMode blend = BlendMode::Opaque;
    // Texture file names inside the archives; more than one means an animated
    // texture that advances every frame_delay_ms.
    std::vector<std::string> frames;
    std::uint32_t frame_delay_ms = 0;
    // Luclin character materials (SkinMeshLuclin): the second texture, whose
    // alpha selects where its tinted colour replaces frames[0]; or empty.
    std::string tint_layer;
    // A worn armour piece (Hailstone's own, for Armor Minimum Brightness and Dye Boost): a classic model's
    // armour-slot material with an armour variant on, a helm, a robe; a Luclin model's body-slot material as
    // luclin_armor_piece says (with a tint layer, its alpha marks the armour within it); an attached armour model's
    // (armor_attachment) and a classic helm item's. Not set on an EQG body's own materials.
    bool armor = false;
    std::uint32_t raw_render_method = 0; // as stored, for debugging and later shader work
    // Drawn without back-face culling: WLD 0x30 flags bit 0, which
    // CMaterial::ResolveTransparency @0x100138d0 copies to the material's
    // +0x28 byte; D3DXMesh subsets with it draw with CULL_NONE.
    bool two_sided = false;
    EqgShader eqg_shader = EqgShader::None;
    EffectParams effect;
    // EQG: the effect has a multi-pass lighting (MPL) triple (the CB* and
    // CBS* classes); the zone's point lights then shade it when
    // MultiPassLighting is on.
    bool multipass_lighting = false;
    // Classic WLD detail passes over a zone region (assets/wld_detail.h): one
    // layer over the whole surface, or with `detail_palette` (the palette
    // map's file) the entries its pixels pick per vertex.
    std::vector<DetailLayer> detail_layers;
    std::string detail_palette;
    // An EQG terrain material's ground map (assets/eqg_zone.cpp, read_grass_maps): where the zone's own files lay moss
    // or grass on it. For the zone flora's +map rule only; null for every other material.
    std::shared_ptr<const GrassMap> grass_map;
    std::uint32_t banner_base_tint = 0; // a guild banner's cloth colour; tint_layer is its emblem on UV2
    // An M2 batch's: its colour, transparency and texture motion over time; null for every other material.
    std::shared_ptr<const MaterialAnimation> animation;
    // An additive one whose texels' alpha (and its animation's) scales what it adds (an M2's blend 4); else added
    // whole.
    bool additive_by_alpha = false;
    // An EQG item's own archive wins over other equipment packs with the same texture name.
    std::shared_ptr<const std::string> item_archive{};
};

// Only the cache key is qualified. Texture packs and decoders still see the authored member name.
inline std::string texture_identity(const std::string& name, const std::shared_ptr<const std::string>& archive) {
    return archive ? *archive + ":" + name : name;
}

struct Vertex {
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
    glm::vec2 uv{0.0f};
    std::uint32_t color = 0xffffffff; // baked vertex colour, RGBA8 packed as 0xAABBGGRR
    glm::vec2 uv2{0.0f};              // second UV set (EQG v3 meshes, heightmap detail UVs)
    std::uint32_t color2 = 0xffffffff; // second vertex colour (heightmap colour1), RGBA8
};

// A run of indices drawn with one material.
struct MeshPart {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t material = 0; // index into Mesh::materials
    bool solid = true;          // false: passable, no collision (EQG triangle flag bit 0)
    // A level of detail (a replacement model's, assets/gltf_mesh.h): drawn only from `lod_near` to `lod_far` world
    // units from the camera. lod_far 0: at every distance (the game's meshes).
    float lod_near = 0.0f, lod_far = 0.0f;
};

struct Mesh {
    std::string name;
    std::vector<Vertex> vertices; // final positions (mesh centre already added)
    std::vector<std::uint32_t> indices; // triangle list
    std::vector<MeshPart> parts;
    std::vector<Material> materials;
    // Winding of the front faces in this frame. WLD triangles are clockwise
    // from the front; EQG .ter/.mod triangles come out the other way round
    // here (found by testing; how the original handles them is not traced,
    // docs/unknowns.md). Renderers cull the back faces accordingly;
    // collision records take such triangles as (a, c, b) so that floors face
    // up by the original's normal rule (game/swept_sphere.h).
    bool front_ccw = false;
    // Heightmap terrain: drawn with heights truncated to 1/8 unit, as the
    // DLL packs them (z = trunc(height * 8) as a short, TerrainTileChunk_BuildVertices).
    bool heightmap_terrain = false;
    // Each vertex's uv2.x is the height (model z) it sways in the wind as, not its own (render/zone_renderer.cpp
    // sway_plant): a generated tree's branch, its needle sprays and its clump move as one piece (texpack/trees.h).
    bool sway_heights = false;
    // A flag's or banner's cloth: one per vertex, 1 for those the file's own animation moves (wld::MeshAnimation), or
    // without one (and in every EQG zone) the sheet's (assets/cloth_sheet.h), 0 for the pole's or bar's. Empty for every other mesh, but a
    // terrain mesh has it for the banners built into it (built_in_cloth). The wind ripples it (render/zone_geometry.h
    // flag_cloth, built_in_cloths).
    std::vector<std::uint8_t> cloth;
};

// A placed static object (ActorInstance) in a zone.
struct Placement {
    std::string actor;  // key into Zone::objects
    glm::mat4 transform{1.0f}; // object space -> world space, rotation and scale included
    // Per-vertex colours from the zone's object lighting, one per vertex of the
    // object's mesh, or empty to use the mesh's own colours.
    std::vector<std::uint32_t> vertex_colors;
};

struct PointLight {
    glm::vec3 position{0.0f};
    glm::vec3 color{1.0f};
    float radius = 0.0f;
};

// Whether a light read from a zone file is all finite numbers. A damaged file's NaN or infinity is left out at load,
// so the light grid never bins it (the original's files hold none).
inline bool finite_light(const PointLight& l) {
    return std::isfinite(l.position.x) && std::isfinite(l.position.y) && std::isfinite(l.position.z) &&
           std::isfinite(l.color.r) && std::isfinite(l.color.g) && std::isfinite(l.color.b) && std::isfinite(l.radius);
}

} // namespace hailstone::assets
