#pragma once

// The zone's blocks: square cells on the ground plane, the unit a coarser level of the smoothed ground is chosen for
// (assets/ground_refine.h).

#include <cmath>
#include <cstdint>

#include <glm/vec3.hpp>

namespace hailstone::assets {

inline constexpr float kZoneCell = 128.0f; // the renderer's block

struct ZoneCell {
    std::int32_t x = 0, y = 0;
    bool operator==(const ZoneCell&) const = default;
};

// The cell `p` stands in; p is finite.
inline ZoneCell zone_cell(const glm::vec3& p) {
    return {static_cast<std::int32_t>(std::floor(p.x / kZoneCell)),
            static_cast<std::int32_t>(std::floor(p.y / kZoneCell))};
}

// The cell of a terrain triangle: of the flat centroid of its corners as Zone::terrain holds them, in index order.
// The smoothed ground and the renderer both ask here, so they agree to the last bit.
inline ZoneCell zone_cell(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    return zone_cell((a + b + c) / 3.0f);
}

} // namespace hailstone::assets
