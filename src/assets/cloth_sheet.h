#pragma once

// Which part of a flag or banner is its cloth, where the file does not animate it (docs/graphics.md "Wind").

#include <cstdint>
#include <string_view>
#include <vector>

#include "assets/model.h"

namespace hailstone::assets {

// Mesh::cloth from the mesh's shape: 1 for the vertices of its thin upright sheets, a material at a time, and 0 for the
// rest (the bar, the pole, their cords). Empty when no material is such a sheet, or every one is: nothing then tells the
// cloth from what holds it.
std::vector<std::uint8_t> cloth_sheet(const Mesh& mesh);

// The triangles (each the place of its first index) of `mesh` grouped by the pieces they form: joined by corners at the
// same place, whichever vertices they use.
std::vector<std::vector<std::uint32_t>> joined_pieces(const Mesh& mesh, const std::vector<std::uint32_t>& triangles);

// Mesh::cloth of a terrain mesh: the banners built into its walls. By the texture's name, and only a texture whose every
// piece is a thin upright sheet with vertices of its own: some are on drapes and awnings as well, which stay still
// together with their flat pieces. Empty when there are none.
std::vector<std::uint8_t> built_in_cloth(const Mesh& mesh);

// cloth_sheet for an actor (its name in capitals) named a flag, banner, pennant or tapestry, else empty.
std::vector<std::uint8_t> named_cloth_sheet(std::string_view actor, const Mesh& mesh);

} // namespace hailstone::assets
