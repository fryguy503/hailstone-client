#pragma once

// The zone's CPU build, apart from any graphics API: ZoneRenderer::prepare's geometry, draws by material, culling
// chunks, instanced placements, animations, textures by slot and light grid (build_zone), and the predicates that sort
// its draws into passes. The Vulkan renderer (render/zone_renderer.h) uploads and draws it; the draw-list modules'
// zone (render/rhi.h) is to be built from it too.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/object_animation.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/zone_flora.h"
#include "render/detail_reach.h"
#include "render/ground_layers.h"
#include "render/ground_levels.h"
#include "render/horizon.h"
#include "render/light_grid.h"
#include "render/lod_bands.h"
#include "render/texture_use.h"
#include "render/zone_geometry.h"
#include "render/zone_texture_stream.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets {
struct Zone;
struct Mesh;
}

namespace hailstone::render {

// One of the land's materials (render/horizon.h): the zone's plain material it borrows, mapped flat with the zone's
// own texture scale and wound as the zone winds its own, under one colour (the level ground's median baked light).
struct HorizonLook {
    std::vector<std::string> frames;
    std::uint32_t delay = 0;
    bool two_sided = false;
    bool front_ccw = false;
    float density = 0.0f; // texture units a world unit
    bool flip = false;    // the zone's own faces up the other way round
    std::uint32_t color = 0xffffffffu;
    bool valid() const { return !frames.empty() && density > 0.0f; }
};

// What the land round a zone was built from (ZoneRenderer::horizon_build): the field (its grid and lines; how far
// each square lies past the zone's edge), its ground and rock materials.
struct HorizonBuild {
    HorizonField field;
    HorizonSkyline skyline;
    // Its ground near the zone's edge that grows the zone's grass (render::horizon_lawn_ground), drawn with `ground`.
    assets::FloraExtraGround lawn;
    HorizonLook ground, rock;
};

// Whether a placed object is a plant the wind moves (the modern look's sway): assets::is_plant.
using assets::is_plant;
// How tall a mesh stands (its vertices' highest z less their lowest), 0 for none.
float mesh_height(const assets::Mesh& mesh);
// A placed plant at least this tall (its mesh's height times its placement's scale) is a tree: the land's trees are
// the zone's own (render::horizon_trees).
inline constexpr float kLandTreeMinHeight = 20.0f;

struct ZoneRenderOptions {
    // initial.Defaults.MultiPassLighting (render::read_multipass_lighting):
    // the zone's point lights shade zone geometry whose effect has a
    // multi-pass (MPL) triple. Off draws the single-pass path, where the
    // region shaders' point lights are zero.
    bool multipass_lighting = false;
    // The current zone, whose lights the point shadows (render/point_shadows.h) are made for: each light carries its
    // shadow key (render::point_shadow_keys), so the shaders find its shadow without searching. Off, its lights take no
    // shadow.
    bool light_shadow_keys = false;

    // The classic regions' detail passes, and a texture pack's normal and roughness maps.
    bool details = true;
    bool material_maps = true;
    // The ground reads its detail layers itself (render/ground_layers.h), in both lightings; the layers a ground cannot
    // show stay draws. For a renderer whose shaders read ZoneBuild::ground_layers.
    bool ground_layers = false;
    bool classic_ground = false; // painted paths and contact shading on classic terrain
    bool classic_canopy = false; // layered foliage for classic placed trees
    bool classic_relief = false; // inferred height on original timber and masonry
    bool classic_detail = false; // procedural grain on original WLD textures in modern lighting
    // Asked between meshes and materials while preparing: true stops it, and prepare() returns null. Unset: never.
    std::function<bool()> cancelled;
    // The current zone: trees on its land's woods (render::horizon_trees), the zone's own drawn far.
    bool land_trees = true;
    // The current zone: where its land's worn terrain is cached (render::horizon_terrain; cache/terrain/<server>/
    // <zone>.bin, app::terrain_cache_path); empty: worn on every load, not kept.
    std::filesystem::path terrain_cache;
    // Called once while preparing, on the preparing thread, when the land round the zone is final (null: none), so what
    // grows on it can be made while the rest is prepared.
    std::function<void(const std::shared_ptr<const HorizonBuild>&)> land_ready;
    // Share large repeated static meshes with identical baked light. Off keeps the per-placement geometry.
    bool instance_static_props = true;
    // The most threads the draws are cut into chunks on, the caller's among them. 0: up to 4, at most half the
    // hardware's.
    unsigned threads = 0;

