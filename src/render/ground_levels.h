#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include <glm/glm.hpp>

#include "render/culling.h"

// Which level of the smoothed ground (assets::Zone::draw_terrain_levels) a block is drawn at: the coarsest one that
// lies off level 0 by less than a limit on screen.
namespace hailstone::render {

inline constexpr float kGroundPixelError = 1.0f; // the limit, in rendered pixels
inline constexpr float kGroundCoarser = 0.9f;    // of the limit, to go coarser: no flicker on a border

// The limit in use: kGroundPixelError, or HAILSTONE_GROUND_PIXELS from the environment (0 draws level 0 everywhere).
inline float ground_pixel_limit() {
    const char* limit = std::getenv("HAILSTONE_GROUND_PIXELS");
    return limit ? static_cast<float>(std::atof(limit)) : kGroundPixelError;
}

// A chunk without ground levels.
inline constexpr std::uint32_t kNoGroundCell = 0xffffffffu;

// A run of the zone's index buffer.
struct IndexRange {
    std::uint32_t first = 0, count = 0;
};

// A block with refined ground: the box round it, how far levels 1 and 2 lie off level 0 in units, and the distance
// over the ground (x and y, as detail layers fade: render/detail_reach.h) under which it stays at level 0, as a
// detail layer repeats level 0's triangles.
struct GroundCell {
    Box box;
    std::array<float, 2> error{};
    float min_coarse = 0.0f;
};

// Pixels a unit covers at distance 1 on a `height` pixels high picture: row 1 of the view-projection is the
// projection's vertical scale times the view's up axis.
inline float pixels_per_unit(const glm::mat4& view_proj, float height) {
    return 0.5f * height * glm::length(glm::vec3(view_proj[0][1], view_proj[1][1], view_proj[2][1]));
}

// The level for `cell` seen from `eye`, where `last` was drawn before. 0 with the eye in the box, with `pixels` or
// `limit` not above 0, and for anything that is not a number.
inline std::uint8_t ground_level(const GroundCell& cell, const glm::vec3& eye, float pixels, float limit,
                                 std::uint8_t last) {
    const glm::vec3 off = glm::max(glm::max(cell.box.min - eye, eye - cell.box.max), glm::vec3(0.0f));
    const float distance = glm::length(off), over_ground = glm::length(glm::vec2(off));
    if (!(distance > 0.0f && over_ground >= cell.min_coarse && pixels > 0.0f && limit > 0.0f)) return 0;
    for (std::uint8_t level = static_cast<std::uint8_t>(cell.error.size()); level > 0; --level) {
        const float allowed = level > last ? limit * kGroundCoarser : limit;
        if (pixels * cell.error[level - 1] <= allowed * distance) return level;
    }
    return 0;
}

// Each block's level this frame into `levels` (by block, as `cells`; each holds the level drawn before), seen from
// `eye` with `view_proj` on a `height` pixels high picture. Both renderers choose them so (ZoneRenderer, the
// renderer modules' zone: render/portable_zone_gpu.cpp). Returns how many changed: their ground's depth is another.
inline std::size_t choose_ground_levels(std::span<const GroundCell> cells, const glm::vec3& eye,
                                        const glm::mat4& view_proj, float height, float limit,
                                        std::span<std::uint8_t> levels) {
    const float pixels = pixels_per_unit(view_proj, height);
    const std::size_t count = std::min(cells.size(), levels.size());
    std::size_t changed = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t level = ground_level(cells[i], eye, pixels, limit, levels[i]);
        changed += level != levels[i];
        levels[i] = level;
    }
    return changed;
}

} // namespace hailstone::render
