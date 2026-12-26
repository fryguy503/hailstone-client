#pragma once

// The sun shafts' two passes (shaders/sky_cover.frag, shaders/sun_shafts.frag), for every renderer: no glm, which the
// renderer modules do not all have.

#include <algorithm>
#include <cstdint>

namespace hailstone::render {

// Whether shafts of this strength are drawn: their two passes run, and post.frag adds them.
inline bool sun_shafts_run(float strength) { return strength > 0.0f; }

// A side of their images: a quarter of the scene's, at least one texel.
inline std::uint32_t shafts_side(std::uint32_t scene) {
    constexpr std::uint32_t kBlock = 4; // the depth texels a side under one texel (shaders/sky_cover.frag)
    return std::max(1u, scene / kBlock);
}

} // namespace hailstone::render
