#pragma once

// What the zone draws in a frame, apart from any graphics API: which of a build's draws (render/zone_build.h) a phase
// takes and in what order, the runs of their chunks in view (neighbouring chunks joined into one draw call), the
// levels of detail shown, the blended classic draws' chunks back to front, and each draw's flags and push block
// (zone.vert / zone.frag's). The Vulkan renderer (ZoneRenderer::draw and its shadow, depth and reflection passes)
// records from it; the draw-list modules' zone is to be planned by it too.

#include <cstddef>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/lod_bands.h"
#include "render/scene_lighting.h"
#include "render/shadows.h"
#include "render/zone_build.h"
#include "render/zone_surface.h"

namespace hailstone::render {

// Which of the zone's draws a draw() call makes. The modern lighting splits the scene around the copies of the opaque
// scene (VkContext::begin_translucent): Opaque before them (without the water), Translucent after (the water first,
// reading the copies, then the blended and additive draws). All draws everything in one go, the water without them.
// In the classic lighting ClassicSolid draws the Opaque pass's parts, ClassicRest the rest: the background is drawn
// between them where it shows, under the details that blend over it.
enum class ZonePhase : std::uint8_t { All, Opaque, Translucent, ClassicSolid, ClassicRest };

// zone.frag's flags (ZonePush::tex2.z) that the frame sets; the build's surface bits are render/zone_surface.h's.
namespace zone_flags {
inline constexpr std::uint32_t kUnlit = 1; // texture only (full-bright view, or COLOROP SELECTARG1)
inline constexpr std::uint32_t kNoFog = 2;
inline constexpr std::uint32_t kMultiPass = 4;     // add the point lights
inline constexpr std::uint32_t kWaterSurface = 8;  // a water surface (the modern lighting's water)
inline constexpr std::uint32_t kLavaSurface = 16;  // a lava surface
inline constexpr std::uint32_t kWaterCopies = 32;  // the copies of the opaque scene are readable
inline constexpr std::uint32_t kLodFading = 4096;  // a level of detail: extra3 its band (coverage.glsl lod_fade_samples)
// The current zone's land splatted with rock (slot 1) and sand (slot 2) by uv2 (render::HorizonMesh::splat).
inline constexpr std::uint32_t kLandSplat = 2097152;
// The ground that reads its detail layers itself (render/ground_layers.h).
inline constexpr std::uint32_t kGroundLayers = 16777216;
// The depth pre-pass's flags: none of the shading's (zone_push adds kLodFading, which decides discards, to both).
inline constexpr std::uint32_t kDepthOnlyFlags = 0;
} // namespace zone_flags

// The push block of zone.vert / zone.frag.
struct ZonePush {
    glm::uvec4 tex;   // texture slots 0..3
    glm::uvec4 tex2;  // slot 4, mode, flags, a texture pack's maps
    glm::vec4 params; // alpha_ref, opacity, coverage scale, the height map's slot (relief)
    glm::vec4 slide;
    glm::vec4 extra;
    glm::vec4 extra2;
    glm::vec4 extra3;
    glm::vec4 extra4; // water: the reflection colour (rgb) and amount
};
static_assert(sizeof(ZonePush) == 128);

// The flags draw `d` takes (`unlit_view`: VertexLighting::None, the full-bright view; `copies`: kWaterCopies where
// the water reads the copies).
std::uint32_t zone_draw_flags(const ZoneDraw& d, bool unlit_view, std::uint32_t copies);
// Draw `d`'s push block at scene time `time_ms` (its animated texture's frame), its level of detail's band scaled by
// `lod_scale`, its height map only with `relief`.
ZonePush zone_push(const ZoneDraw& d, std::uint32_t flags, std::uint64_t time_ms, float lod_scale, bool relief);

// What zone.frag's plain build leaves out (its kRareSurface): a water, lava or land surface, the EQG materials' maps
// and highlights, the classic relief.
inline constexpr std::uint32_t kRareSurface =
    zone_flags::kUnlit | zone_flags::kWaterSurface | zone_flags::kLavaSurface | zone_flags::kWaterCopies |
    zone_surface::kNormalMap | zone_surface::kSpecular | zone_surface::kReflective | zone_surface::kPackedNormal |
    zone_surface::kGlow | zone_surface::kAdditiveGlow | zone_surface::kMplCoverage | zone_flags::kLandSplat |
    zone_surface::kClassicRelief;
// Whether a draw with these push constants is one the plain build shades as the full one does (zone.frag
// kPlainSurface), in the modern lighting without weather.
inline bool zone_plain_surface(const ZonePush& pc) {
    return pc.tex2.y == 0 && (pc.tex2.z & kRareSurface) == 0 && pc.tex2.w == 0 && pc.params.w < 0.5f;
}

// The modern lighting's water: drawn blended, after the opaque scene.
inline bool zone_modern_water(const ZoneDraw& d, bool modern) { return modern && d.liquid == ZoneLiquid::Water; }
// Drawn in the translucent phase: the blended and additive draws but the ground's detail passes, and the water.
inline bool zone_late(const ZoneDraw& d, bool modern) {
    return (d.pass != ZonePass::Opaque && !zone_blended_ground(d)) || zone_modern_water(d, modern);
}
// The flag of the ground that shows its layers itself, for the colour pass.
inline std::uint32_t zone_ground_layers(const ZoneDraw& d) { return d.ground_layers ? zone_flags::kGroundLayers : 0u; }
// The pipeline's pass for `d`: its own, the modern water's blended.
inline ZonePass zone_pipeline_pass(const ZoneDraw& d, bool modern) {
    return zone_modern_water(d, modern) ? ZonePass::Blended : d.pass;
}
// The draws `phase` takes, in drawing order, into `out` (cleared): the build's order, the water first in the modern
// translucent phase (`water`: the water draws, in the build's order), the flames left out with `hide_flames`.
void zone_phase_order(std::span<const ZoneDraw> draws, std::span<const ZoneDraw* const> water, ZonePhase phase,
                      bool modern, bool hide_flames, std::vector<const ZoneDraw*>& out);

// One draw call: indices [first_index, first_index + index_count) of instances [instance, instance + instance_count).
struct ZoneRun {
    std::uint32_t first_index = 0, index_count = 0, instance = 0, instance_count = 1;
    std::size_t triangles() const { return std::size_t{index_count / 3} * instance_count; }
};
// Whether `c` (a chunk, or the run of one) continues `run`: the zone's own geometry end to end in the index buffer, or an instanced model's
// next placement. Grows the run.
template <class Next>
bool zone_extends_run(const Next& c, ZoneRun& run) {
    if (c.instance == 0 && run.instance == 0 && c.first_index == run.first_index + run.index_count) {
        run.index_count += c.index_count;
        return true;
    }
    if (c.instance != 0 && c.instance == run.instance + run.instance_count && c.first_index == run.first_index &&
        c.index_count == run.index_count) {
        run.instance_count += c.instance_count;
        return true;
    }
    return false;
}

// The levels of detail by where the camera stands: a banded draw's chunks are an instanced model's placements, each
// at the distance to where it stands (zone.vert fades it by the same, v_flat.x), so every level of a tree
// changes together.
struct ZoneLod {
    std::span<const glm::vec3> origins; // each instance's translation (ZoneGpuInstance's)
    glm::vec3 eye{0.0f};
    float scale = 1.0f; // the tree detail setting
    // The level each ground block is drawn at (ZoneChunk::cell; render/ground_levels.h); empty: level 0 everywhere.
    std::span<const std::uint8_t> ground_levels{};
    std::uint8_t ground_level(const ZoneChunk& c) const {
        return c.cell < ground_levels.size() ? ground_levels[c.cell] : std::uint8_t{0};
    }
    bool shows(const ZoneDraw& d, const ZoneChunk& c, LodPick pick = {}) const {
        if (!d.lod.banded()) return true;
        const glm::vec3 at = c.instance < origins.size() ? origins[c.instance] : (c.box_min + c.box_max) * 0.5f;
        return lod_shows(d.lod, glm::distance(at, eye), pick, scale);
    }
};
// Each instance's translation, for ZoneLod::origins.
std::vector<glm::vec3> zone_instance_origins(std::span<const ZoneGpuInstance> instances);

// Draw `d`'s chunks that `keep` passes and the level `pick` shows, in index order, to `each(chunk, its own run)`: the
// one test zone_draw_runs and zone_band_runs are made of, whose rules are zone_draw_runs'.
template <class Keep, class Each>
void zone_shown_chunks(const ZoneDraw& d, std::span<const ZoneChunk> chunks, const ZoneLod& lod, LodPick pick,
                       Keep&& keep, Each&& each) {
    ZoneChunk whole;
    whole.box_min = d.box_min;
    whole.box_max = d.box_max;
    if (d.chunk_count == 0 || !keep(whole)) return;
    const auto range_of_chunks = [&](std::uint32_t begin, std::uint32_t end) {
        for (std::uint32_t i = begin; i < end; ++i) {
            const ZoneChunk& c = chunks[i];
            if (!lod.shows(d, c, pick) || !keep(c)) continue;
            IndexRange range{c.first_index, c.index_count};
            if (const std::uint8_t level = lod.ground_level(c); level > 0) range = c.coarse[level - 1];
            each(c, ZoneRun{range.first, range.count, c.instance, c.instance_count});
        }
    };
    if (d.groves.empty()) return range_of_chunks(d.first_chunk, d.first_chunk + d.chunk_count);
    // Exact shadow picks ignore distance. All other passes can reject an entire
    // stand beyond the outer edge of the fade before walking its placements.
    const float reach = d.lod.far * lod.scale * (1.0f + kLodFade);
    std::uint32_t begin = d.first_chunk;
    for (const auto& group : d.groves) {
        const auto end = d.first_chunk + group.end;
        whole.box_min = group.low;
        whole.box_max = group.high;
        if (keep(whole) && (pick.exact || !d.lod.banded() ||
                            glm::distance(lod.eye, glm::clamp(lod.eye, group.low, group.high)) <= reach))
            range_of_chunks(begin, end);
        begin = end;
    }
}

// Draw `d`'s runs of the chunks that `keep` (a predicate on a ZoneChunk) passes and the level `pick` shows, in index
// order, to `emit(const ZoneRun&)`. The draw's own box first: a draw wholly out of view tests no chunk. Skipping
// chunks keeps the order of the rest, which the blended draws need. `keep` is given the chunk in `chunks` itself (a
// caller may take its number from its address), or the draw's box with no indices. A ground block at a coarser level
// (ZoneLod::ground_levels) draws that level's indices.
template <class Keep, class Emit>
void zone_draw_runs(const ZoneDraw& d, std::span<const ZoneChunk> chunks, const ZoneLod& lod, LodPick pick,
                    Keep&& keep, Emit&& emit) {
    ZoneRun run;
    run.index_count = 0;
    zone_shown_chunks(d, chunks, lod, pick, keep, [&](const ZoneChunk&, const ZoneRun& next) {
        if (run.index_count > 0 && zone_extends_run(next, run)) return;
        if (run.index_count > 0) emit(run);
        run = next;
    });
    if (run.index_count > 0) emit(run);
}

// The cut-outs' runs sorted by how far their chunks are from the camera, the nearest band first: a leaf behind one that
// is drawn already fails the depth test before its texture is read. By bands and not by the exact distance, so that
// most neighbouring placements still go in one draw call.
inline constexpr std::array<float, 3> kCutoutBands{100.0f, 300.0f, 800.0f}; // where a band ends; the last has no end
struct ZoneBandRun {
    const ZoneDraw* draw = nullptr;
    ZoneRun run;
};
using ZoneBandRuns = std::array<std::vector<ZoneBandRun>, kCutoutBands.size() + 1>;
// The band of a chunk, by the point of its box nearest to `eye`.
inline std::size_t zone_cutout_band(const ZoneChunk& c, const glm::vec3& eye) {
    const float distance = glm::distance(glm::clamp(eye, c.box_min, c.box_max), eye);
    std::size_t band = 0;
    while (band < kCutoutBands.size() && distance >= kCutoutBands[band]) ++band;
    return band;
}
// Adds `d`'s runs as zone_draw_runs finds them, cut at the bands, to `out`.
template <class Keep>
void zone_band_runs(const ZoneDraw& d, std::span<const ZoneChunk> chunks, const ZoneLod& lod, LodPick pick,
                    const glm::vec3& eye, Keep&& keep, ZoneBandRuns& out) {
    zone_shown_chunks(d, chunks, lod, pick, keep, [&](const ZoneChunk& c, const ZoneRun& next) {
        auto& band = out[zone_cutout_band(c, eye)];
        if (!band.empty() && band.back().draw == &d && zone_extends_run(next, band.back().run)) return;
        band.push_back({&d, next});
    });
}

// A blended chunk in view and its depth, for drawing back to front.
struct ZoneAlphaChunk {
    std::uint32_t index; // in the chunks
    float depth;         // farther first: the smaller (zone_alpha_chunks)
};
// Draw `d`'s chunks in `frustum` that the scene's level shows, with their centres' depth in `view_proj` (reversed or
// conventional), added to `out`. A box spanning the eye goes at the near end, as with the world's objects.
void zone_alpha_chunks(const ZoneDraw& d, std::span<const ZoneChunk> chunks, const Frustum& frustum,
                       const glm::mat4& view_proj, bool reversed_depth, const ZoneLod& lod,
                       std::vector<ZoneAlphaChunk>& out);
// Farthest first; a tie keeps the build's order.
void zone_sort_alpha_chunks(std::vector<ZoneAlphaChunk>& chunks);

// A phase's drawing in order (ZoneRenderer::draw's): `order` (zone_phase_order's), each draw by `ordinary(d)` but the
// blended classic draws (zone_sort_alpha) before the first additive one, whose chunks in view go back to front as
// `alpha(d, run)`, neighbours in that order joined into a run; then the rest by `ordinary`. `alpha_scratch` is reused.
template <class Ordinary, class Alpha>
void zone_phase_walk(std::span<const ZoneDraw* const> order, std::span<const ZoneDraw> draws,
                     std::span<const ZoneChunk> chunks, const Frustum& frustum, const glm::mat4& view_proj,
                     bool reversed_depth, bool modern, const ZoneLod& lod, std::vector<ZoneAlphaChunk>& alpha_scratch,
                     Ordinary&& ordinary, Alpha&& alpha) {
    alpha_scratch.clear();
    auto it = order.begin();
    for (; it != order.end() && ((*it)->pass != ZonePass::Additive || zone_modern_water(**it, modern)); ++it) {
        const ZoneDraw& d = **it;
        if (!zone_sort_alpha(d)) {
            ordinary(d);
            continue;
        }
        zone_alpha_chunks(d, chunks, frustum, view_proj, reversed_depth, lod, alpha_scratch);
    }
    zone_sort_alpha_chunks(alpha_scratch);
    for (std::size_t i = 0; i < alpha_scratch.size();) {
        const ZoneChunk& c = chunks[alpha_scratch[i++].index];
        ZoneRun run{c.first_index, c.index_count, c.instance, c.instance_count};
        while (i < alpha_scratch.size()) {
            const ZoneChunk& next = chunks[alpha_scratch[i].index];
            if (next.draw != c.draw || !zone_extends_run(next, run)) break;
            ++i;
        }
        alpha(draws[c.draw], run);
    }
    for (; it != order.end(); ++it) ordinary(**it);
}

// The depth pre-pass (ZoneRenderer::draw_depth, SceneOptions::depth_prepass), in the modern lighting: the opaque and
// alpha-tested draws (zone_in_depth_prepass) into the scene's depth, then their colour tested equal, writing none.
// Whether zone_depth.frag would keep every pixel of a draw: no alpha test (a NaN reference tests nothing), no fading
// level of detail, and no isometric cut this frame (`cut`). The pre-pass draws such a draw with no pixel shader, and
// all of them first, so more of the cut-outs behind them fail the depth test before they are shaded.
inline bool zone_depth_is_solid(float alpha_ref, bool banded, bool cut) { return !(alpha_ref > 0.0f) && !banded && !cut; }
// Whether the pre-pass's round of solid (or other) draws draws `d`: not a flame the fire renderer draws
// (`hide_flames`), and only what the colour pass draws, which tests equal (`show_distant`: the land round the zone).
inline bool zone_in_prepass_round(const ZoneDraw& d, bool solid, bool cut, bool hide_flames, bool show_distant) {
    if (d.flame && hide_flames) return false;
    if (!zone_in_depth_prepass(d) || zone_depth_is_solid(d.alpha_ref, d.lod.banded(), cut) != solid) return false;
    return show_distant || !(d.distant || d.land_trees);
}
// Whether the opaque phase's colour may come after the opaque objects and characters: over the pre-pass it tests
// equal and writes no depth, so what covers the zone fails the test and is not shaded. Not where the details blend
// over the background (zone_blends_background): they write no depth, and an object behind one would gain its blend.
inline bool zone_colour_after_opaque(bool prepass, bool blends_background) { return prepass && !blends_background; }
// Whether the pre-pass is left to the cut-outs: their depth, the solid ground writing its own, then the cut-outs' colour
// tested equal. A GPU with tile memory finds the nearest solid surface without help (`tile_part`:
// DeviceCaps::tile_memory, tile_part::kCutoutPrepass), so a pre-pass of the ground only draws it twice. The cut-outs'
// depth comes first: a pixel shader that discards has the GPU shade what waits under it, seen in the end or not.
// With one sample the whole pre-pass stays: the GPU culling and the clouds' mask read its depth.
inline bool zone_cutout_prepass(bool prepass, bool tile_part, std::uint32_t samples) {
    return prepass && tile_part && samples > 1;
}

// The shadow passes (ZoneRenderer::draw_shadow): layer `layer` is a sun cascade (below kShadowCascades), the cover
// map (kCoverLayer) or the water map (kWaterLayer). The untextured casters (ZoneBuild::solid) go into every layer but
// the water map; then, with their textures, the draws zone_shadow_draw passes, at the level zone_shadow_lod picks.
inline bool zone_shadow_solid(std::uint32_t layer) { return layer != kWaterLayer; }
inline bool zone_shadow_draw(const ZoneDraw& d, std::uint32_t layer) {
    if (d.distant || d.land_trees) return false; // far past the shadows' reach and the maps' square
    if (layer == kWaterLayer) return d.liquid == ZoneLiquid::Water; // the water surfaces alone
    if (!zone_casts_shadow(d) || zone_casts_untextured(d)) return false; // the latter in solid
    // The cover map keeps to solid things: leaves and grass are crossed cards, which from above would shelter thin
    // lines of ground. Instanced props and replacements have their own transforms outside solid.
    return layer != kCoverLayer || zone_casts_instanced_cover(d);
}
inline LodPick zone_shadow_lod(std::uint32_t layer) {
    static_assert(kShadowLodLevel.size() == kShadowCascades);
    const std::uint8_t min_level = layer < kShadowCascades ? kShadowLodLevel[layer] : std::uint8_t{0};
    return LodPick{min_level, layer == kCoverLayer};
}
// A shadow draw's push block: the layer, and a textured draw's texture at `texture_ms` and its alpha test (`d` null:
// the untextured casters).
ZonePush zone_shadow_push(const ZoneDraw* d, std::uint32_t layer, std::uint64_t texture_ms);

// A zone light's shadow cube (render/point_shadows.h; ZoneRenderer::draw_point_shadow, the draw-list modules' cubes):
// its casters within `radius` of `light`, found once for its six faces, in drawing order: the untextured casters
// (ZoneBuild::solid) a chunk at a time, then the alpha-tested draws that cast the sun's shadow, each at
// kPointShadowLod (the same wherever the eye is). For a cached cube (`cached`) an animated object's chunks go into
// `moving`, drawn into the live copy at the scene's pose instead, and the animated cutouts it has to follow into
// `cutouts`; otherwise everything goes into `chunks`.
struct ZonePointReach {
    std::vector<PointShadowChunk> chunks;
    std::vector<PointShadowChunk> moving;
    std::vector<ShadowCutout> cutouts;
};
void zone_point_reach(const ZoneDraw& solid, std::span<const ZoneDraw> draws, std::span<const ZoneChunk> chunks,
                      const glm::vec3& light, float radius, ZonePointReach& out, bool cached);
// The draw the untextured casters' chunks name (ZoneChunk::draw).
inline constexpr std::uint32_t kZoneSolidDraw = 0xffffffffu;
// Face `face`'s runs of `reach` (zone_point_reach's chunks, or its moving ones) to `emit(std::uint32_t draw, const
// ZoneRun&)`: the chunks on the face's side of the light, neighbouring ones of one draw joined into one call; `draw`
// kZoneSolidDraw for the untextured casters. With `touched`, each chunk adds its box there.
template <class Emit>
void zone_point_face_runs(std::span<const PointShadowChunk> reach, std::span<const ZoneChunk> chunks,
                          const glm::vec3& light, std::uint32_t face, Emit&& emit,
                          PointShadowTouched* touched = nullptr) {
    std::uint32_t draw = 0;
    ZoneRun run;
    run.index_count = 0;
    for (const PointShadowChunk& entry : reach) {
        if ((entry.faces & (1u << face)) == 0) continue;
        const ZoneChunk& c = chunks[entry.chunk];
        if (touched) touched->add(face, c.box_min - light, c.box_max - light);
        if (run.index_count > 0 && c.draw == draw && zone_extends_run(c, run)) continue;
        if (run.index_count > 0) emit(draw, run);
        draw = c.draw;
        run = ZoneRun{c.first_index, c.index_count, c.instance, c.instance_count};
    }
    if (run.index_count > 0) emit(draw, run);
}
// A shadow cube face's push block (zone_point_shadow.vert / .frag): the face, the light and its radius,
// kPointShadowFaceScale and kPointShadowNear, and a textured draw's texture at `texture_ms` with its alpha test (`d`
// null: the untextured casters). `layer`: the layer drawn to where one rendering holds several faces
// (VkContext::begin_point_shadow_layers).
ZonePush zone_point_shadow_push(const ZoneDraw* d, std::uint32_t face, const glm::vec3& light, float radius,
                                std::uint64_t texture_ms, std::uint32_t layer = 0);

// The lamp light the zone's light pass would move in a frame (render/zone_light_pass.h zone_light_work): the zone's
// lamps (`lamps`, the grid's) and the dynamic lights the shaders loop over (`lighting`'s first params.z) that reach
// into `view_proj`'s frustum, each by the share of the screen its sphere can cover (sphere_screen_share).
float zone_light_in_view(const glm::mat4& view_proj, std::span<const assets::PointLight> lamps,
                         const SceneLighting& lighting);
// Whether a draw over the pre-pass is in the light pass, and so reads its light in its colour pass (as
// ZoneRenderer::in_light_pass, for a draw the pre-pass drew this frame): lit, and not in the full-bright view.
inline bool zone_in_light_pass(const ZoneDraw& d, bool unlit) {
    return zone_in_depth_prepass(d) && d.lit && !unlit;
}

// The sun casters' chunks that move (an animated object's, bounds spanning its poses) or sway in the wind: a kept
// cascade whose view holds one is busy (docs/graphics.md "Culling: kept sun cascades").
struct ZoneMovingCasters {
    std::vector<Box> moving, swaying;
    // Whether one in `view` moves this frame: the swaying ones only with wind (`wind`.z above 0; zone_shadow.vert moves
    // them only then, lighting.glsl wind_offset).
    bool in(const Frustum& view, const glm::vec4& wind) const;
    // What moves in `view` for the sun cascades kept between frames (render/shadows.h): Busy with a moving one in it,
    // Sway with only swaying ones moving, else None (both renderers').
    ShadowMotion motion(const Frustum& view, const glm::vec4& wind) const;
};
// Those of `solid` (ZoneBuild::solid) and of the textured casters among `draws`.
ZoneMovingCasters zone_moving_casters(const ZoneDraw& solid, std::span<const ZoneDraw> draws,
                                      std::span<const ZoneChunk> chunks);

// The water's reflection (ZoneRenderer::prepare_reflection): the height of the water that shows most, its flat chunks
// below the eye in `view_proj`'s frustum weighed by their area over their squared distance; false where none shows.
bool zone_mirror_height(std::span<const ZoneDraw* const> water, std::span<const ZoneChunk> chunks,
                        const glm::mat4& view_proj, const glm::vec3& eye, bool show_distant, float& height);
// The draws the reflection takes: the plain opaque classic ones with one texture, not moving, no flames.
inline bool zone_mirror_draw(const ZoneDraw& d, bool show_distant) {
    return d.pass == ZonePass::Opaque && d.mode == zone_mode::kClassic && d.liquid == ZoneLiquid::None && !d.moving &&
           !d.flame && !(d.alpha_ref > 0) && d.frame_slots.size() == 1 && !d.land_trees &&
           !(d.distant && !show_distant);
}
// A chunk the reflection over water at `height` shows (in the reflected view's frustum).
inline bool zone_mirror_chunk(const ZoneChunk& c, float height, const Frustum& reflected) {
    return c.box_max.z >= height && box_in_frustum(reflected, {c.box_min, c.box_max});
}

// The animated objects' motion rows (shaders/zone_motion.glsl), each entry a 3 x 4 matrix's rows: motion k (from 1)
// now at entry 2k and a frame ago at 2k + 1, motion 0 the identity at 0 and 1. zone_motion_rows writes them at the
// animation clock `ms` into `out` ((motions + 1) x 2 entries); `previous` holds the rows last written, the frame ago
// where `continuous` (the zone drawn the frame before), else this frame's (no motion). `poses`: scratch, per animation.
using ZoneMotionRow = std::array<glm::vec4, 3>;
inline constexpr ZoneMotionRow kZoneMotionIdentity{glm::vec4(1, 0, 0, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 1, 0)};
void zone_motion_rows(std::span<const ZoneMotion> motions, std::span<const assets::ObjectAnimation> animations,
                      std::uint64_t ms, bool continuous, std::vector<std::vector<glm::mat4>>& poses,
                      std::vector<ZoneMotionRow>& previous, std::span<ZoneMotionRow> out);

} // namespace hailstone::render
