#include "render/zone_build.h"

#include <bit>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <thread>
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
#include "assets/zone_cell.h"
#include "assets/zone_fires.h"
#include "core/atomic_file.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "game/scene_light.h"
#include "platform/process.h"
#include "render/cloth_room.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/horizon_scenery.h"
#include "render/leaf_sheets.h"
#include "render/light_grid.h"
#include "render/material_state.h"
#include "render/point_shadows.h"
#include "render/shadow_chunks.h"
#include "render/texture_prepare.h"
#include "render/tree_impostor.h"
#include "render/zone_liquid.h"
#include "render/zone_surface.h"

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
constexpr std::size_t kLandUseGrain = 16384; // triangles a thread takes at a time
// ZoneRenderOptions::threads left at 0, as the triangle order's (zone_geometry.cpp). Each thread holds the triangles of
// the draw it cuts while it sorts them.
constexpr unsigned kZoneBuildThreads = 4;
unsigned zone_build_threads(const ZoneRenderOptions& options) {
    if (options.threads > 0) return options.threads;
    return std::clamp(std::thread::hardware_concurrency() / 2, 1u, kZoneBuildThreads);
}
// A texture named as building material is not the land's rock or sand, whatever its triangles' shape (a second guard
// after the measures above: a city's roofs and a maze's walls stand by its edge).
bool built_texture(std::string name) {
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* word : {"roof", "brick", "wall", "tile", "floor", "plank", "wood", "shingle"})
        if (name.find(word) != std::string::npos) return true;
    return false;
}
}

