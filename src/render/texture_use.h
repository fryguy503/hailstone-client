#pragma once

#include <cstdint>

namespace hailstone::render {

// What a texture holds. Colour textures of the world get their mip chain built on the CPU (assets::build_color_mips:
// linear filtering, alpha-weighted colour, cut-out coverage kept); data (normal maps, UI art) keeps the plain chain.
// OpaqueColor is a colour texture whose alpha its material never reads (MaterialState::alpha_unused): made opaque
// first (assets::make_opaque), so the colour under its transparent texels is kept, as the original draws it; a Color
// texture painted on a colour key has it taken out first (assets::remove_color_key: no cyan fringe on the leaves).
enum class TextureUse : std::uint8_t { Data, Color, OpaqueColor };

} // namespace hailstone::render
