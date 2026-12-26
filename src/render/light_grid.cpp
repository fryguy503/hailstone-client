#include "render/light_grid.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

#include "render/scene_lighting.h"

namespace hailstone::render {

namespace {

// A light the grid can hold: a radius, and a finite reach (a NaN position or an infinite radius would make the
// grid's size, and the cell numbers cast from it, undefined). The zone's loader filters these too; this is the
// grid's own guard.
bool usable(const assets::PointLight& l) {
    if (!(l.radius > 0.0f) || !std::isfinite(l.radius)) return false;
    const glm::vec2 p(l.position);
    return std::isfinite(p.x - l.radius) && std::isfinite(p.x + l.radius) && std::isfinite(p.y - l.radius) &&
           std::isfinite(p.y + l.radius);
}

// Only split crowded cells. Keep the flat representation for the rest of the map and for very large extents.
bool refine(LightGrid& grid, std::size_t parent, std::span<const assets::PointLight> lights,
            const std::vector<std::uint32_t>& list, std::uint32_t limit) {
    constexpr std::uint32_t side = 4, levels = 8, count = side * side * levels;
    if (grid.cells.size() + 1 + count > std::size_t(grid.width) * grid.height + kMaxGridCells) return false;
    float bottom = std::numeric_limits<float>::max(), top = -bottom;
    for (auto i : list) {
        const auto& l = lights[i];
        if (!std::isfinite(l.position.z)) return false;
        bottom = std::min(bottom, l.position.z - l.radius);
        top = std::max(top, l.position.z + l.radius);
    }
    const float step = grid.cell / side;
    const float slice = std::max(step, (top - bottom) / levels);
    if (!(step > 0.0f) || !std::isfinite(slice) || !std::isfinite(1.0f / slice)) return false;
    const glm::vec2 base = grid.origin + glm::vec2(parent % grid.width, parent / grid.width) * grid.cell;
    const glm::vec3 size(step, step, slice);
    // Extra subdivisions never rank or truncate. Include boundary contacts, with room for the
    // rounding of the shader's world-to-cell transform and the inverse transform here.
    const bool exact = list.size() <= limit;
    const glm::vec3 margin = (glm::abs(glm::vec3(grid.origin, bottom)) + glm::abs(glm::vec3(base, top)) +
                              size * 8.0f) * (16.0f * std::numeric_limits<float>::epsilon());
    grid.cells[parent] = {static_cast<std::uint32_t>(grid.cells.size()), kLightSubgrid};
    grid.cells.emplace_back(std::bit_cast<std::uint32_t>(bottom), std::bit_cast<std::uint32_t>(1.0f / slice));
    std::vector<std::pair<float, std::uint32_t>> ranked;
    ranked.reserve(list.size());
    for (std::uint32_t n = 0; n < count; ++n) {
        const glm::vec3 lo = glm::vec3(base, bottom) + size * glm::vec3(n % side, (n / side) % side, n / (side * side));
        ranked.clear();
        for (auto i : list) {
            const auto& l = lights[i];
            if (exact) {
                const auto delta = glm::clamp(l.position, lo - margin, lo + size + margin) - l.position;
                if (glm::dot(delta, delta) <= l.radius * l.radius) ranked.emplace_back(0.0f, i);
                continue;
            }
            const glm::vec3 d = (glm::clamp(l.position, lo, lo + size) - l.position) / l.radius;
            const float reach = 1.0f - glm::dot(d, d);
            if (!(reach > 0.0f)) continue;
            // Favor strong local light without losing a small lamp just inside a cell boundary.
            const glm::vec3 delta = (lo + size * 0.5f - l.position) / l.radius;
            const float peak = std::max({l.color.r, l.color.g, l.color.b});
            const float score = peak * reach / (1.0f + glm::dot(delta, delta));
            if (score > 0.0f) ranked.emplace_back(-score, i);
        }
        if (ranked.size() > limit) {
            std::partial_sort(ranked.begin(), ranked.begin() + limit, ranked.end());
            ranked.resize(limit);
        }
        grid.cells.emplace_back(static_cast<std::uint32_t>(grid.indices.size()), static_cast<std::uint32_t>(ranked.size()));
        for (const auto& entry : ranked) grid.indices.push_back(entry.second);
    }
    return true;
}

} // namespace

std::span<const std::uint32_t> LightGrid::at(const glm::vec3& point) const {
    const auto xy = (glm::vec2(point) - origin) * (1.0f / cell);
    if (!(xy.x >= 0.0f && xy.x < static_cast<float>(width) && xy.y >= 0.0f && xy.y < static_cast<float>(height)) ||
        !std::isfinite(point.z))
        return {};
    const glm::uvec2 tile(xy);
    auto list = cells[tile.y * width + tile.x];
    if (list.y == kLightSubgrid) {
        const auto header = cells[list.x];
        const float z = (point.z - std::bit_cast<float>(header.x)) * std::bit_cast<float>(header.y);
        const auto level = static_cast<std::uint32_t>(std::clamp(z, 0.0f, 7.0f));
        const glm::uvec2 local(glm::clamp((xy - glm::vec2(tile)) * 4.0f, 0.0f, 3.0f));
        list = cells[list.x + 1 + level * 16 + local.y * 4 + local.x];
    }
    return std::span(indices).subspan(list.x, list.y);
}

LightGrid build_light_grid(std::span<const assets::PointLight> lights, float cell, std::uint32_t max_per_cell,
                           bool subdivide, std::uint32_t refine_above) {
    LightGrid grid;
    if (!(cell > 0.0f) || !std::isfinite(cell)) return grid;
    glm::vec2 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const auto& l : lights) {
        if (!usable(l)) continue;
        lo = glm::min(lo, glm::vec2(l.position) - l.radius);
        hi = glm::max(hi, glm::vec2(l.position) + l.radius);
    }
    if (lo.x > hi.x) return grid;
    glm::vec2 extent = hi - lo;
    if (!std::isfinite(extent.x) || !std::isfinite(extent.y)) return grid; // lights at both ends of the float range
    // Coarser cells when the lights spread too far for the cell count.
    // In double: a spread near the float range squared would be infinite.
    const double area_cells = (static_cast<double>(extent.x) / cell + 1.0) * (static_cast<double>(extent.y) / cell + 1.0);
    if (area_cells > static_cast<double>(kMaxGridCells))
        cell = static_cast<float>(cell * std::sqrt(area_cells / static_cast<double>(kMaxGridCells)) * 1.01);
    grid.origin = lo;
    grid.cell = cell;
    // Within kMaxGridCells whatever the rounding (the cell's growth above aims just under it).
    auto cells_across = [&](float span) {
        const float n = std::floor(span / cell) + 1.0f;
        return n >= static_cast<float>(kMaxGridCells) ? kMaxGridCells : std::max(1u, static_cast<std::uint32_t>(n));
    };
    grid.width = cells_across(extent.x);
    grid.height = std::min(cells_across(extent.y), std::max(1u, kMaxGridCells / grid.width));

