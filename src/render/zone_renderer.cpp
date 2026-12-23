#include "render/zone_renderer.h"
#include "core/path_utf8.h"
#include "render/horizon_scenery.h"
#include "render/zone_geometry.h"
#include "render/ray_lighting.h"
#include "render/actor_renderer.h"
#include "render/object_renderer.h"
#include "render/zone_visibility.h"
#include "render/lighting_plus.h"
#include "render/zone_texture_stream.h"
#include "render/zone_surface.h"
#include "assets/zone_cell.h"

#include <bit>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <future>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/dds_mips.h"
#include "assets/eqg.h"
#include "assets/ground_refine.h"
#include "assets/mesh_tangents.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/wld_detail.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "core/atomic_file.h"
#include "core/env.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/scene_light.h"
#include "game/view_distance.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/light_grid.h"
#include "render/material_state.h"
#include "render/shadow_chunks.h"
#include "render/tree_impostor.h"
#include "render/pipeline_objects.h"
#include "render/scene_shader.h"
#include "platform/process.h"

namespace hailstone::render {

namespace {
// The land's ground and rock come from the zone's terrain within this band of its box's edge (HorizonUse::edge_level):
// at least kLandEdgeBand units, or kLandEdgeShare of the box across.
constexpr float kLandEdgeBand = 400.0f;
constexpr float kLandEdgeShare = 0.12f;
// The grid the land's materials are measured on, and how far over the lowest surface of its square a slope may stand
// and still be rock (a roof or an overhang stands over a floor).
constexpr float kLandUseCell = 16.0f;
constexpr float kLandOverhang = 40.0f;
// A texture named as building material is not the land's rock or sand, whatever its triangles' shape (a second guard
// after the measures above: a city's roofs and a maze's walls stand by its edge).
bool built_texture(std::string name) {
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* word : {"roof", "brick", "wall", "tile", "floor", "plank", "wood", "shingle"})
        if (name.find(word) != std::string::npos) return true;
    return false;
}
}

namespace {
// What a step of the zone's build leaves in memory, so a build that holds much more than its geometry can be read
// (debug level). The time counts from the start of this build (Prepared::started).
void mark(const char* phase, std::chrono::steady_clock::time_point start) {
    if (!log::enabled(log::Level::Debug)) return;
    if (auto rss = platform::resident_memory())
        log::debug("zone build: {}: {:.0f} MB resident (+{:.2f}s)", phase, double(*rss) / (1024 * 1024),
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
}
} // namespace

float mesh_height(const assets::Mesh& mesh) {
    float lo = std::numeric_limits<float>::max(), hi = -lo;
    for (const auto& v : mesh.vertices) {
        lo = std::min(lo, v.position.z);
        hi = std::max(hi, v.position.z);
    }
    return hi > lo ? hi - lo : 0.0f;
}

namespace {

// Where an instanced replacement model stands (zone.vert's per-instance inputs, lighting.glsl instance_point): its
// placement's transform, model to world, as the rows of a 3 x 4 matrix; the normal matrix's rows, the first's w how
// much the sway's distances scale, the second's w an animated object's motion (ZoneRenderer::motions_, 0: none); and
// what its vertex colours are multiplied by (the placement's baked light). The buffer's first is the identity, for the
// zone's own geometry.
struct GpuInstance {
    glm::vec4 row[3]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    glm::vec4 normal_row[3]{{1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    glm::vec4 tint{1.0f};
};

GpuInstance make_instance(const glm::mat4& m, const glm::vec4& tint) {
    GpuInstance g;
    const glm::mat3 n = glm::transpose(glm::inverse(glm::mat3(m)));
    for (int r = 0; r < 3; ++r) {
        g.row[r] = glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
        g.normal_row[r] = glm::vec4(n[0][r], n[1][r], n[2][r], 0.0f);
    }
    // sway_plant measures a plant by its height: scaled with its up axis.
    g.normal_row[0].w = glm::length(glm::vec3(m[2]));
    g.tint = tint;
    return g;
}

// Some heightmaps place the same model at exactly the same transform more than once. Only suppress
// equivalent static, opaque draws. Collision, picking, effects and placement indices keep every record.
std::unordered_set<const assets::Placement*> duplicate_props(const assets::Zone& zone) {
    using Prop = const assets::Placement*;
    std::unordered_set<Prop> duplicates;
    if (!zone.from_eqg || zone.terrain.empty() || !zone.terrain.front().heightmap_terrain) return duplicates;
    auto hash = [](Prop p) {
        auto h = std::hash<std::string>{}(p->actor);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 3; ++r)
                h = h * 31 + std::hash<float>{}(p->transform[c][r]);
        return h;
    };
    auto equal = [](Prop a, Prop b) { return a->actor == b->actor && a->transform == b->transform; };
    std::unordered_set<Prop, decltype(hash), decltype(equal)> seen(0, hash, equal);
    seen.reserve(zone.placements.size());
    for (const auto& p : zone.placements) {
        if (!p.vertex_colors.empty() || seen.insert(&p).second) continue;
        const auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end() || zone.draw_objects.contains(p.actor) || zone.object_animations.contains(p.actor))
            continue;
        const auto& mesh = it->second;
        if (mesh.sway_heights || mesh.heightmap_terrain || mesh.parts.empty() || is_plant(p.actor, mesh)) continue;
        const auto opaque = [&](const assets::MeshPart& part) {
            if (part.material >= mesh.materials.size() || part.lod_near != 0 || part.lod_far != 0) return false;
            const auto& m = mesh.materials[part.material];
            return m.blend == assets::BlendMode::Opaque && m.eqg_shader == assets::EqgShader::None &&
                   m.frames.size() == 1 && !m.animation && assets::flame_material_hue(m) == assets::FlameHue::None;
        };
        if (std::all_of(mesh.parts.begin(), mesh.parts.end(), opaque)) duplicates.insert(&p);
    }
    return duplicates;
}

// Each material of an instanced mesh has a separate draw and culling boxes. Keep small props in the zone's
// merged batches. Require a saving of 128 KiB per model and 8 KiB per potential placement/part chunk, ignoring
// any further savings in the shadow indices.
bool share_static_prop(const std::string& actor, const assets::Mesh& mesh,
                       std::span<const assets::Placement* const> placements) {
    if (placements.size() < 4 || mesh.parts.empty() || mesh.heightmap_terrain || mesh.sway_heights) return false;
    // Keep the original batching threshold. Using the packed stride expands previously shared
    // meshes (notably in Plane of Knowledge), increasing both index storage and shadow work.
    constexpr std::size_t kVertexWeight = 80;
    const std::uint64_t bytes = mesh.vertices.size() * kVertexWeight + mesh.indices.size() * sizeof(std::uint32_t);
    const auto cost = placements.size() * sizeof(GpuInstance);
    const auto saved = bytes * (placements.size() - 1);
    if (saved < cost + 128 * 1024 || (saved - cost) / placements.size() / mesh.parts.size() < 8192) return false;
    if (is_plant(actor, mesh)) return false;
    // A missing WLD normal becomes world up in the expanded path. Putting that fallback in the model
    // would tilt it with the placement.
    for (const auto& v : mesh.vertices) {
        const float length2 = glm::dot(v.normal, v.normal);
        if (!(length2 > 0.0f) || !std::isfinite(length2)) return false;
    }
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size() || part.lod_near != 0 || part.lod_far != 0) return false;
        const auto& m = mesh.materials[part.material];
        if ((m.blend != assets::BlendMode::Opaque && m.blend != assets::BlendMode::Masked) ||
            m.eqg_shader != assets::EqgShader::None || m.frames.size() != 1 || m.animation ||
            assets::flame_material_hue(m) != assets::FlameHue::None) return false;
    }
    // A placement's colors replace the model's per vertex. Never substitute an average tint or move a plant's
    // wind origin. Rotation and uniform positive scale preserve the mesh's local tangent frame.
    const auto& colors = placements.front()->vertex_colors;
    if (!colors.empty() && colors.size() != mesh.vertices.size()) return false;
    for (const auto* p : placements) {
        if (p->vertex_colors != colors) return false;
        const glm::mat3 m(p->transform);
        const float scale2 = glm::dot(m[0], m[0]);
        if (!std::isfinite(scale2) || !(glm::determinant(m) > 1e-8f)) return false;
        const float tolerance = scale2 * 1e-4f;
        if (std::abs(glm::dot(m[1], m[1]) - scale2) > tolerance ||
            std::abs(glm::dot(m[2], m[2]) - scale2) > tolerance ||
            std::abs(glm::dot(m[0], m[1])) > tolerance || std::abs(glm::dot(m[0], m[2])) > tolerance ||
            std::abs(glm::dot(m[1], m[2])) > tolerance) return false;
    }
    return true;
}

// The generator keeps the tile for flora and for packs. A replacement ColorMap can supply coverage of its
// own, including a keyed variant or authored mips, so only skip the original at render preparation.
bool empty_tile_overlay(const assets::Zone& zone, const assets::Material& m) {
    if (m.eqg_shader != assets::EqgShader::TerrainTile || !m.effect.overlay || !m.effect.empty_overlay ||
        m.frames.size() != 1) return false;
    const auto& name = m.frames.front();
    const auto file = zone.generated_files.find(name);
    if (file == zone.generated_files.end()) return false;
    const auto& pack = assets::texture_overrides();
    if (pack.size() == 0) return true;
    const auto hash = pack.has_hashed() ? assets::texture_content_hash(file->second) : 0;
    return !pack.find(name, zone.name, hash, ".k") && !pack.find(name, zone.name, hash);
}

// Each vertex's tangent over the triangles of every list (assets/mesh_tangents.h).
void set_tangents(std::span<ZoneGpuVertex> vertices, std::span<const std::span<const std::uint32_t>> lists,
                  std::span<const std::uint8_t> selected = {}) {
    if (vertices.empty() || !assets::mesh_tangents_enabled()) return;
    std::vector<glm::vec3> positions(vertices.size()), normals(vertices.size());
    std::vector<glm::vec2> uvs(vertices.size());
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        positions[i] = vertices[i].position;
        normals[i] = vertices[i].unpack_normal();
        uvs[i] = vertices[i].uv;
    }
    const auto tangents = assets::mesh_tangents(positions, normals, uvs, lists, selected);
    for (std::size_t i = 0; i < vertices.size(); ++i)
        if (selected.empty() || selected[i]) vertices[i].tangent = assets::pack_tangent(tangents[i]);
}

// A placed plant's sway (zone.vert, lighting.glsl wind_offset): the higher a vertex stands above the plant's foot, the
// further it bends, as the square of its height (a stiff trunk, supple tips), up to plant_sway's bend at full wind;
// the vertices of its leaves (the masked parts) also flutter.
void sway_plant(const assets::Mesh& mesh, const glm::mat4& transform, std::span<ZoneGpuVertex> out) {
    if (out.empty()) return;
    float low = out[0].position.z, high = low;
    for (const auto& v : out) {
        low = std::min(low, v.position.z);
        high = std::max(high, v.position.z);
    }
    float height = high - low;
    if (!(height > 0.5f)) return;
    std::vector<bool> leaf(out.size(), false);
    for (const auto& part : mesh.parts) {
        if (part.material >= mesh.materials.size() || mesh.materials[part.material].blend != assets::BlendMode::Masked)
            continue;
        for (std::uint32_t i = 0; i < part.index_count; ++i) {
            std::uint32_t k = mesh.indices[part.first_index + i];
            if (k < leaf.size()) leaf[k] = true;
        }
    }
    glm::vec2 foot(transform[3]);
    const auto [bend, flutter] = plant_sway(mesh, height);
    // A mesh's own sway heights (assets::Mesh::sway_heights) are in its own frame: measured against its own lowest
    // and highest vertex, as a share of its height.
    const bool own = mesh.sway_heights && mesh.vertices.size() == out.size();
    float model_low = 0.0f, model_height = 1.0f;
    if (own) {
        float hi = mesh.vertices[0].position.z;
        model_low = hi;
        for (const auto& v : mesh.vertices) model_low = std::min(model_low, v.position.z), hi = std::max(hi, v.position.z);
        model_height = std::max(hi - model_low, 1e-3f);
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        float h = own ? std::clamp((mesh.vertices[i].uv2.x - model_low) / model_height, 0.0f, 1.0f)
                      : (out[i].position.z - low) / height;
        out[i].light_or_sway = glm::vec4(foot, bend * h * h, leaf[i] ? flutter * std::min(h * 2.0f, 1.0f) : 0.0f);
    }
}

// How far a vertex's sway (sway_plant) can move it, at most, for the culling boxes: lighting.glsl wind_offset leans it
// by wind.xy x wind.z x (0.35 + wind.w x gust + rock) x sway.z, and wind_at keeps wind.z <= 1 and wind.w <= 1.4, gust
// <= 1 and the rocking <= 0.35, so <= 2.1 x sway.z; its leaves flutter by <= 0.8 x 1.5 x sway.w. Rounded up.
float sway_reach(const glm::vec4& sway) { return 2.5f * sway.z + 1.5f * sway.w; }


// Matches the push_constant block in zone.vert / zone.frag.
struct PushConstants {
    glm::uvec4 tex;    // texture slots 0..3
    glm::uvec4 tex2;   // slot 4, mode, flags
    glm::vec4 params;  // alpha_ref, opacity, coverage scale, 0
    glm::vec4 slide;
    glm::vec4 extra;
    glm::vec4 extra2;
    glm::vec4 extra3;
    glm::vec4 extra4; // water: the reflection colour (rgb) and amount
};
constexpr std::uint32_t kUnlit = 1; // texture only (full-bright view, or COLOROP SELECTARG1)
constexpr std::uint32_t kNoFog = 2;
constexpr std::uint32_t kMultiPass = 4; // add the point lights
constexpr std::uint32_t kWaterSurface = 8; // a water surface (the modern lighting's water)
constexpr std::uint32_t kLavaSurface = 16;  // a lava surface
constexpr std::uint32_t kWaterCopies = 32;  // VkContext::begin_translucent's copies are readable
using zone_surface::kNormalMap;  // render/zone_surface.h, with the other EQG surface bits
using zone_surface::kSpecular;
using zone_surface::kReflective;
constexpr std::uint32_t kMolten = 512;      // modern: RegionLava drawn as lava (its texture's name says so)
constexpr std::uint32_t kEnergy = 1024;     // modern: RegionLavaH drawn as a glowing field
constexpr std::uint32_t kEnvMap = 2048;     // modern: slot 2 is the water's own environment (an octahedral map)
constexpr std::uint32_t kLodFading = 4096;  // a level of detail: extra3 its band (coverage.glsl lod_fade_samples)
// The current zone's land splatted with rock (slot 1) and sand (slot 2) by uv2 (render::HorizonMesh::splat).
constexpr std::uint32_t kLandSplat = 2097152;
constexpr float kLandRockScale = 0.5f;
using zone_surface::kAdditiveGlow; // render/zone_surface.h
// The depth pre-pass's flags: none of the shading's (bind_draw adds kLodFading, which decides discards, to both).
constexpr std::uint32_t kDepthOnlyFlags = 0;
constexpr VkColorComponentFlags kAllChannels =
    VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
static_assert(sizeof(PushConstants) <= 128);

// zone.frag's effects.
enum Mode : std::uint32_t {
    kClassic = 0, kTerrainTile = 1, kWaterFall = 2, kLava = 3, kRegionTerrain = 4, kWater = 5, kWldDetail = 6
};

Mode mode_of(assets::EqgShader s) {
    using assets::EqgShader;
    switch (s) {
    case EqgShader::TerrainTile: return kTerrainTile;
    case EqgShader::WaterFall: return kWaterFall;
    case EqgShader::Lava:
    case EqgShader::Lava2: return kLava; // RegionLava2's formula is not settled
    case EqgShader::Terrain: return kRegionTerrain;
    case EqgShader::Water:
    case EqgShader::LavaH: return kWater; // RegionLavaH's formula is not settled
    case EqgShader::WldDetail: return kWldDetail;
    default: return kClassic;
    }
}

// The effect parameters as a grouping key.
std::string effect_key(const assets::EffectParams& e) {
    std::string k;
    for (const auto& t : e.textures) k += t + "|";
    for (float f : {e.slide.x, e.slide.y, e.slide.z, e.slide.w, e.water_color1.r, e.water_color1.g, e.water_color1.b,
                    e.water_color2.r, e.water_color2.g, e.water_color2.b, e.fresnel_bias, e.fresnel_power,
                    e.reflection_amount, e.uv_scale, e.coverage_scale, e.detail_scale.x, e.detail_scale.y,
                    e.detail_scale.z, e.detail_scale.w})
        k += std::to_string(f) + ",";
    k += e.overlay ? "o" : "";
    if (!e.coverage_map.empty()) k += "|coverage:" + e.coverage_map;
    k += "|" + e.normal_map + "|" + std::to_string(e.shininess) + "," + std::to_string(e.gloss) + "," +
         std::to_string(e.env_strength) + (e.specular ? "s" : "") + (e.reflective ? "r" : "") +
         (e.packed_normal ? "p" : "") + (e.glow ? "g" : "");
    return k;
}

// Draw grouping key: one draw per distinct material look.
struct MaterialKey {
    std::vector<std::string> frames;
    std::uint32_t delay = 0;
    assets::BlendMode blend = assets::BlendMode::Opaque;
    bool two_sided = false;
    bool front_ccw = false;
    assets::EqgShader eqg = assets::EqgShader::None;
    bool multipass = false;
    std::string effect;
    std::uint8_t liquid = 0; // ZoneRenderer::Liquid
    bool flame = false;      // a placed object's flame (assets::flame_material_hue)
    LodBand lod; // assets::MeshPart's level-of-detail band, its place among the mesh's
    std::uint32_t instanced = 0; // an instanced model's number + 1 (ZoneRenderer::Draw::instanced)
    bool distant = false;        // the land round the zone (render/horizon.h)
    bool land_splat = false;     // ZoneRenderer::Draw::land_splat
    bool operator<(const MaterialKey& o) const {
        return std::tie(blend, eqg, two_sided, front_ccw, frames, delay, multipass, effect, liquid, flame, lod,
                        instanced, distant, land_splat) <
               std::tie(o.blend, o.eqg, o.two_sided, o.front_ccw, o.frames, o.delay, o.multipass, o.effect, o.liquid,
                        o.flame, o.lod, o.instanced, o.distant, o.land_splat);
    }
};

// The MPL light passes take the point light's colour x 0.5. The notes say the
// path uses every constant at x 0.5; whether a x 2 follows (the full-screen
// quad EnableMultiPassLighting creates) is not settled, so the base pass keeps
// the single-pass constants and only the light colour is halved.
constexpr float kMplLightScale = 0.5f;

// Whether a zone mesh's material runs the multi-pass point-light passes: its
// render-material descriptor has the three MPL effect ids
// (CRender::AddTerrainTileToBucket @0x10090740). Heightmap tiles and the EQG
// CB* classes have them; lava, water, waterfall, the old-style (WLD
// translucent and detail) regions and every actor do not. Classic opaque
// WLD regions are taken as RegionC1's; whether that descriptor carries an MPL
// triple is not settled (docs/unknowns.md).
bool has_mpl_triple(const assets::Mesh& mesh, const assets::Material& m) {
    using assets::EqgShader;
    if (m.eqg_shader == EqgShader::TerrainTile) return true;
    if (m.eqg_shader != EqgShader::None) return false;
    if (m.blend != assets::BlendMode::Opaque) return false;
    if (mesh.front_ccw) return m.multipass_lighting; // EQG .ter: the loader marks the CB* classes
    return true;                                      // classic WLD opaque region
}

// The capture tools' names for the light grid's buffers (render/debug_labels.h).
void name_light_grid(VkDevice device, const ZoneLightBuffers& buffers) {
    name_buffer(device, buffers.grid[0].buffer, "zone lights");
    name_buffer(device, buffers.grid[1].buffer, "zone light grid cells");
    name_buffer(device, buffers.grid[2].buffer, "zone light grid indices");
}

} // namespace

struct ZoneRenderer::Prepared {
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now(); // for the build's log lines
    std::vector<ZoneGpuVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Draw> draws;
    std::vector<GpuInstance> instances; // the identity, then the instanced models' placements
    std::vector<Motion> motions;                     // ZoneRenderer::motions_
    std::vector<assets::ObjectAnimation> animations; // ZoneRenderer::animations_
    std::size_t animated_instances = 0;
    std::vector<Chunk> chunks; // the draws', then solid's
    std::size_t draw_chunks = 0;
    std::size_t triangles = 0; // as drawn, each instance's counted
    Draw solid; // ZoneRenderer::solid_
    std::vector<GroundCell> ground_cells; // ZoneRenderer::cells_
    struct Image {
        assets::Image image;
        TextureUse use = TextureUse::Data;
    };
    std::unique_ptr<Streaming> streaming;
    std::vector<Image> images; // by texture slot; slot 0 plain white
    std::size_t pack_map_lookups = 0;
    std::size_t absent = 0, undecodable = 0, out_of_slots = 0;
    std::vector<std::byte> lights; // the light grid's header and GPU lights
    std::vector<float> lamp_keys;  // each light's shadow key, as in its GPU light (point_shadow_keys; 0 none)
    ParticleLampGrid particle_lamps;
    HorizonLand horizon;                                      // the land round the zone
    std::shared_ptr<const HorizonBuild> horizon_build;        // ZoneRenderer::horizon_build_
};

struct ZoneRenderer::Streaming {
    struct Entry {
        std::uint32_t slot;
        assets::PackMipSource source;
        unsigned coarse;
        unsigned fade; // minimum LOD in quarter levels on the full image
        Texture detail;
        std::array<bool, VkContext::kFramesInFlight> dirty{};
    };
    std::vector<Entry> entries;
    std::vector<zone_stream::Demand> demand;
    std::vector<std::size_t> order;
    std::vector<std::size_t> by_slot;
    std::array<VkSampler, assets::kMaxPackDrop * zone_stream::kFadeSteps> samplers{};
    std::future<std::optional<assets::Image>> read;
    std::size_t pending = 0;
    std::uint64_t resident = 0, budget = 0, limit = 0;
    std::uint64_t next_plan = 0;
    unsigned promoted = 0, evicted = 0;
    bool busy = false;
    std::array<bool, VkContext::kFramesInFlight> refresh{};
};

static ZoneStreamLimits texture_stream_limits(VkContext& vk) {
    // Broker-owned images may serve several clients and always need their complete chains.
    if (!vk.caps().bc_textures || vk.gpu_shared_cache()) return {};
    std::uint64_t limit = std::numeric_limits<std::uint64_t>::max();
    if (const char* value = core::env("TEXTURE_STREAM_MIB")) {
        std::uint32_t mib = 0;
        const auto end = value + std::strlen(value);
        auto result = std::from_chars(value, end, mib);
        if (result.ec == std::errc{} && result.ptr == end) limit = std::uint64_t{mib} << 20;
    }
    return {vk.caps().max_image_2d, limit};
}

void ZoneRenderer::PreparedDeleter::operator()(Prepared* p) const { delete p; }

ZoneRenderer::PreparedCounts ZoneRenderer::prepared_counts(const Prepared& p) {
    PreparedCounts counts{p.vertices.size(), p.indices.size(), p.instances.empty() ? 0 : p.instances.size() - 1,
                          p.triangles, p.draw_chunks, p.images.size(), p.pack_map_lookups, p.absent, p.undecodable,
                          p.out_of_slots};
    for (std::size_t i = 1; i < p.images.size(); ++i)
        if (p.images[i].use == TextureUse::Data) ++counts.data_textures;
    for (const auto& vertex : p.vertices)
        if (vertex.tangent != 0) ++counts.tangents;
    for (const auto& draw : p.draws) {
        if (draw.liquid == Liquid::Water) ++counts.water_draws;
        if (blended_ground(draw)) ++counts.blended_ground_draws;
    }
    return counts;
}

bool ZoneRenderer::prepared_blends_background(const Prepared& p) {
    return std::any_of(p.draws.begin(), p.draws.end(), blends_background);
}

ZoneRenderer::PreparedLand ZoneRenderer::prepared_land(const Prepared& p) {
    PreparedLand out;
    out.build = p.horizon_build;
    std::vector<std::uint32_t> tree_models;
    for (const Draw& d : p.draws) {
        if (d.land_trees) {
            out.trees += d.chunk_count;
            if (std::find(tree_models.begin(), tree_models.end(), d.instanced) == tree_models.end())
                tree_models.push_back(d.instanced);
        }
        if (!d.distant) continue;
        if (d.liquid == Liquid::Water) {
            out.water_triangles += d.index_count / 3;
            out.water_two_sided &= d.two_sided;
            continue;
        }
        out.triangles += d.index_count / 3;
    }
    out.tree_kinds = tree_models.size();
    return out;
}

ZoneRenderer::PreparedGround ZoneRenderer::prepared_ground(const Prepared& prepared) {
    PreparedGround out;
    out.blocks = prepared.ground_cells.size();
    for (std::size_t i = 0; i < prepared.draw_chunks; ++i) {
        const Chunk& c = prepared.chunks[i];
        out.block.push_back(c.cell);
        out.ranges.push_back({IndexRange{c.first_index, c.index_count}, c.coarse[0], c.coarse[1]});
    }
    out.indices = prepared.indices;
    for (const ZoneGpuVertex& v : prepared.vertices) out.positions.push_back(v.position);
    return out;
}

std::size_t ZoneRenderer::prepared_cover_triangles(const Prepared& p) {
    std::size_t total = p.solid.index_count / 3;
    for (const auto& d : p.draws) {
        if (!casts_instanced_cover(d)) continue;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            total += std::size_t{d.index_count / 3} * p.chunks[i].instance_count;
    }
    return total;
}

std::size_t ZoneRenderer::prepared_detail_triangles(const Prepared& p, glm::vec2 eye, float fog_end) {
    std::size_t total = 0;
    for (const Draw& d : p.draws) {
        if (d.mode != kWldDetail) continue;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            if (detail_shows(p.chunks[i].detail, eye, fog_end)) total += p.chunks[i].index_count / 3;
    }
    return total;
}

std::size_t ZoneRenderer::prepared_bytes(const Prepared& p) {
    std::size_t n = p.vertices.size() * sizeof(ZoneGpuVertex) + p.indices.size() * sizeof(std::uint32_t) +
                    p.instances.size() * sizeof(GpuInstance);
    for (const auto& i : p.images)
        for (const auto& level : i.image.mips) n += level.size();
    return n;
}

