#include "render/lawn_tile.h"

#include <algorithm>
#include <cmath>

#include "assets/zone_flora.h"
#include "render/flora_rules.h"

namespace hailstone::render {

namespace {
// Rounding at the edge of the view (the same margin the patches' bounds leave for it).
constexpr float kSlack = 0.25f;
} // namespace

LawnTileReach lawn_tile_reach(std::span<const assets::FloraInstance> lawn) {
    LawnTileReach tile;
    for (const auto& p : lawn) {
        if (!tile.any) {
            tile.feet.min = tile.feet.max = p.position;
            tile.any = true;
        } else {
            tile.feet.min = glm::min(tile.feet.min, p.position);
            tile.feet.max = glm::max(tile.feet.max, p.position);
        }
        tile.side = std::max(tile.side, p.width * std::max(1.0f, p.cover));
        tile.height = std::max(tile.height, p.height);
        tile.steep = std::max(tile.steep, std::abs(p.slope.x) + std::abs(p.slope.y));
    }
    return tile;
}

Box lawn_tile_bounds(const LawnTileReach& tile, const glm::vec3& from, float wide_at, float blade, float longest) {
    if (!tile.any) return {};
    // Every patch's distance from `from` is no more than the tile's farthest feet corner. Stride 8 is the widest
    // square at any distance and widens with distance (lawn_patch_side, lawn_stride); one unit of slack for rounding.
    const glm::vec3 reach = glm::max(glm::abs(tile.feet.min - from), glm::abs(tile.feet.max - from));
    const float farthest = glm::length(reach);
    const float widening = lawn_patch_side(8, farthest + 1.0f, wide_at) / assets::kLawnCell;
    // A FloraInstance at the origin runs lawn_patch_bounds over the tile's greatest height, steepness, side and length
    // share, so the bounds' formula stays in one place.
    assets::FloraInstance patch;
    patch.height = tile.height;
    patch.slope = {tile.steep, 0.0f};
    const Box margin = lawn_patch_bounds(patch, tile.side * widening, blade, longest);
    return {tile.feet.min + margin.min - glm::vec3(kSlack), tile.feet.max + margin.max + glm::vec3(kSlack)};
}

} // namespace hailstone::render
