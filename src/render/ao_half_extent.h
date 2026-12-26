#pragma once

// The half-size AO image's size (shaders/ao_half.glsl ao_half_size), for every renderer: no glm, which the renderer
// modules do not all have.

#include <cstdint>

namespace hailstone::render {

// The half-size AO image's width and height.
struct AoHalfExtent {
    std::uint32_t width;
    std::uint32_t height;
};

// The half-size AO image for a scene of `width` x `height`: a texel for every row and every other column. The twin
// of shaders/ao_half.glsl ao_half_size.
inline constexpr AoHalfExtent ao_half_extent(std::uint32_t width, std::uint32_t height) {
    return {(width + 1) / 2, height};
}

} // namespace hailstone::render