void ZoneRenderer::upload(Prepared& p) {
    UploadBatch upload(vk_);
    streaming_ = std::move(p.streaming);
    textures_.reserve(p.images.size());
    // What the zone's textures and geometry cost, so a load that holds much more than this can be read (the
    // textures are held twice on the way up: decoded on the CPU, then in the staging buffers).
    std::size_t texture_bytes = 0;
    // A big zone has thousands of textures and a vertex buffer as big as its geometry: their staging is released
    // as the GPU reads it, so the load does not hold the zone twice over.
    constexpr std::size_t kStagingBudget = 32u * 1024 * 1024;
    for (auto& i : p.images) {
        for (const auto& level : i.image.mips) texture_bytes += level.size();
        textures_.push_back(upload.immutable_texture(i.image, i.use));
        i.image = {}; // freed as it goes
        if (upload.staging_bytes() >= kStagingBudget) {
            upload.submit();
            vk_.release_finished_uploads(kStagingBudget);
            vk_.check_device("ZoneRenderer texture upload");
        }
    }
    mark("textures staged", p.started);
    if (vk_.gpu_shared_cache()) {
        const auto shared = std::count_if(textures_.begin(), textures_.end(), [](const Texture& texture) {
            return static_cast<bool>(texture.shared);
        });
        log::info("GPU immutable zone textures: total={} shared={} private={}", textures_.size(), shared,
                  textures_.size() - static_cast<std::size_t>(shared));
    }
    light_buffers_.grid[0] = upload.buffer(p.lights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    particle_lamps_ = std::move(p.particle_lamps);
    const auto& grid = particle_lamps_.grid;
    light_buffers_.grid[1] = upload.buffer(std::as_bytes(std::span(grid.cells)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    light_buffers_.grid[2] = upload.buffer(std::as_bytes(std::span(grid.indices)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    name_light_grid(vk_.device(), light_buffers_);
    lamp_shadows_ = LampShadowEntries(p.lamp_keys);
    lamp_count_ = static_cast<std::uint32_t>(p.lamp_keys.size());
    create_lamp_shadows(light_buffers_, lamp_count_);
    create_lamp_constants(light_buffers_, lamp_count_);
    vertex_buffer_ = upload.buffer_pieces(std::as_bytes(std::span(p.vertices)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                          kStagingBudget);
    vk_.check_device("ZoneRenderer vertex upload");
    index_buffer_ = upload.buffer_pieces(std::as_bytes(std::span(p.indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                         kStagingBudget);
    vk_.check_device("ZoneRenderer index upload");
    name_buffer(vk_.device(), vertex_buffer_.buffer, "zone vertices");
    name_buffer(vk_.device(), index_buffer_.buffer, "zone indices");
    if (p.instances.empty()) p.instances.emplace_back();
    motions_ = std::move(p.motions);
    animations_ = std::move(p.animations);
    animated_instances_ = p.animated_instances;
    animation_poses_.assign(animations_.size(), {});
    motion_rows_.clear();
    animated_frame_ = 0;
    instance_buffer_ = upload.buffer(std::as_bytes(std::span(p.instances)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    name_buffer(vk_.device(), instance_buffer_.buffer, "zone instances");
    {
        // The motions' rows now and a frame ago (6 per motion; motion 0 the identity), one buffer per frame in flight:
        // the identity until animate_instances writes them.
        const std::array<glm::vec4, 3> identity{glm::vec4(1, 0, 0, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 1, 0)};
        std::vector<std::array<glm::vec4, 3>> rows((motions_.size() + 1) * 2, identity);
        for (std::size_t i = 0; i < motion_slots_.size(); ++i) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = rows.size() * sizeof(rows[0]);
            bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            VmaAllocationCreateInfo ai{};
            ai.usage = VMA_MEMORY_USAGE_AUTO;
            ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo info{};
            check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &motion_slots_[i].buffer,
                                          &motion_slots_[i].allocation, &info),
                          motion_slots_[i].buffer, "create the zone's motion buffer");
            motion_slots_[i].size = bi.size;
            motion_mapped_[i] = info.pMappedData;
            std::memcpy(motion_mapped_[i], rows.data(), bi.size);
            vk_check(vmaFlushAllocation(vk_.allocator(), motion_slots_[i].allocation, 0, bi.size),
                     "flush zone motion");
        }
    }
    upload.submit();
    mark("submitted", p.started);
    log::info("zone renderer prepared: {} textures ({} MB), {} vertices ({} MB), {} indices ({} MB), {} instances",
              textures_.size(), texture_bytes / (1024 * 1024), p.vertices.size(),
              p.vertices.size() * sizeof(ZoneGpuVertex) / (1024 * 1024), p.indices.size(),
              p.indices.size() * sizeof(std::uint32_t) / (1024 * 1024), p.instances.size() - 1);
    draws_ = std::move(p.draws);
    water_draws_.clear();
    shadow_cutouts_.clear();
    for (const Draw& draw : draws_) {
        if (draw.liquid == Liquid::Water) water_draws_.push_back(&draw);
        if (draw.animated_cutout) shadow_cutouts_.push_back({draw.frame_delay_ms, draw.frame_slots.size()});
    }
    opaque_blends_background_ = std::any_of(draws_.begin(), draws_.end(), blends_background);
    chunks_ = std::move(p.chunks);
    cells_ = std::move(p.ground_cells);
    cell_levels_.assign(cells_.size(), 0);
    if (const char* limit = std::getenv("HAILSTONE_GROUND_PIXELS")) ground_limit_ = static_cast<float>(std::atof(limit));
    instance_origins_.clear();
    for (const GpuInstance& i : p.instances) instance_origins_.emplace_back(i.row[0].w, i.row[1].w, i.row[2].w);
    solid_ = p.solid;
    list_moving_casters();
    stats_.triangles = p.triangles;
    stats_.draws = draws_.size();
    stats_.textures = textures_.size();
    stats_.chunks = p.draw_chunks;
    stats_.missing_textures = p.absent + p.undecodable + p.out_of_slots;
}

std::uint32_t zone_texture_layout_count(std::uint32_t textures, std::uint32_t max_sampled_images) {
    return std::max(textures, std::max(1u, std::min(kZoneTextureBound, max_sampled_images)));
}

ZoneRenderer::ZoneRenderer(VkContext& vk, const assets::Zone& zone, const std::filesystem::path& shader_dir,
                           const ZoneRenderOptions& options)
    : ZoneRenderer(vk, prepare(zone, options, vk.caps().max_sampled_images, texture_stream_limits(vk)),
                   shader_dir) {}

ZoneRenderer::ZoneRenderer(VkContext& vk, PreparedPtr prepared, const std::filesystem::path& shader_dir)
    : ZoneRenderer(vk) {
    vk_.check_device("ZoneRenderer construction");
    static std::atomic<std::uint64_t> made{0};
    id_ = ++made;
    horizon_ = prepared->horizon;
    horizon_build_ = std::move(prepared->horizon_build);
    // Any zone builds the depth pre-pass's pipelines whether it is on or not (set_depth_prepass switches it at once);
    // it starts as the options have it.
    depth_prepass_built_ = true;
    depth_prepass_on_ = vk.scene_options().depth_prepass;
    using Ms = std::chrono::duration<float, std::milli>;
    auto step = std::chrono::steady_clock::now();
    const auto lap = [&step] {
        const auto now = std::chrono::steady_clock::now();
        return Ms(now - std::exchange(step, now)).count();
    };
    if (vk.caps().ray_light && vk.scene_options().modern_lighting) {
        try {
            const auto& p = *prepared;
            std::vector<glm::vec4> vertices;
            for (const auto& d : p.draws) {
                if (!casts_shadow(d) || d.moving || d.alpha_ref > 0 || d.lod.banded()) continue;
                // Decode only a pre-existing 1x1 mip. Never read back from
                // the GPU or expand a streaming texture for this estimate.
                unsigned tint = 0x808080;
                if (!d.frame_slots.empty() && d.frame_slots.front() < p.images.size()) {
                    const auto& src = p.images[d.frame_slots.front()].image;
                    if (!src.mips.empty() && src.mips.size() <= 32 && src.mips.back().size() <= 16 &&
                        (std::max(src.width, src.height) >> (src.mips.size() - 1)) == 1) {
                        assets::Image pixel;
                        pixel.width = pixel.height = 1;
                        pixel.format = src.format;
                        pixel.mips.push_back(src.mips.back());
                        const auto rgb = assets::to_rgba8(pixel);
                        if (!rgb.mips.empty() && rgb.mips.front().size() >= 3) {
                            const auto& bytes = rgb.mips.front();
                            tint = unsigned(bytes[0]) | (unsigned(bytes[1]) << 8) | (unsigned(bytes[2]) << 16);
                        }
                    }
                }
                for (unsigned c = d.first_chunk; c < d.first_chunk + d.chunk_count; ++c) {
                    const auto& chunk = p.chunks[c];
                    if (chunk.sways) continue;
                    if (std::uint64_t(chunk.index_count) * chunk.instance_count > 3600000 - vertices.size())
                        throw std::runtime_error("zone exceeds ray triangle budget");
                    for (unsigned i = 0; i < chunk.instance_count; ++i) {
                        for (unsigned j = 0; j < chunk.index_count; ++j) {
                            const auto index = p.indices[chunk.first_index + j];
                            glm::vec4 v(p.vertices[index].position, 1);
                            if (chunk.instance + i != 0) {
                                const auto& m = p.instances[chunk.instance + i];
                                v = {glm::dot(m.row[0], v), glm::dot(m.row[1], v), glm::dot(m.row[2], v), 1};
                            }
                            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z))
                                throw std::runtime_error("non-finite ray geometry");
                            v.w = static_cast<float>(tint);
                            vertices.push_back(v);
                        }
                    }
                }
            }
            if (!vertices.empty()) ray_light_ = std::make_unique<RayLighting>(vk, shader_dir, vertices);
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("Ray lighting unavailable: {}", e.what());
        }
    }
    upload(*prepared);
    vk_.check_device("ZoneRenderer geometry upload");
    prepared.reset();
    stats_.upload_ms = lap();
    if (vk_.scene_options().quality.reflections && vk_.scene_options().modern_lighting && has_water() && textures_.size() < vk_.caps().max_sampled_images) create_mirror();
    create_descriptors();
    stats_.descriptors_ms = lap();
    create_pipelines(shader_dir);
    create_shadow_pipeline(shader_dir);
    create_underwater_pipeline(shader_dir);
    create_lamp_pipeline(shader_dir);
    stats_.pipelines_ms = lap();
    const CullMode culling = vk_.scene_options().quality.culling;
    // The pre-pass's triangles over the whole zone.
    std::uint64_t solid = 0;
    for (const Draw& d : draws_) {
        if (!in_depth_prepass(d)) continue;
        for (unsigned i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            solid += std::uint64_t{chunks_[i].index_count / 3} * chunks_[i].instance_count;
    }
    if (culling != CullMode::Cpu && depth_prepass_built_ &&
        (culling == CullMode::Gpu || cull_can_pay(solid, stats_.chunks)) &&
        zone_visibility_supported(vk_.caps(), vk_.scene_samples(), stats_.chunks)) {
        std::vector<VisibilityChunk> bounds(stats_.chunks);
        std::vector<glm::uvec2> ranges;
        for (const Draw& d : draws_) {
            if (!in_depth_prepass(d)) continue;
            if (d.chunk_count) ranges.emplace_back(d.first_chunk, d.chunk_count);
            const unsigned flags = ((d.distant || d.land_trees) ? 1u : 0u) | (d.flame ? 2u : 0u);
            for (unsigned i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                const auto& c = chunks_[i];
                const auto origin = c.instance < instance_origins_.size() ? instance_origins_[c.instance]
                                                                          : (c.box_min + c.box_max) * 0.5f;
                bounds[i] = {{c.box_min, d.lod.near * (1.0f - 0.5f * kLodFade)},
                             {c.box_max, d.lod.far * (1.0f + 0.5f * kLodFade)},
                             {origin, static_cast<float>(flags)},
                             {c.index_count, c.instance_count, c.first_index, c.instance},
                             {c.coarse[0].first, c.coarse[0].count, c.coarse[1].first, c.coarse[1].count},
                             {c.cell, 0, 0, 0}};
            }
        }
        try {
            visibility_ = std::make_unique<ZoneVisibility>(vk_);
            visibility_->create(bounds, shader_dir, ranges, cells_.size());
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            visibility_.reset();
            log::warn("GPU visibility unavailable: {}", e.what());
        }
    }
}

ZoneRenderer::ZoneRenderer(VkContext& vk) : vk_(vk) {}

ZoneRenderer::~ZoneRenderer() {
    // Retired rather than destroyed after a wait for the device: its objects go once the frames that may still draw
    // it, and its uploads, are done (VkContext::retire).
    struct Objects {
        std::vector<VkPipeline> pipelines;
        std::vector<VkPipelineLayout> layouts;
        VkDescriptorPool pool;
        std::vector<VkDescriptorSetLayout> set_layouts;
        std::vector<Buffer> buffers;
        VkSampler sampler;
        std::vector<VkSampler> mip_samplers;
        std::vector<Texture> textures;
    } o{{shadow_pipeline_, shadow_solid_pipeline_, point_shadow_pipeline_, underwater_pipeline_, depth_pipeline_, opaque_equal_pipeline_,
         depth_solid_pipeline_, light_pipeline_, opaque_light_pipeline_, opaque_solid_pipeline_, opaque_solid_equal_pipeline_},
        {layout_},
        pool_,
        {set_layout_, shade_layout_},
        {},
        sampler_,
        {},
        std::move(textures_)};
    if (streaming_) {
        o.mip_samplers.assign(streaming_->samplers.begin(), streaming_->samplers.end());
        for (auto& entry : streaming_->entries)
            if (entry.detail.image) o.textures.push_back(std::move(entry.detail));
        log::debug("zone texture streaming: {} promotions, {} evictions, {} bytes detail",
                   streaming_->promoted, streaming_->evicted, streaming_->resident);
    }
    if (mirror_depth_.image) o.textures.push_back(std::move(mirror_depth_));
    if (mirror_pipeline_) o.pipelines.push_back(mirror_pipeline_);
    for (VkPipeline p : pipelines_) o.pipelines.push_back(p);
    for (const auto& b : scene_buffers_) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.grid) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.shadows) o.buffers.push_back(b);
    for (const auto& b : light_buffers_.constants) o.buffers.push_back(b);
    if (lamp_pipeline_) o.pipelines.push_back(lamp_pipeline_);
    o.layouts.push_back(lamp_layout_);
    o.buffers.push_back(vertex_buffer_);
    o.buffers.push_back(instance_buffer_);
    for (const auto& b : motion_slots_) o.buffers.push_back(b);
    o.buffers.push_back(index_buffer_);
    vk_.retire([d = vk_.device(), allocator = vk_.allocator(), o]() mutable {
        for (VkPipeline p : o.pipelines)
            if (p) vkDestroyPipeline(d, p, nullptr);
        for (VkPipelineLayout l : o.layouts)
            if (l) vkDestroyPipelineLayout(d, l, nullptr);
        if (o.pool) vkDestroyDescriptorPool(d, o.pool, nullptr);
        for (VkDescriptorSetLayout l : o.set_layouts)
            if (l) vkDestroyDescriptorSetLayout(d, l, nullptr);
        for (Buffer& b : o.buffers) b.destroy(allocator);
        if (o.sampler) vkDestroySampler(d, o.sampler, nullptr);
        for (auto sampler : o.mip_samplers)
            if (sampler) vkDestroySampler(d, sampler, nullptr);
        for (Texture& t : o.textures) t.destroy(d, allocator);
    });
}

ZoneRenderer::PreparedPtr ZoneRenderer::prepare(const assets::Zone& zone, const ZoneRenderOptions& options,
                                                std::uint32_t max_images, ZoneStreamLimits limits) {
    PreparedPtr prepared(new Prepared);
    Prepared& prep = *prepared;
    mark("prepare start", prep.started);
    auto& vertices = prep.vertices;
    std::map<MaterialKey, std::vector<std::uint32_t>> by_material;
    std::map<MaterialKey, assets::Material> looks;

    // The zone's point lights in a coarse grid, for the MPL passes.
    constexpr float kCell = 128.0f;
    std::unordered_map<std::int64_t, std::vector<std::uint32_t>> light_grid;
    auto cell_key = [](std::int64_t x, std::int64_t y) { return (x << 32) ^ (y & 0xffffffffLL); };
    if (options.multipass_lighting)
        for (std::uint32_t i = 0; i < zone.lights.size(); ++i) {
            const auto& l = zone.lights[i];
            if (!(l.radius > 0.0f)) continue;
            auto x0 = static_cast<std::int64_t>(std::floor((l.position.x - l.radius) / kCell));
            auto x1 = static_cast<std::int64_t>(std::floor((l.position.x + l.radius) / kCell));
            auto y0 = static_cast<std::int64_t>(std::floor((l.position.y - l.radius) / kCell));
            auto y1 = static_cast<std::int64_t>(std::floor((l.position.y + l.radius) / kCell));
            for (auto x = x0; x <= x1; ++x)
                for (auto y = y0; y <= y1; ++y) light_grid[cell_key(x, y)].push_back(i);
        }
    std::size_t lit_vertices = 0;

    // The classic regions' liquid surfaces, by terrain mesh and triangle.
    static_assert(static_cast<std::uint8_t>(Liquid::Water) == kLiquidWater &&
                  static_cast<std::uint8_t>(Liquid::Lava) == kLiquidLava);
    const auto terrain_liquid = classic_liquid_triangles(zone);
    std::size_t liquid_triangles = 0;

    // A classic region's detail passes (assets/wld_detail.h), as the region builder 0x10019780 adds them: each
    // batch's triangles once more, over the base, with vertices of their own: the UVs x the layer's scale, the pass's
    // vertex alpha in color2's alpha and the batch's box in uv2 (min x, min y) and light_or_sway (max x, max y), for
    // zone.vert / zone.frag mode 6 (the WLD colour stays for the light). A single detail's alpha is the vertex
    // colour's; a palette layer's 0xff where the map gives the vertex the layer and 0 where it does not.
    std::map<std::string, std::optional<assets::wld::PaletteMap>> palette_maps;
    std::size_t detail_triangles = 0;
    auto append_details = [&](const assets::Mesh& mesh, std::uint32_t base,
                              const std::vector<std::vector<std::uint32_t>>& material_blocks) {
        for (std::uint32_t mi = 0; mi < mesh.materials.size(); ++mi) {
            const auto& m = mesh.materials[mi];
            if (m.detail_layers.empty() || m.blend == assets::BlendMode::Invisible || m.frames.empty() ||
                !material_state(m).draw)
                continue;
            const assets::wld::PaletteMap* map = nullptr;
            if (!m.detail_palette.empty()) {
                auto [it, fresh] = palette_maps.try_emplace(m.detail_palette);
                if (fresh) {
                    if (auto data = zone.read_file(m.detail_palette)) it->second = assets::wld::decode_palette_map(*data);
                    if (!it->second) log::warn("zone detail palette {}: not found or not an 8-bit BMP", m.detail_palette);
                }
                if (!it->second) continue;
                map = &*it->second;
            }
            const auto batches = assets::wld::detail_batches(mesh, mi, map);
            // A detail layer repeats level 0's triangles: their ground stays at level 0 as long as the layer shows.
            float largest = 0.0f;
            for (const auto& batch : batches)
                largest = std::max(largest, glm::length(glm::vec2(batch.box.y - batch.box.x, batch.box.w - batch.box.z)));
            if (mi < material_blocks.size())
                for (const std::uint32_t block : material_blocks[mi]) {
                    float& least = prep.ground_cells[block].min_coarse;
                    least = std::max(least, kDetailReach + largest);
                }
            for (const auto& batch : batches) {
                const auto& l = m.detail_layers[batch.layer];
                if (l.texture.empty()) continue;
                std::unordered_map<std::uint32_t, std::uint32_t> copy; // mesh vertex -> its vertex in this batch
                std::vector<std::uint32_t> tris;
                tris.reserve(batch.indices.size());
                for (std::uint32_t v : batch.indices) {
                    auto [it, fresh] = copy.try_emplace(v, static_cast<std::uint32_t>(vertices.size()));
                    if (fresh) {
                        ZoneGpuVertex g = vertices[base + v];
                        g.uv = mesh.vertices[v].uv * l.uv_scale;
                        std::uint32_t alpha =
                            map ? (assets::wld::palette_entry(*map, mesh.vertices[v].uv, m.detail_layers.size()) ==
                                           static_cast<int>(batch.layer)
                                       ? 0xffu
                                       : 0u)
                                : g.color >> 24;
                        g.color2 = (g.color2 & 0x00ffffffu) | alpha << 24;
                        g.uv2 = glm::vec2(batch.box.x, batch.box.z);
                        g.light_or_sway = glm::vec4(batch.box.y, batch.box.w, 0.0f, -1.0f);
                        vertices.push_back(g);
                    }
                    tris.push_back(it->second);
                }
                assets::Material look;
                look.name = m.name;
                look.frames = {l.texture};
                look.two_sided = m.two_sided;
                look.eqg_shader = assets::EqgShader::WldDetail;
                MaterialKey key{look.frames, 0, look.blend, look.two_sided, mesh.front_ccw, look.eqg_shader, false, {}};
                looks.try_emplace(key, look);
                auto& out = by_material[key];
                out.insert(out.end(), tris.begin(), tris.end());
                detail_triangles += tris.size() / 3;
            }
        }
    };

    // The zone's terrain for the land round it (render/horizon.h): its own opaque triangles and its liquid surfaces.
    std::vector<HorizonTriangle> horizon_triangles;
    // Per material: its level ground's and its slopes' area, its texture's scale (UV area over area), which way up
    // its level triangles face, and how many liquid triangles; the level ground's vertex colours. edge_level and
    // edge_slope count only what lies by the edge of the zone's box (kLandEdgeBand), where the land meets it: the
    // land takes its ground and rock from there when there are any, since over a whole city or maze the most level
    // ground and slopes are its floors, roofs and walls (Qeynos's roofs drew the land's peaks pink, Freeport's
    // harbour floor its ground teal).
    struct HorizonUse {
        float level = 0.0f, slope = 0.0f, uv_area = 0.0f, area = 0.0f, up = 0.0f;
        float edge_level = 0.0f, edge_slope = 0.0f;
        std::size_t liquid = 0;
        std::vector<std::uint32_t> colors;
    };
    std::map<MaterialKey, HorizonUse> horizon_uses;
    // Each level or sloped opaque triangle measured, counted into its HorizonUse after the loop, once the water and the
    // lowest surface under each spot are known (count_land_uses).
    struct LandTri {
        HorizonUse* use;
        float area;
        glm::vec3 mid;
        bool level, by_edge;
    };
    std::vector<LandTri> land_tris;
    std::size_t plants = 0;
    // The replacement models (assets/model_overrides.h), drawn instanced: each mesh once, in its own space, with a
    // transform for each of its placements (GpuInstance). Kept apart from `vertices` and `by_material` until the end.
    struct InstancedModel {
        std::vector<GpuInstance> instances;
        std::vector<glm::mat4> transforms; // the instances' own, for their boxes
        std::uint32_t first_instance = 0;  // in Prepared::instances
        // An animated object's moving triangles: how far they get from the object's origin over the animation (the
        // instances' boxes are that far round their placement); 0 for a replacement model.
        float reach = 0.0f;
        bool land_trees = false; // the land's trees (Draw::land_trees)
        bool static_prop = false;
        bool replacement_cover = false;
    };
    std::vector<InstancedModel> models;
    std::unordered_map<const assets::Mesh*, std::uint32_t> model_numbers; // mesh -> its number in models + 1
    std::vector<ZoneGpuVertex> model_vertices;
    std::map<MaterialKey, std::vector<std::uint32_t>> model_by_material;
    // The objects that play their own animation (assets/object_animation.h): each definition's still triangles are
    // drawn with every placement as any object's; its moving triangles are one instanced model with an instance per
    // placement, each vertex put through its node's motion every frame (ZoneRenderer::animate_instances). The model's
    // vertices take the first placement's baked light; another placement's instance tints them by its own over that
    // one's.
    struct AnimatedDefinition {
        std::uint32_t animation = 0;            // in prep.animations
        assets::Mesh still;                     // the mesh with the moving triangles left out
        std::vector<std::uint16_t> nodes;       // the moving nodes with triangles
        std::uint32_t number = 0;               // the moving triangles' instanced model (number in models + 1; 0: none)
        std::uint32_t first_motion = 0;         // nodes[k]'s motion is first_motion + k (ZoneRenderer::motions_)
        std::vector<std::uint32_t> vertices;    // the moving triangles' vertices
        std::vector<std::uint32_t> base_colors; // the colours its model was built with
    };
    std::unordered_map<std::string, AnimatedDefinition> animated_defs;
    std::size_t animated_placements = 0;
    // Expanded meshes occupy disjoint vertex ranges in append order. Mark where a new mesh can start
    // so nearby placements sharing an alpha material can still sort on opposite sides of another surface.
    std::vector<std::uint32_t> alpha_bases;
    // The refined ground's coarser levels (assets::Zone::draw_terrain_levels): the materials that have them, and the
    // blocks, numbered by their cell key.
    struct TerrainLevels {
        const assets::Mesh& flat; // zone.terrain[m]: a source triangle's cell is that of its corners there
        const std::vector<std::uint32_t>& source;
        const std::array<assets::Zone::GroundLevel, assets::Zone::kCoarseGround>& levels;
        const std::vector<std::array<float, assets::Zone::kCoarseGround>>& error;
        const std::vector<std::uint8_t>& liquid; // by source triangle
    };
    struct GroundList {
        std::vector<std::uint32_t> cells; // the block of each leading triangle of the material's list: the ground's
        std::array<std::vector<std::uint32_t>, 2> indices, level_cells; // levels 1 and 2, a block per triangle
    };
    std::map<MaterialKey, GroundList> ground_lists;
    std::unordered_map<std::int64_t, std::uint32_t> cell_numbers;
    std::vector<std::int64_t> cell_keys; // by block number
    std::uint32_t last_block = 0;
    const auto ground_block = [&](const TerrainLevels& t, std::uint32_t source) {
        const auto corner = [&](int k) { return t.flat.vertices[t.flat.indices[source * 3 + k]].position; };
        const auto cell = assets::zone_cell(corner(0), corner(1), corner(2));
        const auto key = cell_key(cell.x, cell.y);
        // Millions of triangles ask, neighbours mostly for the same block: look up only where it changes.
        if (cell_keys.empty() || cell_keys[last_block] != key) {
            const auto [it, fresh] = cell_numbers.try_emplace(key, static_cast<std::uint32_t>(cell_keys.size()));
            if (fresh) {
                cell_keys.push_back(key);
                prep.ground_cells.emplace_back();
            }
            last_block = it->second;
        }
        GroundCell& block = prep.ground_cells[last_block];
        if (source < t.error.size())
            for (std::size_t l = 0; l < block.error.size(); ++l) block.error[l] = std::max(block.error[l], t.error[source][l]);
        return last_block;
    };
    // `instanced`: an instanced model's number + 1, its mesh appended to model_vertices untransformed.
    auto append = [&](const assets::Mesh& mesh, const glm::mat4& transform, const std::vector<std::uint32_t>& colors,
                      bool region, bool plant, const std::vector<std::uint8_t>* liquid = nullptr,
                      std::uint32_t instanced = 0, const TerrainLevels* terrain = nullptr) {
        std::vector<ZoneGpuVertex>& out = instanced ? model_vertices : vertices;
        auto& out_by_material = instanced ? model_by_material : by_material;
        auto base = static_cast<std::uint32_t>(out.size());
        glm::mat3 normal_matrix = glm::transpose(glm::inverse(glm::mat3(transform)));
        // Point lights reach only zone regions (not placed actors) whose
        // material has an MPL triple.
        bool any_mpl = false;
        if (region && options.multipass_lighting)
            for (const auto& m : mesh.materials) any_mpl |= has_mpl_triple(mesh, m);
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            const auto& v = mesh.vertices[i];
            ZoneGpuVertex g;
            g.position = glm::vec3(transform * glm::vec4(v.position, 1.0f));
            g.position.z = assets::drawn_height(mesh, g.position.z);
            glm::vec3 n = normal_matrix * v.normal;
            n = glm::dot(n, n) > 0.0f ? glm::normalize(n) : glm::vec3(0, 0, 1);
            g.set_normal(n);
            g.uv = v.uv;
            g.color = i < colors.size() ? colors[i] : v.color;
            g.uv2 = v.uv2;
            g.color2 = v.color2;
            if (any_mpl) {
                auto it = light_grid.find(cell_key(static_cast<std::int64_t>(std::floor(g.position.x / kCell)),
                                                   static_cast<std::int64_t>(std::floor(g.position.y / kCell))));
                if (it != light_grid.end()) {
                    glm::vec3 light(0.0f);
                    for (std::uint32_t li : it->second) {
                        const auto& l = zone.lights[li];
                        // One additive pass per light with its colour x 0.5
                        // (0x10099fc0); each pass saturates on its own.
                        light += glm::min(game::point_light_term(l.position, l.color * kMplLightScale, l.radius,
                                                                 g.position, n),
                                          glm::vec3(1.0f));
                    }
                    g.light_or_sway = glm::vec4(light, -1.0f);
                    if (light != glm::vec3(0.0f)) ++lit_vertices;
                }
            }
            out.push_back(g);
        }
        if (plant) sway_plant(mesh, transform, std::span(out).subspan(base));
        plants += plant;
        // The mesh's levels of detail by their near ends, nearest first: the shadow passes pick a level by its place.
        std::vector<float> bands;
        for (const auto& part : mesh.parts)
            if (part.lod_far > 0.0f) bands.push_back(part.lod_near);
        std::sort(bands.begin(), bands.end());
        bands.erase(std::unique(bands.begin(), bands.end()), bands.end());
        // The blocks each material's ground stands in, for its detail layers' least distance.
        std::vector<std::vector<std::uint32_t>> material_blocks(terrain ? mesh.materials.size() : 0);
        for (std::size_t part_index = 0; part_index < mesh.parts.size(); ++part_index) {
            const auto& part = mesh.parts[part_index];
            if (part.material >= mesh.materials.size()) continue;
            const auto& m = mesh.materials[part.material];
            if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
            const auto state = material_state(m);
            if (!state.draw) continue; // no render effect: the original draws nothing
            if (region && empty_tile_overlay(zone, m)) continue;
            if (!instanced && static_cast<Pass>(state.pass) == Pass::Blended &&
                (alpha_bases.empty() || alpha_bases.back() != base)) alpha_bases.push_back(base);
            MaterialKey key{m.frames, m.frame_delay_ms, m.blend, m.two_sided, mesh.front_ccw, m.eqg_shader,
                            region && options.multipass_lighting && has_mpl_triple(mesh, m),
                            mode_of(m.eqg_shader) == kWater ? assets::eqg::water_material_key(m.effect) : effect_key(m.effect)};
            if (m.eqg_shader == assets::EqgShader::Water) key.liquid = static_cast<std::uint8_t>(Liquid::Water);
            key.flame = !region && assets::flame_material_hue(m) != assets::FlameHue::None;
            key.instanced = instanced;
            if (part.lod_far > 0.0f) {
                key.lod.near = part.lod_near;
                key.lod.far = part.lod_far;
                key.lod.level = static_cast<std::uint8_t>(std::min<std::ptrdiff_t>(
                    std::lower_bound(bands.begin(), bands.end(), part.lod_near) - bands.begin(), 255));
                key.lod.levels = static_cast<std::uint8_t>(std::min<std::size_t>(bands.size(), 255));
            }
            // Only the liquid class can change within a part. Keep the map entries for a run of that class.
            // Map insertions leave them valid, and appending in place keeps blended triangles in source order.
            const bool classify = region && liquid != nullptr;
            const auto default_liquid = key.liquid;
            std::vector<std::uint32_t>* batch = nullptr;
            GroundList* ground_list = nullptr; // the batch's, looked up with it: the map compares whole materials
            HorizonUse* land_use = nullptr;
            for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                std::uint32_t t[3];
                bool valid = true;
                for (int k = 0; k < 3; ++k) {
                    t[k] = mesh.indices[part.first_index + i + k];
                    valid &= t[k] < mesh.vertices.size();
                }
                if (!valid) continue;
                auto kind = default_liquid;
                if (classify) {
                    const std::size_t at = (part.first_index + i) / 3;
                    if (at < liquid->size() && (*liquid)[at]) {
                        kind = (*liquid)[at];
                        ++liquid_triangles;
                    }
                }
                if (!batch || kind != key.liquid) {
                    key.liquid = kind;
                    batch = &out_by_material[key];
                    looks.try_emplace(key, m);
                    ground_list = terrain && kind == 0 && m.blend == assets::BlendMode::Opaque ? &ground_lists[key] : nullptr;
                    land_use = region && (kind != 0 || m.blend == assets::BlendMode::Opaque)
                                   ? &horizon_uses[key] : nullptr;
                }
                if (land_use) {
                    const ZoneGpuVertex &va = vertices[base + t[0]], &vb = vertices[base + t[1]], &vc = vertices[base + t[2]];
                    horizon_triangles.push_back({va.position, vb.position, vc.position, kind != 0});
                    HorizonUse& use = *land_use;
                    const glm::vec3 n = glm::cross(vb.position - va.position, vc.position - va.position);
                    const float twice = glm::length(n);
                    const glm::vec2 mid = (glm::vec2(va.position) + glm::vec2(vb.position) + glm::vec2(vc.position)) / 3.0f;
                    const glm::vec2 band = glm::max(glm::vec2(kLandEdgeBand),
                                                    kLandEdgeShare * (glm::vec2(zone.bounds_max) - glm::vec2(zone.bounds_min)));
                    const bool by_edge = mid.x < zone.bounds_min.x + band.x || mid.x > zone.bounds_max.x - band.x ||
                                         mid.y < zone.bounds_min.y + band.y || mid.y > zone.bounds_max.y - band.y;
                    if (twice > 1e-4f && std::isfinite(twice)) {
                        const float up = std::abs(n.z) / twice;
                        const glm::vec2 du = vb.uv - va.uv, dv = vc.uv - va.uv;
                        use.uv_area += 0.5f * std::abs(du.x * dv.y - du.y * dv.x);
                        use.area += 0.5f * twice;
                        if (kind != 0) {
                            ++use.liquid;
                            use.up += n.z > 0.0f ? 0.5f * twice : -0.5f * twice;
                            if (use.colors.size() < 4096)
                                use.colors.insert(use.colors.end(), {va.color, vb.color, vc.color});
                        } else if (up >= kHorizonLevel) {
                            use.up += n.z > 0.0f ? 0.5f * twice : -0.5f * twice;
                            if (use.colors.size() < 4096) use.colors.insert(use.colors.end(), {va.color, vb.color, vc.color});
                            land_tris.push_back({&use, 0.5f * twice, (va.position + vb.position + vc.position) / 3.0f,
                                                 true, by_edge});
                        } else if (up >= 0.3f) {
                            land_tris.push_back({&use, 0.5f * twice, (va.position + vb.position + vc.position) / 3.0f,
                                                 false, by_edge});
                        }
                    }
                }
                for (std::uint32_t k : t) batch->push_back(base + k);
                // Solid ground alone has levels: water and cut-outs are drawn as they are.
                if (ground_list) {
                    const std::size_t at = (part.first_index + i) / 3;
                    if (at < terrain->source.size()) {
                        const auto block = ground_block(*terrain, terrain->source[at]);
                        ground_list->cells.push_back(block);
                        auto& blocks = material_blocks[part.material];
                        if (blocks.empty() || blocks.back() != block) blocks.push_back(block);
                    }
                }
            }
            if (!terrain || default_liquid != 0 || m.blend != assets::BlendMode::Opaque) continue;
            key.liquid = default_liquid;
            // Looked up with the first coarse triangle: an entry without one would hand levels to a placed object that
            // shares this material.
            GroundList* list = nullptr;
            for (std::size_t l = 0; l < terrain->levels.size(); ++l) {
                const auto& level = terrain->levels[l];
                if (part_index >= level.parts.size()) continue;
                const auto& coarse = level.parts[part_index];
                for (std::uint32_t i = 0; i + 2 < coarse.index_count; i += 3) {
                    const std::size_t at = (coarse.first_index + i) / 3;
                    if (at >= level.source.size()) continue;
                    const std::uint32_t source = level.source[at];
                    if (source < terrain->liquid.size() && terrain->liquid[source]) continue;
                    if (!list) list = &ground_lists[key];
                    for (int k = 0; k < 3; ++k) list->indices[l].push_back(base + level.indices[coarse.first_index + i + k]);
                    list->level_cells[l].push_back(ground_block(*terrain, source));
                }
            }
        }
        if (region && options.details) append_details(mesh, base, material_blocks);
    };

    // Vertex colours are the WLD's, unchanged: RGB is baked light, alpha how
    // much ambient and sun reach the vertex (CRender::BuildRegionVertices
    // @0x1008d380; game/scene_light.h).
    static const std::vector<std::uint32_t> kNoColors;
    // options.cancelled: a load thrown away stops here and between materials below.
    auto cancelled = [&] { return options.cancelled && options.cancelled(); };
    // The smoothed ground (assets/ground_refine.h) when the zone has it: its triangles take the liquid class of the
    // terrain triangles they were cut from.
    assets::require_drawn_ground(zone);
    const bool refined = zone.draw_terrain.size() == zone.terrain.size() &&
                         zone.draw_terrain_source.size() == zone.terrain.size();
    for (std::size_t mi = 0; mi < zone.terrain.size(); ++mi) {
        if (cancelled()) return nullptr;
        if (!refined) {
            append(zone.terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &terrain_liquid[mi]);
            continue;
        }
        const auto& source = zone.draw_terrain_source[mi];
        std::vector<std::uint8_t> liquid(source.size(), 0);
        for (std::size_t t = 0; t < source.size(); ++t)
            if (source[t] < terrain_liquid[mi].size()) liquid[t] = terrain_liquid[mi][source[t]];
        if (zone.draw_terrain_levels.size() != zone.terrain.size() || zone.draw_terrain_error.size() != zone.terrain.size()) {
            append(zone.draw_terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &liquid);
            continue;
        }
        const TerrainLevels levels{zone.terrain[mi], source, zone.draw_terrain_levels[mi], zone.draw_terrain_error[mi],
                                   terrain_liquid[mi]};
        append(zone.draw_terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &liquid, 0, &levels);
    }
    const auto duplicates = duplicate_props(zone);
    if (!duplicates.empty()) log::info("zone renderer: skipped {} duplicate static prop placements", duplicates.size());
    std::map<std::string, std::vector<const assets::Placement*>> shared_props;
    if (options.instance_static_props) {
        for (const auto& p : zone.placements)
            if (!duplicates.contains(&p)) shared_props[p.actor].push_back(&p);
        for (auto it = shared_props.begin(); it != shared_props.end();) {
            if (cancelled()) return nullptr;
            const auto& actor = it->first;
            const auto mesh = zone.objects.find(actor);
            if (mesh == zone.objects.end() || zone.draw_objects.contains(actor) || zone.object_animations.contains(actor) ||
                !share_static_prop(actor, mesh->second, it->second))
                it = shared_props.erase(it);
            else
                ++it;
        }
    }
    std::size_t missing_objects = 0, replaced_objects = 0;
    std::uint32_t willow_model = 0; // the three extended trunks share a separate instance batch
    for (std::size_t pi = 0; pi < zone.placements.size(); ++pi) {
        if (pi % 256 == 0 && cancelled()) return nullptr;
        const auto& p = zone.placements[pi];
        if (duplicates.contains(&p) || shared_props.contains(p.actor)) continue;
        auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end()) { ++missing_objects; continue; }
        const bool willow = !zone.from_eqg && floating_willow(zone.name, p.actor, glm::vec3(p.transform[3]));
        // A replacement model (assets/model_overrides.h): the placement's baked light is one colour per vertex of the
        // game's mesh, so the replacement takes their average (its shade, not its gradient), times its own vertex
        // colours (a generated tree's shade inside its crown).
        if (auto r = zone.draw_objects.find(p.actor); r != zone.draw_objects.end()) {
            glm::vec4 tint(1.0f);
            if (!p.vertex_colors.empty()) {
                std::uint64_t sum[4] = {};
                for (std::uint32_t c : p.vertex_colors)
                    for (int k = 0; k < 4; ++k) sum[k] += (c >> (8 * k)) & 0xff;
                for (int k = 0; k < 4; ++k)
                    tint[k] = static_cast<float>(sum[k]) / static_cast<float>(p.vertex_colors.size()) / 255.0f;
            }
            const bool extend = willow && r->second.sway_heights;
            auto& number = extend ? willow_model : model_numbers[&r->second];
            if (number == 0) {
                models.emplace_back();
                number = static_cast<std::uint32_t>(models.size());
                const bool plant = is_plant(p.actor, r->second);
                models.back().replacement_cover = !plant && !r->second.sway_heights;
                const auto base = model_vertices.size();
                append(r->second, glm::mat4(1.0f), kNoColors, false, plant, nullptr, number);
                if (extend) extend_willow_base(std::span(model_vertices).subspan(base), 0.0f);
            }
            InstancedModel& model = models[number - 1];
            model.instances.push_back(make_instance(p.transform, tint));
            model.transforms.push_back(p.transform);
            ++replaced_objects;
            continue;
        }
        if (auto a = zone.object_animations.find(p.actor); a != zone.object_animations.end()) {
            const assets::Mesh& mesh = it->second;
            const assets::ObjectAnimation& anim = a->second;
            auto [found, fresh] = animated_defs.try_emplace(p.actor);
            AnimatedDefinition& def = found->second;
            if (fresh) {
                def.animation = static_cast<std::uint32_t>(prep.animations.size());
                prep.animations.push_back(anim);
                def.base_colors = p.vertex_colors.size() == mesh.vertices.size() ? p.vertex_colors
                                                                                  : std::vector<std::uint32_t>{};
                // The mesh with only the triangles that go with `node` (kStillVertex: those that stay still).
                auto filtered = [&](std::uint16_t node) {
                    assets::Mesh out;
                    out.name = mesh.name;
                    out.vertices = mesh.vertices;
                    out.materials = mesh.materials;
                    out.front_ccw = mesh.front_ccw;
                    for (const auto& part : mesh.parts) {
                        assets::MeshPart kept = part;
                        kept.first_index = static_cast<std::uint32_t>(out.indices.size());
                        for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                            if (std::size_t{part.first_index} + i + 2 >= mesh.indices.size()) break;
                            const std::uint32_t t[3] = {mesh.indices[part.first_index + i],
                                                        mesh.indices[part.first_index + i + 1],
                                                        mesh.indices[part.first_index + i + 2]};
                            if (assets::moving_triangle_node(anim.vertex_node, t[0], t[1], t[2]) != node) continue;
                            out.indices.insert(out.indices.end(), {t[0], t[1], t[2]});
                        }
                        kept.index_count = static_cast<std::uint32_t>(out.indices.size()) - kept.first_index;
                        if (kept.index_count) out.parts.push_back(kept);
                    }
                    return out;
                };
                def.still = filtered(assets::kStillVertex);
                for (std::uint32_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                    const std::uint16_t n =
                        assets::moving_triangle_node(anim.vertex_node, mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]);
                    if (n != assets::kStillVertex && std::find(def.nodes.begin(), def.nodes.end(), n) == def.nodes.end())
                        def.nodes.push_back(n);
                }
                // One instanced model of all the moving triangles; each vertex names its node in light_or_sway.x (its
                // offset among def.nodes + 1; 0: still), which no placed object uses otherwise (point lights reach
                // only regions), and the instance names the definition's first motion (zone.vert adds them).
                assets::Mesh moving;
                moving.name = mesh.name;
                moving.vertices = mesh.vertices;
                moving.materials = mesh.materials;
                moving.front_ccw = mesh.front_ccw;
                for (const auto& part : mesh.parts) {
                    assets::MeshPart kept = part;
                    kept.first_index = static_cast<std::uint32_t>(moving.indices.size());
                    for (std::uint32_t i = 0; i + 2 < part.index_count; i += 3) {
                        if (std::size_t{part.first_index} + i + 2 >= mesh.indices.size()) break;
                        const std::uint32_t t[3] = {mesh.indices[part.first_index + i], mesh.indices[part.first_index + i + 1],
                                                    mesh.indices[part.first_index + i + 2]};
                        if (assets::moving_triangle_node(anim.vertex_node, t[0], t[1], t[2]) == assets::kStillVertex)
                            continue;
                        moving.indices.insert(moving.indices.end(), {t[0], t[1], t[2]});
                        def.vertices.insert(def.vertices.end(), {t[0], t[1], t[2]});
                    }
                    kept.index_count = static_cast<std::uint32_t>(moving.indices.size()) - kept.first_index;
                    if (kept.index_count) moving.parts.push_back(kept);
                }
                std::sort(def.vertices.begin(), def.vertices.end());
                def.vertices.erase(std::unique(def.vertices.begin(), def.vertices.end()), def.vertices.end());
                def.first_motion = static_cast<std::uint32_t>(prep.motions.size()) + 1;
                for (std::uint16_t n : def.nodes) prep.motions.push_back({def.animation, n});
                // How far its vertices get from the object's origin, at every key and between keys.
                float reach = 0.0f;
                std::vector<glm::mat4> pose;
                const std::uint32_t samples = std::clamp<std::uint32_t>(anim.period_ms / 8, 8, 512);
                for (std::uint32_t k = 0; k <= samples; ++k) {
                    anim.pose(std::uint64_t{anim.period_ms} * k / samples, pose);
                    for (std::uint32_t v : def.vertices) {
                        const std::uint16_t n = v < anim.vertex_node.size() ? anim.vertex_node[v] : assets::kStillVertex;
                        const glm::mat4 m = n < pose.size() ? pose[n] : glm::mat4(1.0f);
                        reach = std::max(reach, glm::length(glm::vec3(m * glm::vec4(mesh.vertices[v].position, 1.0f))));
                    }
                }
                models.emplace_back();
                models.back().reach = reach * 1.01f + 0.5f;
                def.number = static_cast<std::uint32_t>(models.size());
                const std::size_t base = model_vertices.size();
                append(moving, glm::mat4(1.0f), def.base_colors, false, false, nullptr, def.number);
                for (std::size_t i = 0; i < mesh.vertices.size() && base + i < model_vertices.size(); ++i) {
                    const std::uint16_t n = i < anim.vertex_node.size() ? anim.vertex_node[i] : assets::kStillVertex;
                    const auto at = std::find(def.nodes.begin(), def.nodes.end(), n);
                    model_vertices[base + i].light_or_sway.x =
                        at == def.nodes.end() ? 0.0f : static_cast<float>(at - def.nodes.begin() + 1);
                }
            }
            append(def.still, p.transform, p.vertex_colors, false, false);
            if (def.number != 0) {
                // This placement's baked light over the one the model was built with, channel by channel.
                glm::vec4 tint(1.0f);
                if (p.vertex_colors.size() == mesh.vertices.size()) {
                    glm::vec4 mine(0.0f), base(0.0f);
                    for (std::uint32_t v : def.vertices) {
                        const std::uint32_t b = v < def.base_colors.size() ? def.base_colors[v] : mesh.vertices[v].color;
                        for (int c = 0; c < 4; ++c) {
                            mine[c] += static_cast<float>((p.vertex_colors[v] >> (8 * c)) & 0xff);
                            base[c] += static_cast<float>((b >> (8 * c)) & 0xff);
                        }
                    }
                    for (int c = 0; c < 4; ++c) tint[c] = base[c] > 0.0f ? std::clamp(mine[c] / base[c], 0.0f, 8.0f) : 1.0f;
                }
                InstancedModel& model = models[def.number - 1];
                GpuInstance instance = make_instance(p.transform, tint);
                instance.normal_row[1].w = static_cast<float>(def.first_motion); // zone.vert: its motions first
                model.instances.push_back(instance);
                model.transforms.push_back(p.transform);
                ++prep.animated_instances;
            }
            ++animated_placements;
            continue;
        }
        const auto base = vertices.size();
        append(it->second, p.transform, p.vertex_colors, false, is_plant(p.actor, it->second));
        if (willow) extend_willow_base(std::span(vertices).subspan(base), p.transform[3].z);
    }
    if (plants) log::info("zone renderer: {} plants sway in the wind", plants);
    if (missing_objects) log::warn("{} placements name objects the zone does not define", missing_objects);
    if (replaced_objects)
        log::info("zone renderer: {} placements drawn from model overrides, {} models instanced", replaced_objects,
                  models.size());
    if (animated_placements)
        log::info("zone renderer: {} placements of {} animated objects, {} moving parts", animated_placements,
                  animated_defs.size(), prep.animated_instances);
    if (options.multipass_lighting)
        log::info("multi-pass lighting: {} lights reach {} zone vertices", zone.lights.size(), lit_vertices);
    if (liquid_triangles) log::info("zone renderer: {} water and lava surface triangles", liquid_triangles);
    if (detail_triangles) log::info("zone renderer: {} detail texture triangles", detail_triangles);
    mark("mesh loop done", prep.started);

    // The land's uses counted (HorizonUse::level, slope): level ground under water (a harbour's floor, the sea bed) is
    // not the land's ground, and a slope with another surface under it (a roof, an overhang) is not its rock. Each
    // spot's water and lowest surface on a grid of kLandUseCell squares.
    if (!land_tris.empty()) {
        glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
        for (const auto& t : horizon_triangles)
            for (const glm::vec3& p : {t.a, t.b, t.c}) {
                lo = glm::min(lo, glm::vec2(p));
                hi = glm::max(hi, glm::vec2(p));
            }
        for (const auto& t : land_tris) {
            lo = glm::min(lo, glm::vec2(t.mid));
            hi = glm::max(hi, glm::vec2(t.mid));
        }
        const auto cells = [&](float a, float b) {
            return static_cast<int>(std::clamp(std::ceil((b - a) / kLandUseCell) + 1.0f, 1.0f, 4096.0f));
        };
        const int gx = cells(lo.x, hi.x), gy = cells(lo.y, hi.y);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::vector<float> water(static_cast<std::size_t>(gx) * static_cast<std::size_t>(gy), nan);
        std::vector<float> lowest(water.size(), nan);
        auto cell_of = [&](glm::vec2 p) {
            const int x = std::clamp(static_cast<int>((p.x - lo.x) / kLandUseCell), 0, gx - 1);
            const int y = std::clamp(static_cast<int>((p.y - lo.y) / kLandUseCell), 0, gy - 1);
            return static_cast<std::size_t>(y) * static_cast<std::size_t>(gx) + static_cast<std::size_t>(x);
        };
        // Each triangle's height at the middle of each square it covers (seen from above): the water's highest, the
        // solid surfaces' lowest. A wall (no area from above) marks nothing.
        for (const auto& t : horizon_triangles) {
            const glm::vec2 pa(t.a), pb(t.b), pc(t.c);
            const float det = (pb.x - pa.x) * (pc.y - pa.y) - (pb.y - pa.y) * (pc.x - pa.x);
            if (!(std::abs(det) > 1e-3f)) continue;
            const glm::vec2 a = glm::min(glm::min(pa, pb), pc), b = glm::max(glm::max(pa, pb), pc);
            const int x0 = static_cast<int>(std::floor((a.x - lo.x) / kLandUseCell));
            const int x1 = static_cast<int>(std::floor((b.x - lo.x) / kLandUseCell));
            const int y0 = static_cast<int>(std::floor((a.y - lo.y) / kLandUseCell));
            const int y1 = static_cast<int>(std::floor((b.y - lo.y) / kLandUseCell));
            for (int y = std::max(y0, 0); y <= std::min(y1, gy - 1); ++y)
                for (int x = std::max(x0, 0); x <= std::min(x1, gx - 1); ++x) {
                    const glm::vec2 p = lo + (glm::vec2(static_cast<float>(x), static_cast<float>(y)) + 0.5f) * kLandUseCell;
                    const float w1 = ((p.x - pa.x) * (pc.y - pa.y) - (p.y - pa.y) * (pc.x - pa.x)) / det;
                    const float w2 = ((pb.x - pa.x) * (p.y - pa.y) - (pb.y - pa.y) * (p.x - pa.x)) / det;
                    if (w1 < 0.0f || w2 < 0.0f || w1 + w2 > 1.0f) continue;
                    const float z = t.a.z + w1 * (t.b.z - t.a.z) + w2 * (t.c.z - t.a.z);
                    const std::size_t c = static_cast<std::size_t>(y) * static_cast<std::size_t>(gx) + static_cast<std::size_t>(x);
                    if (t.liquid) water[c] = std::isnan(water[c]) ? z : std::max(water[c], z);
                    else lowest[c] = std::isnan(lowest[c]) ? z : std::min(lowest[c], z);
                }
        }
        // A classic zone's water is a region more than a surface (Freeport's sea floor has none drawn over most of it):
        // the point just over a level triangle in a water region is under water too.
        std::vector<std::uint8_t> water_region(zone.regions.region_count() + 1, 0);
        for (std::uint32_t r = 1; r < water_region.size(); ++r) {
            using T = assets::RegionType;
            const auto type = static_cast<T>(zone.regions.info(r).flags & 0xffu);
            water_region[r] = type == T::Water || type == T::Slime || type == T::FreezingWater || type == T::Water2 ||
                              type == T::Water3 || type == T::Lava;
        }
        auto in_water = [&](const glm::vec3& p) {
            if (zone.regions.empty()) return false;
            const std::uint32_t r = zone.regions.region_at(p + glm::vec3(0.0f, 0.0f, 4.0f));
            return r < water_region.size() && water_region[r] != 0;
        };
        std::size_t under_water = 0, over_something = 0;
        for (const auto& t : land_tris) {
            const std::size_t c = cell_of(glm::vec2(t.mid));
            if (t.level) {
                if ((!std::isnan(water[c]) && t.mid.z < water[c] - 1.0f) || in_water(t.mid)) {
                    ++under_water;
                    continue;
                }
                t.use->level += t.area;
                if (t.by_edge) t.use->edge_level += t.area;
            } else {
                if (!std::isnan(lowest[c]) && t.mid.z > lowest[c] + kLandOverhang) {
                    ++over_something;
                    continue;
                }
                t.use->slope += t.area;
                if (t.by_edge) t.use->edge_slope += t.area;
            }
        }
        log::info("zone renderer: the land's materials measured over {} triangles ({} level ones under water, {} slopes "
                  "over something, left out)",
                  land_tris.size(), under_water, over_something);
    }

    // The land's materials (render/horizon.h): the zone's plain materials (no shader effect of their own, no
    // scrolling) that cover the most level ground and slopes, and its most used water.
    struct LandPick {
        const MaterialKey *ground = nullptr, *rock = nullptr, *water = nullptr;
    };
    auto pick_land = [&] {
        LandPick p;
        // By the zone's edge when anything plain lies there (HorizonUse::edge_level), else over the whole zone.
        bool edge_ground = false, edge_rock = false;
        for (const auto& [key, use] : horizon_uses)
            if (key.liquid == 0 && key.eqg == assets::EqgShader::None && !key.frames.empty() &&
                looks.at(key).effect.slide == glm::vec4(0.0f) && use.uv_area > 0.0f && use.area > 0.0f) {
                edge_ground |= use.edge_level > 0.0f;
                edge_rock |= use.edge_slope > 0.0f;
            }
        auto level_of = [&](const HorizonUse& u) { return edge_ground ? u.edge_level : u.level; };
        auto slope_of = [&](const HorizonUse& u) { return edge_rock ? u.edge_slope : u.slope; };
        for (const auto& [key, use] : horizon_uses) {
            if (!(use.uv_area > 0.0f) || !(use.area > 0.0f)) continue;
            const bool plain = key.eqg == assets::EqgShader::None && !key.frames.empty() &&
                               looks.at(key).effect.slide == glm::vec4(0.0f);
            if (plain && key.liquid == 0) {
                if (!p.ground || level_of(use) > level_of(horizon_uses.at(*p.ground))) p.ground = &key;
                if ((!p.rock || slope_of(use) > slope_of(horizon_uses.at(*p.rock))) && !built_texture(key.frames.front()))
                    p.rock = &key;
            }
            if (key.liquid == static_cast<std::uint8_t>(Liquid::Water) &&
                (!p.water || use.liquid > horizon_uses.at(*p.water).liquid))
                p.water = &key;
        }
        if (p.ground && !(horizon_uses.at(*p.ground).level > 0.0f)) p.ground = nullptr;
        if (p.ground && (!p.rock || !(horizon_uses.at(*p.rock).slope > 0.0f))) p.rock = p.ground;
        if (!p.ground) p.rock = nullptr;
        return p;
    };
    // The median of each channel, so a few lamp-lit vertices do not tint the land.
    auto median_color = [](const std::vector<std::uint32_t>& colors) {
        if (colors.empty()) return 0xffffffffu;
        std::uint32_t out = 0;
        std::vector<std::uint32_t> channel(colors.size());
        for (std::uint32_t k = 0; k < 4; ++k) {
            for (std::size_t i = 0; i < colors.size(); ++i) channel[i] = (colors[i] >> (8 * k)) & 0xffu;
            const auto mid = channel.begin() + static_cast<std::ptrdiff_t>(channel.size() / 2);
            std::nth_element(channel.begin(), mid, channel.end());
            out |= *mid << (8 * k);
        }
        return out;
    };
    auto look_of = [&](const MaterialKey& key, std::uint32_t color) {
        const HorizonUse& use = horizon_uses.at(key);
        HorizonLook look;
        look.frames = key.frames;
        look.delay = key.delay;
        look.two_sided = key.two_sided;
        look.front_ccw = key.front_ccw;
        look.density = std::sqrt(use.uv_area / use.area);
        look.flip = use.up < 0.0f;
        look.color = color;
        return look;
    };
    // Appends `tris` of `mesh` as the land under `key`'s material (`material` its look, if not yet known): mapped
    // flat with `look`'s texture scale, wound its way, its colour times the vertices' shade. Returns the triangles
    // added.
    HorizonScenery scenery;
    auto pack_mask = [](glm::vec4 mask) {
        std::uint32_t packed = 0;
        for (int k = 0; k < 4; ++k)
            packed |= static_cast<std::uint32_t>(std::clamp(mask[k], 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * k);
        return packed;
    };
    auto add_land = [&](MaterialKey key, const assets::Material& material, const HorizonLook& look,
                        const HorizonMesh& mesh, const std::vector<std::uint32_t>& tris, bool splat = false) {
        if (tris.empty()) return std::size_t{0};
        key.distant = true;
        key.multipass = false;
        key.land_splat = splat;
        looks.try_emplace(key, material);
        auto& out = by_material[key];
        std::unordered_map<std::uint32_t, std::uint32_t> made;
        for (std::size_t i = 0; i + 2 < tris.size(); i += 3) {
            const std::uint32_t t[3] = {tris[i], tris[i + (look.flip ? 2 : 1)], tris[i + (look.flip ? 1 : 2)]};
            for (std::uint32_t v : t) {
                auto [it, fresh] = made.try_emplace(v, static_cast<std::uint32_t>(vertices.size()));
                if (fresh) {
                    ZoneGpuVertex g{};
                    g.position = mesh.positions[v];
                    g.set_normal(mesh.normals[v]);
                    g.uv = glm::vec2(g.position) * look.density;
                    std::uint32_t c = look.color & 0xff000000u;
                    for (std::uint32_t k = 0; k < 3; ++k)
                        c |= static_cast<std::uint32_t>(
                                 static_cast<float>((look.color >> (8 * k)) & 0xffu) * mesh.shade[v] + 0.5f)
                             << (8 * k);
                    g.color = c;
                    if (splat && v < mesh.splat.size()) g.uv2 = mesh.splat[v];
                    if (splat && v < scenery.surface.size()) g.color2 = pack_mask(scenery.surface[v]);
                    vertices.push_back(g);
                }
                out.push_back(it->second);
            }
        }
        return tris.size() / 3;
    };

    std::string splat_rock, splat_sand; // the generated terrain's splat textures (Draw::land_splat)
    float splat_rock_density = 0.0f;
    // Pictures made here rather than read from the zone's files (the land's trees'), by texture name.
    std::unordered_map<std::string, assets::Image> generated_textures;
    // The land's trees (render::horizon_trees): the zone's own commonest trees (placed plants at least
    // kLandTreeMinHeight tall and at most kLandTreeMaxHeight times the commonest's, at most kLandTreeKinds of them,
    // each placed at least a quarter as often as the most), each drawn far as two crossed cards with its picture
    // (render/tree_impostor.h), instanced, standing where the land's woods are; as far apart as the zone's own trees
    // stand, a third of that in the woods and one and a half times it elsewhere. Tinted by the median of the zone's
    // light on its placements, as a replacement model is.
    constexpr std::size_t kLandTreeKinds = 3;
    constexpr float kLandTreeMaxHeight = 2.0f; // times the commonest tree's
    std::size_t land_trees = 0, land_tree_kinds = 0;
    auto add_land_trees = [&](const HorizonField& field, const HorizonMesh& land) {
        const auto started = std::chrono::steady_clock::now();
        struct Kind {
            const assets::Mesh* mesh = nullptr;
            std::size_t count = 0;
            std::vector<float> scales;
            std::vector<std::uint32_t> colors;
        };
        std::map<std::string, Kind> kinds;
        std::unordered_map<std::string, bool> plant;
        for (const auto& p : zone.placements) {
            auto it = zone.objects.find(p.actor);
            if (it == zone.objects.end()) continue;
            auto [known, fresh] = plant.try_emplace(p.actor, false);
            if (fresh) known->second = is_plant(p.actor, it->second);
            if (!known->second) continue;
            Kind& k = kinds[p.actor];
            k.mesh = &it->second;
            ++k.count;
            k.scales.push_back(glm::length(glm::vec3(p.transform[2])));
            if (k.colors.size() < 4096) k.colors.insert(k.colors.end(), p.vertex_colors.begin(), p.vertex_colors.end());
        }
        struct Chosen {
            const Kind* kind;
            float scale;  // the median placement's
            float height; // at that scale
        };
        std::vector<Chosen> chosen;
        for (auto& [actor, k] : kinds) {
            std::nth_element(k.scales.begin(), k.scales.begin() + static_cast<std::ptrdiff_t>(k.scales.size() / 2),
                             k.scales.end());
            const float scale = k.scales[k.scales.size() / 2];
            const float height = mesh_height(*k.mesh) * scale;
            if (height >= kLandTreeMinHeight) chosen.push_back({&k, scale, height});
        }
        std::sort(chosen.begin(), chosen.end(), [](const Chosen& a, const Chosen& b) { return a.kind->count > b.kind->count; });
        if (chosen.empty()) {
            log::info("zone renderer: no trees on the land ({} kinds of placed plants, none {:.0f} units tall)",
                      kinds.size(), kLandTreeMinHeight);
            return;
        }
        const std::size_t most = chosen.front().kind->count;
        const float usual = chosen.front().height;
        // Nor the giants: a zone walls its edges with trees several times its usual one's height (North Karana's
        // RPINE1, 304 units, by its 91-unit TREE5), which across the land would stand as a wall of their own.
        std::erase_if(chosen, [&](const Chosen& c) {
            return c.kind->count * 4 < most || c.height > kLandTreeMaxHeight * usual;
        });
        if (chosen.size() > kLandTreeKinds) chosen.resize(kLandTreeKinds);
        // The pictures from the game's own textures (a texture pack's replacement is not read: the far trees take the
        // zone's look).
        std::vector<std::unique_ptr<assets::Image>> decoded;
        std::unordered_map<std::string, const assets::Image*> by_name;
        auto lookup = [&](const assets::Material& m) -> const assets::Image* {
            if (m.frames.empty()) return nullptr;
            const std::string key = m.frames.front() + (m.blend == assets::BlendMode::Masked ? "#m" : "");
            if (auto f = by_name.find(key); f != by_name.end()) return f->second;
            const assets::Image* image = nullptr;
            if (auto data = zone.read_file(m.frames.front())) {
                auto decoded_image = assets::decode_texture(
                    *data, {.palette_index0_transparent = m.blend == assets::BlendMode::Masked, .wld_bmp_rows = true});
                if (decoded_image && decoded_image->format != assets::PixelFormat::RGBA8)
                    decoded_image = assets::to_rgba8(*decoded_image); // a DDS's blocks
                if (decoded_image && decoded_image->format == assets::PixelFormat::RGBA8 && !decoded_image->mips.empty()) {
                    decoded.push_back(std::make_unique<assets::Image>(std::move(*decoded_image)));
                    image = decoded.back().get();
                }
            }
            by_name.emplace(key, image);
            return image;
        };
        struct Made {
            std::uint32_t number;
            glm::mat4 base; // the impostor's foot to its origin, at the median scale
            glm::vec4 tint;
            float share;    // where its part of [0, 1) ends
        };
        std::vector<Made> made;
        std::size_t total = 0;
        for (const Chosen& c : chosen) total += c.kind->count;
        std::size_t placed = 0;
        for (const Chosen& c : chosen) {
            const std::string name = "hs_land_tree_" + std::to_string(made.size()) + ".bmp";
            auto impostor = tree_impostor(*c.kind->mesh, lookup, name);
            placed += c.kind->count;
            if (!impostor) continue;
            generated_textures[name] = std::move(impostor->image);
            models.emplace_back();
            models.back().land_trees = true;
            const auto number = static_cast<std::uint32_t>(models.size());
            append(impostor->mesh, glm::mat4(1.0f), kNoColors, false, false, nullptr, number);
            glm::vec4 tint(1.0f);
            if (!c.kind->colors.empty()) {
                const std::uint32_t m = median_color(c.kind->colors);
                for (int k = 0; k < 4; ++k) tint[k] = static_cast<float>((m >> (8 * k)) & 0xffu) / 255.0f;
            }
            const glm::vec3 mid = 0.5f * (impostor->lo + impostor->hi);
            const glm::mat4 base = glm::scale(glm::mat4(1.0f), glm::vec3(c.scale)) *
                                   glm::translate(glm::mat4(1.0f), -glm::vec3(mid.x, mid.y, impostor->lo.z));
            made.push_back({number, base, tint, static_cast<float>(placed) / static_cast<float>(total)});
            log::info("zone renderer: the land's trees: {} ({} placed, {:.0f} units tall)", c.kind->mesh->name,
                      c.kind->count, c.height);
        }
        if (made.empty()) {
            log::info("zone renderer: no trees on the land (no picture drawn of {} trees)", chosen.size());
            return;
        }
        made.back().share = 1.0f;
        // How far apart the zone's own trees stand, over its level ground.
        const glm::vec2 extent = prep.horizon.hi - prep.horizon.lo;
        const float spacing = std::sqrt(std::max(extent.x * extent.y, 1.0f) / static_cast<float>(total));
        const float woods = std::clamp(spacing / 3.0f, 40.0f, 400.0f);
        const float open = std::clamp(spacing * 1.5f, woods, 1600.0f);
        for (const HorizonTree& t : horizon_trees(field, land, woods, open)) {
            if (scenery.clear_of_trees(field, glm::vec2(t.foot))) continue;
            const Made* m = &made.back();
            for (const Made& k : made)
                if (t.pick < k.share) {
                    m = &k;
                    break;
                }
            const glm::mat4 transform = glm::translate(glm::mat4(1.0f), t.foot) *
                                        glm::rotate(glm::mat4(1.0f), t.yaw, glm::vec3(0.0f, 0.0f, 1.0f)) *
                                        glm::scale(glm::mat4(1.0f), glm::vec3(t.scale)) * m->base;
            InstancedModel& model = models[m->number - 1];
            model.instances.push_back(make_instance(transform, m->tint));
            model.transforms.push_back(transform);
            ++land_trees;
        }
        land_tree_kinds = made.size();
        log::info("zone renderer: the land's trees, {} of {} kinds of the zone's (spacing {:.0f}: {:.0f} in the woods, "
                  "{:.0f} elsewhere), in {:.0f} ms", land_trees, land_tree_kinds, spacing, woods, open,
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    };
    // The land round the zone (render/horizon.h): a mesh past its edges, drawn with the zone's own plain materials that cover the most level ground, slopes and water (their
    // texture scale, their winding, the level ground's median baked light), so it is shaded, lit and hazed as the zone
    // is. Its draws are `distant`: no shadows, shown by set_distant.
    {
        prep.horizon = horizon_land(horizon_triangles, horizon_seed(zone.name));
        // A zone floating in the sky has open sky under it: no land round it (and so no fog past its edge).
        if (horizon_open_below(zone.name)) prep.horizon.valid = false;
        // Heightmap tiles can give a valid extent without any plain material for the distant ground.
        // Keep the measurement, but build and cache hills only when the renderer can draw them.
        const LandPick pick = pick_land();
        HorizonField field = pick.ground ? horizon_field(horizon_triangles, prep.horizon) : HorizonField{};
        HorizonMesh land;
        // Its hills worn (render::horizon_terrain): read back from the cache when worn from the same ground before.
        if (field.valid()) {
            const auto started = std::chrono::steady_clock::now();
            const std::uint64_t key = horizon_terrain_key(field);
            std::optional<HorizonTerrain> terrain;
            if (!options.terrain_cache.empty())
                if (auto bytes = read_file(options.terrain_cache)) terrain = read_horizon_terrain(*bytes, key);
            const bool cached = terrain.has_value();
            if (!terrain) {
                terrain = horizon_terrain(field);
                if (terrain->valid() && !options.terrain_cache.empty()) {
                    const auto bytes = write_horizon_terrain(*terrain, key);
                    write_file_atomic(options.terrain_cache,
                                      std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
                }
            }
            log::info("zone renderer: the land's terrain, {}x{} nodes of {:.0f} units, worn {:.0f} to {:.0f} units, {} "
                      "in {:.0f} ms",
                      terrain->nx, terrain->ny, terrain->cell, terrain->worn_lo, terrain->worn_hi,
                      cached ? "from the cache" : "worn",
                      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
            if (terrain->valid()) field.terrain = std::make_shared<const HorizonTerrain>(std::move(*terrain));
            land = horizon_mesh(field);
            if (pick.water) join_horizon_water(field, horizon_triangles, land);
        }
        std::size_t land_triangles = 0;
        if (pick.ground && !land.empty()) {
            const std::uint32_t land_color = median_color(horizon_uses.at(*pick.ground).colors);
            auto build = std::make_shared<HorizonBuild>();
            build->ground = look_of(*pick.ground, land_color);
            build->rock = look_of(*pick.rock, land_color);
            scenery = horizon_scenery(field, land, horizon_landscape(zone.name), pick.water != nullptr);
            land_triangles +=
                add_land(*pick.ground, looks.at(*pick.ground), build->ground, land, land.ground, !land.splat.empty());
            if (!land.splat.empty()) {
                splat_rock = pick.rock->frames.front();
                splat_rock_density = build->rock.density;
                // Sand: the zone's plain level texture that says so by its name, else the ground's own, made sandy.
                float best = 0.0f;
                for (const auto& [key, use] : horizon_uses) {
                    if (key.liquid != 0 || key.frames.empty() || key.eqg != assets::EqgShader::None) continue;
                    std::string name = key.frames.front();
                    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (name.find("sand") == std::string::npos && name.find("beach") == std::string::npos) continue;
                    if (built_texture(name)) continue;
                    if (use.level > best) {
                        best = use.level;
                        splat_sand = key.frames.front();
                    }
                }
                if (splat_sand.empty()) splat_sand = pick.ground->frames.front();
                log::info("zone renderer: the land splatted: rock '{}', sand '{}'", splat_rock, splat_sand);
            }
            if (pick.water) {
                const HorizonLook water = look_of(*pick.water, median_color(horizon_uses.at(*pick.water).colors));
                // Both faces: a classic water surface is two sheets, one facing up and one down (its facing measures
                // 0), so the facing the land would take from it is a guess, and the wrong one hid the whole sea.
                MaterialKey water_key = *pick.water;
                water_key.two_sided = true;
                land_triangles += add_land(water_key, looks.at(*pick.water), water, land, land.water);
            }
            if (!scenery.faces.empty()) {
                // Both faces of the sails can show. Keep every part in the distant batch, out of collision,
                // shadow maps, cover, water probes and the terrain cache.
                MaterialKey key = *pick.ground;
                key.two_sided = key.distant = key.land_splat = true;
                key.multipass = false;
                looks.try_emplace(key, looks.at(*pick.ground));
                auto& indices_out = by_material[key];
                for (const auto& face : scenery.faces) {
                    ZoneGpuVertex v{};
                    const bool stone = face.color.r < 0.0f;
                    v.color = land_color;
                    v.uv2 = {stone ? 2.0f : -1.0f, 0.0f};
                    v.color2 = stone ? 0u : pack_mask(glm::vec4(face.color, 0.0f));
                    v.light_or_sway = face.motion;
                    v.set_normal(glm::normalize(glm::cross(face.b - face.a, face.c - face.a)));
                    for (auto p : {face.a, face.b, face.c}) {
                        v.position = p;
                        v.uv = glm::vec2(p) * build->ground.density;
                        indices_out.push_back(static_cast<std::uint32_t>(vertices.size()));
                        vertices.push_back(v);
                    }
                }
                log::info("horizon: {} rocks, {} clearings, {} ships, {} scenery triangles",
                          scenery.rocks, scenery.clearings.size(), scenery.ships, scenery.faces.size());
            }
            if (options.land_trees) add_land_trees(field, land);
            if (build->ground.valid())
                build->lawn = {horizon_lawn_ground(field, land), build->ground.frames.front(), build->ground.density};
            build->skyline = horizon_skyline(field, zone.name);
            build->field = std::move(field);
            prep.horizon_build = std::move(build);
        }
        const HorizonLand& h = prep.horizon;
        if (land_triangles)
            log::info("zone renderer: the land round the zone, {} triangles ({} ground '{}', rock '{}', {} water), "
                      "level ground ({:.0f} {:.0f}) to ({:.0f} {:.0f}) at {:.0f}, relief {:.0f}",
                      land_triangles, land.ground.size() / 3, pick.ground->frames.front(), pick.rock->frames.front(),
                      pick.water ? land.water.size() / 3 : 0, h.lo.x, h.lo.y, h.hi.x, h.hi.y, h.ground, h.relief);
        else
            log::info("zone renderer: no land round the zone ({} terrain triangles{})", horizon_triangles.size(),
                      horizon_open_below(zone.name) ? ", open sky under it"
                      : !h.valid                    ? ", too little level ground"
                      : pick.ground                 ? ""
                                                    : ", no plain ground material");
    }

    // The mesh tangents (assets/mesh_tangents.h): the zone's own geometry's in the world, welded across its meshes; the
    // instanced models' in their own space (zone.vert turns them with the placement).
    // Pack maps resolve during texture decoding below, so an active pack keeps the full path. Otherwise only
    // vertices used by a native normal map need a tangent, even in a zone with millions of other corners.
    const auto& pack = assets::texture_overrides();
    const bool pack_maps = options.material_maps && pack.material_maps() && pack.size() != 0;
    const auto add_tangents = [&](std::span<ZoneGpuVertex> verts, const auto& lists) {
        if (verts.empty() || !assets::mesh_tangents_enabled()) return;
        std::vector<std::span<const std::uint32_t>> spans;
        spans.reserve(lists.size());
        std::vector<std::uint8_t> selected;
        for (const auto& [key, list] : lists) {
            spans.emplace_back(list);
            if (pack_maps || looks.at(key).effect.normal_map.empty()) continue;
            if (selected.empty()) selected.resize(verts.size());
            for (const auto index : list)
                if (index < selected.size()) selected[index] = 1;
        }
        if (pack_maps || !selected.empty()) set_tangents(verts, spans, selected);
    };
    add_tangents(vertices, by_material);
    add_tangents(model_vertices, model_by_material);
    // Make tangents in each prop's own space. Welding unrelated models at their local origins mixes their UVs.
    std::size_t shared_placements = 0;
    for (const auto& [actor, placements] : shared_props) {
        if (cancelled()) return nullptr;
        const auto& mesh = zone.objects.at(actor);
        auto& model = models.emplace_back();
        model.static_prop = true;
        const auto start = model_vertices.size();
        append(mesh, glm::mat4(1.0f), placements.front()->vertex_colors, false, false, nullptr,
               static_cast<std::uint32_t>(models.size()));
        if (pack_maps || std::any_of(mesh.materials.begin(), mesh.materials.end(),
                                     [](const auto& mat) { return !mat.effect.normal_map.empty(); })) {
            const std::span<const std::uint32_t> lists[] = {mesh.indices};
            set_tangents(std::span(model_vertices).subspan(start), lists);
        }
        for (const auto* p : placements) {
            model.instances.push_back(make_instance(p->transform, glm::vec4(1.0f)));
            model.transforms.push_back(p->transform);
        }
        shared_placements += placements.size();
    }
    if (shared_placements)
        log::info("zone renderer: {} placements share {} static models", shared_placements, shared_props.size());

    // The instanced models join the geometry: their meshes' vertices and triangles at the end, their placements in the
    // instance buffer after the identity, each model's together and by 128-unit cell (so that the neighbouring ones in
    // view go in one call).
    prep.instances.assign(1, GpuInstance{});
    {
        const auto vbase = static_cast<std::uint32_t>(vertices.size());
        vertices.insert(vertices.end(), model_vertices.begin(), model_vertices.end());
        std::vector<ZoneGpuVertex>().swap(model_vertices);
        for (auto& [key, list] : model_by_material) {
            for (std::uint32_t& i : list) i += vbase;
            by_material.emplace(key, std::move(list));
        }
        for (InstancedModel& model : models) {
            struct Placed { std::int64_t cell; std::size_t at; };
            std::vector<Placed> order;
            for (std::size_t i = 0; i < model.instances.size(); ++i) {
                const glm::mat4& m = model.transforms[i];
                order.push_back({cell_key(static_cast<std::int64_t>(std::floor(m[3].x / 128.0f)),
                                          static_cast<std::int64_t>(std::floor(m[3].y / 128.0f))),
                                 i});
            }
            std::stable_sort(order.begin(), order.end(),
                             [](const Placed& a, const Placed& b) { return a.cell < b.cell; });
            std::vector<GpuInstance> instances;
            std::vector<glm::mat4> transforms;
            for (const Placed& o : order) {
                instances.push_back(model.instances[o.at]);
                transforms.push_back(model.transforms[o.at]);
            }
            model.instances = std::move(instances);
            model.transforms = std::move(transforms);
            model.first_instance = static_cast<std::uint32_t>(prep.instances.size());
            prep.instances.insert(prep.instances.end(), model.instances.begin(), model.instances.end());
        }
    }
    // Texture slot 0 is plain white, used for anything that fails to load.
    const std::size_t replaced_before = assets::texture_overrides().applied();
    {
        assets::Image white;
        white.width = white.height = 1;
        white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
        prep.images.push_back({std::move(white), TextureUse::Data});
    }
    // Find shared uses before decoding the first material. A later animation, cut-out or special
    // pass must still see full detail. Terrain tiles need level zero for the deduplication index.
    const auto limit = limits.max_side && pack.size() ? limits.detail_bytes : 0;
    auto slot_key = [](const std::string& name, bool masked, TextureUse use, bool reads_alpha, bool wave) {
        return name + (masked ? "#m" : "") + (use == TextureUse::Data ? "#d" : "") +
               (reads_alpha ? "#a" : "") + (wave ? "#w" : "");
    };
    std::unordered_set<std::string> pinned;
    if (limit) {
        pinned.insert(splat_rock);
        pinned.insert(splat_sand);
        for (const auto& [key, look] : looks) {
            const auto st = material_state(look);
            const auto mode = mode_of(look.eqg_shader);
            const auto& e = look.effect;
            if (static_cast<Pass>(st.pass) != Pass::Opaque || st.alpha_ref > 0.0f || st.opacity != 1.0f ||
                key.frames.size() != 1 || mode != kClassic || static_cast<Liquid>(key.liquid) != Liquid::None ||
                key.flame) {
                for (const auto& name : key.frames)
                    pinned.insert(slot_key(name, st.masked_texture, TextureUse::Color, !st.alpha_unused(), false));
                if (pack_maps && mode == kClassic && !key.frames.empty() && !e.specular) {
                    const auto& name = key.frames.front();
                    pinned.insert(name + "#n");
                    pinned.insert(name + "#r");
                    if (st.alpha_unused()) pinned.insert(name + "#h");
                }
            }
            // Only extra colour slots can alias a diffuse slot. Wave and linear data slots
            // have their own keys and never request a streaming source.
            pinned.insert(e.textures.begin(), e.textures.end());
            pinned.insert(e.coverage_map);
        }
    }
    std::uint64_t full = 0, tails = 0, skipped = 0;
    auto keep_image = [&](assets::Image image, TextureUse use, assets::PackMipSource source = {}) {
        if (source.drop) {
            if (!prep.streaming) prep.streaming = std::make_unique<Streaming>();
            auto& stream = *prep.streaming;
            const auto slot = static_cast<std::uint32_t>(prep.images.size());
            const auto coarse = source.drop;
            const auto bytes = source.file_bytes - source.header_bytes;
            full += bytes;
            tails += source.file_bytes - source.offset;
            skipped += source.offset - assets::kMaxDdsHeader;
            stream.order.push_back(stream.entries.size());
            stream.entries.push_back({slot, std::move(source), coarse, coarse * zone_stream::kFadeSteps, {}});
            stream.demand.push_back({bytes});
        }
        prep.images.push_back({std::move(image), use});
    };
    std::unordered_map<std::string, std::uint32_t> slots; // name + masked, data and reads-alpha flags -> slot
    std::unordered_map<std::string, assets::TextureMapSource> map_sources;
    auto unavailable = [&](const std::string& name) {
        if (++prep.out_of_slots == 1)
            log::warn("zone texture {}: no free texture slots ({} used)", name, prep.images.size());
    };
    // The same heightmap image can occur on hundreds of tiles under different names. Index the decoded level
    // zero after border handling and pack overrides. Its bytes belong to the image's mip vector, which keeps
    // its allocation when prep.images grows. Compare the rest of the image too before sharing a slot.
    std::unordered_multimap<std::string_view, std::uint32_t> tile_slots;
    auto tile_slot = [&](const assets::Image& image, TextureUse use, std::uint32_t next) {
        if (image.mips.empty() || image.mips.front().empty()) return next;
        const auto& pixels = image.mips.front();
        const std::string_view level(reinterpret_cast<const char*>(pixels.data()), pixels.size());
        const auto range = tile_slots.equal_range(level);
        for (auto it = range.first; it != range.second; ++it) {
            const auto& other = prep.images[it->second];
            if (other.use == use && other.image.format == image.format && other.image.width == image.width &&
                other.image.height == image.height && other.image.mips == image.mips) return it->second;
        }
        if (next < max_images) tile_slots.emplace(level, next);
        return next;
    };
    auto slot_for = [&](const assets::Material& material, const std::string& name, bool masked, TextureUse use = TextureUse::Color,
                        bool reads_alpha = false, bool wave = false) -> std::uint32_t {
        if (name.empty()) return 0;
        std::string key = slot_key(name, masked, use, reads_alpha, wave);
        if (auto it = slots.find(key); it != slots.end()) return it->second;
        std::uint32_t slot = 0;
        const bool tile = name.starts_with("__terrain_") && zone.generated_files.contains(name);
        if (prep.images.size() >= max_images && (!tile || generated_textures.contains(name))) {
            unavailable(name);
        } else if (auto g = generated_textures.find(name); g != generated_textures.end()) {
            slot = static_cast<std::uint32_t>(prep.images.size());
            keep_image(g->second, use);
        } else {
            auto data = zone.read_file(name);
            std::string error;
            assets::PackMipSource mips{{}, limits.max_side};
            auto image = assets::decode_game_texture(
                name, data, {.palette_index0_transparent = masked, .wld_bmp_rows = true, .reads_alpha = reads_alpha},
                &error, zone.name, pack_maps ? &map_sources[name] : nullptr,
                limit && use == TextureUse::Color && !tile && !pinned.contains(key) ? &mips : nullptr);
            if (image) {
                // A single compressed normal needs expanding for the upload's linear UNORM blit.
                if (wave && image->mips.size() == 1 && image->format != assets::PixelFormat::RGBA8)
                    *image = assets::to_rgba8(*image);
                const auto next = static_cast<std::uint32_t>(prep.images.size());
                slot = tile ? tile_slot(*image, use, next) : next;
                if (slot == next) {
                    if (next < max_images) {
                        keep_image(std::move(*image), use, std::move(mips));
                    } else {
                        unavailable(name);
                        slot = 0;
                    }
                }
            } else if (data) {
                ++prep.undecodable;
                log::warn("{}: zone texture {}: decode failed ({}, material {})", zone.name, name, error, material.name);
            } else {
                ++prep.absent;
                const char* role = name == "grid_standard.dds" ? "editor placeholder"
                                 : use == TextureUse::Data ? "surface map" : "texture";
                log::warn("{}: zone {} {}: not found (material {}, sources {})", zone.name, role, name, material.name,
                          zone.from_eqg ? "EQG, loose files, Resources/WaterSwap" : "zone files and archives");
            }
        }
        slots.emplace(std::move(key), slot);
        return slot;
    };
    // A texture pack's normal or roughness map for the texture `name` (assets/texture_overrides.h), 0 = none.
    auto map_slot_for = [&](const std::string& name, assets::TextureMap map) -> std::uint32_t {
        if (name.empty()) return 0;
        std::string key = name + (map == assets::TextureMap::Normal ? "#n" : map == assets::TextureMap::Height ? "#h" : "#r");
        if (auto it = slots.find(key); it != slots.end()) return it->second;
        std::uint32_t slot = 0;
        // The diffuse upload read this file already. Generated impostors have no pack source.
        if (const auto source = map_sources.find(name); source != map_sources.end()) {
            ++prep.pack_map_lookups;
            assets::PackMipSource mips{{}, limits.max_side};
            if (auto image = assets::decode_texture_map_from_source(
                    name, source->second, map, true, zone.name, limit && !pinned.contains(key) ? &mips : nullptr)) {
                if (prep.images.size() < max_images && prep.images.size() <= 0xffff) {
                    slot = static_cast<std::uint32_t>(prep.images.size());
                    keep_image(std::move(*image), TextureUse::Data, std::move(mips));
                } else {
                    unavailable(name);
                }
            }
        }
        slots.emplace(std::move(key), slot);
        return slot;
    };

    // A water material's own environment, a cube map whose name holds "noswap" (the original keeps it instead of the
    // scene's sky cube; a cave's, a volcano's): laid out as an octahedral map (assets::decode_cube_as_octahedral).
    auto env_slot_for = [&](const std::string& name) -> std::uint32_t {
        if (name.find("noswap") == std::string::npos) return 0;
        std::string key = name + "#env";
        if (auto it = slots.find(key); it != slots.end()) return it->second;
        std::uint32_t slot = 0;
        if (auto data = zone.read_file(name))
            if (auto image = assets::decode_cube_as_octahedral(*data); image && prep.images.size() < max_images) {
                slot = static_cast<std::uint32_t>(prep.images.size());
                keep_image(std::move(*image), TextureUse::Color);
            }
        if (!slot) log::debug("zone environment map {}: not a cube map", name);
        slots.emplace(std::move(key), slot);
        return slot;
    };

    std::vector<std::uint32_t> indices;
    std::vector<GroundList*> ground_of; // Draw::ground
    for (auto& [key, list] : by_material) {
        if (cancelled()) return nullptr; // (each material may decode its textures)
        const assets::Material& look = looks.at(key);
        Draw d;
        d.first_index = static_cast<std::uint32_t>(indices.size());
        d.index_count = static_cast<std::uint32_t>(list.size());
        d.frame_delay_ms = key.delay;
        d.two_sided = key.two_sided;
        d.front_ccw = key.front_ccw;
        d.lod = key.lod;
        d.instanced = key.instanced;
        d.land_trees = key.instanced != 0 && models[key.instanced - 1].land_trees;
        d.land_splat = key.land_splat;
        MaterialState st = material_state(look);
        d.mode = mode_of(look.eqg_shader);
        const auto& e = look.effect;
        // RegionWater and RegionLavaH both scroll a normal. Keep authored mip chains intact.
        const bool waves = d.mode == kWater && !e.textures.empty() && !e.textures.front().empty();
        if (waves) d.extra_slots[0] = slot_for(look, e.textures.front(), false, TextureUse::Data, false, true);
        for (const auto& name : key.frames) {
            // A missing diffuse is represented by the normal's name. Reuse its actual slot so zone.frag
            // never mistakes a second upload of the wave directions for a separate color texture.
            const auto slot = waves && name == e.textures.front()
                                  ? d.extra_slots[0]
                                  : slot_for(look, name, st.masked_texture, TextureUse::Color, !st.alpha_unused());
            d.frame_slots.push_back(waves && !slot ? d.extra_slots[0] : slot);
        }
        for (std::size_t i = 0; i < e.textures.size() && i < d.extra_slots.size(); ++i) {
            // The wave normal is already bound. Only a noswap cube is used, via env_slot_for below.
            if (i < 2 && d.mode == kWater) continue;
            // Terrain blend weights are linear data. Color mip generation would brighten intermediate weights.
            if (i == 0 && look.eqg_shader == assets::EqgShader::TerrainTile) {
                if (e.detail_scale.w >= 2.0f) d.extra_slots[i] = slot_for(look, e.textures[i], false, TextureUse::Data);
                continue;
            }
            d.extra_slots[i] = slot_for(look, e.textures[i], false);
        }
        d.slide = e.slide;
        if (d.mode == kClassic) {
            // The surface maps of the opaque, Alpha and Chroma classes (the modern lighting's): the normal map in
            // slot 1, filtered as data.
            const bool normal_map = !e.normal_map.empty();
            if (normal_map) d.extra_slots[0] = slot_for(look, e.normal_map, false, TextureUse::Data);
            d.surface |= zone_surface::eqg_surface_flags(e, normal_map && d.extra_slots[0] != 0);
            d.extra = {e.shininess, e.gloss, e.env_strength, 0.0f};
            if (!key.land_splat && !e.coverage_map.empty()) {
                // As on actors, coverage modulates RGB only. Slot 4 and params.z are free on the classic path.
                d.extra_slots[3] = slot_for(look, e.coverage_map, false);
                if (d.extra_slots[3]) {
                    d.surface |= zone_surface::kMplCoverage;
                    d.param_z = std::clamp(e.coverage_scale, 0.0f, 65536.0f);
                }
            }
            // A material's own normal map and highlight win over a texture pack's.
            if (pack_maps && !key.frames.empty() && (d.surface & (kNormalMap | kSpecular)) == 0u) {
                d.maps = map_slot_for(key.frames.front(), assets::TextureMap::Normal);
                d.maps |= map_slot_for(key.frames.front(), assets::TextureMap::Roughness) << 16;
            }
            // A pack's height map: the relief (zone.frag), on opaque surfaces only. It moves the texture coordinates,
            // and the depth pre-pass's alpha test (zone_depth.frag) reads the unmoved ones.
            if (d.maps != 0u && st.alpha_unused()) d.height_slot = map_slot_for(key.frames.front(), assets::TextureMap::Height);
        }
        // RegionLava draws more than lava (energy, slime, mist): the shader makes a fire-coloured texture lava, and
        // one named so whatever its colour.
        if (d.mode == kLava && !key.frames.empty()) {
            const std::string& name = key.frames.front();
            for (const char* word : {"lava", "magma", "molten"})
                if (name.find(word) != std::string::npos) d.surface |= kMolten;
        }
        if (look.eqg_shader == assets::EqgShader::LavaH) d.surface |= kEnergy;
        if (look.eqg_shader == assets::EqgShader::AddAlpha) d.surface |= kAdditiveGlow;
        switch (d.mode) {
        case kTerrainTile: d.extra = e.detail_scale; break;
        case kRegionTerrain: d.param_z = e.coverage_scale; break;
        case kWater:
            d.extra = {e.fresnel_bias, e.fresnel_power, e.uv_scale, e.reflection_amount};
            d.extra2 = e.water_color1;
            d.extra3 = e.water_color2;
            d.extra4 = glm::vec4(glm::vec3(e.reflection_color), e.reflection_amount);
            if (e.textures.size() > 1)
                if (std::uint32_t env = env_slot_for(e.textures[1])) {
                    d.extra_slots[1] = env;
                    d.surface |= kEnvMap;
                }
            break;
        default: break;
        }
        d.multipass = key.multipass;
        d.liquid = static_cast<Liquid>(key.liquid);
        d.flame = key.flame;
        d.distant = key.distant;
        if (d.land_splat) {
            d.extra_slots[0] = slot_for(look, splat_rock, false);
            d.extra_slots[1] = slot_for(look, splat_sand, false);
            // zone.frag: the rock's texture scale (its repeats a unit), half the zone's own: at the zone's scale its
            // pattern repeated every square or two down the land's long slopes, as stripes.
            d.param_z = splat_rock_density * kLandRockScale;
        }
        d.pass = static_cast<Pass>(st.pass);
        d.alpha_ref = st.alpha_ref;
        d.opacity = st.opacity;
        d.fog = st.fog;
        d.lit = st.lit;
        if (d.mode == kClassic && d.pass == Pass::Opaque && d.alpha_ref <= 0 && d.liquid == Liquid::None &&
            d.instanced == 0 && !d.moving && key.frames.size() == 1 && zone_surface::natural_ground(key.frames.front()))
            d.surface |= zone_surface::kNaturalGround;
        if (d.pass == Pass::Opaque && !d.flame && !d.distant && !d.land_trees && d.alpha_ref > 0.0f &&
            d.frame_delay_ms && d.frame_slots.size() > 1) {
            const auto first = d.frame_slots.front();
            d.animated_cutout = std::any_of(d.frame_slots.begin() + 1, d.frame_slots.end(), [&](auto slot) {
                return slot != first && !same_shadow_alpha(prep.images[first].image, prep.images[slot].image);
            });
        }
        if (const auto ground = ground_lists.find(key); ground != ground_lists.end() && d.pass == Pass::Opaque) {
            d.ground = static_cast<std::int32_t>(ground_of.size());
            ground_of.push_back(&ground->second);
        }
        indices.insert(indices.end(), list.begin(), list.end());
        prep.draws.push_back(std::move(d));
    }
    if (prep.streaming) {
        auto& stream = *prep.streaming;
        stream.limit = limit;
        stream.by_slot.resize(prep.images.size(), SIZE_MAX);
        for (auto i : stream.order) stream.by_slot[stream.entries[i].slot] = i;
        log::info("zone texture streaming: {} slots, {} bytes full, {} bytes initially, {} file bytes skipped",
                  stream.entries.size(), full, tails, skipped);
    }
    by_material.clear(); // release the source index lists before allocating the fetch remap
    std::stable_sort(prep.draws.begin(), prep.draws.end(), [](const Draw& a, const Draw& b) { return a.pass < b.pass; });
    // The draws' triangles in chunks, the culling's unit (render/culling.h; draw, draw_shadow, draw_point_shadow). An
    // opaque draw's triangles, whose order shows nowhere (the depth test settles what is in front), are sorted by the
    // 128-unit cell of their centre, one chunk a cell. A blended or additive draw keeps its triangles' order (a
    // blended one shows it where its triangles cross), so its chunks are runs of neighbouring triangles: a new one
    // starts when the next triangle would stretch the run's box past a cell's size across. Ordinary alpha runs
    // also stop between placements. Each vertex counts with the room its sway can take it (sway_reach).
    constexpr float kChunk = 128.0f;
    std::vector<std::int64_t> chunk_cells; // an opaque draw's chunks' cells, by chunk
    if (cancelled()) return nullptr;
    // Each vertex once: Smooth Ground gives every source triangle vertices of its own, so the two at a shared corner
    // hold the same bytes. Sorted alpha draws keep theirs: their chunks are cut by vertex number. The unused copies
    // go in optimize_fetch below.
    const std::size_t source_vertices = vertices.size();
    {
        const auto first = first_equal_vertex(vertices);
        for (const Draw& d : prep.draws)
            if (!sort_alpha(d))
                for (std::uint32_t& i : std::span(indices).subspan(d.first_index, d.index_count)) i = first[i];
        for (GroundList* ground : ground_of)
            for (auto& level : ground->indices)
                for (std::uint32_t& i : level) i = first[i];
    }
    mark("vertices welded", prep.started);
    if (cancelled()) return nullptr;
    // The opaque index ranges whose triangles are reordered for the vertex cache, once the chunks are cut. No two
    // overlap.
    std::vector<IndexRange> cache_ranges;
    for (std::uint32_t di = 0; di < prep.draws.size(); ++di) {
        Draw& d = prep.draws[di];
        const std::uint32_t count = d.index_count / 3;
        if (d.instanced) {
            if (d.pass == Pass::Opaque) cache_ranges.push_back({d.first_index, d.index_count});
            // Each placement starts with the model's box in the placement's transform. Nearby static copies
            // can share a chunk below.
            glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
            bool sways = false;
            for (std::uint32_t i = 0; i < d.index_count; ++i) {
                const ZoneGpuVertex& v = vertices[indices[d.first_index + i]];
                const float r = sway_reach(v.sway());
                sways |= r > 0.0f;
                lo = glm::min(lo, v.position - r);
                hi = glm::max(hi, v.position + r);
            }
            const InstancedModel& model = models[d.instanced - 1];
            d.cover_prop = model.static_prop || (model.replacement_cover && !sways);
            // An animated part: anywhere its animation takes it (a cube round its object's origin).
            if (model.reach > 0.0f) {
                d.moving = true;
                lo = glm::vec3(-model.reach);
                hi = glm::vec3(model.reach);
            }
            d.first_chunk = static_cast<std::uint32_t>(prep.chunks.size());
            for (std::size_t i = 0; i < model.instances.size() && d.index_count > 0; ++i) {
                const glm::mat4& m = model.transforms[i];
                Chunk c;
                c.draw = di;
                c.first_index = d.first_index;
                c.index_count = d.index_count;
                c.instance = model.first_instance + static_cast<std::uint32_t>(i);
                c.sways = sways;
                c.box_min = glm::vec3(std::numeric_limits<float>::max());
                c.box_max = glm::vec3(-std::numeric_limits<float>::max());
                for (int k = 0; k < 8; ++k) {
                    const glm::vec3 corner((k & 1) ? hi.x : lo.x, (k & 2) ? hi.y : lo.y, (k & 4) ? hi.z : lo.z);
                    const glm::vec3 w(m * glm::vec4(corner, 1.0f));
                    c.box_min = glm::min(c.box_min, w);
                    c.box_max = glm::max(c.box_max, w);
                }
                prep.triangles += count;
                d.box_min = i == 0 ? c.box_min : glm::min(d.box_min, c.box_min);
                d.box_max = i == 0 ? c.box_max : glm::max(d.box_max, c.box_max);
                // Instances are contiguous in spatial order. Coalesce only static props, which have neither
                // per-instance LOD selection nor moving bounds, and keep their combined box within a cell's span.
                if (model.static_prop && i != 0) {
                    auto& last = prep.chunks.back();
                    const auto low = glm::min(last.box_min, c.box_min), high = glm::max(last.box_max, c.box_max);
                    if (glm::all(glm::lessThanEqual(high - low, glm::vec3(kChunk)))) {
                        last.box_min = low;
                        last.box_max = high;
                        ++last.instance_count;
                        continue;
                    }
                }
                prep.chunks.push_back(c);
                chunk_cells.push_back(0);
            }
            d.chunk_count = static_cast<std::uint32_t>(prep.chunks.size()) - d.first_chunk;
            continue;
        }
        prep.triangles += count;
        const bool sorted = d.pass == Pass::Opaque;
        const GroundList* ground = d.ground >= 0 ? ground_of[static_cast<std::size_t>(d.ground)] : nullptr;
        // The levels hold the coarser ground and, after it, the material's other triangles as they are.
        std::array<std::vector<std::uint32_t>, 2> level_indices;
        std::array<std::vector<std::int64_t>, 2> level_keys;
        if (ground)
            for (std::size_t l = 0; l < level_indices.size(); ++l) {
                level_indices[l] = ground->indices[l];
                for (const std::uint32_t block : ground->level_cells[l]) level_keys[l].push_back(cell_keys[block]);
                for (std::uint32_t t = static_cast<std::uint32_t>(ground->cells.size()); t < count; ++t) {
                    const std::uint32_t* idx = &indices[d.first_index + t * 3];
                    const glm::vec3 c =
                        (vertices[idx[0]].position + vertices[idx[1]].position + vertices[idx[2]].position) / 3.0f;
                    level_indices[l].insert(level_indices[l].end(), idx, idx + 3);
                    level_keys[l].push_back(cell_key(static_cast<std::int64_t>(std::floor(c.x / kChunk)),
                                                     static_cast<std::int64_t>(std::floor(c.y / kChunk))));
                }
            }
        std::vector<std::int64_t> keys;
        if (sorted) {
            struct Tri { std::int64_t key; std::uint32_t at; };
            std::vector<Tri> tris(count);
            for (std::uint32_t t = 0; t < count; ++t) {
                const std::uint32_t* idx = &indices[d.first_index + t * 3];
                const glm::vec3 c =
                    (vertices[idx[0]].position + vertices[idx[1]].position + vertices[idx[2]].position) / 3.0f;
                const float cell = d.distant ? kDistantChunk : kChunk;
                tris[t] = {cell_key(static_cast<std::int64_t>(std::floor(c.x / cell)),
                                    static_cast<std::int64_t>(std::floor(c.y / cell))), t};
                // Refined ground stands in its source triangle's block.
                if (ground && t < ground->cells.size()) tris[t].key = cell_keys[ground->cells[t]];
            }
            std::stable_sort(tris.begin(), tris.end(), [](const Tri& a, const Tri& b) { return a.key < b.key; });
            std::vector<std::uint32_t> old(indices.begin() + d.first_index,
                                           indices.begin() + d.first_index + std::size_t{count} * 3);
            keys.resize(count);
            for (std::uint32_t t = 0; t < count; ++t) {
                for (int k = 0; k < 3; ++k)
                    indices[d.first_index + t * 3 + static_cast<std::uint32_t>(k)] =
                        old[tris[t].at * 3 + static_cast<std::size_t>(k)];
                keys[t] = tris[t].key;
            }
        }
        d.first_chunk = static_cast<std::uint32_t>(prep.chunks.size());
        const bool separate = sort_alpha(d);
        std::uint32_t next_base = 0;
        for (std::uint32_t t = 0; t < count; ++t) {
            const std::uint32_t* idx = &indices[d.first_index + t * 3];
            glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
            bool sways = false;
            for (int k = 0; k < 3; ++k) {
                const ZoneGpuVertex& v = vertices[idx[k]];
                float r = sway_reach(v.sway());
                sways |= r > 0.0f;
                // Bound the full excursion in zone.vert, including the opposite tip of a turning sail.
                if (d.land_splat && v.light_or_sway.w == -2.0f) r = 186.0f;
                if (d.land_splat && v.light_or_sway.w == -3.0f) r = 74.0f;
                lo = glm::min(lo, v.position - r);
                hi = glm::max(hi, v.position + r);
            }
            DetailBox detail; // never far but for a detail layer
            if (d.mode == kWldDetail) {
                // append_details: the batch's box in uv2 (min) and light_or_sway (max).
                detail = {vertices[idx[0]].uv2, glm::vec2(vertices[idx[0]].light_or_sway)};
                for (int k = 1; k < 3; ++k)
                    detail = join_detail(detail, {vertices[idx[k]].uv2, glm::vec2(vertices[idx[k]].light_or_sway)});
            }
            bool fresh = t == 0;
            if (separate && idx[0] >= next_base) {
                fresh = true;
                const auto next = std::upper_bound(alpha_bases.begin(), alpha_bases.end(), idx[0]);
                next_base = next == alpha_bases.end() ? std::numeric_limits<std::uint32_t>::max() : *next;
            }
            if (!fresh && sorted) fresh = keys[t] != keys[t - 1];
            if (!fresh && !sorted) {
                const Chunk& c = prep.chunks.back();
                glm::vec3 span = glm::max(c.box_max, hi) - glm::min(c.box_min, lo);
                fresh = span.x > kChunk || span.y > kChunk;
            }
            if (fresh) {
                Chunk c;
                c.draw = di;
                c.first_index = d.first_index + t * 3;
                c.box_min = lo;
                c.box_max = hi;
                c.detail = detail;
                prep.chunks.push_back(c);
                chunk_cells.push_back(sorted ? keys[t] : 0);
            }
            Chunk& c = prep.chunks.back();
            c.index_count += 3;
            c.sways |= sways;
            c.box_min = glm::min(c.box_min, lo);
            c.box_max = glm::max(c.box_max, hi);
            if (d.mode == kWldDetail) c.detail = join_detail(c.detail, detail);
        }
        d.chunk_count = static_cast<std::uint32_t>(prep.chunks.size()) - d.first_chunk;
        // The coarser levels' indices follow, a level at a time in the blocks' order, so neighbouring blocks at one
        // level still join into one call. A block a level says nothing of keeps level 0's.
        for (std::size_t l = 0; ground && l < level_indices.size(); ++l) {
            std::vector<std::uint32_t> at(level_keys[l].size());
            for (std::uint32_t t = 0; t < at.size(); ++t) at[t] = t;
            std::stable_sort(at.begin(), at.end(),
                             [&](std::uint32_t a, std::uint32_t b) { return level_keys[l][a] < level_keys[l][b]; });
            std::unordered_map<std::int64_t, IndexRange> ranges;
            for (const std::uint32_t t : at) {
                IndexRange& range = ranges[level_keys[l][t]];
                if (range.count == 0) range.first = static_cast<std::uint32_t>(indices.size());
                for (int k = 0; k < 3; ++k) indices.push_back(level_indices[l][t * 3 + static_cast<std::size_t>(k)]);
                range.count += 3;
            }
            for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                Chunk& c = prep.chunks[i];
                const auto block = cell_numbers.find(chunk_cells[i]);
                if (block == cell_numbers.end()) continue;
                c.cell = block->second;
                const auto found = ranges.find(chunk_cells[i]);
                c.coarse[l] = found != ranges.end() ? found->second : IndexRange{c.first_index, c.index_count};
                for (std::uint32_t k = 0; k < c.coarse[l].count; ++k) {
                    const glm::vec3& p = vertices[indices[c.coarse[l].first + k]].position;
                    c.box_min = glm::min(c.box_min, p);
                    c.box_max = glm::max(c.box_max, p);
                }
                // A block the level says nothing of points at level 0's range, which the chunk's own entry orders.
                if (found != ranges.end()) cache_ranges.push_back(found->second);
            }
        }
        for (std::uint32_t i = 0; i < d.chunk_count; ++i) {
            const Chunk& c = prep.chunks[d.first_chunk + i];
            if (sorted) cache_ranges.push_back({c.first_index, c.index_count});
            d.box_min = i == 0 ? c.box_min : glm::min(d.box_min, c.box_min);
            d.box_max = i == 0 ? c.box_max : glm::max(d.box_max, c.box_max);
        }
    }
    mark("chunks cut", prep.started);
    optimize_opaque_ranges(indices, cache_ranges, vertices.size()); // before the casters copy them
    mark("vertex cache ordered", prep.started);
    // The solid casters in one chunk a cell, for the shadow passes (render/shadow_chunks.h): the draws every shadow
    // pass but the water map draws with no texture (draw_shadow's cover map criterion), their indices copied to the
    // end of the buffer.
    {
        std::vector<CellChunk> solid;
        for (const Draw& d : prep.draws) {
            if (!casts_untextured(d)) continue;
            for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                const Chunk& c = prep.chunks[i];
                solid.push_back({chunk_cells[i], c.first_index, c.index_count, Box{c.box_min, c.box_max}, c.sways});
            }
        }
        prep.draw_chunks = prep.chunks.size();
        for (const Chunk& c : prep.chunks) {
            if (c.cell == kNoGroundCell) continue;
            Box& box = prep.ground_cells[c.cell].box;
            const bool first = box.min == box.max;
            box = {first ? c.box_min : glm::min(box.min, c.box_min), first ? c.box_max : glm::max(box.max, c.box_max)};
        }
        // The casters once more at level 1; no shadow is read far enough for level 2.
        std::vector<CellChunk> coarse;
        if (!prep.ground_cells.empty())
            for (const Draw& d : prep.draws) {
                if (!casts_untextured(d)) continue;
                for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                    const Chunk& c = prep.chunks[i];
                    const IndexRange r = c.cell == kNoGroundCell ? IndexRange{c.first_index, c.index_count} : c.coarse[0];
                    coarse.push_back({chunk_cells[i], r.first, r.count, Box{c.box_min, c.box_max}, c.sways});
                }
            }
        Draw& s = prep.solid;
        s.first_chunk = static_cast<std::uint32_t>(prep.chunks.size());
        const auto merged = merge_cell_chunks(solid, indices);
        // The same blocks in the same order: both lists hold every caster's cell.
        const auto merged_coarse = merge_cell_chunks(coarse, indices);
        for (std::size_t k = 0; k < merged.size(); ++k) {
            const CellChunk& m = merged[k];
            Chunk c;
            const auto block = cell_numbers.find(m.cell);
            if (block != cell_numbers.end() && k < merged_coarse.size()) {
                c.cell = block->second;
                c.coarse.fill({merged_coarse[k].first_index, merged_coarse[k].index_count});
            }
            c.draw = std::numeric_limits<std::uint32_t>::max();
            c.first_index = m.first_index;
            c.index_count = m.index_count;
            c.box_min = m.box.min;
            c.box_max = m.box.max;
            c.sways = m.sways;
            s.box_min = s.chunk_count == 0 ? c.box_min : glm::min(s.box_min, c.box_min);
            s.box_max = s.chunk_count == 0 ? c.box_max : glm::max(s.box_max, c.box_max);
            if (s.chunk_count == 0) s.first_index = c.first_index;
            s.index_count += c.index_count;
            ++s.chunk_count;
            prep.chunks.push_back(c);
        }
        // Without levels a chunk's coarser ranges are its own.
        for (Chunk& c : prep.chunks)
            if (c.cell == kNoGroundCell) c.coarse.fill({c.first_index, c.index_count});
    }
    if (std::size_t replaced = assets::texture_overrides().applied() - replaced_before)
        log::info("zone renderer: {} textures replaced from {}", replaced, assets::texture_overrides().folder().string());

    if (!prep.ground_cells.empty()) log::debug("smoothed ground levels: {} blocks", prep.ground_cells.size());

    prepare_light_grid(prep, zone, options.light_shadow_keys);
    // Remap once, including the copied indices of the merged shadow casters.
    if (cancelled()) return nullptr;
    ZoneVertexOrder(vertices.size()).optimize_fetch(vertices, indices);
    log::info("zone vertices: {} stored once as {}", source_vertices, vertices.size());
    prep.indices = std::move(indices);
    if (prep.absent || prep.undecodable || prep.out_of_slots)
        log::info("zone textures: {} absent, {} decode failures, {} out of slots",
                  prep.absent, prep.undecodable, prep.out_of_slots);
    mark("prepared", prep.started);
    return prepared;
}

