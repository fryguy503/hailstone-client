#pragma once

// Smoothed ground (docs/graphics.md, "Smoothed ground"): a classic zone's ground drawn with smooth normals and
// curved, subdivided triangles instead of the file's flat facets. Not the original's; the look only. Zone::terrain
// stays as loaded and keeps collision, the regions, the liquids' classification and everything the server's geometry
// must agree with; the refined copy goes into Zone::draw_terrain, which the zone renderer and the zone flora use.
//
// - Ground: the solid, opaque triangles of the classic (WLD) terrain meshes. Not the cut-outs, the translucent or
//   invisible surfaces, the passable ones (water), nor EQG meshes (their own art is already detailed).
// - Normals: the ground's corners are welded by position across meshes and materials, and each corner takes the
//   angle-weighted average of the faces round it within `crease_degrees` of its own face: hills turn smooth, while a
//   wall's corner or a cliff's edge stays sharp.
// - Shape: each triangle becomes a curved PN triangle (Vlachos et al. 2001) over its corner normals, cut into 2, 3,
//   4, 6 or 8 segments a side where its curve leaves the flat triangle by more than `tolerance`. An edge is curved
//   only where both of its triangles are ground and agree on both corner normals; elsewhere (a crease, the edge of
//   the ground, a seam with a wall or a cut-out) it stays the file's straight edge and is not cut, so the refined
//   ground meets the rest of the zone without cracks. The curve's offset from the flat triangle is held within
//   `max_offset`, so feet and the server's spawn heights (measured on the flat ground) stay where they meet the drawn
//   ground.
// - Levels: the same ground again in two coarser index lists over the same vertices (Zone::draw_terrain_levels): every
//   edge in half as many segments (3 make 2), and the file's own triangles. An edge between two cells
//   (assets/zone_cell.h) keeps level 0's segments at every level, so neighbouring cells fit whatever levels they are
//   drawn at.
// - Vertices: a drawn mesh holds each corner once, shared by the triangles round it that agree on all of it, and of
//   the file's own vertices only those a triangle left alone uses.

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "assets/zone.h"

namespace hailstone::assets {

// EQG heightmap tiles pack each vertex height in eighths before interpolation (TerrainTileChunk_BuildVertices).
// Movement keeps the file's heights. Drawing and queries on the drawn scene share the packed heights.
inline float drawn_height(const Mesh& mesh, float z) {
    return mesh.heightmap_terrain ? std::trunc(z * 8.0f) / 8.0f : z;
}

struct GroundRefineOptions {
    bool wall_bevels = false;         // experimental, exposed vertical corners only
    bool round_trunks = false;        // experimental, steep bark surfaces only
    float crease_degrees = 45.0f;    // faces more than this apart do not share a normal
    float tolerance = 0.1f;          // units: about the most a segment may cut through its edge's curve
    float max_offset = 1.0f;         // units: the most the drawn ground leaves the flat triangle
    std::uint32_t max_segments = 8;  // a side: 1, 2, 3, 4, 6, 8, 12 and so on to 64
    bool levels = true;              // make the coarser levels too
    // Threads at most, the caller's among them, and at most half the hardware's. The result does not depend on them.
    unsigned threads = 4;
};

struct GroundRefineStats {
    std::size_t ground_triangles = 0; // of the terrain, refined
    std::size_t beveled_edges = 0;
    std::size_t curved_edges = 0;
    std::size_t triangles = 0;        // drawn in their place
    float max_offset = 0.0f;          // the most a drawn vertex leaves its flat triangle
    std::array<std::size_t, Zone::kCoarseGround> coarse_triangles{}; // drawn in their place at levels 1 and 2
};

// Fills zone.draw_terrain, zone.draw_terrain_source, zone.draw_terrain_levels and zone.draw_terrain_error from
// zone.terrain (all cleared first). Leaves them empty when the zone has no ground to refine.
GroundRefineStats refine_ground(Zone& zone, const GroundRefineOptions& options = {});

// Gives back the memory of the smoothed ground. Call once everything that reads it has: the zone renderer, the
// visual collision mesh (game::CollisionMesh::build_visual) and the zone flora (add_zone_flora), which all keep
// copies of their own. A zone loaded again is refined again.
void release_drawn_ground(Zone& zone);

// For those readers: throws std::logic_error after release_drawn_ground freed a smoothed ground.
void require_drawn_ground(const Zone& zone);

} // namespace hailstone::assets