    // The same zone gives the same build with both. The callbacks do not count, nor do the threads.
    bool same_build(const ZoneRenderOptions& o) const {
        return multipass_lighting == o.multipass_lighting && light_shadow_keys == o.light_shadow_keys &&
               details == o.details && material_maps == o.material_maps && ground_layers == o.ground_layers &&
               land_trees == o.land_trees && terrain_cache == o.terrain_cache &&
               instance_static_props == o.instance_static_props && classic_ground == o.classic_ground &&
               classic_canopy == o.classic_canopy && classic_relief == o.classic_relief &&
               classic_detail == o.classic_detail;
    }
};

// CRender::ReadIniRenderSettings @0x10098350 and CDisplay::InitWorld: true
// when initial.Defaults.MultiPassLighting starts with t, T or 1. The
// original also needs a ps_1_1 card with a stencil depth format, which every
// Vulkan device here is taken to have.
bool multipass_lighting_setting(std::string_view value);
// The shared options captured at startup.
ZoneRenderOptions zone_render_options(const GameDir& game);

// The EQG effects' scroll time k for a scene time in ms: a_fTime =
// (T mod 100000) x 0.001 s (CRender::SetEffectSceneConstants @0x10088c70),
// k = fmod(a_fTime, 100). A slide offset is k x e_fSlide texture units.
float effect_scroll_seconds(std::uint64_t scene_ms);

// How much a placed plant of `height` units bends in the wind at its top (world units at full strength; lighting.glsl
// wind_offset) and how much its leaves flutter. A replacement with levels of detail (a generated tree,
// docs/graphics.md "Generated trees") does not flutter, and sways only with its sway heights (assets::Mesh::
// sway_heights: each branch with its needle sprays and clump moves as one piece), else stands still: its crown is many
// small crisp sprays crossing each other, and a sway by each vertex's own height (or a flutter) moved crossing cards
// apart, leaves flipping back and forth up close; the game's few big soft cards hide the same motion.
struct PlantSway {
    float bend = 0.0f, flutter = 0.0f;
};
PlantSway plant_sway(const assets::Mesh& mesh, float height);

// Supply the device limits when preparing a zone with private BC textures. Zero keeps complete images.
struct ZoneStreamLimits {
    std::uint32_t max_side = 0;
    std::uint64_t detail_bytes = 0;
    bool operator==(const ZoneStreamLimits&) const = default;
};

// zone.frag's effects (ZoneDraw::mode).
namespace zone_mode {
enum Mode : std::uint32_t {
    kClassic = 0, kTerrainTile = 1, kWaterFall = 2, kLava = 3, kRegionTerrain = 4, kWater = 5, kWldDetail = 6
};
}

// Where an instanced replacement model stands (zone.vert's per-instance inputs, lighting.glsl instance_point): its
// placement's transform, model to world, as the rows of a 3 x 4 matrix; the normal matrix's rows, the first's w how
// much the sway's distances scale, the second's w an animated object's motion (ZoneBuild::motions, 0: none); and
// what its vertex colours are multiplied by (the placement's baked light). The buffer's first is the identity, for the
// zone's own geometry.
struct ZoneGpuInstance {
    glm::vec4 row[3]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    glm::vec4 normal_row[3]{{1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    glm::vec4 tint{1.0f};
};
static_assert(sizeof(ZoneGpuInstance) == 112);

// Which of the scene's passes draws a material: the opaque (and alpha-tested), the blended or the additive.
enum class ZonePass : std::uint8_t { Opaque, Blended, Additive };
// A surface on a water or lava region's top (classic zones, by the regions under and over each triangle), or
// an EQG water effect: the modern lighting draws them as liquids.
enum class ZoneLiquid : std::uint8_t { None, Water, Lava };

struct ZoneDraw {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::vector<std::uint32_t> frame_slots; // texture slots; more than one = animated
    std::uint32_t frame_delay_ms = 0;
    bool animated_cutout = false;
    std::array<std::uint32_t, 4> extra_slots{}; // the effect's other textures (shader slots 1..4)
    std::uint32_t mode = 0;                    // zone.frag's effect
    std::uint32_t maps = 0; // a texture pack's normal map slot | roughness map slot << 16 (kClassic; 0 = none)
    std::uint32_t height_slot = 0; // a texture pack's height map (kClassic, opaque, with maps; 0 = none)
    ZonePass pass = ZonePass::Opaque;
    float alpha_ref = 0.0f;
    float opacity = 1.0f;
    bool two_sided = false;
    bool front_ccw = false;
    bool fog = true;
    bool lit = true;
    bool multipass = false; // add the point lights (MPL path)
    ZoneLiquid liquid = ZoneLiquid::None;
    bool flame = false; // a placed object's flame mesh: set_hide_flames leaves it out
    bool distant = false; // the land round the zone: no shadows; set_distant
    // The land's trees (render::horizon_trees, render/tree_impostor.h): an instanced model drawn as the land is,
    // with no shadows and shown by set_distant, but from the shared index buffer.
    bool land_trees = false;
    bool cover_prop = false; // static instance or a stationary replacement
    bool moving = false; // an instanced object's animated parts, with bounds spanning all its poses
    // The current zone's land splatted with rock and sand by its vertices' weights (uv2; zone.frag kLandSplat):
    // extra_slots[0] the rock's texture, [1] the sand's.
    bool land_splat = false;
    // Classic ground whose corners name its detail layers (ZoneRenderOptions::ground_layers), in both lightings.
    bool ground_layers = false;
    std::vector<std::uint32_t> layer_slots; // the textures of the layers its ground shows
    glm::vec4 slide{0.0f}, extra{0.0f}, extra2{0.0f}, extra3{0.0f}, extra4{0.0f};
    float param_z = 0.0f;
    std::uint32_t surface = 0; // the modern lighting's surface maps (kNormalMap, kSpecular, kReflective)
    std::uint32_t first_chunk = 0; // its chunks in ZoneBuild::chunks
    std::uint32_t chunk_count = 0;
    bool wrote_depth = false; // the material had at least one run in this frame's depth prepass
    bool skipped = false; // the pre-pass left out blocks of it this frame, for draw_depth_late
    glm::vec3 box_min{0.0f}, box_max{0.0f}; // round all of them: a draw wholly out of view tests no chunk
    // Coarse bounds around consecutive tree placements. A visible group still checks
    // each tree's own bounds and detail band. Ends are relative to first_chunk.
    struct Grove {
        glm::vec3 low, high;
        std::uint32_t end;
    };
    std::vector<Grove> groves;
    // A model's level of detail (render/lod_bands.h): its chunks show only within its band
    // (lod_shows).
    LodBand lod;
    // An instanced model's number + 1 (0: expanded geometry). A chunk uses all the draw's indices and
    // a consecutive range of placements starting at Chunk::instance.
    std::uint32_t instanced = 0;
    std::int32_t ground = -1; // while building: the refined ground's coarser levels, -1 none
};

// Each draw's triangles in pieces of the zone with their bounding box, in draw order and, within a draw, in index
// order: the culling's unit. The opaque draws' are by 128-unit cell; the blended and additive draws keep their
// triangles' order, cut into runs that stay within a cell's size. The boxes take in how far the plants sway.
struct ZoneChunk {
    std::uint32_t draw = 0;
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    glm::vec3 box_min{0.0f}, box_max{0.0f};
    bool sways = false; // some of its vertices sway in the wind
    bool scenery = false; // the land's moving scenery (zone.vert scenery_position)
    std::uint32_t instance = 0; // in the instance buffer (0: the identity, the zone's own geometry)
    std::uint32_t instance_count = 1; // neighbouring identical static props may share a culling box
    DetailBox detail; // a detail layer's chunk: round its batches' boxes
    // The ground block it stands in (ZoneBuild::ground_cells), and its indices at levels 1 and 2
    // (render/ground_levels.h). Without levels they are its own.
    std::uint32_t cell = kNoGroundCell;
    std::array<IndexRange, 2> coarse{};
};

// An animated object's moving node (assets/object_animation.h): motion k (>= 1) is node motions[k - 1].node of
// animations[motions[k - 1].animation]; an instance's normal_row[1].w names the motion its object space goes through
// before its placement (0: none).
struct ZoneMotion {
    std::uint32_t animation = 0;
    std::uint16_t node = 0;
};

// A texture pack's image whose finer levels stream in as the camera nears it (render/zone_texture_stream.h): only
// its coarse levels in ZoneBuild::images at first.
struct ZoneStreamEntry {
    std::uint32_t slot = 0;
    assets::PackMipSource source;
    unsigned coarse = 0;
    unsigned fade = 0; // minimum LOD in quarter levels on the full image
};
struct ZoneStreamPlan {
    std::vector<ZoneStreamEntry> entries;
    std::vector<zone_stream::Demand> demand;
    std::vector<std::size_t> order;
    std::vector<std::size_t> by_slot;
    std::uint64_t limit = 0;
};

// One zone texture image waiting for its upload, and whether its final mip levels are already in `image`.
// `use` stays the material's; the upload uses TextureUse::Data when levels_final (prepare_zone_texture_levels,
// render/zone_renderer.h; build_zone leaves both fields below as they are). `ray_tint` is the colour ray lighting
// measures from the decoded image before its mip levels are prepared: its own 1x1 last mip, else grey.
struct ZoneTextureImage {
    assets::Image image;
    TextureUse use = TextureUse::Data;
    bool levels_final = false;
    unsigned ray_tint = 0x808080;
};

// The land round the zone's chunks are cells this size.
inline constexpr float kZoneDistantChunk = 256.0f;

struct ZoneBuild {
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now(); // for the build's log lines
    std::vector<ZoneGpuVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<ZoneDraw> draws;
    std::vector<ZoneGpuInstance> instances; // the identity, then the instanced models' placements
    std::vector<ZoneMotion> motions;
    std::vector<assets::ObjectAnimation> animations;
    std::size_t animated_instances = 0;
    std::vector<ZoneChunk> chunks; // the draws', then solid's
    std::size_t draw_chunks = 0;
    std::size_t triangles = 0; // as drawn, each instance's counted
    // The draws that cast an untextured shadow (zone_casts_untextured) merged, one chunk a cell
    // (render/shadow_chunks.h): its chunks follow the draws' in `chunks`, its indices the draws'. Only its chunk
    // fields are set.
    ZoneDraw solid;
    std::vector<GroundCell> ground_cells; // the blocks with refined ground, by ZoneChunk::cell
    std::vector<GroundLayer> ground_layers{1}; // by a corner's number (render/ground_layers.h); 0 is none
    using Image = ZoneTextureImage;
    std::unique_ptr<ZoneStreamPlan> streaming; // null: every image complete
    std::vector<Image> images; // by texture slot; slot 0 plain white
    std::size_t pack_map_lookups = 0;
    std::size_t absent = 0, undecodable = 0, out_of_slots = 0;
    std::vector<std::byte> lights; // the light grid's header and GPU lights
    std::vector<float> lamp_keys;  // each light's shadow key, as in its GPU light (point_shadow_keys; 0 none)
    ParticleLampGrid particle_lamps;
    HorizonLand horizon;                               // the land round the zone
    std::shared_ptr<const HorizonBuild> horizon_build; // what it was built from
};

// Builds `zone` into `out` (empty), on any thread. `max_images`: the device's sampled image limit. False when
// options.cancelled stopped it. `drop_empty_leaves`: for a scene of one sample a pixel (render/leaf_sheets.h).
bool build_zone(ZoneBuild& out, const assets::Zone& zone, const ZoneRenderOptions& options, std::uint32_t max_images,
                ZoneStreamLimits limits = {}, bool drop_empty_leaves = false,
                std::uint32_t refine_above = kMaxLightsPerCell);
// The light grid of `zone`'s lights into `out` (lights, lamp_keys, particle_lamps); `shadow_keys` as
// ZoneRenderOptions::light_shadow_keys.
void build_zone_light_grid(ZoneBuild& out, const assets::Zone& zone, bool shadow_keys,
                           std::uint32_t refine_above = kMaxLightsPerCell);
// What a step of the zone's build leaves in memory (debug level), the time from `start`.
void zone_build_mark(const char* phase, std::chrono::steady_clock::time_point start);

// Whether the depth pre-pass draws `d`, and the colour pass then tests it equal: the opaque pass's draws but the
// water, which the modern lighting draws blended after the opaque scene.
inline bool zone_in_depth_prepass(const ZoneDraw& d) { return d.pass == ZonePass::Opaque && d.liquid != ZoneLiquid::Water; }
// Classic water can have an opaque source material. Like the depth prepass, shadow casters exclude it.
inline bool zone_casts_shadow(const ZoneDraw& d) {
    return zone_in_depth_prepass(d) && !d.flame && !d.distant && !d.land_trees;
}
// These draws go into ZoneBuild::solid. A level of detail is drawn on its own so its shadow changes level with it.
inline bool zone_casts_untextured(const ZoneDraw& d) {
    return zone_casts_shadow(d) && !(d.alpha_ref > 0.0f) && !d.lod.banded() && d.instanced == 0;
}
inline bool zone_casts_instanced_cover(const ZoneDraw& d) {
    // The cached map outlives changes to the camera's scene LOD. Use the finest roof once.
    return d.cover_prop && zone_casts_shadow(d) && !(d.alpha_ref > 0.0f) && d.lod.level == 0;
}
// Tile overlays repeat their opaque base's depth. If drawn after water they paint over its reflection.
inline bool zone_blended_ground(const ZoneDraw& d) {
    return d.pass != ZonePass::Opaque && (d.mode == zone_mode::kWldDetail || d.mode == zone_mode::kTerrainTile);
}
// The blended classic draws, sorted back to front by chunk.
inline bool zone_sort_alpha(const ZoneDraw& d) {
    return d.pass == ZonePass::Blended && d.mode == zone_mode::kClassic && d.liquid == ZoneLiquid::None && !d.distant &&
           !d.land_trees;
}
// WLD details blend in the opaque group, including over bases that may leave depth clear.
inline bool zone_blends_background(const ZoneDraw& d) {
    return d.mode == zone_mode::kWldDetail && d.pass != ZonePass::Opaque;
}

} // namespace hailstone::render