void ZoneRenderer::prepare_light_grid(Prepared& prep, const assets::Zone& zone, bool shadow_keys) {
    // The light grid: a header (origin, 1 / cell; width, height, light count) and the lights, then the cells and
    // their light numbers. Each buffer holds at least one element, for a zone without lights.
    auto& grid = prep.particle_lamps.grid;
    grid = build_light_grid(zone.lights);
    prep.particle_lamps.lights = zone.lights;
    prep.lamp_keys = shadow_keys ? point_shadow_keys(zone.lights) : std::vector<float>(zone.lights.size(), 0.0f);
    const std::vector<float>& keys = prep.lamp_keys;
    struct Header { glm::vec4 grid; glm::uvec4 dims; };
    std::vector<std::byte>& lights = prep.lights;
    lights.resize(sizeof(Header));
    Header h{glm::vec4(grid.origin, 1.0f / grid.cell, 0.0f),
             glm::uvec4(grid.width, grid.height, static_cast<std::uint32_t>(zone.lights.size()), 0u)};
    std::memcpy(lights.data(), &h, sizeof(h));
    for (std::size_t i = 0; i < zone.lights.size(); ++i) {
        const auto& l = zone.lights[i];
        GpuPointLight g{glm::vec4(l.position, l.radius), glm::vec4(l.color, keys[i])};
        const auto* b = reinterpret_cast<const std::byte*>(&g);
        lights.insert(lights.end(), b, b + sizeof(g));
    }
    if (grid.cells.empty()) grid.cells.emplace_back(0u, 0u);
    if (grid.indices.empty()) grid.indices.push_back(0u);
    if (grid.width) log::info("zone renderer: {} lights in a {}x{} grid of {:.0f}-unit cells", zone.lights.size(),
                              grid.width, grid.height, grid.cell);
}