// What a step of the zone's build leaves in memory, so a build that holds much more than its geometry can be read
// (debug level). The time counts from the start of this build (ZoneBuild::started).
void zone_build_mark(const char* phase, std::chrono::steady_clock::time_point start) {
    if (!log::enabled(log::Level::Debug)) return;
    if (auto rss = platform::resident_memory())
        log::debug("zone build: {}: {:.0f} MB resident (+{:.2f}s)", phase, double(*rss) / (1024 * 1024),
                   std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
}

float mesh_height(const assets::Mesh& mesh) {
    float lo = std::numeric_limits<float>::max(), hi = -lo;
    for (const auto& v : mesh.vertices) {
        lo = std::min(lo, v.position.z);
        hi = std::max(hi, v.position.z);
    }
    return hi > lo ? hi - lo : 0.0f;
}

namespace {
using namespace zone_mode;
using GpuInstance = ZoneGpuInstance;
using Draw = ZoneDraw;
using Chunk = ZoneChunk;
using Pass = ZonePass;
using Liquid = ZoneLiquid;

using zone_surface::kNormalMap;  // render/zone_surface.h, with the other EQG surface bits
using zone_surface::kSpecular;
using zone_surface::kReflective;
constexpr std::uint32_t kMolten = 512;      // modern: RegionLava drawn as lava (its texture's name says so)
constexpr std::uint32_t kEnergy = 1024;     // modern: RegionLavaH drawn as a glowing field
constexpr std::uint32_t kEnvMap = 2048;     // modern: slot 2 is the water's own environment (an octahedral map)
constexpr float kLandRockScale = 0.5f;
using zone_surface::kAdditiveGlow; // render/zone_surface.h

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
    if (!(zone.from_eqg || zone.native_world) || zone.terrain.empty() || !zone.terrain.front().heightmap_terrain) return duplicates;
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
bool share_prop(const std::string& actor, const assets::Mesh& mesh,
                std::span<const assets::Placement* const> placements, bool tree) {
    if (placements.size() < 4 || mesh.parts.empty() || mesh.heightmap_terrain || mesh.sway_heights) return false;
    // Keep the original batching threshold. Using the packed stride expands previously shared
    // meshes (notably in Plane of Knowledge), increasing both index storage and shadow work.
    constexpr std::size_t kVertexWeight = 80;
    const std::uint64_t bytes = mesh.vertices.size() * kVertexWeight + mesh.indices.size() * sizeof(std::uint32_t);
    const auto cost = placements.size() * sizeof(GpuInstance);
    const auto saved = bytes * (placements.size() - 1);
    if (saved < cost + 128 * 1024 || (saved - cost) / placements.size() / mesh.parts.size() < 8192) return false;
    if ((!tree && is_plant(actor, mesh)) || !mesh.cloth.empty()) return false;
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
            (m.eqg_shader != assets::EqgShader::None && !(tree && m.eqg_shader == assets::EqgShader::Alpha)) ||
            m.frames.size() != 1 || m.animation ||
            assets::flame_material_hue(m) != assets::FlameHue::None) return false;
    }
    // A placement's colors replace the model's per vertex. Never substitute an average tint or move a plant's
    // wind origin. Rotation and uniform positive scale preserve the mesh's local tangent frame.
    const auto& colors = placements.front()->vertex_colors;
    if (!colors.empty() && colors.size() != mesh.vertices.size()) return false;
    for (const auto* p : placements) {
        if (p->vertex_colors != colors) return false;
        if (tree && (p->transform[2].z <= 0 || std::abs(p->transform[2].x) > 1e-4f ||
                     std::abs(p->transform[2].y) > 1e-4f)) return false;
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
// A flag's cloth (wave_flag; sway.z below 0) goes by lighting.glsl flag_wave: at most 0.36 of its length away, at
// kMaxClothSway times the normal strength (0.15 at the normal one). A hanging one's (sway.z from -2 down) by
// banner_wave: at most kClothSwing of its height across it, and 0.04 up.
float sway_reach(const glm::vec4& sway) {
    return sway.z < 0.0f ? (sway.z <= -2.0f ? 0.2f : 0.4f) * sway.w : 2.5f * sway.z + 1.5f * sway.w;
}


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
    std::uint32_t ground = 0; // separate terrain from objects sharing its material
    bool in_ground = false;      // with options.ground_layers, only reserves the layer texture's slot (no draw)
    bool operator<(const MaterialKey& o) const {
        return std::tie(blend, eqg, two_sided, front_ccw, frames, delay, multipass, effect, liquid, flame, lod,
                        instanced, distant, land_splat, ground, in_ground) <
               std::tie(o.blend, o.eqg, o.two_sided, o.front_ccw, o.frames, o.delay, o.multipass, o.effect, o.liquid,
                        o.flame, o.lod, o.instanced, o.distant, o.land_splat, o.ground, o.in_ground);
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

} // namespace

bool build_zone(ZoneBuild& prep, const assets::Zone& zone, const ZoneRenderOptions& options, std::uint32_t max_images,
                ZoneStreamLimits limits, bool drop_empty_leaves, std::uint32_t refine_above) {
    zone_build_mark("prepare start", prep.started);
    core::profile::Steps steps;
    steps.next("zone meshes");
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
    // A mesh's detail passes, by material. With options.ground_layers the ground of an `in_ground` one shows them
    // itself (render/ground_layers.h): each batch has an entry in prep.ground_layers, from `first_number` on, and
    // `triangles` holds the entries of each mesh triangle.
    struct MaterialDetails {
        bool passes = false; // the material has layers, and their palette
        const assets::wld::PaletteMap* map = nullptr;
        std::vector<assets::wld::DetailBatch> batches;
        bool in_ground = false;
        std::uint16_t first_number = 0;
        std::vector<std::size_t> order; // the batch of first_number, the next one's, ...: as the layers are drawn
    };
    struct MeshDetails {
        std::vector<MaterialDetails> materials;
        std::vector<GroundLayerNumbers> triangles; // empty: no ground shows its layers
    };
    std::vector<std::string> layer_textures{1}; // by entry of prep.ground_layers
    std::size_t layers_kept_drawn = 0;          // materials whose ground does not show them
    // A texture pack's maps bend the ground's light and not its layers', so such ground keeps them as draws.
    std::unordered_map<std::string, bool> mapped_textures;
    const auto has_pack_map = [&](const std::string& name) {
        const auto& pack = assets::texture_overrides();
        if (!options.material_maps || !pack.material_maps() || pack.size() == 0) return false;
        const auto [it, fresh] = mapped_textures.try_emplace(name, false);
        if (fresh) {
            const auto data = pack.has_hashed() ? zone.read_file(name) : std::nullopt;
            const auto hash = data ? assets::texture_content_hash(*data) : 0;
            for (const char* map : {".n", ".r", ".h"}) it->second |= pack.find(name, zone.name, hash, map).has_value();
        }
        return it->second;
    };
    // The materials whose detail passes the ground can show: solid, lit and hazed like the layer, no water on it.
    const auto shows_layers = [&](const assets::Mesh& mesh, std::uint32_t mi, const std::vector<std::uint8_t>* liquid) {
        const auto& m = mesh.materials[mi];
        const auto st = material_state(m);
        if (m.blend != assets::BlendMode::Opaque || m.eqg_shader != assets::EqgShader::None || !st.alpha_unused() ||
            !st.fog || !st.lit || !m.effect.normal_map.empty() || !m.effect.coverage_map.empty() || m.effect.specular ||
            m.effect.reflective || m.effect.glow)
            return false;
        if (liquid)
            for (const auto& part : mesh.parts) {
                if (part.material != mi) continue;
                for (std::size_t t = part.first_index / 3, end = t + part.index_count / 3; t < end; ++t)
                    if (t < liquid->size() && (*liquid)[t]) return false;
            }
        return std::none_of(m.frames.begin(), m.frames.end(), has_pack_map);
    };
    const auto mesh_details = [&](const assets::Mesh& mesh, const std::vector<std::uint8_t>* liquid) {
        MeshDetails out;
        out.materials.resize(mesh.materials.size());
        for (std::uint32_t mi = 0; mi < mesh.materials.size(); ++mi) {
            const auto& m = mesh.materials[mi];
            MaterialDetails& details = out.materials[mi];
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
            details.passes = true;
            details.map = map;
            details.batches = assets::wld::detail_batches(mesh, mi, map);
            const auto& batches = details.batches;
            if (!options.ground_layers || batches.empty()) continue;
            for (std::size_t b = 0; b < batches.size(); ++b)
                if (!m.detail_layers[batches[b].layer].texture.empty()) details.order.push_back(b);
            const auto texture = [&](std::size_t b) -> const std::string& {
                return m.detail_layers[batches[b].layer].texture;
            };
            // The draws go by texture (MaterialKey), and a draw's batches as they come.
            std::stable_sort(details.order.begin(), details.order.end(),
                             [&](std::size_t a, std::size_t b) { return texture(a) < texture(b); });
            details.in_ground = prep.ground_layers.size() + details.order.size() <= kMaxGroundLayers + 1 &&
                                shows_layers(mesh, mi, liquid);
            if (!details.in_ground) {
                ++layers_kept_drawn;
                continue;
            }
            if (out.triangles.empty()) out.triangles.resize(mesh.indices.size() / 3);
            details.first_number = static_cast<std::uint16_t>(prep.ground_layers.size());
            for (const std::size_t b : details.order) {
                const auto number = static_cast<std::uint16_t>(prep.ground_layers.size());
                const glm::vec4& box = batches[b].box; // min x, max x, min y, max y
                prep.ground_layers.push_back(
                    {{box.x, box.z, box.y, box.w}, 0, m.detail_layers[batches[b].layer].uv_scale});
                layer_textures.push_back(texture(b));
                for (const std::uint32_t t : batches[b].triangles) add_ground_layer(out.triangles[t], number);
            }
        }
        return out;
    };
    // The weight of `layer` at a mesh vertex, 0 to 255.
    const auto layer_weight = [](const assets::Mesh& mesh, const assets::Material& m, const MaterialDetails& details,
                                 std::size_t layer, std::uint32_t v, std::uint32_t color) -> std::uint32_t {
        if (!details.map) return color >> 24;
        const int entry = assets::wld::palette_entry(*details.map, mesh.vertices[v].uv, m.detail_layers.size());
        return entry == static_cast<int>(layer) ? 0xffu : 0u;
    };
    auto append_details = [&](const assets::Mesh& mesh, std::uint32_t base, const MeshDetails& mesh_passes,
                              const std::vector<std::vector<std::uint32_t>>& material_blocks) {
        for (std::uint32_t mi = 0; mi < mesh.materials.size(); ++mi) {
            const auto& m = mesh.materials[mi];
            const MaterialDetails& details = mesh_passes.materials[mi];
            if (!details.passes) continue;
            const auto& batches = details.batches;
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
                assets::Material look;
                look.name = m.name;
                look.frames = {l.texture};
                look.two_sided = m.two_sided;
                look.eqg_shader = assets::EqgShader::WldDetail;
                MaterialKey key{look.frames, 0, look.blend, look.two_sided, mesh.front_ccw, look.eqg_shader, false, {}};
                key.in_ground = details.in_ground;
                if (details.in_ground) {
                    // The ground reads this layer itself: keep its key only so its texture gets a slot.
                    looks.try_emplace(key, look);
                    by_material[key];
                    continue;
                }
                std::unordered_map<std::uint32_t, std::uint32_t> copy; // mesh vertex -> its vertex in this batch
                std::vector<std::uint32_t> tris;
                tris.reserve(batch.indices.size());
                for (std::uint32_t v : batch.indices) {
                    auto [it, fresh] = copy.try_emplace(v, static_cast<std::uint32_t>(vertices.size()));
                    if (fresh) {
                        ZoneGpuVertex g = vertices[base + v];
                        g.uv = mesh.vertices[v].uv * l.uv_scale;
                        const std::uint32_t alpha = layer_weight(mesh, m, details, batch.layer, v, g.color);
                        g.color2 = (mesh.vertices[v].color2 & 0x00ffffffu) | alpha << 24;
                        g.uv2 = glm::vec2(batch.box.x, batch.box.z);
                        g.light_or_sway = glm::vec4(batch.box.y, batch.box.w, 0.0f, -1.0f);
                        vertices.push_back(g);
                    }
                    tris.push_back(it->second);
                }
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
    const auto& pack = assets::texture_overrides();
    const bool classic_ground = options.classic_ground && !(zone.from_eqg || zone.native_world) && pack.size() == 0;
    const bool layer_trees = options.classic_canopy && !(zone.from_eqg || zone.native_world) && pack.size() == 0;
    std::unordered_map<const assets::Mesh*, ClassicCanopy> canopies;
    std::size_t layered_crowns = 0;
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
        TreeImpostor* tree = nullptr; // stable entry in far_trees until texture assignment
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
    std::map<MaterialKey, std::set<std::string>> layered_grounds; // ZoneDraw::ground_layers, with the layers' textures
    auto append = [&](const assets::Mesh& mesh, const glm::mat4& transform, const std::vector<std::uint32_t>& colors,
                      bool region, bool plant, const std::vector<std::uint8_t>* liquid = nullptr,
                      std::uint32_t instanced = 0, const TerrainLevels* terrain = nullptr,
                      std::span<const std::uint32_t> sources = {}, std::span<const std::uint8_t> left_out = {},
                      LodBand tree_band = {}) {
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
            // A vertex added to a layered crown takes its source's placement colour.
            const auto original = mesh.vertices.size() - sources.size();
            const auto source = i < original ? i : sources[i - original];
            g.color = source < colors.size() ? colors[source] : v.color;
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
        const MeshDetails details = region && options.details ? mesh_details(mesh, liquid) : MeshDetails{};
        GroundLayerCorners corners(details.triangles.empty() ? 0 : mesh.vertices.size());
        // The vertices something else takes as they are: a triangle without layers, a coarser ground level. The others
        // become their first corner themselves, which saves most of the copies.
        std::vector<std::uint8_t> taken(details.triangles.empty() ? 0 : mesh.vertices.size());
        if (!taken.empty()) {
            const auto take = [&](std::uint32_t v) {
                if (v < taken.size()) taken[v] = 1;
            };
            for (std::size_t t = 0; t < details.triangles.size(); ++t)
                if (details.triangles[t][0] == 0)
                    for (std::size_t k = 0; k < 3; ++k) take(mesh.indices[t * 3 + k]);
            if (terrain)
                for (const auto& level : terrain->levels)
                    std::for_each(level.indices.begin(), level.indices.end(), take);
        }
        // Mesh vertex `v` as a corner of ground under the layers `numbers`.
        const auto layered_corner = [&](std::uint32_t v, std::uint32_t mi, const GroundLayerNumbers& numbers) {
            return corners.at(v, numbers, [&] {
                const MaterialDetails& d = details.materials[mi];
                ZoneGpuVertex g = vertices[base + v];
                g.uv2 = pack_ground_layers(numbers);
                g.color2 = 0;
                for (std::size_t i = 0; i < numbers.size() && numbers[i] != 0; ++i) {
                    const std::size_t layer = d.batches[d.order[numbers[i] - d.first_number]].layer;
                    g.color2 |= layer_weight(mesh, mesh.materials[mi], d, layer, v, g.color) << (8 * i);
                }
                if (!taken[v]) {
                    taken[v] = 1;
                    vertices[base + v] = g;
                    return base + v;
                }
                vertices.push_back(g);
                return static_cast<std::uint32_t>(vertices.size() - 1);
            });
        };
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
            // Placed objects and ground without layers have no details: even a reference into the empty list is undefined
            // (Apple Clang reads in_ground through it before the test, and crashes).
            const MaterialDetails* const material_details =
                details.triangles.empty() ? nullptr : &details.materials[part.material];
            const bool ground_shows_layers = material_details && material_details->in_ground;
            std::set<std::string> shown_layers;
            if (ground_shows_layers)
                for (const std::size_t b : material_details->order)
                    shown_layers.insert(m.detail_layers[material_details->batches[b].layer].texture);
            MaterialKey key{m.frames, m.frame_delay_ms, m.blend, m.two_sided, mesh.front_ccw, m.eqg_shader,
                            region && options.multipass_lighting && has_mpl_triple(mesh, m),
                            mode_of(m.eqg_shader) == kWater ? assets::eqg::water_material_key(m.effect) : effect_key(m.effect)};
            if (m.eqg_shader == assets::EqgShader::Water) key.liquid = static_cast<std::uint8_t>(Liquid::Water);
            key.flame = !region && assets::flame_material_hue(m) != assets::FlameHue::None;
            key.instanced = instanced;
            key.lod = tree_band;
            if (classic_ground && region && part.solid && m.eqg_shader == assets::EqgShader::None &&
                m.blend == assets::BlendMode::Opaque && m.frames.size() == 1 && m.effect.textures.empty())
                key.ground = zone_surface::ground_flags(m.frames.front());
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
            bool layered = false;              // the batch's: its ground shows its detail layers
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
                if ((part.first_index + i) / 3 < left_out.size() && left_out[(part.first_index + i) / 3]) continue;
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
                    layered = ground_shows_layers;
                    if (layered) layered_grounds[key].insert(shown_layers.begin(), shown_layers.end());
                    ground_list = terrain && kind == 0 && m.blend == assets::BlendMode::Opaque ? &ground_lists[key] : nullptr;
                    land_use = region && (kind != 0 || m.blend == assets::BlendMode::Opaque)
                                   ? &horizon_uses[key] : nullptr;
                }
                // The land is measured from the file's ground: smoothed ground gives each of its triangles once, with
                // the first drawn one cut from it, so the land is the same with Smooth Ground on or off.
                const std::size_t drawn = (part.first_index + i) / 3;
                const bool cut_again = terrain && i > 0 && terrain->source[drawn] == terrain->source[drawn - 1];
                if (land_use && !cut_again) {
                    const auto corner = [&](std::size_t k) {
                        if (!terrain) return vertices[base + t[k]];
                        const auto& v = terrain->flat.vertices[terrain->flat.indices[terrain->source[drawn] * 3 + k]];
                        ZoneGpuVertex g{};
                        g.position = {v.position.x, v.position.y, assets::drawn_height(mesh, v.position.z)};
                        g.uv = v.uv;
                        g.color = v.color;
                        return g;
                    };
                    const ZoneGpuVertex va = corner(0), vb = corner(1), vc = corner(2);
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
                const GroundLayerNumbers layers = layered ? details.triangles[drawn] : GroundLayerNumbers{};
                for (std::uint32_t k : t)
                    batch->push_back(layers[0] != 0 ? layered_corner(k, part.material, layers) : base + k);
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
        if (region && options.details) append_details(mesh, base, details, material_blocks);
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
    std::vector<FlagCloth> wall_cloths; // drawn with the placed ones, in place of the terrain's own triangles
    for (std::size_t mi = 0; mi < zone.terrain.size(); ++mi) {
        if (cancelled()) return false;
        BuiltInCloths built_in = built_in_cloths(zone.terrain[mi]);
        std::move(built_in.cloths.begin(), built_in.cloths.end(), std::back_inserter(wall_cloths));
        if (!refined) {
            append(zone.terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &terrain_liquid[mi], 0, nullptr, {},
                   built_in.triangles);
            continue;
        }
        const auto& source = zone.draw_terrain_source[mi];
        std::vector<std::uint8_t> left_out(built_in.triangles.empty() ? 0 : source.size(), 0);
        for (std::size_t t = 0; t < left_out.size(); ++t)
            if (source[t] < built_in.triangles.size()) left_out[t] = built_in.triangles[source[t]];
        std::vector<std::uint8_t> liquid(source.size(), 0);
        for (std::size_t t = 0; t < source.size(); ++t)
            if (source[t] < terrain_liquid[mi].size()) liquid[t] = terrain_liquid[mi][source[t]];
        if (zone.draw_terrain_levels.size() != zone.terrain.size() || zone.draw_terrain_error.size() != zone.terrain.size()) {
            append(zone.draw_terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &liquid, 0, nullptr, {}, left_out);
            continue;
        }
        const TerrainLevels levels{zone.terrain[mi], source, zone.draw_terrain_levels[mi], zone.draw_terrain_error[mi],
                                   terrain_liquid[mi]};
        append(zone.draw_terrain[mi], glm::mat4(1.0f), kNoColors, true, false, &liquid, 0, &levels, {}, left_out);
    }
    const auto duplicates = duplicate_props(zone);
    if (!duplicates.empty()) log::info("zone renderer: skipped {} duplicate static prop placements", duplicates.size());
    // The two views share the source textures while the CPU draws them.
    std::map<std::string, TreeImpostor> far_trees;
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
    std::map<std::string, std::vector<const assets::Placement*>> shared_props;
    if (options.instance_static_props) {
        for (const auto& p : zone.placements)
            if (!duplicates.contains(&p)) shared_props[p.actor].push_back(&p);
        for (auto it = shared_props.begin(); it != shared_props.end();) {
            if (cancelled()) return false;
            const auto& actor = it->first;
            const auto mesh = zone.objects.find(actor);
            if (mesh == zone.objects.end() || zone.draw_objects.contains(actor) || zone.object_animations.contains(actor)) {
                it = shared_props.erase(it);
                continue;
            }
            const auto& source = mesh->second;
            // Only dense, repeated EQG vegetation warrants extra texture slots. Bound the
            // bake cost and leave replacements and per-placement lighting untouched.
            const bool tree = (zone.from_eqg || zone.native_world) && source.materials.size() <= 4 && it->second.size() >= 128 &&
                              source.indices.size() >= 900 && source.indices.size() <= 12000 &&
                              far_trees.size() < 16 && pack.size() == 0 &&
                              it->second.front()->vertex_colors.empty() && is_plant(actor, source);
            if (!share_prop(actor, source, it->second, tree)) {
                it = shared_props.erase(it);
                continue;
            }
            if (tree) {
                const auto name = "hs_far_tree_" + std::to_string(far_trees.size()) + ".bmp";
                bool complete = true;
                auto proxy = tree_impostor(source, [&](const assets::Material& m) {
                    const auto* image = lookup(m);
                    if (!image) complete = false;
                    return image;
                }, name);
                by_name.clear();
                decoded.clear();
                if (!complete || !proxy || proxy->hi.z - proxy->lo.z < 24.0f) {
                    it = shared_props.erase(it);
                    continue;
                }
                // Crossed cards face the sky for lighting and lose the crown's self-shadow.
                // Keep the top sunlit and shade the lower branches before mip generation.
                auto& pixels = proxy->image.mips.front();
                for (std::size_t i = 0; i < pixels.size(); i += 4) {
                    const float down = static_cast<float>(i / 4 / proxy->image.width) / kImpostorSize;
                    const float shade = 0.93f - 0.34f * std::min(1.0f, 1.6f * down);
                    for (std::size_t c = i; c < i + 3; ++c) {
                        const float channel = static_cast<float>(std::to_integer<unsigned>(pixels[c]));
                        pixels[c] = static_cast<std::byte>(std::lround(channel * shade));
                    }
                }
                far_trees.emplace(actor, std::move(*proxy));
            }
            ++it;
        }
    }
    std::unordered_map<const assets::Mesh*, std::optional<FlagCloth>> flags;
    std::size_t waving_flags = 0, hanging_cloths = 0;
    std::optional<ClothSurroundings> surroundings; // for the hanging ones, made for the first
    if (!wall_cloths.empty()) surroundings.emplace(zone);
    for (const FlagCloth& cloth : wall_cloths) {
        // Not as terrain: the point lights of its multi-pass lighting would stand where the sway does.
        const auto base = vertices.size();
        append(cloth.mesh, glm::mat4(1.0f), kNoColors, false, false, nullptr, 0, nullptr, cloth.sources);
        wave_flag(cloth, glm::mat4(1.0f), std::span(vertices).subspan(base), surroundings->room(cloth, glm::mat4(1.0f)));
        ++hanging_cloths;
    }
    std::size_t missing_objects = 0, replaced_objects = 0;
    std::uint32_t willow_model = 0; // the three extended trunks share a separate instance batch
    for (std::size_t pi = 0; pi < zone.placements.size(); ++pi) {
        if (pi % 256 == 0 && cancelled()) return false;
        const auto& p = zone.placements[pi];
        if (duplicates.contains(&p) || shared_props.contains(p.actor)) continue;
        auto it = zone.objects.find(p.actor);
        if (it == zone.objects.end()) { ++missing_objects; continue; }
        const bool willow = !(zone.from_eqg || zone.native_world) && floating_willow(zone.name, p.actor, glm::vec3(p.transform[3]));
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
        if (!it->second.cloth.empty()) {
            auto [entry, fresh] = flags.try_emplace(&it->second);
            if (fresh) entry->second = flag_cloth(it->second);
            if (const auto& flag = entry->second) {
                append(flag->mesh, p.transform, p.vertex_colors, false, false, nullptr, 0, nullptr, flag->sources);
                ClothRoom room;
                if (flag->hangs) {
                    if (!surroundings) surroundings.emplace(zone);
                    room = surroundings->room(*flag, p.transform);
                }
                wave_flag(*flag, p.transform, std::span(vertices).subspan(base), room);
                ++(flag->hangs ? hanging_cloths : waving_flags);
                continue;
            }
        }
        const bool plant = is_plant(p.actor, it->second);
        if (layer_trees && plant && !willow) {
            auto [entry, fresh] = canopies.try_emplace(&it->second);
            if (fresh) entry->second = classic_canopy(it->second);
            const auto& canopy = entry->second;
            if (!canopy.sources.empty()) {
                append(canopy.mesh, p.transform, p.vertex_colors, false, true, nullptr, 0, nullptr, canopy.sources);
                ++layered_crowns;
                continue;
            }
        }
        append(it->second, p.transform, p.vertex_colors, false, plant);
        if (willow) extend_willow_base(std::span(vertices).subspan(base), p.transform[3].z);
    }
    if (waving_flags) log::info("zone renderer: {} flags ripple in the wind", waving_flags);
    if (hanging_cloths)
        log::info("zone renderer: {} banners sway in the wind, {} of them built into the terrain", hanging_cloths,
                  wall_cloths.size());
    if (layered_crowns) log::info("zone renderer: {} layered tree crowns", layered_crowns);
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
    if (options.ground_layers && (prep.ground_layers.size() > 1 || layers_kept_drawn > 0))
        log::info("zone renderer: {} detail layer batches shown by the ground itself, {} materials keep them drawn",
                  prep.ground_layers.size() - 1, layers_kept_drawn);
    zone_build_mark("mesh loop done", prep.started);
    steps.next("land materials");

    // The land's uses counted (HorizonUse::level, slope): level ground under water (a harbour's floor, the sea bed) is
    // not the land's ground, and a slope with another surface under it (a roof, an overhang) is not its rock. Each
    // spot's water and lowest surface on a grid of kLandUseCell squares.
    if (!land_tris.empty()) {
        const HorizonSurfaces seen = horizon_surfaces(horizon_triangles, kLandUseCell);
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
        // Asked on the threads, then added up in order: a sum's last bits depend on it.
        std::vector<std::uint8_t> left_out(land_tris.size());
        core::WorkerPool pool(horizon_threads() - 1);
        pool.parallel_for(land_tris.size(), kLandUseGrain, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) {
                const LandTri& t = land_tris[i];
                const std::size_t c = seen.at(glm::vec2(t.mid));
                const float water = seen.water[c], lowest = seen.lowest[c];
                left_out[i] = t.level ? (!std::isnan(water) && t.mid.z < water - 1.0f) || in_water(t.mid)
                                      : !std::isnan(lowest) && t.mid.z > lowest + kLandOverhang;
            }
        });
        std::size_t under_water = 0, over_something = 0;
        for (std::size_t i = 0; i < land_tris.size(); ++i) {
            const LandTri& t = land_tris[i];
            if (left_out[i]) {
                ++(t.level ? under_water : over_something);
            } else if (t.level) {
                t.use->level += t.area;
                if (t.by_edge) t.use->edge_level += t.area;
            } else {
                t.use->slope += t.area;
                if (t.by_edge) t.use->edge_slope += t.area;
            }
        }
        log::info("zone renderer: the land's materials measured over {} triangles ({} level ones under water, {} slopes "
                  "over something, left out)",
                  land_tris.size(), under_water, over_something);
        decltype(land_tris){}.swap(land_tris); // the rest of the load needs the room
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
        const core::profile::Zone timed("land trees");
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
    steps.next("land around");
    {
        prep.horizon = horizon_land(horizon_triangles, horizon_seed(zone.name));
        // A zone floating in the sky has open sky under it: no land round it (and so no fog past its edge).
        // A scene of Hailstone's own (assets/client_scene.h) brings its whole view.
        if (horizon_open_below(zone.name) || zone.look) prep.horizon.valid = false;
        // Heightmap tiles can give a valid extent without any plain material for the distant ground.
        // Keep the measurement, but build and cache hills only when the renderer can draw them.
        const LandPick pick = pick_land();
        HorizonField field = pick.ground ? horizon_field(horizon_triangles, prep.horizon) : HorizonField{};
        HorizonMesh land;
        // Its hills worn (render::horizon_terrain): read back from the cache when worn from the same ground before.
        if (field.valid()) {
            const core::profile::Zone timed("land terrain");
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
        decltype(horizon_triangles){}.swap(horizon_triangles); // the rest of the load needs the room
        if (options.land_ready) options.land_ready(prep.horizon_build);
    }

    steps.next("zone tangents");
    // The mesh tangents (assets/mesh_tangents.h): the zone's own geometry's in the world, welded across its meshes; the
    // instanced models' in their own space (zone.vert turns them with the placement).
    // Pack maps resolve during texture decoding below, so an active pack keeps the full path. Otherwise only
    // vertices used by a native normal map need a tangent, even in a zone with millions of other corners.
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
        if (cancelled()) return false;
        const auto& mesh = zone.objects.at(actor);
        auto& model = models.emplace_back();
        const auto far = far_trees.find(actor);
        const bool tree = far != far_trees.end();
        if (tree) {
            model.tree = &far->second;
            plants += placements.size() - 1; // append counts the shared mesh once
        }
        model.static_prop = !tree; // Keep one culling box and distance per tree.
        const float split = tree ? std::max(1500.0f, 26.0f * (far->second.hi.z - far->second.lo.z)) : 0.0f;
        // Use shadow priorities 1 and 2 so the closest cascades retain real branches.
        // Pass the band separately to preserve the original mesh's wind weights.
        const auto start = model_vertices.size();
        append(mesh, glm::mat4(1.0f), placements.front()->vertex_colors, false, tree, nullptr,
               static_cast<std::uint32_t>(models.size()), nullptr, {}, {}, tree ? LodBand{0, split, 1, 3} : LodBand{});
        if (pack_maps || std::any_of(mesh.materials.begin(), mesh.materials.end(),
                                     [](const auto& mat) { return !mat.effect.normal_map.empty(); })) {
            const std::span<const std::uint32_t> lists[] = {mesh.indices};
            set_tangents(std::span(model_vertices).subspan(start), lists);
        }
        if (tree)
            append(far->second.mesh, glm::mat4(1.0f), kNoColors, false, false, nullptr,
                   static_cast<std::uint32_t>(models.size()), nullptr, {}, {}, LodBand{split, 1e6f, 2, 3});
        for (const auto* p : placements) {
            model.instances.push_back(make_instance(p->transform, glm::vec4(1.0f)));
            model.transforms.push_back(p->transform);
        }
        shared_placements += placements.size();
    }
    if (plants) log::info("zone renderer: {} plants sway in the wind", plants);
    if (shared_placements)
        log::info("zone renderer: {} placements share {} models", shared_placements, shared_props.size());

    steps.next("zone instances");
    // The instanced models join the geometry: their meshes' vertices and triangles at the end, their placements in the
    // instance buffer after the identity, each model's together by cell (so that the neighbouring ones in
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
            const float span = model.tree ? 1024.0f : 128.0f;
            for (std::size_t i = 0; i < model.instances.size(); ++i) {
                const glm::mat4& m = model.transforms[i];
                order.push_back({cell_key(static_cast<std::int64_t>(std::floor(m[3].x / span)),
                                          static_cast<std::int64_t>(std::floor(m[3].y / span))),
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
    steps.next("zone textures");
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
            if (!prep.streaming) prep.streaming = std::make_unique<ZoneStreamPlan>();
            auto& stream = *prep.streaming;
            const auto slot = static_cast<std::uint32_t>(prep.images.size());
            const auto coarse = source.drop;
            const auto bytes = source.file_bytes - source.header_bytes;
            full += bytes;
            tails += source.file_bytes - source.offset;
            skipped += source.offset - assets::kMaxDdsHeader;
            stream.order.push_back(stream.entries.size());
            stream.entries.push_back({slot, std::move(source), coarse, coarse * zone_stream::kFadeSteps});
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
    std::unordered_map<std::string, std::uint32_t> layer_slots; // the layers' textures (prep.ground_layers)
    // Each fill's layer textures, beside prep.draws (the sets live in layered_grounds).
    std::vector<const std::set<std::string>*> draw_layer_names;
    for (auto& [key, list] : by_material) {
        if (cancelled()) return false; // (each material may decode its textures)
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
        d.ground_layers = layered_grounds.contains(key);
        MaterialState st = material_state(look);
        d.mode = mode_of(look.eqg_shader);
        const auto& e = look.effect;
        // RegionWater and RegionLavaH both scroll a normal. Keep authored mip chains intact.
        const bool waves = d.mode == kWater && !e.textures.empty() && !e.textures.front().empty();
        if (waves) d.extra_slots[0] = slot_for(look, e.textures.front(), false, TextureUse::Data, false, true);
        if (d.instanced && models[d.instanced - 1].tree && d.lod.near > 0) {
            d.frame_slots.push_back(0); // assigned after all authored textures
        } else {
            for (const auto& name : key.frames) {
                // A missing diffuse is represented by the normal's name. Reuse its actual slot so zone.frag
                // never mistakes a second upload of the wave directions for a separate color texture.
                const auto slot = waves && name == e.textures.front()
                                      ? d.extra_slots[0]
                                      : slot_for(look, name, st.masked_texture, TextureUse::Color, !st.alpha_unused());
                d.frame_slots.push_back(waves && !slot ? d.extra_slots[0] : slot);
            }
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
        if (key.in_ground) {
            // The ground reads its layers itself: no draw, only the texture's slot in the layer table.
            layer_slots[key.frames.front()] = d.frame_slots.front();
            continue;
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
        case kTerrainTile:
            d.extra = e.detail_scale;
            // The sign of the detail layer count selects native terrain sampling (zone.frag).
            if (zone.native_world) d.extra.w = -d.extra.w;
            break;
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
        if ((options.classic_detail || options.classic_relief) && !(zone.from_eqg || zone.native_world) && pack.size() == 0 &&
            key.eqg == assets::EqgShader::None && d.lit && d.pass == Pass::Opaque && d.alpha_ref <= 0 &&
            d.liquid == Liquid::None && (!d.instanced || models[d.instanced - 1].static_prop) && !d.distant &&
            !d.flame && key.frames.size() == 1 && d.frame_slots.front() != 0 && d.maps == 0 &&
            look.detail_layers.empty() && (d.surface & ~zone_surface::kNaturalGround) == 0)
            d.surface |= zone_surface::classic_surface_flags(key.frames.front(), options.classic_detail,
                                                             options.classic_relief);
        if (key.ground && !d.distant && d.lit && d.liquid == Liquid::None && d.alpha_ref <= 0 &&
            d.pass == Pass::Opaque && d.frame_slots.front() != 0) d.surface |= key.ground;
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
        // Leaf sheets with one still texture: without the triangles that hold no leaf, before the welding, the chunks
        // and the shadows' lists see them.
        if (drop_empty_leaves && d.pass == Pass::Opaque && d.alpha_ref > 0.0f && d.mode == kClassic && d.ground < 0 &&
            d.frame_slots.size() == 1 && d.frame_slots.front() != 0 && !d.flame && !d.land_trees && !d.land_splat &&
            d.liquid == Liquid::None && d.slide == glm::vec4(0.0f) &&
            !(d.instanced && models[d.instanced - 1].reach > 0.0f)) {
            drop_empty_leaf_triangles(vertices, list, prep.images[d.frame_slots.front()].image, d.alpha_ref);
            d.index_count = static_cast<std::uint32_t>(list.size());
        }
        if (!d.instanced && (d.surface & (zone_surface::kTimber | zone_surface::kStone)) == zone_surface::kTimber &&
            repair_timber_uvs(vertices, list))
            d.surface |= zone_surface::kTimberUV;
        indices.insert(indices.end(), list.begin(), list.end());
        const std::set<std::string>* layer_names = nullptr;
        if (const auto layered = layered_grounds.find(key); layered != layered_grounds.end())
            layer_names = &layered->second;
        prep.draws.push_back(std::move(d));
        draw_layer_names.push_back(layer_names);
    }
    for (std::size_t i = 1; i < prep.ground_layers.size(); ++i)
        prep.ground_layers[i].slot = layer_slots.at(layer_textures[i]);
    for (std::size_t i = 0; i < prep.draws.size(); ++i)
        if (const std::set<std::string>* names = draw_layer_names[i])
            for (const std::string& name : *names) prep.draws[i].layer_slots.push_back(layer_slots.at(name));
    // No room for a picture means the original must stay visible to the horizon.
    if (!far_trees.empty()) {
        std::size_t pictures = 0;
        std::set<std::uint32_t> missing;
        for (auto& d : prep.draws) {
            if (!d.instanced || d.lod.near == 0) continue;
            auto& model = models[d.instanced - 1];
            if (!model.tree) continue;
            if (prep.images.size() >= max_images) {
                missing.insert(d.instanced);
                continue;
            }
            d.frame_slots.front() = static_cast<std::uint32_t>(prep.images.size());
            keep_image(std::move(model.tree->image), TextureUse::Color);
            ++pictures;
        }
        if (!missing.empty()) {
            std::erase_if(prep.draws, [&](const Draw& d) { return d.lod.near > 0 && missing.contains(d.instanced); });
            for (auto& d : prep.draws)
                if (missing.contains(d.instanced)) d.lod = {};
        }
        log::info("zone renderer: {} tree models with distant views", pictures);
    }
    // Reserve the optional contact grid only after every authored texture has a slot.
    if (classic_ground && prep.images.size() < max_images &&
        std::any_of(prep.draws.begin(), prep.draws.end(), [](const Draw& d) {
            return (d.surface & zone_surface::kClassicGround) != 0;
        })) {
        auto contacts = ground_contacts(zone);
        if (!contacts.mips.empty()) {
            const auto slot = static_cast<std::uint32_t>(prep.images.size());
            for (auto& d : prep.draws) {
                if (!(d.surface & zone_surface::kClassicGround)) continue;
                d.extra_slots[2] = slot;
                d.extra4 = glm::vec4(zone.bounds_min, zone.bounds_max.z - zone.bounds_min.z);
            }
            log::info("classic ground: {} x {} contact grid", contacts.width, contacts.height);
            keep_image(std::move(contacts), TextureUse::Data);
        }
    }
    if (prep.streaming) {
        auto& stream = *prep.streaming;
        stream.limit = limit;
        stream.by_slot.resize(prep.images.size(), SIZE_MAX);
        for (auto i : stream.order) stream.by_slot[stream.entries[i].slot] = i;
        log::info("zone texture streaming: {} slots, {} bytes full, {} bytes initially, {} file bytes skipped",
                  stream.entries.size(), full, tails, skipped);
    }
    steps.next("zone chunks");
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
    if (cancelled()) return false;
    // Each vertex once: Smooth Ground shares corners within a mesh only, so two meshes that meet hold the same ones,
    // and other geometry repeats some too. Sorted alpha draws keep theirs: their chunks are cut by vertex number. The
    // unused copies go in optimize_fetch below.
    const std::size_t source_vertices = vertices.size();
    {
        const auto first = first_equal_vertex(vertices);
        for (const Draw& d : prep.draws)
            if (!zone_sort_alpha(d))
                for (std::uint32_t& i : std::span(indices).subspan(d.first_index, d.index_count)) i = first[i];
        for (GroundList* ground : ground_of)
            for (auto& level : ground->indices)
                for (std::uint32_t& i : level) i = first[i];
    }
    zone_build_mark("vertices welded", prep.started);
    if (cancelled()) return false;
    // What cutting a draw makes, joined in the draws' order below.
    struct DrawCut {
        std::vector<Chunk> chunks;
        std::vector<std::int64_t> cells; // an opaque draw's chunks' cells
        std::vector<IndexRange> cache_ranges;
        std::size_t triangles = 0;
    };
    // The coarser levels' indices follow the draws', a draw's levels together from level_first[draw] on: each draw's
    // count is known before it is cut, so the threads write to places of their own.
    std::vector<std::size_t> level_first(prep.draws.size());
    {
        std::size_t end = indices.size();
        for (std::size_t di = 0; di < prep.draws.size(); ++di) {
            const Draw& d = prep.draws[di];
            level_first[di] = end;
            if (d.instanced || d.ground < 0) continue;
            const GroundList& ground = *ground_of[static_cast<std::size_t>(d.ground)];
            const std::size_t triangles = d.index_count / 3;
            const std::size_t other = triangles - std::min(triangles, ground.cells.size());
            for (const auto& level : ground.level_cells) end += (level.size() + other) * 3;
        }
        // Room for the shadow casters' copies too (merge_cell_chunks below), mostly fewer than these: without it the
        // whole list is copied again for each of the two, and stands in memory twice.
        indices.reserve(end * 2);
        indices.resize(end);
    }
    // Reads the vertices and the ground's lists; writes `d`, its range of `indices`, its levels' and `cut` alone.
    const auto cut_draw = [&](std::uint32_t di, DrawCut& cut) {
        Draw& d = prep.draws[di];
        const std::uint32_t count = d.index_count / 3;
        if (d.instanced) {
            if (d.pass == Pass::Opaque) cut.cache_ranges.push_back({d.first_index, d.index_count});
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
                cut.triangles += count;
                d.box_min = i == 0 ? c.box_min : glm::min(d.box_min, c.box_min);
                d.box_max = i == 0 ? c.box_max : glm::max(d.box_max, c.box_max);
                if (model.tree || model.land_trees) {
                    // Carry the root as well as the wind-expanded box for the distance test.
                    const auto low = glm::min(c.box_min, glm::vec3(m[3]));
                    const auto high = glm::max(c.box_max, glm::vec3(m[3]));
                    const auto end = static_cast<std::uint32_t>(i + 1);
                    if (d.groves.empty() ||
                        glm::any(glm::greaterThan(glm::max(d.groves.back().high, high) -
                                                  glm::min(d.groves.back().low, low), glm::vec3(1280.0f)))) {
                        d.groves.push_back({low, high, end});
                    } else {
                        auto& group = d.groves.back();
                        group.low = glm::min(group.low, low);
                        group.high = glm::max(group.high, high);
                        group.end = end;
                    }
                }
                // Instances are contiguous in spatial order. Coalesce only static props, which have neither
                // per-instance LOD selection nor moving bounds, and keep their combined box within a cell's span.
                if (model.static_prop && i != 0) {
                    auto& last = cut.chunks.back();
                    const auto low = glm::min(last.box_min, c.box_min), high = glm::max(last.box_max, c.box_max);
                    if (glm::all(glm::lessThanEqual(high - low, glm::vec3(kChunk)))) {
                        last.box_min = low;
                        last.box_max = high;
                        ++last.instance_count;
                        continue;
                    }
                }
                cut.chunks.push_back(c);
                cut.cells.push_back(0);
            }
            return;
        }
        cut.triangles += count;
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
                const float cell = d.distant ? kZoneDistantChunk : kChunk;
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
        const bool separate = zone_sort_alpha(d);
        std::uint32_t next_base = 0;
        for (std::uint32_t t = 0; t < count; ++t) {
            const std::uint32_t* idx = &indices[d.first_index + t * 3];
            glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
            bool sways = false, travels = false;
            for (int k = 0; k < 3; ++k) {
                const ZoneGpuVertex& v = vertices[idx[k]];
                float r = sway_reach(v.sway());
                sways |= r > 0.0f;
                // Bound the full excursion in zone.vert, including the opposite tip of a turning sail.
                if (d.land_splat && v.light_or_sway.w == -2.0f) r = 186.0f;
                if (d.land_splat && v.light_or_sway.w == -3.0f) r = 74.0f;
                travels |= d.land_splat && (v.light_or_sway.w == -2.0f || v.light_or_sway.w == -3.0f);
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
                const Chunk& c = cut.chunks.back();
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
                cut.chunks.push_back(c);
                cut.cells.push_back(sorted ? keys[t] : 0);
            }
            Chunk& c = cut.chunks.back();
            c.index_count += 3;
            c.sways |= sways;
            c.scenery |= travels;
            c.box_min = glm::min(c.box_min, lo);
            c.box_max = glm::max(c.box_max, hi);
            if (d.mode == kWldDetail) c.detail = join_detail(c.detail, detail);
        }
        // The coarser levels' indices follow, a level at a time in the blocks' order, so neighbouring blocks at one
        // level still join into one call. A block a level says nothing of keeps level 0's.
        std::size_t level_end = level_first[di];
        for (std::size_t l = 0; ground && l < level_indices.size(); ++l) {
            std::vector<std::uint32_t> at(level_keys[l].size());
            for (std::uint32_t t = 0; t < at.size(); ++t) at[t] = t;
            std::stable_sort(at.begin(), at.end(),
                             [&](std::uint32_t a, std::uint32_t b) { return level_keys[l][a] < level_keys[l][b]; });
            std::unordered_map<std::int64_t, IndexRange> ranges;
            for (const std::uint32_t t : at) {
                IndexRange& range = ranges[level_keys[l][t]];
                if (range.count == 0) range.first = static_cast<std::uint32_t>(level_end);
                for (int k = 0; k < 3; ++k) indices[level_end++] = level_indices[l][t * 3 + static_cast<std::size_t>(k)];
                range.count += 3;
            }
            for (std::size_t i = 0; i < cut.chunks.size(); ++i) {
                Chunk& c = cut.chunks[i];
                const auto block = cell_numbers.find(cut.cells[i]);
                if (block == cell_numbers.end()) continue;
                c.cell = block->second;
                const auto found = ranges.find(cut.cells[i]);
                c.coarse[l] = found != ranges.end() ? found->second : IndexRange{c.first_index, c.index_count};
                for (std::uint32_t k = 0; k < c.coarse[l].count; ++k) {
                    const glm::vec3& p = vertices[indices[c.coarse[l].first + k]].position;
                    c.box_min = glm::min(c.box_min, p);
                    c.box_max = glm::max(c.box_max, p);
                }
                // A block the level says nothing of points at level 0's range, which the chunk's own entry orders.
                if (found != ranges.end()) cut.cache_ranges.push_back(found->second);
            }
        }
        for (std::size_t i = 0; i < cut.chunks.size(); ++i) {
            const Chunk& c = cut.chunks[i];
            if (sorted) cut.cache_ranges.push_back({c.first_index, c.index_count});
            d.box_min = i == 0 ? c.box_min : glm::min(d.box_min, c.box_min);
            d.box_max = i == 0 ? c.box_max : glm::max(d.box_max, c.box_max);
        }
    };
    // The opaque index ranges whose triangles are reordered for the vertex cache, once the chunks are cut. No two
    // overlap.
    std::vector<IndexRange> cache_ranges;
    {
        std::vector<DrawCut> cuts(prep.draws.size());
        // The largest first, so that no thread is left with one at the end.
        std::vector<std::uint32_t> order(prep.draws.size());
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
            return prep.draws[a].index_count > prep.draws[b].index_count;
        });
        core::WorkerPool pool(zone_build_threads(options) - 1);
        pool.parallel_for(order.size(), 1, [&](std::size_t begin, std::size_t end) {
            for (std::size_t i = begin; i < end; ++i) cut_draw(order[i], cuts[order[i]]);
        });
        for (std::size_t di = 0; di < cuts.size(); ++di) {
            Draw& d = prep.draws[di];
            const DrawCut& cut = cuts[di];
            d.first_chunk = static_cast<std::uint32_t>(prep.chunks.size());
            d.chunk_count = static_cast<std::uint32_t>(cut.chunks.size());
            prep.chunks.insert(prep.chunks.end(), cut.chunks.begin(), cut.chunks.end());
            chunk_cells.insert(chunk_cells.end(), cut.cells.begin(), cut.cells.end());
            cache_ranges.insert(cache_ranges.end(), cut.cache_ranges.begin(), cut.cache_ranges.end());
            prep.triangles += cut.triangles;
        }
    }
    zone_build_mark("chunks cut", prep.started);
    optimize_opaque_ranges(indices, cache_ranges, vertices.size()); // before the casters copy them
    zone_build_mark("vertex cache ordered", prep.started);
    // The solid casters in one chunk a cell, for the shadow passes (render/shadow_chunks.h): the draws every shadow
    // pass but the water map draws with no texture (draw_shadow's cover map criterion), their indices copied to the
    // end of the buffer.
    {
        std::vector<CellChunk> solid;
        for (const Draw& d : prep.draws) {
            if (!zone_casts_untextured(d)) continue;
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
                if (!zone_casts_untextured(d)) continue;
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
        log::info("zone renderer: {} textures replaced from {}", replaced, path_utf8(assets::texture_overrides().folder()));

    if (!prep.ground_cells.empty()) log::debug("smoothed ground levels: {} blocks", prep.ground_cells.size());

    steps.next("light grid");
    build_zone_light_grid(prep, zone, options.light_shadow_keys, refine_above);
    steps.next("zone vertices");
    // Remap once, including the copied indices of the merged shadow casters.
    if (cancelled()) return false;
    ZoneVertexOrder(vertices.size()).optimize_fetch(vertices, indices);
    log::info("zone vertices: {} stored once as {}", source_vertices, vertices.size());
    prep.indices = std::move(indices);
    if (prep.absent || prep.undecodable || prep.out_of_slots)
        log::info("zone textures: {} absent, {} decode failures, {} out of slots",
                  prep.absent, prep.undecodable, prep.out_of_slots);
    zone_build_mark("prepared", prep.started);
    return true;
}

void build_zone_light_grid(ZoneBuild& prep, const assets::Zone& zone, bool shadow_keys, std::uint32_t refine_above) {
    // The light grid: a header (origin, 1 / cell; width, height, light count) and the lights, then the cells and
    // their light numbers. Each buffer holds at least one element, for a zone without lights.
    auto& grid = prep.particle_lamps.grid;
    grid = build_light_grid(zone.lights, 64.0f, kMaxLightsPerCell, true, refine_above);
    prep.particle_lamps.lights = zone.lights;
    // Their colours at the next set_strength, even at the strength they had: a rebuild for changed lights
    // (PortableZone::refresh_lights) keeps the old grid's, which would light by the old list.
    prep.particle_lamps.linear.clear();
    prep.particle_lamps.strength = 0.0f;
    prep.lamp_keys = shadow_keys ? point_shadow_keys(zone.lights) : std::vector<float>(zone.lights.size(), 0.0f);
    prep.lights = light_grid_lights(grid, zone.lights, prep.lamp_keys);
    pad_light_grid(grid);
    if (grid.width) log::info("zone renderer: {} lights in a {}x{} grid of {:.0f}-unit cells", zone.lights.size(),
                              grid.width, grid.height, grid.cell);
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
