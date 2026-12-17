#include "render/zone_geometry.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <utility>

#include <meshoptimizer.h>

#include "assets/texture.h"
#include "core/ascii_case.h"

namespace hailstone::render {
namespace {
constexpr auto kUnused = std::numeric_limits<unsigned int>::max();
} // namespace

bool floating_willow(std::string_view zone, std::string_view actor, glm::vec3 origin) {
    if (actor != "TREE72_ACTORDEF" || !iequals(zone, "qey2hh1")) return false;
    // The two by the road and a third elsewhere in the zone share the same placement height.
    const glm::vec2 xy(origin);
    return std::abs(origin.z + 3.936f) < 0.01f &&
           (xy == glm::vec2(26, -2369) || xy == glm::vec2(54, -2460) || xy == glm::vec2(-1735, -5223));
}

void extend_willow_base(std::span<ZoneGpuVertex> vertices, float origin_z) {
    // Only the bottom ring lies below the pivot on TREE72 (also the bottom of the generated far cards).
    // The lowest ground is about 9.3 units below that pivot. Leave the lean, crown and sway weights intact.
    for (auto& v : vertices)
        if (v.position.z < origin_z) v.position.z = std::min(v.position.z, origin_z - 11.0f);
}

void ZoneGpuVertex::set_normal(glm::vec3 n) {
    if (!(glm::dot(n, n) > 0.0f)) {
        normal = {0, 0};
        return;
    }
    const glm::vec2 p = assets::octahedral_uv(n) * 2.0f - 1.0f;
    normal = {static_cast<std::int16_t>(meshopt_quantizeSnorm(p.x, 16)),
              static_cast<std::int16_t>(meshopt_quantizeSnorm(p.y, 16))};
}

glm::vec3 ZoneGpuVertex::unpack_normal() const {
    return assets::octahedral_direction(glm::vec2(normal) * (0.5f / 32767.0f) + 0.5f);
}

ZoneVertexOrder::ZoneVertexOrder(std::size_t vertex_count) : remap_(vertex_count, kUnused) {}

void ZoneVertexOrder::optimize_opaque(std::span<std::uint32_t> indices) {
    // Skip small chunks to avoid a separate optimizer allocation for every small prop.
    if (indices.size() < 32 * 3) return;
    local_.clear();
    original_.clear();
    for (const auto index : indices) {
        auto& slot = remap_[index];
        if (slot == kUnused) {
            slot = static_cast<unsigned int>(original_.size());
            original_.push_back(index);
        }
        local_.push_back(slot);
    }
    if (original_.size() < indices.size()) {
        meshopt_optimizeVertexCache(indices.data(), local_.data(), indices.size(), original_.size());
        for (auto& index : indices) index = original_[index];
    }
    for (const auto index : original_) remap_[index] = kUnused;
}

void ZoneVertexOrder::optimize_fetch(std::vector<ZoneGpuVertex>& vertices, std::span<std::uint32_t> indices) {
    assert(vertices.size() == remap_.size());
    if (indices.empty()) {
        vertices.clear();
        return;
    }
    const auto count = meshopt_optimizeVertexFetchRemap(remap_.data(), indices.data(), indices.size(), vertices.size());
    for (auto& index : indices) index = remap_[index];
    // Move the destination along with its vertex. Each swap settles one vertex, leaving unused ones
    // in the tail without allocating a second zone-sized vertex array.
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        while (remap_[i] != kUnused && remap_[i] != i) {
            const auto to = remap_[i];
            std::swap(vertices[i], vertices[to]);
            std::swap(remap_[i], remap_[to]);
        }
    }
    vertices.resize(count);
}

} // namespace hailstone::render