void ZoneRenderer::refresh_light_grid(const assets::Zone& zone) {
    Prepared data;
    prepare_light_grid(data, zone, true);
    LampShadowEntries entries(data.lamp_keys);
    const auto count = static_cast<std::uint32_t>(data.lamp_keys.size());
    const auto allocator = vk_.allocator();
    light_buffers_.replace(
        [&](ZoneLightBuffers& next) {
            create_lamp_shadows(next, count);
            create_lamp_constants(next, count);
            UploadBatch upload(vk_);
            const auto& grid = data.particle_lamps.grid;
            next.grid[0] = upload.buffer(data.lights, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            next.grid[1] = upload.buffer(std::as_bytes(std::span(grid.cells)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            next.grid[2] = upload.buffer(std::as_bytes(std::span(grid.indices)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            name_light_grid(vk_.device(), next);
            upload.submit();
            vk_.check_device("refresh fire lights");
        },
        [allocator](ZoneLightBuffers& partial) { partial.destroy(allocator); },
        [&](ZoneLightBuffers old) {
            vk_.retire([old, allocator]() mutable { old.destroy(allocator); });
        });
    particle_lamps_ = std::move(data.particle_lamps);
    lamp_shadows_ = std::move(entries);
    lamp_count_ = count;
    for (auto& written : lamp_shadow_written_) written.clear();
    light_grid_dirty_.fill(true);
}

bool multipass_lighting_setting(std::string_view v) {
    return !v.empty() && (v[0] == 't' || v[0] == 'T' || v[0] == '1');
}

ZoneRenderOptions zone_render_options(const GameDir& game) {
    ZoneRenderOptions o;
    const auto& ini = game.client_defaults();
    o.multipass_lighting = multipass_lighting_setting(ini.get_string("Defaults", "MultiPassLighting"));
    return o;
}

void ZoneRenderer::choose_ground_levels(const glm::vec3& eye, std::uint32_t height) {
    // Before the first frame the view is not known.
    if (scene_.view_proj == glm::mat4(1.0f)) return;
    const float pixels = pixels_per_unit(scene_.view_proj, static_cast<float>(height));
    for (std::size_t i = 0; i < cells_.size(); ++i)
        cell_levels_[i] = ground_level(cells_[i], eye, pixels, ground_limit_, cell_levels_[i]);
}

void ZoneRenderer::stream_textures(const FrameInfo& frame, glm::vec3 eye) {
    // The first thing of a frame that runs before any recording, in the client and both viewers.
    choose_ground_levels(eye, frame.extent.height);
    if (!streaming_ || vk_.device_lost()) return;
    auto& s = *streaming_;
    if (vk_.frames_begun() >= s.next_plan) {
        s.next_plan = vk_.frames_begun() + 12;
        s.budget = std::min(s.limit, vk_.texture_allowance(false, s.resident));
        for (auto& demand : s.demand) demand.distance = std::numeric_limits<float>::max();
        // A material can cover the whole zone. Measure its nearest chunk, not the union of their boxes.
        for (const auto& d : draws_) {
            if (d.distant || d.frame_slots.empty()) continue;
            const std::size_t ids[] = {s.by_slot[d.frame_slots.front()], s.by_slot[d.maps & 0xffffu],
                                       s.by_slot[d.maps >> 16], s.by_slot[d.height_slot]};
            if (std::all_of(std::begin(ids), std::end(ids), [](auto i) { return i == SIZE_MAX; })) continue;
            float distance = std::numeric_limits<float>::max();
            for (std::size_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
                const auto& c = chunks_[i];
                distance = std::min(distance, glm::distance(eye, glm::clamp(eye, c.box_min, c.box_max)));
                if (distance == 0.0f) break;
            }
            for (auto i : ids)
                if (i != SIZE_MAX) s.demand[i].distance = std::min(s.demand[i].distance, distance);
        }
        const float range = std::clamp(static_cast<float>(frame.extent.height) / 4.5f, 160.0f, 480.0f);
        zone_stream::select(s.demand, s.order, s.budget, range);
        s.busy = true;
    }
    // A loading screen can skip this zone for one slot. Refresh that slot on its next use even
    // if the transition finished in another slot and the read queue has since gone idle.
    if (!s.busy && !s.refresh[frame.frame_slot]) return;
    s.busy = false;
    // One job and at most one upload per frame. A read captures no renderer, Vulkan object or zone.
    // The old zone can retire while the reader is still working.
    if (s.read.valid() && s.read.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
        vk_.upload_staging_in_flight() < VkContext::kMaxStagingInFlight / 2) {
        auto& item = s.demand[s.pending];
        auto& entry = s.entries[s.pending];
        try {
            auto image = s.read.get();
            if (!image) {
                item.failed = true;
                log::warn("zone texture slot {} changed or unreadable, keeping its smaller mips", entry.slot);
            } else if (item.wanted && s.resident + item.bytes <= s.budget) {
                UploadBatch batch(vk_);
                entry.detail = batch.texture(*image);
                batch.submit();
                vk_.check_device("zone texture promotion");
                item.resident = true;
                s.resident += item.bytes;
                ++s.promoted;
            }
        } catch (const DeviceLost& e) {
            vk_.note_device_lost(e.what());
            return;
        } catch (const std::exception& e) {
            // A failed read or allocation must leave the resident tail usable.
            entry.detail.destroy(vk_.device(), vk_.allocator());
            item.failed = true;
            log::warn("zone texture slot {} kept its smaller mips: {}", entry.slot, e.what());
        }
    }
    for (auto i : s.order) {
        auto& item = s.demand[i];
        auto& entry = s.entries[i];
        if (item.resident) {
            const auto before = entry.fade;
            if (item.wanted) {
                if (entry.fade) --entry.fade;
            } else if (++entry.fade >= entry.coarse * zone_stream::kFadeSteps) {
                // The other frame slot can still reference this view. Its descriptor is refreshed
                // after its own fence, before it can be bound again.
                vk_.retire([old = std::move(entry.detail), d = vk_.device(), a = vk_.allocator()]() mutable {
                    old.destroy(d, a);
                });
                item.resident = false;
                s.resident -= item.bytes;
                ++s.evicted;
            }
            if (before != entry.fade) {
                entry.dirty.fill(true);
                s.refresh.fill(true);
                s.busy = true;
            }
        }
        if (entry.dirty[frame.frame_slot]) {
            const auto sampler = item.resident && entry.fade ? s.samplers[entry.fade - 1] : sampler_;
            const auto view = item.resident ? entry.detail.view : textures_[entry.slot].view;
            VkDescriptorImageInfo info{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = texture_sets_[frame.frame_slot];
            write.dstArrayElement = entry.slot;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &info;
            vkUpdateDescriptorSets(vk_.device(), 1, &write, 0, nullptr);
            entry.dirty[frame.frame_slot] = false;
        }
        if (!s.read.valid() && item.wanted && !item.resident && !item.failed && s.resident + item.bytes <= s.budget) {
            s.pending = i;
            s.read = core::file_writer().read([source = entry.source] { return source.reload(); });
        }
    }
    s.refresh[frame.frame_slot] = false;
    s.busy |= s.read.valid();
}

void ZoneRenderer::write_texture_set(VkDescriptorSet set) {
    std::vector<VkDescriptorImageInfo> infos;
    for (const auto& t : textures_) infos.push_back({sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = 0;
    w.descriptorCount = static_cast<std::uint32_t>(infos.size());
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
}

namespace {
constexpr unsigned kMirrorSize = 512;
constexpr VkFormat kMirrorFormat = VK_FORMAT_R8G8B8A8_UNORM;
}

void ZoneRenderer::create_mirror() {
    auto make = [&](Texture& t, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {kMirrorSize, kMirrorSize, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = usage;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        vk_check(vmaCreateImage(vk_.allocator(), &ci, &ai, &t.image, &t.allocation, nullptr), "water mirror image");
        t.width = t.height = kMirrorSize;
        t.view = create_image_view(vk_.device(), t.image, format, aspect, 1);
    };
    Texture color;
    try {
        make(mirror_depth_, vk_.depth_format(), VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
        make(color, kMirrorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        mirror_slot_ = static_cast<unsigned>(textures_.size());
        textures_.push_back(std::move(color));
    } catch (const DeviceLost&) {
        color.destroy(vk_.device(), vk_.allocator());
        throw;
    } catch (const std::exception& e) {
        color.destroy(vk_.device(), vk_.allocator());
        mirror_depth_.destroy(vk_.device(), vk_.allocator());
        mirror_slot_ = 0;
        log::warn("water mirror unavailable: {}", e.what());
    }
}

void ZoneRenderer::write_shade_image(VkDescriptorSet set, std::uint32_t binding, VkDescriptorImageInfo image) {
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &image;
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
}

void ZoneRenderer::update_shade(std::uint32_t slot, VkDescriptorImageInfo clouds) {
    if (!clouds.imageView) clouds = {sampler_, textures_.front().view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    write_shade_image(shade_sets_[slot], kShadeCloudBinding, clouds);
    write_shade_image(light_shade_sets_[slot], kShadeCloudBinding, clouds);
}

bool ZoneRenderer::update_light_shade(std::uint32_t slot) {
    const VkDescriptorImageInfo light = vk_.zone_light_image();
    if (!light.imageView) return false;
    if (light_shade_made_[slot] != vk_.scene_targets_made()) {
        write_shade_image(light_shade_sets_[slot], kShadeLightBinding, light);
        light_shade_made_[slot] = vk_.scene_targets_made();
    }
    return true;
}

void ZoneRenderer::create_descriptors() {
    VkDevice d = vk_.device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = VK_LOD_CLAMP_NONE;
    if (vk_.caps().max_anisotropy > 0.0f) {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min(8.0f, vk_.caps().max_anisotropy);
    }
    check_created(vkCreateSampler(d, &si, nullptr, &sampler_), sampler_, "vkCreateSampler");

    if (streaming_) {
        for (unsigned i = 0; i < streaming_->samplers.size(); ++i) {
            si.minLod = static_cast<float>(i + 1) / zone_stream::kFadeSteps;
            auto& sampler = streaming_->samplers[i];
            check_created(vkCreateSampler(d, &si, nullptr, &sampler), sampler, "zone mip sampler");
        }
    }
    auto count = static_cast<std::uint32_t>(textures_.size());
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    // The variable-count binding's upper bound (the set is allocated with the zone's own count below).
    binding.descriptorCount = zone_texture_layout_count(count, vk_.caps().max_sampled_images);
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT |
        vk_.texture_array_binding_flags();
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 1;
    bf.pBindingFlags = &flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = 1;
    li.pBindings = &binding;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), set_layout_, "vkCreateDescriptorSetLayout");

    const VkDescriptorSetLayoutBinding shade_bindings[kShadeBindings]{
        {kShadeCloudBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {kShadeLightBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo shade{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    shade.bindingCount = kShadeBindings;
    shade.pBindings = shade_bindings;
    check_created(vkCreateDescriptorSetLayout(d, &shade, nullptr, &shade_layout_), shade_layout_, "cloud shade layout");
    const auto scene_layout = vk_.zone_scene_layout();
    for (std::size_t i = 0; i < scene_buffers_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(SceneUniforms);
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &scene_buffers_[i].buffer,
                                      &scene_buffers_[i].allocation, &out),
                      scene_buffers_[i].buffer, "create scene uniform buffer");
        scene_buffers_[i].size = bi.size;
        scene_mapped_[i] = out.pMappedData;
    }

    const std::uint32_t copies = streaming_ ? VkContext::kFramesInFlight : 1;
    const auto sets = copies + (mirror_slot_ ? 1u : 0u);
    // The shade sets, two a frame in flight (shade_sets_, light_shade_sets_).
    constexpr std::uint32_t kShadeSets = 2 * VkContext::kFramesInFlight;
    VkDescriptorPoolSize sizes[3] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * sets + kShadeSets * kShadeBindings},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VkContext::kFramesInFlight},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 * VkContext::kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    // The texture set's flags; the scene sets (set 1) come from it too, as a plain layout may.
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = sets + VkContext::kFramesInFlight + kShadeSets;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "vkCreateDescriptorPool");

    VkDescriptorSetVariableDescriptorCountAllocateInfo vc{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
    vc.descriptorSetCount = 1;
    vc.pDescriptorCounts = &count;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.pNext = &vc;
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    for (std::uint32_t i = 0; i < copies; ++i) {
        vk_check(vkAllocateDescriptorSets(d, &ai, &texture_sets_[i]), "vkAllocateDescriptorSets");
        write_texture_set(texture_sets_[i]);
    }
    if (!streaming_) texture_sets_.fill(texture_sets_[0]);
    VkDescriptorSetAllocateInfo sai_shade{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai_shade.descriptorPool = pool_;
    sai_shade.descriptorSetCount = 1;
    sai_shade.pSetLayouts = &shade_layout_;
    // Until a light pass runs, both hold the stand-in at kShadeLightBinding (sampled by no pipeline that runs).
    const VkDescriptorImageInfo stand_in{sampler_, textures_.front().view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (unsigned i = 0; i < shade_sets_.size(); ++i) {
        vk_check(vkAllocateDescriptorSets(d, &sai_shade, &shade_sets_[i]), "cloud shade descriptors");
        vk_check(vkAllocateDescriptorSets(d, &sai_shade, &light_shade_sets_[i]), "zone light descriptors");
        for (VkDescriptorSet set : {shade_sets_[i], light_shade_sets_[i]})
            write_shade_image(set, kShadeLightBinding, stand_in);
        update_shade(i, {});
    }
    if (mirror_slot_) {
        // The capture reads the permanent mip tails. Its set excludes the active attachment.
        vk_check(vkAllocateDescriptorSets(d, &ai, &mirror_set_), "water mirror set");
        std::vector<VkDescriptorImageInfo> images;
        for (unsigned i = 0; i < mirror_slot_; ++i)
            images.push_back({sampler_, textures_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = mirror_set_;
        write.descriptorCount = mirror_slot_;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = images.data();
        vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);
    }

    for (std::size_t i = 0; i < scene_sets_.size(); ++i) {
        VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        sai.descriptorPool = pool_;
        sai.descriptorSetCount = 1;
        sai.pSetLayouts = &scene_layout;
        vk_check(vkAllocateDescriptorSets(d, &sai, &scene_sets_[i]), "vkAllocateDescriptorSets (scene)");
        VkDescriptorBufferInfo bi[kSceneBindings] = {{scene_buffers_[i].buffer, 0, sizeof(SceneUniforms)}};
        for (std::uint32_t b = 0; b < 3; ++b) bi[b + 1] = {light_buffers_.grid[b].buffer, 0, VK_WHOLE_SIZE};
        bi[4] = {motion_slots_[i].buffer, 0, VK_WHOLE_SIZE};
        bi[kLampShadowBinding] = {light_buffers_.shadows[i].buffer, 0, VK_WHOLE_SIZE};
        bi[kLampConstantsBinding] = {light_buffers_.constants[i].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet sw[kSceneBindings]{};
        for (std::uint32_t b = 0; b < kSceneBindings; ++b) {
            sw[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            sw[b].dstSet = scene_sets_[i];
            sw[b].dstBinding = b;
            sw[b].descriptorCount = 1;
            sw[b].descriptorType = b == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            sw[b].pBufferInfo = &bi[b];
        }
        vkUpdateDescriptorSets(d, kSceneBindings, sw, 0, nullptr);
    }
}

void ZoneRenderer::set_scene_light(const game::SceneLight& light) {
    scene_.lighting.ambient = glm::vec4(light.ambient, scene_.lighting.ambient.w); // w: set_classic_smooth
    scene_.lighting.special_ambient = glm::vec4(light.special_ambient, 0.0f);
    scene_.lighting.directional = glm::vec4(light.directional, 0.0f);
    scene_.lighting.direction = glm::vec4(light.direction, 0.0f);
    scene_.lighting.bounce = glm::vec4(light.bounce, 0.0f);
}

void ZoneRenderer::update_ray_light(const FrameInfo& frame, SceneLighting& lighting) {
    lighting.ray_origin = {};
    if (!ray_light_ || lighting.params.x < 0.5f) return;
    try {
        ray_light_->update(frame, lighting);
    } catch (const DeviceLost&) {
        throw;
    } catch (const std::exception& e) {
        log::warn("Ray lighting disabled: {}", e.what());
        ray_light_.reset();
    }
}

void ZoneRenderer::set_lighting(const SceneLighting& lighting) {
    // The classic fields stay as set_scene_light left them.
    SceneLighting l = lighting;
    l.ambient = scene_.lighting.ambient;
    l.special_ambient = scene_.lighting.special_ambient;
    l.directional = scene_.lighting.directional;
    l.direction = scene_.lighting.direction;
    l.bounce = scene_.lighting.bounce;
    scene_.lighting = l;
}

void ZoneRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout set_layouts[4] = {set_layout_, vk_.zone_scene_layout(), vk_.shadow_set_layout(), shade_layout_};
    li.setLayoutCount = 4;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "vkCreatePipelineLayout");

    PipelineShader vs(d, scene_shader(vk_, shader_dir, "zone.vert.spv"));
    PipelineShader fs(d, scene_shader(vk_, shader_dir, "zone.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};

    const VkVertexInputBindingDescription vb[] = {{0, sizeof(ZoneGpuVertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                  {1, sizeof(GpuInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ZoneGpuVertex, position)},
        {1, 0, VK_FORMAT_R16G16_SNORM, offsetof(ZoneGpuVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ZoneGpuVertex, uv)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ZoneGpuVertex, color)},
        {4, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ZoneGpuVertex, uv2)},
        {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ZoneGpuVertex, color2)},
        {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ZoneGpuVertex, light_or_sway)},
        {15, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(ZoneGpuVertex, tangent)},
        {8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row)},
        {9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + sizeof(glm::vec4)},
        {10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + 2 * sizeof(glm::vec4)},
        {11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row)},
        {12, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + sizeof(glm::vec4)},
        {13, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + 2 * sizeof(glm::vec4)},
        {14, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, tint)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 2;
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(std::size(attrs));
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_BACK_BIT; // dynamic: none for two-sided materials
    rs.frontFace = kEqFrontFace;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
                            VK_DYNAMIC_STATE_FRONT_FACE};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 4;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();

    // Multisampled, the zone shaders combine alpha coverage with the LOD mask themselves. Fixed-function
    // alpha-to-coverage plus SampleMask and discard can hide all zone geometry on Radeon RX 9070 XT.
    const VkBool32 coverage = vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;
    // constant_id 1: the scene's samples, which a level of detail's fade shares out (lighting.glsl lod_fade_samples).
    // constant_id 2 and 3: zone.frag's kLightOnly and kLightFetched (the light pass, create_light_pipelines).
    struct Spec {
        VkBool32 coverage = VK_FALSE;
        std::int32_t samples = 1;
        VkBool32 light_only = VK_FALSE;
        VkBool32 light_fetched = VK_FALSE;
    } spec_value;
    spec_value.samples = static_cast<std::int32_t>(vk_.scene_samples());
    const VkSpecializationMapEntry spec_entries[] = {{0, offsetof(Spec, coverage), sizeof(VkBool32)},
                                                     {1, offsetof(Spec, samples), sizeof(std::int32_t)},
                                                     {2, offsetof(Spec, light_only), sizeof(VkBool32)},
                                                     {3, offsetof(Spec, light_fetched), sizeof(VkBool32)}};
    VkSpecializationInfo spec{static_cast<std::uint32_t>(std::size(spec_entries)), spec_entries, sizeof(Spec),
                              &spec_value};
    stages[1].pSpecializationInfo = &spec;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDynamicState = &ds;
    info.layout = layout_;

    // With both light specializations off, the existing light pass build of zone.frag shades the full colour.
    // It has no motion outputs and cannot change coverage. Keep the ordinary pipeline for all other draws.
    std::optional<PipelineShader> solid;
    if (!vk_.scene_motion()) {
        const auto path = shader_dir / "zone_light.frag.spv";
        std::error_code error;
        if (std::filesystem::exists(path, error)) solid.emplace(d, path);
    }
    const auto solid_colour = [&](VkPipeline& pipeline) {
        if (!solid) return;
        stages[1].module = *solid;
        check_created(make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "zone opaque (solid)"),
                      pipeline, "vkCreateGraphicsPipelines (solid colour)");
        stages[1].module = fs;
    };

    for (int pass = 0; pass < 3; ++pass) {
        spec_value.coverage = pass == 0 ? coverage : VK_FALSE;
        ms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        dss.depthWriteEnable = pass == 0 ? VK_TRUE : VK_FALSE;
        // Behind the current zone, a tie goes to the current zone (drawn first).
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = kAllChannels;
        if (pass == 1) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (pass == 2) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        // The opaque pass draws the zone's own motion (swaying plants, and the camera's exactly); the blended and
        // additive ones (water, glass, glows) the reactive mask.
        const SceneBlends blends = vk_.scene_blends(ba, pass == 0 ? SceneOutput::Motion : SceneOutput::Reactive);
        const VkPipelineColorBlendStateCreateInfo cb = blends.info();

        info.pDepthStencilState = &dss;
        info.pColorBlendState = &cb;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipelines_[pass], "zone"),
                 "vkCreateGraphicsPipelines");
        if (pass == 0) solid_colour(opaque_solid_pipeline_);
    }

    // The depth pre-pass uses the same vertex shader and matching alpha/sample-mask tests, writes depth and no
    // colour. Its shader is optional: an install without it draws the single pass.
    const std::filesystem::path depth_shader = shader_dir / "zone_depth.frag.spv";
    std::error_code missing;
    if (depth_prepass_built_ && !std::filesystem::exists(depth_shader, missing)) {
        log::warn("depth pre-pass unavailable: no {}", depth_shader.string());
        depth_prepass_built_ = false;
    }
    if (depth_prepass_built_) {
        // Both pipelines take the opaque pass's coverage, so an edge covers the same samples in each.
        spec_value.coverage = coverage;
        ms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineColorBlendAttachmentState ba{};
        // The depth-only pass writes nothing; the colour pass over it writes the opaque pass's motion.
        SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Nothing);
        VkPipelineColorBlendStateCreateInfo cb = blends.info();
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        info.pDepthStencilState = &dss;
        info.pColorBlendState = &cb;

        PipelineShader dfs(d, depth_shader);
        stages[1].module = dfs;
        ba.colorWriteMask = 0;
        dss.depthWriteEnable = VK_TRUE;
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &depth_pipeline_, "zone depth"),
                 "vkCreateGraphicsPipelines (depth)");
        // For solid ground the pixel shader decides nothing (depth_is_solid): the vertex shader alone, the same
        // module, so the depth is the same to the bit.
        info.stageCount = 1;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &depth_solid_pipeline_, "zone depth (solid)"),
                 "vkCreateGraphicsPipelines (solid depth)");
        info.stageCount = 2;

        // The colour pass over it: the depth is already the nearest, so test equal and write none.
        stages[1].module = fs;
        ba.colorWriteMask = kAllChannels;
        blends = vk_.scene_blends(ba, SceneOutput::Motion);
        cb = blends.info();
        dss.depthWriteEnable = VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_EQUAL;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &opaque_equal_pipeline_, "zone opaque"),
                 "vkCreateGraphicsPipelines (equal)");
        solid_colour(opaque_solid_equal_pipeline_);
        if (light_pass_built())
            create_light_pipelines(shader_dir, info, spec_value.light_only, spec_value.light_fetched);
    }
    if (mirror_slot_) {
        PipelineShader mirror_vs(d, shader_dir / "zone_mirror.vert.spv");
        PipelineShader mirror_fs(d, shader_dir / "zone_mirror.frag.spv");
        stages[0].module = mirror_vs;
        stages[1].module = mirror_fs;
        stages[1].pSpecializationInfo = nullptr;
        const VkVertexInputAttributeDescription inputs[] = {attrs[0], attrs[2], attrs[3], attrs[8], attrs[9], attrs[10]};
        vi.vertexAttributeDescriptionCount = 6;
        vi.pVertexAttributeDescriptions = inputs;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &kMirrorFormat;
        ri.depthAttachmentFormat = vk_.depth_format();
        ri.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = kAllChannels;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &ba;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blend;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &mirror_pipeline_, "water mirror"), "water mirror");
    }
}

