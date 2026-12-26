#pragma once

// The zone's static point lights (lights.wld) for the modern lighting's per-pixel pass (shaders/zone.frag): a
// uniform grid over the world's XY plane, each cell listing the lights whose reach overlaps it, so a pixel looks at
// its cell's lights only.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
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

    // Every list at() gives some point of the box [lo, hi] (the cells and height slices it touches), each once; a
    // light can be in several. Nothing for a box outside the grid or not finite.
    template <class Visit>
    void lists_in(const glm::vec3& lo, const glm::vec3& hi, Visit&& visit) const;

private:
    // The cells [first, last] along one axis of `count` that the span [lo, hi] (in cells) touches; false for none.
    static bool cell_range(float lo, float hi, std::uint32_t count, std::uint32_t& first, std::uint32_t& last);
    template <class Visit>
    void slices_in(glm::uvec2 list, const glm::vec2& lo, const glm::vec2& hi, const glm::vec2& tile, float bottom,
                   float top, Visit& visit) const;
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
// A crowded cell's slices (light_grid.cpp refine): 4 x 4 across, 8 high.
inline constexpr std::uint32_t kLightSubgridSide = 4;
inline constexpr std::uint32_t kLightSubgridLevels = 8;

inline bool LightGrid::cell_range(float lo, float hi, std::uint32_t count, std::uint32_t& first,
                                  std::uint32_t& last) {
    const float end = static_cast<float>(count);
    if (!(hi >= 0.0f) || !(lo < end) || count == 0) return false; // also NaN
    first = static_cast<std::uint32_t>(std::max(lo, 0.0f));
    last = static_cast<std::uint32_t>(std::min(hi, end - 1.0f));
    return first <= last;
}

template <class Visit>
void LightGrid::lists_in(const glm::vec3& lo, const glm::vec3& hi, Visit&& visit) const {
    if (!width || !height || !std::isfinite(lo.z) || !std::isfinite(hi.z)) return;
    const glm::vec2 a = (glm::vec2(lo) - origin) * (1.0f / cell), b = (glm::vec2(hi) - origin) * (1.0f / cell);
    std::uint32_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    if (!cell_range(a.x, b.x, width, x0, x1) || !cell_range(a.y, b.y, height, y0, y1)) return;
    for (std::uint32_t y = y0; y <= y1; ++y)
        for (std::uint32_t x = x0; x <= x1; ++x) {
            const glm::uvec2 list = cells[std::size_t(y) * width + x];
            if (list.y == kLightSubgrid)
                slices_in(list, a, b, glm::vec2(x, y), lo.z, hi.z, visit);
            else
                visit(std::span(indices).subspan(list.x, list.y));
        }
}

template <class Visit>
void LightGrid::slices_in(glm::uvec2 list, const glm::vec2& lo, const glm::vec2& hi, const glm::vec2& tile,
                          float bottom, float top, Visit& visit) const {
    const glm::uvec2 header = cells[list.x];
    const float base = std::bit_cast<float>(header.x), per_level = std::bit_cast<float>(header.y);
    const float side = static_cast<float>(kLightSubgridSide);
    // Clamped as at() clamps a point: below the slices is the first, above them the last.
    const auto clamp_to = [](float v, std::uint32_t count) {
        return std::clamp(v, 0.0f, static_cast<float>(count - 1));
    };
    const auto l0 = static_cast<std::uint32_t>(clamp_to((bottom - base) * per_level, kLightSubgridLevels));
    const auto l1 = static_cast<std::uint32_t>(clamp_to((top - base) * per_level, kLightSubgridLevels));
    const glm::vec2 s0 = (lo - tile) * side, s1 = (hi - tile) * side;
    const auto sx0 = static_cast<std::uint32_t>(clamp_to(s0.x, kLightSubgridSide));
    const auto sx1 = static_cast<std::uint32_t>(clamp_to(s1.x, kLightSubgridSide));
    const auto sy0 = static_cast<std::uint32_t>(clamp_to(s0.y, kLightSubgridSide));
    const auto sy1 = static_cast<std::uint32_t>(clamp_to(s1.y, kLightSubgridSide));
    for (std::uint32_t level = l0; level <= l1; ++level)
        for (std::uint32_t sy = sy0; sy <= sy1; ++sy)
            for (std::uint32_t sx = sx0; sx <= sx1; ++sx) {
                const std::uint32_t at = list.x + 1 + level * kLightSubgridSide * kLightSubgridSide +
                                         sy * kLightSubgridSide + sx;
                const glm::uvec2 slice = cells[at];
                visit(std::span(indices).subspan(slice.x, slice.y));
            }
}

// The zone's lights as shaders/light_grid.glsl's ZoneLights reads them (binding 1 of the scene set): a header (the
// grid's origin and 1 / cell; its width, height and the light count), then each light (render::GpuPointLight) with its
// shadow key (`keys`, one per light; render/point_shadows.h) in color.w.
std::vector<std::byte> light_grid_lights(const LightGrid& grid, std::span<const assets::PointLight> lights,
                                         std::span<const float> keys);
// Gives an empty grid's cells and indices one element each: each of the grid's buffers holds at least one.
void pad_light_grid(LightGrid& grid);

// Flat grids (and the fallback at the subdivision budget) keep the lights nearest the centre. A refined grid
// spends at most kMaxGridCells further cells on crowded rooms. Each pixel still sees at most max_per_cell.
LightGrid build_light_grid(std::span<const assets::PointLight> lights, float cell,
                           std::uint32_t max_per_cell = kMaxLightsPerCell, bool subdivide = false,
                           std::uint32_t refine_above = kMaxGridCells);

// Zone uploads, including a rebuild after the emitters change, always use the same shader layout.
inline LightGrid build_light_grid(std::span<const assets::PointLight> lights) {
    return build_light_grid(lights, 64.0f, kMaxLightsPerCell, true);
}

} // namespace hailstone::render
