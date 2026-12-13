#pragma once

// The zone's static point lights (lights.wld) for the modern lighting's per-pixel pass (shaders/zone.frag): a
// uniform grid over the world's XY plane, each cell listing the lights whose reach overlaps it, so a pixel looks at
// its cell's lights only.

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "assets/model.h"

namespace hailstone::render {

struct LightGrid {
    glm::vec2 origin{0.0f};       // the world XY of cell (0, 0)'s corner
    float cell = 64.0f;           // a cell's side in world units
    std::uint32_t width = 0, height = 0;
    std::vector<glm::uvec2> cells; // per cell, row by row: first index, count (into `indices`)
    std::vector<std::uint32_t> indices; // light numbers into the list given

    // CPU counterpart of shaders/light_grid.glsl lamp_cell, including crowded cells' height slices.
    std::span<const std::uint32_t> at(const glm::vec3& point) const;
};

// The same cells the zone uploads. Keep the lamp positions and preconvert the colours once per
// change to Baked Lamp Light, before any particle draw is recorded on the workers.
struct ParticleLampGrid {
    LightGrid grid;
    std::vector<assets::PointLight> lights;
    std::vector<glm::vec3> linear;
    float strength = 0.0f;

    void set_strength(float value);
};

inline constexpr std::uint32_t kMaxGridCells = 512 * 512;
inline constexpr std::uint32_t kMaxLightsPerCell = 24;

// A crowded zone cell can point to a header and 4 x 4 x 8 smaller lists. The header holds the bottom and
// reciprocal slice height as float bits. Keep this layout in step with zone_point_lights in zone.frag.
inline constexpr std::uint32_t kLightSubgrid = 0x80000000u;

// Flat grids (and the fallback at the subdivision budget) keep the lights nearest the centre. A refined grid
// spends at most kMaxGridCells further cells on crowded rooms. Each pixel still sees at most max_per_cell.
LightGrid build_light_grid(std::span<const assets::PointLight> lights, float cell,
                           std::uint32_t max_per_cell = kMaxLightsPerCell, bool subdivide = false);

// Zone uploads, including a rebuild after the emitters change, always use the same shader layout.
inline LightGrid build_light_grid(std::span<const assets::PointLight> lights) {
    return build_light_grid(lights, 64.0f, kMaxLightsPerCell, true);
}

} // namespace hailstone::render