bool ZoneRenderer::light_pass_built() const {
    // With or without the scene's motion (scene_motion): the light read colour pipeline is the equal one's, motion
    // targets and all, and the light pass's own fragment shader leaves the motion vertex outputs unread.
    return depth_prepass_built_ && vk_.caps().shading_rate && vk_.scene_samples() == VK_SAMPLE_COUNT_1_BIT;
}

void ZoneRenderer::create_light_pipelines(const std::filesystem::path& shader_dir, VkGraphicsPipelineCreateInfo info,
                                          VkBool32& light_only, VkBool32& light_fetched) {
    VkDevice d = vk_.device();
    // The light pass's own build of zone.frag (no sample mask write): an install without it draws one pass.
    const std::filesystem::path light_shader = shader_dir / "zone_light.frag.spv";
    std::error_code missing;
    if (!std::filesystem::exists(light_shader, missing)) {
        log::warn("zone light pass unavailable: no {}", path_utf8(light_shader));
        return;
    }
    // The colour pass over the light pass: the equal pipeline `info` holds, reading the light.
    light_fetched = VK_TRUE;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &opaque_light_pipeline_, "zone opaque (light read)"),
             "vkCreateGraphicsPipelines (light read)");
    light_fetched = VK_FALSE;
    // The light pass: the same depth test into the light target alone, unblended, at the rate draw_light sets.
    const VkPipelineRenderingCreateInfo ri = vk_.zone_light_rendering();
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = kAllChannels;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
                                  VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = static_cast<std::uint32_t>(std::size(dyn));
    ds.pDynamicStates = dyn;
    PipelineShader fs(d, light_shader);
    VkPipelineShaderStageCreateInfo stages[2] = {info.pStages[0], info.pStages[1]};
    stages[1].module = fs;
    info.pStages = stages;
    info.pNext = &ri;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    light_only = VK_TRUE;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &light_pipeline_, "zone light"),
             "vkCreateGraphicsPipelines (light)");
    light_only = VK_FALSE;
}

