#pragma once

// A grown lawn tile's reach and the box round every patch it can draw (render/flora_selection.h): a tile whose box
// lies wholly outside the view can have its lawn skipped in one step. Only work that could draw nothing is left out.

#include <span>

#include <glm/glm.hpp>

#include "assets/flora.h"
#include "render/culling.h"

namespace hailstone::render {

// What a tile's lawn reaches: the box round its patches' feet, and the greatest of what they add.
struct LawnTileReach {
    Box feet;
    float side = 0.0f;   // the greatest width * max(1, cover)
    float height = 0.0f; // the greatest height
    float steep = 0.0f;  // the greatest |slope.x| + |slope.y|
    bool any = false;    // false when there is no lawn patch (feet is then empty)
};

// `lawn`: a grown tile's lawn patches.
LawnTileReach lawn_tile_reach(std::span<const assets::FloraInstance> lawn);

// The box round all of the tile's lawn patches' bounds (lawn_patch_bounds), at the player's feet `from`, with the
// widest blade over a square `blade` and the longest length share `longest` (>= 0). Contains every patch's bounds,
// with a little slack for rounding: see render/lawn_tile.cpp.
Box lawn_tile_bounds(const LawnTileReach& tile, const glm::vec3& from, float wide_at, float blade, float longest);

} // namespace hailstone::render
