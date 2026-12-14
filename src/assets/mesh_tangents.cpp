#include "assets/mesh_tangents.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>

namespace hailstone::assets {

namespace {

// Corners this close (units; texture repeats) weld: a repeated vertex, or two meshes' shared edge, read back with a
// float's rounding.
constexpr float kWeldPosition = 64.0f;   // 1/64 unit
constexpr float kWeldUv = 8192.0f;       // 1/8192 of a repeat
// A handedness the vertex's triangles hold under this share of their weight does not count (a sliver's noise); more
// than that and the vertex is on a mirrored seam and has no tangent.
constexpr float kMinorityShare = 0.01f;

std::atomic<bool> g_enabled{true};

struct WeldKey {
    std::int64_t px, py, pz, u, v;
    bool operator==(const WeldKey&) const = default;
};

struct WeldHash {
    std::size_t operator()(const WeldKey& k) const {
        std::uint64_t h = 1469598103934665603ull;
        for (std::int64_t x : {k.px, k.py, k.pz, k.u, k.v}) {
            h ^= static_cast<std::uint64_t>(x);
            h *= 1099511628211ull;
            h ^= h >> 29;
        }
        return static_cast<std::size_t>(h);
    }
};

std::int64_t quantize(float x, float scale) {
    const double q = std::round(static_cast<double>(x) * static_cast<double>(scale));
    // Far off or not a number: its own bucket, never welded by accident with a real corner.
    if (!(std::abs(q) < 4.0e18)) return std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(q);
}

// What a welded corner's triangles add up to: their tangents and weights by handedness.
struct Group {
    glm::vec3 right{0.0f}, left{0.0f};
    float right_weight = 0.0f, left_weight = 0.0f;
};

float corner_angle(const glm::vec3& a, const glm::vec3& b) {
    const float la = glm::length(a), lb = glm::length(b);
    if (!(la > 0.0f) || !(lb > 0.0f)) return 0.0f;
    return std::acos(std::clamp(glm::dot(a, b) / (la * lb), -1.0f, 1.0f));
}

} // namespace

std::vector<glm::vec4> mesh_tangents(std::span<const glm::vec3> positions, std::span<const glm::vec3> normals,
                                     std::span<const glm::vec2> uvs,
                                     std::span<const std::span<const std::uint32_t>> index_lists,
                                     std::span<const std::uint8_t> selected) {
    const std::size_t count = std::min({positions.size(), normals.size(), uvs.size()});
    std::vector<glm::vec4> out(count, glm::vec4(0.0f));
    if (count == 0 || !g_enabled.load(std::memory_order_relaxed)) return out;

    // A material without a normal map can share a seam with one that has a map. Seed just the requested
    // groups, then include matching corners from the rest of the mesh when accumulating their angles.
    constexpr auto unused = std::numeric_limits<std::uint32_t>::max();
    const bool selective = selected.size() == count;
    const auto key = [&](std::size_t i) {
        return WeldKey{quantize(positions[i].x, kWeldPosition), quantize(positions[i].y, kWeldPosition),
                       quantize(positions[i].z, kWeldPosition), quantize(uvs[i].x, kWeldUv),
                       quantize(uvs[i].y, kWeldUv)};
    };
    std::vector<std::uint32_t> group_of(count);
    std::unordered_map<WeldKey, std::uint32_t, WeldHash> groups_by_key;
    groups_by_key.reserve(selective ? count - static_cast<std::size_t>(std::count(selected.begin(), selected.end(), 0))
                                    : count);
    for (std::size_t i = 0; i < count; ++i) {
        if (selective && !selected[i]) continue;
        group_of[i] = groups_by_key.try_emplace(key(i), static_cast<std::uint32_t>(groups_by_key.size())).first->second;
    }
    if (selective) {
        if (groups_by_key.empty()) return out;
        for (std::size_t i = 0; i < count; ++i) {
            if (selected[i]) continue;
            const auto it = groups_by_key.find(key(i));
            group_of[i] = it == groups_by_key.end() ? unused : it->second;
        }
    }
    std::vector<Group> groups(groups_by_key.size());
    groups_by_key = {};

    for (std::span<const std::uint32_t> indices : index_lists) {
        for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
            const std::uint32_t t[3] = {indices[i], indices[i + 1], indices[i + 2]};
            if (t[0] >= count || t[1] >= count || t[2] >= count) continue;
            if (group_of[t[0]] == unused && group_of[t[1]] == unused && group_of[t[2]] == unused) continue;
            const glm::vec3 e1 = positions[t[1]] - positions[t[0]], e2 = positions[t[2]] - positions[t[0]];
            const glm::vec2 d1 = uvs[t[1]] - uvs[t[0]], d2 = uvs[t[2]] - uvs[t[0]];
            const float r = d1.x * d2.y - d2.x * d1.y;
            // Collapsed texture coordinates (a line or a point): no direction to give.
            if (!(std::abs(r) > 1e-12f) || !std::isfinite(r)) continue;
            const glm::vec3 tangent = (e1 * d2.y - e2 * d1.y) / r;
            const glm::vec3 bitangent = (e2 * d1.x - e1 * d2.x) / r;
            const float tl = glm::length(tangent);
            if (!(tl > 0.0f) || !std::isfinite(tl)) continue;
            const glm::vec3 dir = tangent / tl;
            const glm::vec3 face = glm::cross(e1, e2);
            for (int k = 0; k < 3; ++k) {
                if (group_of[t[k]] == unused) continue;
                const glm::vec3& p = positions[t[k]];
                const float angle = corner_angle(positions[t[(k + 1) % 3]] - p, positions[t[(k + 2) % 3]] - p);
                if (!(angle > 0.0f)) continue;
                // The handedness on the vertex's own normal, so a triangle's winding does not matter.
                glm::vec3 n = normals[t[k]];
                if (!(glm::dot(n, n) > 0.0f)) n = face;
                Group& g = groups[group_of[t[k]]];
                if (glm::dot(glm::cross(n, dir), bitangent) >= 0.0f) {
                    g.right += dir * angle;
                    g.right_weight += angle;
                } else {
                    g.left += dir * angle;
                    g.left_weight += angle;
                }
            }
        }
    }