template <class Keep, class First>
void ZoneRenderer::draw_chunks(VkCommandBuffer cmd, const Draw& d, Counted counted, Keep&& keep, First&& first,
                               LodPick lod, bool ground_levels) {
    // The draw's box first: a draw wholly out of view tests none of its chunks. Neighbouring chunks lie end to end in
    // the index buffer (build), so a run of kept ones is one draw. Skipping chunks keeps the order of the rest, which
    // the blended draws need.
    Chunk whole;
    whole.box_min = d.box_min;
    whole.box_max = d.box_max;
    if (d.chunk_count == 0 || !keep(whole)) return;
    bool started = false;
    // A run: neighbouring chunks of the zone's own geometry (end to end in the index buffer), or of an instanced
    // model's placements (one range of indices, neighbouring instances).
    std::uint32_t run_first = 0, run_count = 0, run_instance = 0, run_instances = 0;
    auto flush = [&] {
        if (run_count == 0) return;
        if (!started) {
            first();
            started = true;
        }
        vkCmdDrawIndexed(cmd, run_count, run_instances, run_first, 0, run_instance);
        if (counted == Counted::Scene) {
            drawn_.triangles += std::size_t{run_count / 3} * run_instances;
            ++drawn_.calls;
        } else if (counted == Counted::Shadow) {
            drawn_.shadow_triangles += std::size_t{run_count / 3} * run_instances;
            ++drawn_.shadow_calls;
        } else if (counted == Counted::Depth) {
            depth_sum_ += std::uint64_t{run_count / 3} * run_instances;
        }
        run_count = 0;
    };
    for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
        const Chunk& block = chunks_[i];
        if (!lod_shows(d, block, lod) || !keep(block)) continue;
        // A ground block at a coarser level draws that level's indices.
        Chunk c = block;
        const std::uint8_t level = ground_levels && c.cell != kNoGroundCell ? cell_levels_[c.cell] : std::uint8_t{0};
        if (level > 0) {
            c.first_index = c.coarse[level - 1].first;
            c.index_count = c.coarse[level - 1].count;
        }
        if (run_count > 0 && extends_run(c, run_first, run_count, run_instance, run_instances)) continue;
        flush();
        run_first = c.first_index;
        run_count = c.index_count;
        run_instance = c.instance;
        run_instances = c.instance_count;
    }
    flush();
}

