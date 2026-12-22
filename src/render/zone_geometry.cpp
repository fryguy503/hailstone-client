#include "render/zone_geometry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

#include <meshoptimizer.h>

#include "assets/texture.h"
#include "core/ascii_case.h"
#include "core/worker_pool.h"

namespace hailstone::render {
namespace {
constexpr auto kUnused = std::numeric_limits<unsigned int>::max();
// first_equal_vertex: a share takes the hashes' top bits, a table slot the low ones.
constexpr unsigned kWeldShareBits = 2, kWeldShares = 1u << kWeldShareBits;
constexpr std::size_t kWeldGrain = 1u << 16;
// optimize_opaque_ranges: each thread holds a remap of 4 bytes a vertex, 68 MB on 17 million.
constexpr unsigned kOrderThreads = 4;

std::uint32_t vertex_hash(const ZoneGpuVertex& vertex) {
    std::array<std::uint32_t, sizeof(ZoneGpuVertex) / sizeof(std::uint32_t)> words{};
    std::memcpy(words.data(), &vertex, sizeof(vertex));
    std::uint32_t hash = 0x811c9dc5u; // FNV-1a a word at a time, then murmur3's finish to spread every bit
    for (const std::uint32_t word : words) {
        hash = (hash ^ word) * 0x01000193u;
        hash ^= hash >> 15; // a multiply only carries upwards: two flipped signs would cancel
    }
    hash = (hash ^ (hash >> 16)) * 0x85ebca6bu;
    hash = (hash ^ (hash >> 13)) * 0xc2b2ae35u;
    return hash ^ (hash >> 16);
}

// first_equal_vertex for the vertices of one share: an open-addressed table of the first of each, filled from the
// front, so the one kept is the lowest.
void weld_share(std::span<const ZoneGpuVertex> vertices, std::span<const std::uint32_t> hashes, std::uint32_t share,
                std::span<std::uint32_t> result) {
    const auto mine = [&](std::size_t i) { return hashes[i] >> (32 - kWeldShareBits) == share; };
    std::size_t count = 0;
    for (std::size_t i = 0; i < hashes.size(); ++i) count += mine(i);
    std::vector<std::uint32_t> table(std::bit_ceil(count * 2 + 1), kUnused); // at most half full
    const std::size_t mask = table.size() - 1;
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        if (!mine(i)) continue;
        std::size_t slot = hashes[i] & mask;
        while (table[slot] != kUnused && std::memcmp(&vertices[table[slot]], &vertices[i], sizeof(ZoneGpuVertex)) != 0)
            slot = (slot + 1) & mask;
        if (table[slot] == kUnused) table[slot] = static_cast<std::uint32_t>(i);
        result[i] = table[slot];
    }
}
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

std::vector<std::uint32_t> first_equal_vertex(std::span<const ZoneGpuVertex> vertices) {
    std::vector<std::uint32_t> result(vertices.size());
    if (vertices.empty()) return result;
    // One thread took 1.3 s over Jaggedpine's 17 million, so the zone is split by hash: equal vertices hash alike, so
    // each share finds its own, and the answer does not depend on the threads.
    core::WorkerPool pool(std::clamp(std::thread::hardware_concurrency() / 2, 1u, kWeldShares) - 1);
    std::vector<std::uint32_t> hashes(vertices.size());
    pool.parallel_for(vertices.size(), kWeldGrain, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) hashes[i] = vertex_hash(vertices[i]);
    });
    pool.parallel_for(kWeldShares, 1, [&](std::size_t begin, std::size_t end) {
        for (auto share = static_cast<std::uint32_t>(begin); share < end; ++share)
            weld_share(vertices, hashes, share, result);
    });
    return result;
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

void optimize_opaque_ranges(std::span<std::uint32_t> indices, std::span<const IndexRange> ranges,
                            std::size_t vertex_count) {
    if (ranges.empty()) return;
    // meshoptimizer's pass over 23 million triangles is seconds of one thread; a range shares nothing with another.
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, kOrderThreads);
    core::WorkerPool pool(threads - 1);
    std::atomic<std::size_t> next{0};
    pool.parallel_for(threads, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t share = begin; share < end; ++share) {
            ZoneVertexOrder order(vertex_count);
            // One at a time: ranges differ a hundredfold in size.
            for (std::size_t i = next++; i < ranges.size(); i = next++)
                order.optimize_opaque(indices.subspan(ranges[i].first, ranges[i].count));
        }
    });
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