    for (std::size_t i = 0; i < count; ++i) {
        if (selective && !selected[i]) continue;
        const Group& g = groups[group_of[i]];
        const float total = g.right_weight + g.left_weight;
        if (!(total > 0.0f)) continue;
        const bool right = g.right_weight >= g.left_weight;
        if ((right ? g.left_weight : g.right_weight) > kMinorityShare * total) continue; // a mirrored seam
        const float nl = glm::length(normals[i]);
        if (!(nl > 0.0f)) continue;
        const glm::vec3 n = normals[i] / nl;
        const glm::vec3 sum = right ? g.right : g.left;
        const glm::vec3 t = sum - n * glm::dot(n, sum);
        const float len = glm::length(t);
        // Along the normal (or the triangles' directions cancel): nothing to square up.
        if (!(len > 1e-4f * total) || !std::isfinite(len)) continue;
        out[i] = glm::vec4(t / len, right ? 1.0f : -1.0f);
    }
    return out;
}

std::vector<glm::vec4> mesh_tangents(std::span<const glm::vec3> positions, std::span<const glm::vec3> normals,
                                     std::span<const glm::vec2> uvs, std::span<const std::uint32_t> indices) {
    const std::span<const std::uint32_t> one[] = {indices};
    return mesh_tangents(positions, normals, uvs, std::span<const std::span<const std::uint32_t>>(one));
}

void set_mesh_tangents_enabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }
bool mesh_tangents_enabled() { return g_enabled.load(std::memory_order_relaxed); }

std::uint32_t pack_tangent(const glm::vec4& t) {
    std::uint32_t out = 0;
    for (int k = 0; k < 4; ++k) {
        const float c = std::isfinite(t[k]) ? std::clamp(t[k], -1.0f, 1.0f) : 0.0f;
        const auto s = static_cast<std::int8_t>(std::lround(c * 127.0f));
        out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(s)) << (8 * k);
    }
    return out;
}

} // namespace hailstone::assets