void ZoneRenderer::prepare_reflection(const FrameInfo& frame, const glm::mat4& vp, glm::vec3 eye,
                                      VkDescriptorImageInfo clouds, ActorRenderer* actors, ObjectRenderer* objects) {
    update_shade(frame.frame_slot, clouds);
    cloud_shadows_ = clouds.imageView != VK_NULL_HANDLE;
    if (!mirror_pipeline_) return;
    const auto visible = frustum_from(vp);
    float best = 0.0f;
    for (const auto* water : water_draws_) {
        if (water->distant && !show_distant_) continue;
        for (unsigned i = water->first_chunk; i < water->first_chunk + water->chunk_count; ++i) {
            const auto& c = chunks_[i];
            const auto size = c.box_max - c.box_min;
            if (size.z > 0.3f || c.box_max.z > eye.z || !box_in_frustum(visible, {c.box_min, c.box_max})) continue;
            const glm::vec3 delta = eye - glm::clamp(eye, c.box_min, c.box_max);
            const float weight = size.x * size.y / (glm::dot(delta, delta) + 1.0f);
            if (weight > best) {
                best = weight;
                mirror_z_ = (c.box_min.z + c.box_max.z) * 0.5f;
            }
        }
    }
    if (best == 0.0f) return;
    if (!mirror_frame_) log::debug("water mirror: capturing at height {}", mirror_z_);
    mirror_frame_ = vk_.frames_begun();
    const auto cmd = frame.cmd;
    auto& target = textures_[mirror_slot_];
    constexpr auto output = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | output,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    image_barrier(cmd, mirror_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = mirror_depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    VkRenderingInfo render{VK_STRUCTURE_TYPE_RENDERING_INFO};
    render.renderArea.extent = {kMirrorSize, kMirrorSize};
    render.layerCount = render.colorAttachmentCount = 1;
    render.pColorAttachments = &color;
    render.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &render);
    constexpr float side = static_cast<float>(kMirrorSize);
    const VkViewport viewport{0, side, side, -side, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &render.renderArea);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mirror_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &mirror_set_, 0, nullptr);
    bind_geometry(cmd);
    const auto reflected = vp * water_reflection(mirror_z_);
    const auto frustum = frustum_from(reflected);
    const auto keep = [&](const Chunk& c) {
        return c.box_max.z >= mirror_z_ && box_in_frustum(frustum, {c.box_min, c.box_max});
    };
    struct MirrorPush { glm::mat4 vp; glm::vec4 plane_slot, daylight; };
    lod_eye_ = eye;
    for (const Draw& d : draws_) {
        if (d.pass != Pass::Opaque || d.mode != kClassic || d.liquid != Liquid::None || d.moving || d.flame ||
            d.alpha_ref > 0 || d.frame_slots.size() != 1 || d.land_trees || (d.distant && !show_distant_)) continue;
        draw_chunks(cmd, d, Counted::None, keep, [&] {
            vkCmdSetCullMode(cmd, d.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);
            vkCmdSetFrontFace(cmd, d.front_ccw ? kEqFrontFace : opposite(kEqFrontFace));
            const MirrorPush push{reflected, {mirror_z_, static_cast<float>(d.frame_slots.front()), 0, 0},
                                  scene_.lighting.sky + scene_.lighting.light * 0.4f};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(push), &push);
        }, kSceneLod);
    }
    if (actors) actors->draw_reflection(frame, reflected, mirror_z_);
    if (objects) objects->draw_reflection(frame, reflected, mirror_z_);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

bool ZoneRenderer::lod_shows(const Draw& d, const Chunk& c, LodPick pick) const {
    if (!d.lod.banded()) return true;
    const glm::vec3 at = c.instance < instance_origins_.size() ? instance_origins_[c.instance]
                                                               : (c.box_min + c.box_max) * 0.5f;
    return render::lod_shows(d.lod, glm::distance(at, lod_eye_), pick, lod_scale_);
}

void ZoneRenderer::bind_geometry(VkCommandBuffer cmd) const {
    const VkBuffer buffers[] = {vertex_buffer_.buffer, instance_buffer_.buffer};
    const VkDeviceSize offsets[] = {0, 0};
    vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
    vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
}

bool ZoneRenderer::modern_lighting() const { return scene_.lighting.params.x > 0.5f; }

bool ZoneRenderer::blended_ground(const Draw& d) {
    // Tile overlays repeat their opaque base's depth. If drawn after water they paint over its reflection.
    return d.pass != Pass::Opaque && (d.mode == kWldDetail || d.mode == kTerrainTile);
}

bool ZoneRenderer::sort_alpha(const Draw& d) {
    return d.pass == Pass::Blended && d.mode == kClassic && d.liquid == Liquid::None && !d.distant && !d.land_trees;
}

bool ZoneRenderer::blends_background(const Draw& d) {
    return d.mode == kWldDetail && d.pass != Pass::Opaque;
}

std::uint64_t ZoneRenderer::begin_draw(const FrameInfo& frame, const glm::mat4& view_proj,
                                       const glm::vec3& camera_pos, const game::ViewDistance& view,
                                       double time_seconds) {
    VkCommandBuffer cmd = frame.cmd;
    bind_geometry(cmd);
    auto time_ms = static_cast<std::uint64_t>(time_seconds * 1000.0);
    scene_.view_proj = view_proj;
    scene_.fog_color = glm::vec4(view.fog_color, 1.0f);
    scene_.camera_pos = glm::vec4(camera_pos, 1.0f);
    lod_eye_ = camera_pos;
    scene_.fog = glm::vec4(view.fog_start, view.fog_end, effect_scroll_seconds(time_ms), view.fog_density);
    if (wind_frame_ != vk_.frames_begun()) {
        // The last frame's wind clock if this zone was drawn then, else this frame's (and across the clock's wrap).
        const float now = scene_.lighting.time.x;
        wind_time_before_ = wind_frame_ + 1 == vk_.frames_begun() && wind_time_ <= now ? wind_time_ : now;
        wind_time_ = now;
        wind_frame_ = vk_.frames_begun();
    }
    scene_.lighting.time.y = wind_time_before_;
    // The classic light vectors only consume rgb. Keep the zone-only options out of other renderers.
    const auto& quality = vk_.scene_options().quality;
    const bool plus = quality.materials && modern_lighting();
    scene_.lighting.bounce.w = plus ? 1.0f : 0.0f;
    scene_.lighting.directional.w = quality.atmosphere && modern_lighting() ? (cloud_shadows_ ? 2.0f : 1.0f) : 0.0f;
    scene_.lighting.special_ambient.w = quality.reflections && modern_lighting() && mirror_frame_ == vk_.frames_begun() ? static_cast<float>(mirror_slot_) : 0.0f;
    scene_.lighting.direction.w = mirror_z_;
    upload_scene(frame.frame_slot);
    const VkDescriptorSet sets[] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set(),
                                    shade_sets_[frame.frame_slot]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, static_cast<std::uint32_t>(std::size(sets)),
                            sets, 0, nullptr);
    return time_ms;
}

void ZoneRenderer::bind_draw(VkCommandBuffer cmd, const Draw& d, std::uint32_t flags, std::uint64_t time_ms) {
    vkCmdSetCullMode(cmd, d.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);
    vkCmdSetFrontFace(cmd, d.front_ccw ? opposite(kEqFrontFace) : kEqFrontFace);
    PushConstants pc{};
    pc.tex = {animated_texture_slot(d.frame_slots, 0, time_ms, d.frame_delay_ms),
              d.extra_slots[0], d.extra_slots[1], d.extra_slots[2]};
    // The heightmap tiles bind their third detail map in slot 4.
    pc.tex2 = {d.extra_slots[3], d.mode, flags, d.maps};
    pc.params = glm::vec4(d.alpha_ref, d.opacity, d.param_z, static_cast<float>(relief_ ? d.height_slot : 0u));
    pc.slide = d.slide;
    pc.extra = d.extra;
    pc.extra2 = d.extra2;
    pc.extra3 = d.extra3;
    // A level of detail fades into its neighbours (render/lod_bands.h): its band as the scene sees it. Only the
    // classic effect is banded (a replacement model's), which leaves extra3 to it.
    if (d.lod.banded()) {
        pc.tex2.z |= kLodFading;
        pc.extra3 = glm::vec4(d.lod.near * lod_scale_, d.lod.far * lod_scale_, render::kLodFade, 0.0f);
    }
    pc.extra4 = d.extra4;
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
}

void ZoneRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                        const game::ViewDistance& view, double time_seconds, ZonePhase phase) {
    if (draws_.empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);

    // The modern water draws blended after the opaque world, reading begin_translucent's copies when split. The
    // regions' detail passes belong to the ground under it: blended, but with the opaque world (after its draws).
    const bool modern = modern_lighting();
    // The equal pipeline only where draw_depth wrote this frame's depth (a caller that draws without it, the model
    // viewer, would otherwise test equal against an empty buffer and lose the world).
    // draw_depth decided for this frame: the pre-pass switched off since does not change the frame it drew.
    const bool prepassed = depth_prepass_built_ && modern && depth_drawn_;
    // draw_light's light, read by the colour pass over it (its own set: light_shade_sets_).
    const bool light_read = prepassed && light_drawn_ && phase == ZonePhase::Opaque;
    if (phase != ZonePhase::Translucent) depth_drawn_ = light_drawn_ = false;
    if (light_read)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, kShadeSet, 1,
                                &light_shade_sets_[frame.frame_slot], 0, nullptr);
    auto modern_water = [&](const Draw& d) { return modern && d.liquid == Liquid::Water; };
    auto late = [&](const Draw& d) {
        return (d.pass != Pass::Opaque && !blended_ground(d)) || modern_water(d);
    };
    std::vector<const Draw*>& order = draw_order_; // kept from call to call (two or three a frame)
    order.clear();
    order.reserve(draws_.size());
    if (phase == ZonePhase::Translucent && modern)
        order.insert(order.end(), water_draws_.begin(), water_draws_.end());
    for (const auto& d : draws_) {
        if (d.flame && hide_flames_) continue;
        if (phase == ZonePhase::Opaque && late(d)) continue;
        if (phase == ZonePhase::Translucent && (!late(d) || modern_water(d))) continue;
        order.push_back(&d);
    }
    const std::uint32_t copies = phase == ZonePhase::Translucent ? kWaterCopies : 0u;
    // Only the chunks in the camera's view; a draw none of whose chunks shows sets up nothing.
    const Frustum frustum = frustum_from(view_proj);

    const bool cut = isometric_cut();
    const VkPipeline solid = prepassed ? opaque_solid_equal_pipeline_ : opaque_solid_pipeline_;
    VkPipeline bound = VK_NULL_HANDLE;
    const auto bind = [&](const Draw& d) {
        const int pass = modern_water(d) ? static_cast<int>(Pass::Blended) : static_cast<int>(d.pass);
        VkPipeline pipeline = pipelines_[pass];
        if (modern && in_depth_prepass(d)) {
            if (light_read && in_light_pass(d)) pipeline = opaque_light_pipeline_;
            else if (solid && depth_is_solid(d.alpha_ref, d.lod.banded(), cut)) pipeline = solid;
            else if (prepassed) pipeline = opaque_equal_pipeline_;
        }
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        bind_draw(cmd, d, draw_flags(d, copies), time_ms);
    };
    const auto seen = [&](const Chunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
    // A detail layer past its reach has alpha 0 at every vertex (zone.vert): not drawn. The eye and the fog are
    // begin_draw's, the shader's own.
    const glm::vec2 eye(scene_.camera_pos);
    const auto detail_seen = [&](const Chunk& c) { return seen(c) && detail_shows(c.detail, eye, scene_.fog.y); };
    const auto ordinary_draw = [&](const Draw& d) {
        if ((d.distant || d.land_trees) && !show_distant_) return;
        if (prepassed && visibility_ && visibility_frame_ == vk_.frames_begun() && in_depth_prepass(d)) {
            if (d.wrote_depth) {
                bind(d);
                drawn_.calls += visibility_->draw(frame, d.first_chunk, d.chunk_count);
            }
            return;
        }
        if (d.mode == kWldDetail)
            draw_chunks(cmd, d, Counted::Scene, detail_seen, [&] { bind(d); }, kSceneLod);
        else
            draw_chunks(cmd, d, Counted::Scene, seen, [&] { bind(d); }, kSceneLod);
    };

    // Leave water and the layered ground to their own passes. Collect only visible alpha geometry,
    // in the LOD the shader will draw. The zone's material order is independent of the camera.
    alpha_chunks_.clear();
    auto it = order.begin();
    for (; it != order.end() && ((*it)->pass != Pass::Additive || modern_water(**it)); ++it) {
        const auto& d = **it;
        if (!sort_alpha(d)) {
            ordinary_draw(d);
            continue;
        }
        if (!box_in_frustum(frustum, Box{d.box_min, d.box_max})) continue;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
            const auto& c = chunks_[i];
            if (!seen(c) || !lod_shows(d, c, kSceneLod)) continue;
            const auto clip = view_proj * glm::vec4((c.box_min + c.box_max) * 0.5f, 1.0f);
            // Reversed Z. As with world objects, put a box spanning the eye at the near end.
            const float depth = clip.w > 0.0f ? clip.z / clip.w : 1.0f;
            alpha_chunks_.push_back({i, std::isfinite(depth) ? depth : 1.0f});
        }
    }
    std::sort(alpha_chunks_.begin(), alpha_chunks_.end(), [](const AlphaChunk& a, const AlphaChunk& b) {
        return a.depth != b.depth ? a.depth < b.depth : a.index < b.index;
    });
    // Adjacent runs in camera order can still be submitted together when their index or instance ranges join.
    const Draw* previous = nullptr;
    for (std::size_t i = 0; i < alpha_chunks_.size();) {
        const auto& c = chunks_[alpha_chunks_[i++].index];
        const Draw& d = draws_[c.draw];
        if (previous != &d) bind(d);
        previous = &d;
        auto count = c.index_count, instances = c.instance_count;
        while (i < alpha_chunks_.size()) {
            const auto& next = chunks_[alpha_chunks_[i].index];
            if (next.draw != c.draw || !extends_run(next, c.first_index, count, c.instance, instances)) break;
            ++i;
        }
        vkCmdDrawIndexed(cmd, count, instances, c.first_index, 0, c.instance);
        drawn_.triangles += std::size_t{count / 3} * instances;
        ++drawn_.calls;
    }
    for (; it != order.end(); ++it) ordinary_draw(**it);
}

std::uint32_t ZoneRenderer::draw_flags(const Draw& d, std::uint32_t copies) const {
    return (lighting_ == VertexLighting::None || !d.lit ? kUnlit : 0u) | (d.fog ? 0u : kNoFog) |
           (d.multipass && lighting_ != VertexLighting::None ? kMultiPass : 0u) |
           (d.liquid == Liquid::Water ? kWaterSurface | copies : 0u) | (d.liquid == Liquid::Lava ? kLavaSurface : 0u) |
           (d.land_splat ? kLandSplat : 0u) |
           zone_surface::view_surface_flags(d.surface, lighting_ == VertexLighting::None);
}

bool ZoneRenderer::in_light_pass(const Draw& d) const {
    // As draw_depth and draw's opaque phase choose them, lit.
    return in_depth_prepass(d) && d.wrote_depth && !(d.flame && hide_flames_) &&
           !((d.distant || d.land_trees) && !show_distant_) && lighting_ != VertexLighting::None && d.lit;
}

float ZoneRenderer::light_work(const glm::mat4& view_proj) const {
    const Frustum frustum = frustum_from(view_proj);
    const auto share = [&](const glm::vec3& at, float radius) {
        const bool reaches = radius > 0.0f && box_in_frustum(frustum, sphere_box(at, radius));
        return reaches ? sphere_screen_share(view_proj, at, radius) : 0.0f;
    };
    float lamps = 0.0f;
    for (const assets::PointLight& lamp : particle_lamps_.lights) lamps += share(lamp.position, lamp.radius);
    // The dynamic lights the shaders loop over (SceneLighting::params.z).
    const auto dynamic = std::min(static_cast<std::size_t>(std::max(scene_.lighting.params.z, 0.0f) + 0.5f),
                                  scene_.lighting.lights.size());
    float dynamic_share = 0.0f;
    for (std::size_t i = 0; i < dynamic; ++i) {
        const glm::vec4& light = scene_.lighting.lights[i].position_radius;
        dynamic_share += share(glm::vec3(light), light.w);
    }
    return zone_light_work(lamps, dynamic_share);
}

bool ZoneRenderer::light_pass_ready(const glm::mat4& view_proj) {
    // Where the pass cannot run, the next frame it can starts from off: it must reach the upper threshold.
    const auto cannot = [&] {
        light_pays_ = false;
        return false;
    };
    if (!light_pipeline_ || draws_.empty() || !vk_.zone_light_image().imageView) return cannot();
    const SceneOptions& options = vk_.scene_options();
    ZoneLightConditions frame;
    frame.rate = options.zone_light;
    frame.shading_rate = vk_.caps().shading_rate;
    frame.samples = static_cast<std::uint32_t>(vk_.scene_samples());
    frame.depth_prepass = prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting());
    frame.modern_lighting = modern_lighting();
    // The light last: weighing it is what costs. Once a frame (the client asks before draw_light asks again), so the
    // last frame's choice is what the thresholds hold to.
    frame.light_pays = true;
    if (!zone_light_pass_runs(frame)) return cannot();
    // Before a zone's first pre-pass its triangles are not known: no choice yet, which the hold would keep.
    if (depth_load_.pixels == 0) return cannot();
    if (light_pays_frame_ != vk_.frames_begun()) {
        light_pays_frame_ = vk_.frames_begun();
        light_work_ = light_work(view_proj);
        const auto now = std::chrono::steady_clock::now();
        const float since = std::chrono::duration<float>(now - light_switched_).count();
        // The triangles the pass would draw: what the GPU kept where it chose this frame's chunks, else the pre-pass's.
        const bool culled = visibility_frame_ == vk_.frames_begun() && cull_result_ &&
                            vk_.frames_begun() - cull_result_->frame <= VkContext::kFramesInFlight;
        const std::uint64_t triangles = culled ? cull_result_->kept : depth_load_.triangles;
        const float per_pixel = static_cast<float>(triangles) / static_cast<float>(depth_load_.pixels);
        const bool pays = zone_light_pays(light_work_, light_pays_, per_pixel, since);
        if (pays != light_pays_) {
            log::info("zone light pass {}: {:.2f} lamps a pixel in view, {:.2f} needed", pays ? "on" : "off",
                      light_work_, zone_light_needed(per_pixel, light_pays_));
            light_switched_ = now;
        }
        light_pays_ = pays;
    }
    frame.light_pays = light_pays_;
    return zone_light_pass_runs(frame);
}

bool ZoneRenderer::draw_light(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                              const game::ViewDistance& view, double time_seconds) {
    light_drawn_ = false;
    if (!light_pass_ready(view_proj) || !depth_drawn_ || !update_light_shade(frame.frame_slot)) return false;
    const FragmentSize size = zone_light_fragment_size(vk_.scene_options().zone_light);
    light_drawn_ = vk_.zone_light_pass(frame, [&](VkCommandBuffer cmd) {
        FrameInfo pass = frame;
        pass.cmd = cmd;
        const std::uint64_t time_ms = begin_draw(pass, view_proj, camera_pos, view, time_seconds);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, light_pipeline_);
        const VkExtent2D fragment{size.width, size.height};
        const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR,
                                                            VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
        vkCmdSetFragmentShadingRateKHR(cmd, &fragment, keep);
        const Frustum frustum = frustum_from(view_proj);
        const auto seen = [&](const Chunk& c) { return box_in_frustum(frustum, Box{c.box_min, c.box_max}); };
        // The chunks draw's opaque phase draws: the GPU's visible ones where it chose them this frame.
        const bool gpu_visible = visibility_ && visibility_frame_ == vk_.frames_begun();
        for (const Draw& d : draws_) {
            if (!in_light_pass(d)) continue;
            const auto bind = [&] { bind_draw(cmd, d, draw_flags(d, 0u), time_ms); };
            if (gpu_visible) {
                bind();
                visibility_->draw(pass, d.first_chunk, d.chunk_count);
            } else {
                draw_chunks(cmd, d, Counted::None, seen, bind, kSceneLod);
            }
        }
    });
    if (light_drawn_) light_frame_ = vk_.frames_begun();
    return light_drawn_;
}

void ZoneRenderer::restart_choices() {
    choice_ = {};
    depth_load_ = {};
    cull_result_.reset();
    light_frame_ = visibility_frame_ = 0;
    choices_from_ = vk_.frames_begun();
    late_pending_ = false;
    if (!early_stale()) std::fill(last_seen_.begin(), last_seen_.end(), std::uint64_t{0});
    light_pays_ = false;
    light_work_ = 0.0f;
    light_switched_ = {};
    light_pays_frame_ = std::numeric_limits<std::uint64_t>::max();
    std::fill(cell_levels_.begin(), cell_levels_.end(), std::uint8_t{0});
}

bool ZoneRenderer::gpu_visibility() {
    if (!visibility_ || !depth_prepass_on_) return false;
    if (vk_.scene_options().quality.culling == CullMode::Gpu) return true;
    // The frame's passes that draw the selection: the colour pass, and the light pass where it ran last frame.
    const unsigned passes = light_frame_ && light_frame_ + 1 >= vk_.frames_begun() ? kCullPasses : 1u;
    const std::chrono::duration<double> now = std::chrono::steady_clock::now().time_since_epoch();
    const bool gpu = choice_.next(depth_load_, stats_.chunks, passes, cull_result_, vk_.frames_begun(), now.count(),
                                  visibility_->can_draw_late());
    const CullResult& judged = choice_.judged();
    if (choice_.event() == CullChoice::Event::On)
        log::info("zone GPU culling on: {} triangles sent, {} kept", judged.sent, judged.kept);
    else if (choice_.event() == CullChoice::Event::Off)
        log::info("zone GPU culling off: {} triangles sent, {} kept", judged.sent, judged.kept);
    else if (choice_.event() == CullChoice::Event::Failed)
        log::debug("zone GPU culling does not pay: {} triangles sent, {} kept", judged.sent, judged.kept);
    return gpu;
}

void ZoneRenderer::cull_opaque(const FrameInfo& frame) {
    if (!visibility_ || !depth_drawn_ || vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT) return;
    vk_.after_zone_depth(frame, [&](VkDescriptorImageInfo depth) {
        const unsigned flags = (show_distant_ ? 0u : 1u) | (hide_flames_ ? 2u : 0u);
        const auto last = visibility_->dispatch(frame, depth, scene_.view_proj, lod_eye_, lod_scale_, flags,
                                                depth_load_.triangles, vk_.frames_begun(), cell_levels_,
                                                early_ ? std::span<const std::uint32_t>(early_bits_)
                                                       : std::span<const std::uint32_t>{});
        if (last.frame > choices_from_) {
            cull_result_ = CullResult{last.frame, last.sent, last.counts.triangles};
            // An older one is from before a pause of the GPU selection.
            if (vk_.frames_begun() - last.frame <= VkContext::kFramesInFlight) drawn_.triangles += last.counts.triangles;
        }
        if (last.counts.visible && !visibility_frame_reported_) {
            log::debug("GPU visibility: {} visible chunks, {} hidden by depth", last.counts.visible, last.counts.hidden);
            visibility_frame_reported_ = true;
        }
        visibility_frame_ = vk_.frames_begun();
    });
}

bool ZoneRenderer::early_stale() {
    static const bool on = [] {
        const char* value = core::env("EARLY_CULL");
        return value && std::string_view(value) == "stale";
    }();
    return on;
}

