#include "render/far_reach.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/common.hpp>
#include <glm/exponential.hpp>

#include "render/zone_build.h"

namespace hailstone::render {

// The base of the reach in w: the shaders' own.
namespace far_steady_maths {
using glm::abs;
using glm::clamp;
using glm::floor;
using glm::smoothstep;
#include "../../shaders/far_steady.glsl"
} // namespace far_steady_maths

namespace {

constexpr std::uint32_t kNoVertex = 0xffffffffu;
constexpr float kNoTriangle = -1.0f;

// For each vertex the first vertex at its place: the same position to the bit, so -0 and 0 stay apart. A flat table,
// at most half full.
std::vector<std::uint32_t> first_at_place(const std::vector<ZoneGpuVertex>& vertices) {
    const std::size_t slots = std::bit_ceil(vertices.size() * 2);
    std::vector<std::uint32_t> table(slots, kNoVertex), first(vertices.size());
    const auto bits = [](float f) { return static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(f)); };
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const glm::vec3& p = vertices[i].position;
        std::uint64_t h = (bits(p.x) | bits(p.y) << 32) * 0x9e3779b97f4a7c15ull;
        h = (h ^ (h >> 32) ^ bits(p.z)) * 0xc2b2ae3d27d4eb4full;
        std::size_t at = static_cast<std::size_t>(h >> 32) & (slots - 1);
        while (table[at] != kNoVertex) {
            const glm::vec3& q = vertices[table[at]].position;
            if (bits(p.x) == bits(q.x) && bits(p.y) == bits(q.y) && bits(p.z) == bits(q.z)) break;
            at = (at + 1) & (slots - 1);
        }
        if (table[at] == kNoVertex) table[at] = static_cast<std::uint32_t>(i);
        first[i] = table[at];
    }
    return first;
}

// The draws whose triangles stand still where they are built.
bool stays_put(const ZoneDraw& d) {
    return d.instanced == 0 && !d.moving && !d.distant && !d.land_trees && !d.lod.banded() &&
           d.liquid == ZoneLiquid::None;
}

} // namespace

void far_reach(ZoneBuild& zone) {
    std::vector<ZoneGpuVertex>& vertices = zone.vertices;
    if (vertices.empty()) return;
    const std::vector<std::uint32_t> first = first_at_place(vertices);
    // Both by the place's first vertex. `longest` is the square of the longest edge there.
    std::vector<float> longest(vertices.size(), kNoTriangle);
    std::vector<std::uint8_t> held(vertices.size(), 0);
    for (std::size_t i = 0; i < vertices.size(); ++i)
        if (vertices[i].light_or_sway.w != -1.0f) held[first[i]] = 1;

    const auto square = [](const glm::vec3& a, const glm::vec3& b) {
        const glm::vec3 d = a - b;
        return d.x * d.x + d.y * d.y + d.z * d.z;
    };
    for (const ZoneDraw& draw : zone.draws) {
        const std::size_t end = std::min<std::size_t>(std::size_t{draw.first_index} + draw.index_count,
                                                      zone.indices.size());
        if (!stays_put(draw)) {
            for (std::size_t i = draw.first_index; i < end; ++i) held[first[zone.indices[i]]] = 1;
        } else if (zone_in_depth_prepass(draw)) {
            // Overlays and see-through draws take the reach of the ground they lie on, and give none.
            for (std::size_t i = draw.first_index; i + 2 < end; i += 3) {
                const std::uint32_t corner[3] = {zone.indices[i], zone.indices[i + 1], zone.indices[i + 2]};
                const glm::vec3& a = vertices[corner[0]].position;
                const glm::vec3& b = vertices[corner[1]].position;
                const glm::vec3& c = vertices[corner[2]].position;
                const float edge = std::max({square(a, b), square(b, c), square(c, a)});
                for (const std::uint32_t v : corner) longest[first[v]] = std::max(longest[first[v]], edge);
            }
        }
    }

    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const std::uint32_t place = first[i];
        if (held[place] || longest[place] == kNoTriangle) continue;
        vertices[i].light_or_sway.w = -(far_steady_maths::kFarReachBase + std::ceil(std::sqrt(longest[place])));
    }
}

} // namespace hailstone::render