    std::vector<std::vector<std::uint32_t>> lists(std::size_t(grid.width) * grid.height);
    for (std::uint32_t i = 0; i < lights.size(); ++i) {
        const auto& l = lights[i];
        if (!usable(l)) continue;
        glm::vec2 p(l.position);
        // A cell number, clamped before the cast: past the grid's last cell is that cell.
        auto cell_of = [&](float d, std::uint32_t last) {
            const float n = std::floor(d / cell);
            return n <= 0.0f ? 0u : n >= static_cast<float>(last) ? last : static_cast<std::uint32_t>(n);
        };
        const std::uint32_t x0 = cell_of(p.x - l.radius - lo.x, grid.width - 1);
        const std::uint32_t y0 = cell_of(p.y - l.radius - lo.y, grid.height - 1);
        const std::uint32_t x1 = cell_of(p.x + l.radius - lo.x, grid.width - 1);
        const std::uint32_t y1 = cell_of(p.y + l.radius - lo.y, grid.height - 1);
        for (std::uint32_t y = y0; y <= y1; ++y)
            for (std::uint32_t x = x0; x <= x1; ++x) {
                // The circle against the cell's square: the nearest point of the square within the radius.
                glm::vec2 c0 = lo + glm::vec2(x, y) * cell;
                glm::vec2 nearest = glm::clamp(p, c0, c0 + cell);
                if (glm::dot(nearest - p, nearest - p) <= l.radius * l.radius)
                    lists[std::size_t(y) * grid.width + x].push_back(i);
            }
    }
    grid.cells.resize(lists.size(), glm::uvec2(0));
    // Spend the original budget on overfull cells first, in exactly their previous order.
    // Extra splits must never change which lamps survive the cap in a different room.
    const bool early = subdivide && refine_above < max_per_cell;
    if (early) {
        for (std::size_t c = 0; c < lists.size(); ++c)
            if (lists[c].size() > max_per_cell) refine(grid, c, lights, lists[c], max_per_cell);
    }
    unsigned extras = 0;
    for (std::size_t c = 0; c < lists.size(); ++c) {
        auto& list = lists[c];
        if (early && grid.cells[c].y == kLightSubgrid) continue;
        if (early && list.size() > refine_above && list.size() <= max_per_cell && extras < 512 &&
            refine(grid, c, lights, list, max_per_cell)) {
            ++extras;
            continue;
        }
        if (list.size() > max_per_cell) {
            if (!early && subdivide && max_per_cell && refine(grid, c, lights, list, max_per_cell)) continue;
            glm::vec2 centre = lo + (glm::vec2(c % grid.width, c / grid.width) + 0.5f) * cell;
            auto d2 = [&](std::uint32_t i) {
                glm::vec2 d = glm::vec2(lights[i].position) - centre;
                return glm::dot(d, d);
            };
            std::partial_sort(list.begin(), list.begin() + max_per_cell, list.end(),
                              [&](std::uint32_t a, std::uint32_t b) { return d2(a) < d2(b); });
            list.resize(max_per_cell);
        }
        grid.cells[c] = glm::uvec2(static_cast<std::uint32_t>(grid.indices.size()), static_cast<std::uint32_t>(list.size()));
        grid.indices.insert(grid.indices.end(), list.begin(), list.end());
    }
    return grid;
}

std::vector<std::byte> light_grid_lights(const LightGrid& grid, std::span<const assets::PointLight> lights,
                                         std::span<const float> keys) {
    struct Header {
        glm::vec4 grid;
        glm::uvec4 dims;
    };
    std::vector<std::byte> bytes(sizeof(Header) + sizeof(GpuPointLight) * lights.size());
    const Header h{glm::vec4(grid.origin, 1.0f / grid.cell, 0.0f),
                   glm::uvec4(grid.width, grid.height, static_cast<std::uint32_t>(lights.size()), 0u)};
    std::memcpy(bytes.data(), &h, sizeof(h));
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto& l = lights[i];
        const GpuPointLight g{glm::vec4(l.position, l.radius), glm::vec4(l.color, i < keys.size() ? keys[i] : 0.0f)};
        std::memcpy(bytes.data() + sizeof(Header) + sizeof(GpuPointLight) * i, &g, sizeof(g));
    }
    return bytes;
}

void pad_light_grid(LightGrid& grid) {
    if (grid.cells.empty()) grid.cells.emplace_back(0u, 0u);
    if (grid.indices.empty()) grid.indices.push_back(0u);
}

} // namespace hailstone::render