bool ZoneRenderer::start_early(const FrameInfo& frame) {
    static const bool off = [] {
        const char* value = core::env("EARLY_CULL");
        return value && std::string_view(value) == "off";
    }();
    if (off || !gpu_visibility() || !visibility_->can_draw_late() || vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT)
        return false;
    const VisibilityResult last = visibility_->collect(frame);
    // A result of the last frames, made since the last restart. Without one the whole pre-pass is drawn, as at a zone's
    // and a try's start.
    const bool fresh = last.frame > choices_from_ &&
                       vk_.frames_begun() - last.frame <= VkContext::kFramesInFlight + 1;
    if (!fresh && !(early_stale() && stale_result_)) return false;
    last_seen_.resize(chunks_.size(), 0);
    if (!early_stale() || !stale_result_) {
        const auto words = visibility_->seen();
        for (std::size_t w = 0; w < words.size(); ++w)
            for (std::uint32_t bits = words[w]; bits != 0; bits &= bits - 1) {
                const std::size_t chunk = w * 32 + static_cast<std::size_t>(std::countr_zero(bits));
                if (chunk < last_seen_.size()) last_seen_[chunk] = last.frame;
            }
        stale_result_ = last.frame;
    }
    early_bits_.assign(visibility_->bit_words(), 0);
    return true;
}

bool ZoneRenderer::in_prepass_round(const Draw& d, bool solid, bool cut) const {
    if (d.flame && hide_flames_) return false;
    if (!in_depth_prepass(d) || depth_is_solid(d.alpha_ref, d.lod.banded(), cut) != solid) return false;
    // The colour pass tests equal: it must draw the same.
    return show_distant_ || !(d.distant || d.land_trees);
}

void ZoneRenderer::draw_depth(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                              const game::ViewDistance& view, double time_seconds) {
    // The modern lighting's: the classic one has no per-pixel shading to save.
    if (!prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting()) || draws_.empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);
    const Frustum frustum = frustum_from(view_proj);
    const bool cut = isometric_cut();
    depth_sum_ = 0;
    early_ = start_early(frame);
    late_pending_ = false;
    for (auto& d : draws_) d.wrote_depth = d.skipped = false;
    const std::uint64_t result = early_stale() ? stale_result_ : visibility_ ? visibility_->collect(frame).frame : 0;
    // The solid draws first, so more of the cut-outs behind them fail the depth test before they are shaded.
    const auto draw_pass = [&](bool solid, VkPipeline pipeline) {
        bool bound = false;
        for (auto& d : draws_) {
            if (!in_prepass_round(d, solid, cut)) continue;
            const auto seen = [&](const Chunk& c) {
                if (!box_in_frustum(frustum, Box{c.box_min, c.box_max})) return false;
                // index_count 0: draw_chunks' test of the whole draw, not a block.
                if (!early_ || c.index_count == 0) return true;
                const auto chunk = static_cast<std::size_t>(&c - chunks_.data());
                if (early_block(last_seen_[chunk], result)) {
                    early_bits_[chunk / 32] |= 1u << (chunk % 32);
                    return true;
                }
                // Left out, but sent: the culling choice weighs all in view. The colour pass issues this draw's list.
                const std::uint8_t level = c.cell != kNoGroundCell ? cell_levels_[c.cell] : std::uint8_t{0};
                const std::uint32_t indices = level > 0 ? c.coarse[level - 1].count : c.index_count;
                depth_sum_ += std::uint64_t{indices / 3} * c.instance_count;
                d.wrote_depth = d.skipped = late_pending_ = true;
                return false;
            };
            draw_chunks(cmd, d, Counted::Depth, seen, [&] {
                if (!bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = true;
                d.wrote_depth = true;
                bind_draw(cmd, d, kDepthOnlyFlags, time_ms);
            }, kSceneLod);
        }
    };
    draw_pass(true, depth_solid_pipeline_);
    draw_pass(false, depth_pipeline_);
    depth_load_ = {depth_sum_, std::uint64_t{frame.extent.width} * frame.extent.height};
    depth_drawn_ = true;
}

void ZoneRenderer::draw_depth_late(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                                   const game::ViewDistance& view, double time_seconds) {
    if (!late_pending_) return;
    late_pending_ = false;
    VkCommandBuffer cmd = frame.cmd;
    const std::uint64_t time_ms = begin_draw(frame, view_proj, camera_pos, view, time_seconds);
    const Frustum frustum = frustum_from(view_proj);
    const bool cut = isometric_cut();
    // Without this frame's test (cull_opaque could not run) every block left out is drawn.
    const bool tested = visibility_frame_ == vk_.frames_begun();
    const auto draw_pass = [&](bool solid, VkPipeline pipeline) {
        bool bound = false;
        for (const Draw& d : draws_) {
            if (!d.skipped || !in_prepass_round(d, solid, cut)) continue;
            const auto bind = [&] {
                if (!bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = true;
                bind_draw(cmd, d, kDepthOnlyFlags, time_ms);
            };
            if (tested) {
                bind();
                drawn_.calls += visibility_->draw_late(frame, d.first_chunk, d.chunk_count);
                continue;
            }
            const auto left_out = [&](const Chunk& c) {
                return box_in_frustum(frustum, Box{c.box_min, c.box_max}) &&
                       (c.index_count == 0 || !early_drawn(static_cast<std::size_t>(&c - chunks_.data())));
            };
            draw_chunks(cmd, d, Counted::None, left_out, bind, kSceneLod);
        }
    };
    draw_pass(true, depth_solid_pipeline_);
    draw_pass(false, depth_pipeline_);
}

void ZoneRenderer::share_light_grid(FrameInfo& frame) {
    update_light_grid(frame.frame_slot);
    write_lamp_shadows(frame.frame_slot);
    // The lamp constants read this frame's scene block (its lights and vision.w, as the characters' and objects'
    // lighting has them) even when the zone has nothing to draw, so no begin_draw writes it.
    write_scene_block(frame.frame_slot);
    compute_lamp_constants(frame);
    frame.lamp_grid = scene_sets_[frame.frame_slot];
    particle_lamps_.set_strength(scene_.lighting.vision.w);
    frame.particle_lamps = particle_lamps_.grid.width ? &particle_lamps_ : nullptr;
    frame.shadowed_lamps = lamp_shadow_written_[frame.frame_slot];
}

void ZoneRenderer::update_light_grid(std::uint32_t frame_slot) {
    // This slot's fence has completed. Update once before its first draw, never a set still in use.
    if (light_grid_dirty_[frame_slot]) {
        // Bindings 1 to 3 the grid, 5 and 6 this frame's lamp shadow entries and lamp constants.
        constexpr std::array<std::uint32_t, 5> kBindings{1, 2, 3, kLampShadowBinding, kLampConstantsBinding};
        const std::array<const Buffer*, kBindings.size()> sources{
            &light_buffers_.grid[0], &light_buffers_.grid[1], &light_buffers_.grid[2],
            &light_buffers_.shadows[frame_slot], &light_buffers_.constants[frame_slot]};
        std::array<VkDescriptorBufferInfo, kBindings.size()> buffers{};
        std::array<VkWriteDescriptorSet, kBindings.size()> writes{};
        for (std::uint32_t i = 0; i < writes.size(); ++i) {
            buffers[i] = {sources[i]->buffer, 0, VK_WHOLE_SIZE};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = scene_sets_[frame_slot];
            writes[i].dstBinding = kBindings[i];
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &buffers[i];
        }
        vkUpdateDescriptorSets(vk_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        light_grid_dirty_[frame_slot] = false;
    }
}

void ZoneRenderer::create_lamp_shadows(ZoneLightBuffers& buffers, std::size_t lights) {
    // One entry per light (at least one, for a zone without lights), each frame in flight its own, all none.
    const std::size_t count = std::max<std::size_t>(lights, 1);
    for (std::size_t i = 0; i < buffers.shadows.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = count * sizeof(std::int32_t);
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffers.shadows[i].buffer,
                                      &buffers.shadows[i].allocation, &info),
                      buffers.shadows[i].buffer, "create the zone's lamp shadow entries");
        buffers.shadows[i].size = bi.size;
        buffers.mapped[i] = std::span(static_cast<std::int32_t*>(info.pMappedData), count);
        std::fill(buffers.mapped[i].begin(), buffers.mapped[i].end(), kNoLampShadow);
        vk_check(vmaFlushAllocation(vk_.allocator(), buffers.shadows[i].allocation, 0, VK_WHOLE_SIZE),
                 "flush zone lamp shadows");
    }
}

void ZoneRenderer::create_lamp_constants(ZoneLightBuffers& buffers, std::size_t count) {
    // One vec4 per scene light, then kLampConstantsPerLamp per zone light (at least one light, for a zone without
    // lights), each frame in flight its own; the GPU fills it.
    for (auto& buffer : buffers.constants) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = (kMaxSceneLights + std::max<std::size_t>(count, 1) * kLampConstantsPerLamp) * sizeof(glm::vec4);
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffer.buffer, &buffer.allocation, nullptr),
                      buffer.buffer, "create the zone's lamp constants");
        buffer.size = bi.size;
    }
}

void ZoneRenderer::create_lamp_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    const VkDescriptorSetLayout scene_layout = vk_.zone_scene_layout();
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &scene_layout;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &lamp_layout_), lamp_layout_, "lamp constants layout");
    PipelineShader shader(d, shader_dir / "zone_lamps.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                shader, "main", nullptr};
    ci.layout = lamp_layout_;
    check_created(make_pipeline(d, vk_.pipeline_cache(), ci, &lamp_pipeline_, "zone lamp constants"),
                  lamp_pipeline_, "lamp constants pipeline");
}

void ZoneRenderer::compute_lamp_constants(const FrameInfo& frame) {
    if (!lamp_pipeline_) return;
    // Outside any pass, before this frame's zone passes (share_light_grid); the scene block is read as it stands
    // when the frame runs, as the zone's pixels read it. Every scene light, even in a zone without lights of its own.
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lamp_pipeline_);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lamp_layout_, 0, 1,
                            &scene_sets_[frame.frame_slot], 0, nullptr);
    const auto lights = std::max(lamp_count_, static_cast<std::uint32_t>(kMaxSceneLights));
    vkCmdDispatch(frame.cmd, (lights + kLampConstantsGroup - 1) / kLampConstantsGroup, 1, 1);
    VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = light_buffers_.constants[frame.frame_slot].buffer;
    barrier.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(frame.cmd, &dep);
}

void ZoneRenderer::write_lamp_shadows(std::uint32_t frame_slot) {
    lamp_shadows_.fill(scene_.lighting, light_buffers_.mapped[frame_slot], lamp_shadow_written_[frame_slot]);
    vk_check(vmaFlushAllocation(vk_.allocator(), light_buffers_.shadows[frame_slot].allocation, 0, VK_WHOLE_SIZE),
             "flush zone lamp shadows");
}

void ZoneRenderer::upload_scene(std::uint32_t frame_slot) {
    update_light_grid(frame_slot);
    write_lamp_shadows(frame_slot);
    write_scene_block(frame_slot);
    animate_instances(frame_slot);
}

void ZoneRenderer::write_scene_block(std::uint32_t frame_slot) {
    std::memcpy(scene_mapped_[frame_slot], &scene_, sizeof(scene_));
    vk_check(vmaFlushAllocation(vk_.allocator(), scene_buffers_[frame_slot].allocation, 0, sizeof(scene_)),
             "flush zone uniforms");
}

void ZoneRenderer::animate_instances(std::uint32_t frame_slot) {
    if (motions_.empty() || animated_frame_ == vk_.frames_begun()) return;
    // A frame ago: the rows written then, if this zone was drawn in the frame before; else these (no motion).
    const bool continuous = animated_frame_ != 0 && animated_frame_ + 1 == vk_.frames_begun() &&
                            motion_rows_.size() == motions_.size();
    animated_frame_ = vk_.frames_begun();
    for (std::size_t a = 0; a < animations_.size(); ++a) animations_[a].pose(animation_ms_, animation_poses_[a]);
    auto* out = static_cast<std::array<glm::vec4, 3>*>(motion_mapped_[frame_slot]);
    motion_rows_.resize(motions_.size());
    for (std::size_t k = 0; k < motions_.size(); ++k) {
        const std::vector<glm::mat4>& pose = animation_poses_[motions_[k].animation];
        const glm::mat4 m = motions_[k].node < pose.size() ? pose[motions_[k].node] : glm::mat4(1.0f);
        std::array<glm::vec4, 3> rows;
        for (int r = 0; r < 3; ++r) rows[static_cast<std::size_t>(r)] = glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
        out[(k + 1) * 2] = rows;
        out[(k + 1) * 2 + 1] = continuous ? motion_rows_[k] : rows;
        motion_rows_[k] = rows;
    }
    vk_check(vmaFlushAllocation(vk_.allocator(), motion_slots_[frame_slot].allocation, 0, VK_WHOLE_SIZE),
             "flush zone motion");
}

void ZoneRenderer::draw_backdrop(const FrameInfo& frame, const glm::mat4& view_proj) {
    if (!underwater_pipeline_) return;
    VkCommandBuffer cmd = frame.cmd;
    scene_.view_proj = view_proj;
    upload_scene(frame.frame_slot);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, underwater_pipeline_);
    VkDescriptorSet sets[3] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void ZoneRenderer::create_underwater_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    PipelineShader vs(d, shader_dir / "underwater.vert.spv");
    PipelineShader fs(d, shader_dir / "underwater.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    // Reverse Z: underwater.vert emits the clear depth (0). Only uncovered samples
    // receive the background; keep their depth clear for the sky and later effects.
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_FALSE;
    dss.depthCompareOp = VK_COMPARE_OP_EQUAL;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                        VK_COLOR_COMPONENT_A_BIT;
    // The water's colour behind everything: the camera's motion (nothing of its own).
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Nothing);
    const VkPipelineColorBlendStateCreateInfo cb = blends.info();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout_;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &underwater_pipeline_, "zone underwater"),
             "vkCreateGraphicsPipelines (underwater)");
}

bool ZoneRenderer::map_moves(std::uint32_t layer) const {
    // zone_shadow.vert moves only the swaying vertices, and only with wind (lighting.glsl wind_offset).
    if (scene_.lighting.wind.z <= 0.0f) return false;
    const Box area = cover_box(scene_.lighting.cover, scene_.lighting.cover_params);
    auto moves = [&](const Draw& d) {
        if (!boxes_overlap(area, Box{d.box_min, d.box_max})) return false;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i)
            if (chunks_[i].sways && boxes_overlap(area, Box{chunks_[i].box_min, chunks_[i].box_max})) return true;
        return false;
    };
    if (layer == kCoverLayer) return moves(solid_);
    return std::any_of(draws_.begin(), draws_.end(),
                       [&](const Draw& d) { return d.liquid == Liquid::Water && moves(d); });
}

bool ZoneRenderer::water_in_view(const glm::mat4& view_proj) const {
    if (water_draws_.empty()) return false;
    const Frustum frustum = frustum_from(view_proj);
    for (const Draw* water : water_draws_) {
        const auto chunks = std::span(chunks_).subspan(water->first_chunk, water->chunk_count);
        if (water_draw_seen(frustum, show_distant_, water->distant || water->land_trees,
                            {water->box_min, water->box_max}, chunks))
            return true;
    }
    return false;
}

void ZoneRenderer::list_moving_casters() {
    moving_casters_.clear();
    swaying_casters_.clear();
    const auto add = [&](const Draw& d) {
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
            const Chunk& chunk = chunks_[i];
            if (d.moving) moving_casters_.push_back({chunk.box_min, chunk.box_max});
            else if (chunk.sways) swaying_casters_.push_back({chunk.box_min, chunk.box_max});
        }
    };
    add(solid_);
    for (const Draw& d : draws_)
        if (casts_shadow(d) && !casts_untextured(d)) add(d);
}

bool ZoneRenderer::shadow_casters_move(const Frustum& view, const glm::vec4& wind) const {
    const auto seen = [&](const Box& box) { return box_in_frustum(view, box); };
    // zone_shadow.vert moves the swaying vertices only with wind (lighting.glsl wind_offset).
    return std::any_of(moving_casters_.begin(), moving_casters_.end(), seen) ||
           (wind.z > 0.0f && std::any_of(swaying_casters_.begin(), swaying_casters_.end(), seen));
}

bool ZoneRenderer::set_shadow_time(double time_seconds) {
    const auto before = shadow_texture_ms_;
    shadow_texture_ms_ = static_cast<std::uint64_t>(time_seconds * 1000.0);
    return std::any_of(shadow_cutouts_.begin(), shadow_cutouts_.end(),
                       [&](const auto& cutout) { return cutout.changed(before, shadow_texture_ms_); });
}

void ZoneRenderer::draw_shadow(const FrameInfo& frame, std::uint32_t cascade) {
    if (draws_.empty() || !shadow_pipeline_) return;
    VkCommandBuffer cmd = frame.cmd;
    // The cascades in this frame's block; draw() writes it again later in the frame with the same cascades.
    upload_scene(frame.frame_slot);
    bind_geometry(cmd);
    VkDescriptorSet sets[3] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    // Only the chunks in the layer's view, for a cascade cut down to its scissor. A cascade's box (render/shadows.h)
    // already reaches kShadowCasterReach towards the light past its slice, for the casters out there, and the
    // pipeline clips at its ends (no depth clamp), so that volume is exactly what can land in the scissor. The cover
    // and water maps see a square of the zone round the camera, through their depth range (render/cover_map.h).
    const bool map = cascade >= kShadowCascades;
    const Frustum frustum = map ? Frustum{}
                                : frustum_from(shadow_rect_view(scene_.lighting.shadow_view_proj[cascade],
                                                                vk_.shadow_scissor(cascade), vk_.shadow_size()));
    const Box area = map ? cover_box(scene_.lighting.cover, scene_.lighting.cover_params) : Box{};
    auto seen = [&](const Chunk& c) {
        Box b{c.box_min, c.box_max};
        return map ? boxes_overlap(area, b) : box_in_frustum(frustum, b);
    };
    PushConstants pc{};
    pc.tex2.w = cascade;
    static_assert(kShadowLodLevel.size() == kShadowCascades);
    const std::uint8_t min_level = cascade < kShadowCascades ? kShadowLodLevel[cascade] : std::uint8_t{0};
    // Both pipelines share layout_, so the sets and the push constants stay valid across a switch. Bound only
    // for a draw with something in view.
    VkPipeline bound = VK_NULL_HANDLE;
    const auto bind = [&](bool solid) {
        const VkPipeline wanted = solid ? shadow_solid_pipeline_ : shadow_pipeline_;
        if (wanted == bound) return;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
        bound = wanted;
    };
    // The solid casters first, a cell at a time whatever their material: they need no texture.
    if (cascade != kWaterLayer)
        draw_chunks(cmd, solid_, Counted::Shadow, seen, [&] {
            bind(true);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
        }, LodPick{}, cascade < kShadowCascades);
    for (const auto& d : draws_) {
        if (d.distant || d.land_trees) continue; // far past the shadows' reach and the maps' square
        // The water map: the water surfaces alone.
        if (cascade == kWaterLayer) {
            if (d.liquid != Liquid::Water) continue;
        } else {
            if (!casts_shadow(d)) continue;
            if (casts_untextured(d)) continue;               // in solid_
            // The cover map keeps to solid things: leaves and grass are crossed cards, which from above would
            // shelter thin lines of ground.
            // Instanced props and replacements have their own transforms outside solid_.
            if (cascade == kCoverLayer && !casts_instanced_cover(d)) continue;
        }
        draw_chunks(cmd, d, Counted::Shadow, seen, [&] {
            bind(shadow_is_solid(d.alpha_ref));
            pc.tex.x = animated_texture_slot(d.frame_slots, 0, shadow_texture_ms_, d.frame_delay_ms);
            pc.params = glm::vec4(d.alpha_ref, 1.0f, 0.0f, 0.0f);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
        }, LodPick{min_level, cascade == kCoverLayer}, cascade < kShadowCascades);
    }
}

void ZoneRenderer::point_reach(const glm::vec3& light, float radius, PointReach& out, bool cached) const {
    collect_point_reach(solid_, draws_, chunks_, light, radius, out, cached);
}

ZoneRenderer::PointReach ZoneRenderer::prepared_point_reach(const Prepared& p, const glm::vec3& light,
                                                             float radius, bool cached) {
    PointReach out;
    collect_point_reach(p.solid, p.draws, p.chunks, light, radius, out, cached);
    return out;
}

void ZoneRenderer::collect_point_reach(const Draw& solid, std::span<const Draw> draws, std::span<const Chunk> chunks,
                                       const glm::vec3& light, float radius, PointReach& out, bool cached) {
    out.chunks.clear();
    out.moving.clear();
    out.cutouts.clear();
    auto in_reach = [&](const glm::vec3& lo, const glm::vec3& hi) {
        glm::vec3 nearest = glm::clamp(light, lo, hi);
        return glm::dot(nearest - light, nearest - light) <= radius * radius;
    };
    // The solid casters a cell at a time (no texture), then the alpha-tested ones by material: draw_point_shadow's
    // order.
    auto add = [&](const Draw& d) {
        if (d.chunk_count == 0 || !in_reach(d.box_min, d.box_max)) return;
        // Point shadows use an exact LOD independent of the eye. A fixed lamp can retain its moving
        // chunks' face masks because the bounds include their whole animation.
        if (!render::lod_shows(d.lod, 0.0f, kPointShadowLod)) return;
        auto& list = cached && d.moving ? out.moving : out.chunks;
        bool track = cached && !d.moving && d.animated_cutout;
        for (std::uint32_t i = d.first_chunk; i < d.first_chunk + d.chunk_count; ++i) {
            const auto& c = chunks[i];
            if (!in_reach(c.box_min, c.box_max)) continue;
            list.push_back({i, point_shadow_faces(light, c.box_min, c.box_max)});
            if (track) {
                out.cutouts.push_back({d.frame_delay_ms, d.frame_slots.size()});
                track = false;
            }
        }
    };
    add(solid);
    for (const Draw& d : draws)
        if (casts_shadow(d) && !casts_untextured(d)) add(d);
}

void ZoneRenderer::draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                                      std::span<const PointShadowChunk> chunks, std::uint32_t face,
                                      PointShadowTouched* touched) {
    if (chunks.empty() || !point_shadow_pipeline_) return;
    // A cube can be the first shadow drawn, including indoors with the sun off. The pose is uploaded
    // once per frame, shared with the other faces, sun and color passes.
    update_light_grid(frame.frame_slot);
    animate_instances(frame.frame_slot);
    VkCommandBuffer cmd = frame.cmd;
    bind_geometry(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, point_shadow_pipeline_);
    const VkDescriptorSet sets[] = {texture_sets_[frame.frame_slot], scene_sets_[frame.frame_slot]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    PushConstants pc{};
    pc.tex2.w = face;
    pc.slide = glm::vec4(light, radius);
    pc.extra = glm::vec4(kPointShadowFaceScale, kPointShadowNear, 0.0f, 0.0f);
    // The chunks in the light's reach on this face's side of it; a run of neighbouring ones of one draw in one call
    // (as draw_chunks), its texture pushed when the draw changes.
    std::uint32_t pushed = 0, run_draw = 0, run_first = 0, run_count = 0, run_instance = 0, run_instances = 0;
    bool any_pushed = false;
    auto flush = [&] {
        if (run_count == 0) return;
        if (!any_pushed || pushed != run_draw) {
            const bool solid = run_draw == std::numeric_limits<std::uint32_t>::max();
            pc.tex.x = solid ? 0u : animated_texture_slot(draws_[run_draw].frame_slots, 0, shadow_texture_ms_,
                                                         draws_[run_draw].frame_delay_ms);
            pc.params = glm::vec4(solid ? 0.0f : draws_[run_draw].alpha_ref, 1.0f, 0.0f, 0.0f);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
            pushed = run_draw;
            any_pushed = true;
        }
        vkCmdDrawIndexed(cmd, run_count, run_instances, run_first, 0, run_instance);
        drawn_.shadow_triangles += std::size_t{run_count / 3} * run_instances;
        ++drawn_.shadow_calls;
        run_count = 0;
    };
    for (const auto& entry : chunks) {
        if ((entry.faces & (1u << face)) == 0) continue;
        const Chunk& c = chunks_[entry.chunk];
        if (touched) touched->add(face, c.box_min - light, c.box_max - light);
        if (run_count > 0 && c.draw == run_draw && extends_run(c, run_first, run_count, run_instance, run_instances))
            continue;
        flush();
        run_draw = c.draw;
        run_first = c.first_index;
        run_count = c.index_count;
        run_instance = c.instance;
        run_instances = c.instance_count;
    }
    flush();
}

void ZoneRenderer::create_shadow_pipeline(const std::filesystem::path& shader_dir) {
    create_shadow_pipeline(shader_dir, false);
    create_shadow_pipeline(shader_dir, true);
}

void ZoneRenderer::create_shadow_pipeline(const std::filesystem::path& shader_dir, bool point) {
    VkDevice d = vk_.device();
    PipelineShader vs(d, shader_dir / (point ? "zone_point_shadow.vert.spv" : "zone_shadow.vert.spv"));
    PipelineShader fs(d, shader_dir / (point ? "zone_point_shadow.frag.spv" : "zone_shadow.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    const VkVertexInputBindingDescription vb[] = {{0, sizeof(ZoneGpuVertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                  {1, sizeof(GpuInstance), VK_VERTEX_INPUT_RATE_INSTANCE}};
    // The light cubes track authored motions but keep the plants at rest (omit the last attribute).
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ZoneGpuVertex, position)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ZoneGpuVertex, uv)},
        {8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row)},
        {9, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + sizeof(glm::vec4)},
        {10, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, row) + 2 * sizeof(glm::vec4)},
        // An animated part's first motion and its vertex's node (zone_motion.glsl).
        {12, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row) + sizeof(glm::vec4)},
        {6, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ZoneGpuVertex, light_or_sway)},
        {11, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuInstance, normal_row)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 2;
    vi.pVertexBindingDescriptions = vb;
    vi.vertexAttributeDescriptionCount = point ? 7 : 8;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE; // thin walls and cards shadow from either side
    rs.depthBiasEnable = point ? VK_FALSE : VK_TRUE; // VkContext::begin_shadow_cascade sets it; the cubes need none
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = point ? 2 : 3;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.depthAttachmentFormat = vk_.shadow_format();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout_;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, point ? &point_shadow_pipeline_ : &shadow_pipeline_, "zone shadow"),
             "vkCreateGraphicsPipelines (zone shadow)");
    // The casters' cubes keep one pipeline: their pixel shader writes the depth itself.
    if (point) return;
    // shadow_is_solid: the same state without the pixel shader, so the card writes depth without launching one.
    info.stageCount = 1;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &shadow_solid_pipeline_, "zone shadow (solid)"),
             "vkCreateGraphicsPipelines (zone shadow, solid)");
}

float effect_scroll_seconds(std::uint64_t scene_ms) {
    // CRender::SetEffectSceneConstants @0x10088c70: a_fTime = (T mod 100000)
    // x 0.001 s; the effects' preshader takes k = fmod(a_fTime, 100).
    float a_ftime = static_cast<float>(scene_ms % 100000u) * 0.001f;
    return std::fmod(a_ftime, 100.0f);
}

PlantSway plant_sway(const assets::Mesh& mesh, float height) {
    PlantSway s{std::clamp(0.04f * height, 0.08f, 3.0f), std::clamp(0.012f * height, 0.04f, 0.35f)};
    const bool generated = std::any_of(mesh.parts.begin(), mesh.parts.end(), [](const assets::MeshPart& p) { return p.lod_far > 0.0f; });
    // Its branches sway whole when it says how (assets::Mesh::sway_heights): no flutter, which moves each vertex on its
    // own. Without them (a pack built before), it stands still. (It stood still for a while: the flicker by a swaying
    // pine turned out to be its branch-end clumps, upright cards, gone since; with them gone the sway is calm.)
    if (generated) s = mesh.sway_heights ? PlantSway{s.bend, 0.0f} : PlantSway{0.0f, 0.0f};
    return s;
}

} // namespace hailstone::render
