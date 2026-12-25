#pragma once

// The parts of leaf sheets that hold no leaf (docs/graphics.md "Leaf sheets: empty triangles"). A finely cut sheet has
// triangles whose whole piece of the texture is clear: the alpha test throws away every pixel of them, after the card
// has drawn them in the depth pre-pass, the colour pass and each shadow map.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "assets/texture.h"
#include "render/zone_geometry.h"

namespace hailstone::render {

// Lists shorter than this stay as they are: looking at them costs more than they can give.
inline constexpr std::size_t kLeafListMin = std::size_t{1} << 14;

// Takes the triangles out of `list`, an alpha-tested draw with the repeating texture `leaf` (tested against
// `alpha_ref`, 0..1), that no texel passing the test can reach. In doubt a triangle stays, and so does a list with few
// empty ones among a sample of it. Returns how many went; the others keep their order. For a scene of one sample a
// pixel: with MSAA a sample on an edge reads the texture outside its triangle.
std::size_t drop_empty_leaf_triangles(std::span<const ZoneGpuVertex> vertices, std::vector<std::uint32_t>& list,
                                      const assets::Image& leaf, float alpha_ref);

} // namespace hailstone::render
