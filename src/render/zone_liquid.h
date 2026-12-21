#pragma once

#include <cstdint>
#include <vector>

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

// The liquid surfaces of a classic zone's terrain, which the modern lighting draws as water or lava: per terrain mesh,
// per triangle (index / 3), 0 none, kLiquidWater or kLiquidLava. A level, passable triangle (of a plain material)
// with a liquid region just under it and not just over it; and one of the same material at the same height as such a
// surface where a dry region cuts into the liquid (a zone line's region over the sea, the strip by a zone's edge).
inline constexpr std::uint8_t kLiquidWater = 1, kLiquidLava = 2;
std::vector<std::vector<std::uint8_t>> classic_liquid_triangles(const assets::Zone& zone);

} // namespace hailstone::render
