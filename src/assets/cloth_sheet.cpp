#include "assets/cloth_sheet.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <numeric>

namespace hailstone::assets {

namespace {

struct Extent {
    float along = 0.0f, across = 0.0f, height = 0.0f; // along: the longer level axis
    float bottom = 0.0f;
};

Extent extent(const Mesh& mesh, const std::vector<std::uint32_t>& vertices) {
    glm::vec2 middle(0.0f);
    for (const std::uint32_t v : vertices) middle += glm::vec2(mesh.vertices[v].position);
    middle /= static_cast<float>(vertices.size());
    float xx = 0.0f, yy = 0.0f, xy = 0.0f;
    for (const std::uint32_t v : vertices) {
        const glm::vec2 d = glm::vec2(mesh.vertices[v].position) - middle;
        xx += d.x * d.x;
        yy += d.y * d.y;
        xy += d.x * d.y;
    }
    const float angle = 0.5f * std::atan2(2.0f * xy, xx - yy);
    const glm::vec2 axis(std::cos(angle), std::sin(angle));
    glm::vec3 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
    for (const std::uint32_t v : vertices) {
        const glm::vec3& p = mesh.vertices[v].position;
        const glm::vec3 at(glm::dot(glm::vec2(p), axis), axis.x * p.y - axis.y * p.x, p.z);
        low = glm::min(low, at);
        high = glm::max(high, at);
    }
    return {high.x - low.x, high.y - low.y, high.z - low.z, low.z};
}

// The game's cloths are up to 0.15 of their width thick (some sag), and at least 0.43 of it high. Its bars are lower, or
// as deep as they are high.
bool is_sheet(const Extent& e) { return e.along > 0.0f && e.across < 0.2f * e.along && e.height > 0.35f * e.along; }

} // namespace

std::vector<std::uint8_t> cloth_sheet(const Mesh& mesh) {
    // Each drawn material's vertices.
    std::vector<std::vector<std::uint32_t>> used(mesh.materials.size());
    for (const auto& part : mesh.parts) {
        if (part.material >= used.size() || std::size_t{part.first_index} + part.index_count > mesh.indices.size()) return {};
        if (mesh.materials[part.material].blend == BlendMode::Invisible) continue;
        for (std::uint32_t i = 0; i < part.index_count; ++i) {
            const std::uint32_t v = mesh.indices[part.first_index + i];
            if (v >= mesh.vertices.size()) return {};
            used[part.material].push_back(v);
        }
    }
    std::vector<Extent> sheets(used.size()); // along is 0 for what is no sheet
    Extent main;                              // the one that hangs lowest, or the taller of two
    bool holder = false;
    for (std::size_t m = 0; m < used.size(); ++m) {
        auto& vertices = used[m];
        if (vertices.empty()) continue;
        std::sort(vertices.begin(), vertices.end());
        vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
        const Extent e = extent(mesh, vertices);
        if (is_sheet(e)) {
            sheets[m] = e;
            const float lower = main.bottom - e.bottom, same = 0.001f * e.height;
            if (!(main.along > 0.0f) || lower > same || (lower >= -same && e.height > main.height)) main = e;
        } else {
            holder = true;
        }
    }
    if (!(main.along > 0.0f) || !holder) return {};
    std::vector<std::uint8_t> cloth(mesh.vertices.size(), 0);
    // A cloth in several materials (stacked, a side each, an emblem on it) has them equally wide and thin. The other
    // sheets hold or trim it: the caps at a bar's ends, a carved board, a length of chain, a row of feathers.
    const auto is_cloth = [&](std::size_t m) {
        const Extent& e = sheets[m];
        return e.along > 0.0f && std::abs(e.along - main.along) <= 0.1f * main.along &&
               e.across <= main.across + 0.03f * main.along;
    };
    for (std::size_t m = 0; m < used.size(); ++m)
        if (is_cloth(m))
            for (const std::uint32_t v : used[m]) cloth[v] = 1;
    for (std::size_t m = 0; m < used.size(); ++m)
        if (!is_cloth(m))
            for (const std::uint32_t v : used[m]) cloth[v] = 0;
    return cloth;
}

std::vector<std::vector<std::uint32_t>> joined_pieces(const Mesh& mesh, const std::vector<std::uint32_t>& triangles) {
    std::vector<std::uint32_t> parent(triangles.size());
    std::iota(parent.begin(), parent.end(), 0u);
    const auto root = [&](std::uint32_t t) {
        while (parent[t] != t) t = parent[t] = parent[parent[t]];
        return t;
    };
    std::map<std::array<float, 3>, std::uint32_t> at; // a triangle with a corner there
    for (std::uint32_t t = 0; t < triangles.size(); ++t)
        for (std::uint32_t k = 0; k < 3; ++k) {
            const glm::vec3& p = mesh.vertices[mesh.indices[triangles[t] + k]].position;
            const auto [entry, fresh] = at.try_emplace({p.x, p.y, p.z}, t);
            if (fresh) continue;
            const std::uint32_t a = root(entry->second), b = root(t);
            parent[std::max(a, b)] = std::min(a, b);
        }
    std::vector<std::vector<std::uint32_t>> pieces;
    std::map<std::uint32_t, std::size_t> number;
    for (std::uint32_t t = 0; t < triangles.size(); ++t) {
        const auto [entry, fresh] = number.try_emplace(root(t), pieces.size());
        if (fresh) pieces.emplace_back();
        pieces[entry->second].push_back(triangles[t]);
    }
    return pieces;
}

std::vector<std::uint8_t> built_in_cloth(const Mesh& mesh) {
    // Not FLAG: flagstones.
    static constexpr std::string_view kWords[] = {"banner", "banr", "bnr", "pennant", "tapest"};
    std::vector<std::uint8_t> named(mesh.materials.size(), 0);
    for (std::size_t m = 0; m < named.size(); ++m) {
        const auto& material = mesh.materials[m];
        if (material.blend == BlendMode::Invisible || material.frames.empty()) continue;
        named[m] = std::ranges::any_of(
            kWords, [&](std::string_view word) { return material.frames[0].find(word) != std::string::npos; });
    }
    if (std::ranges::none_of(named, [](std::uint8_t n) { return n != 0; })) return {};
    std::map<std::uint32_t, std::vector<std::uint32_t>> triangles; // by material
    std::vector<std::uint8_t> elsewhere(mesh.vertices.size(), 0);  // vertices of the other materials
    for (const auto& part : mesh.parts) {
        if (part.material >= named.size() || std::size_t{part.first_index} + part.index_count > mesh.indices.size()) return {};
        for (std::uint32_t i = part.first_index; i + 3 <= part.first_index + part.index_count; i += 3) {
            for (std::uint32_t k = 0; k < 3; ++k) {
                const std::uint32_t v = mesh.indices[i + k];
                if (v >= mesh.vertices.size()) return {};
                if (!named[part.material]) elsewhere[v] = 1;
            }
            if (named[part.material]) triangles[part.material].push_back(i);
        }
    }
    std::vector<std::uint8_t> cloth(mesh.vertices.size(), 0);
    bool any = false;
    for (const auto& [material, list] : triangles) {
        std::vector<std::uint32_t> all, vertices;
        const bool sheets = std::ranges::all_of(joined_pieces(mesh, list), [&](const std::vector<std::uint32_t>& piece) {
            vertices.clear();
            for (const std::uint32_t t : piece)
                for (std::uint32_t k = 0; k < 3; ++k) vertices.push_back(mesh.indices[t + k]);
            all.insert(all.end(), vertices.begin(), vertices.end());
            return is_sheet(extent(mesh, vertices)) &&
                   std::ranges::none_of(vertices, [&](std::uint32_t v) { return elsewhere[v] != 0; });
        });
        if (!sheets) continue;
        for (const std::uint32_t v : all) cloth[v] = 1;
        any = true;
    }
    if (!any) cloth.clear();
    return cloth;
}

std::vector<std::uint8_t> named_cloth_sheet(std::string_view actor, const Mesh& mesh) {
    // Not BAN alone: BANDIT1 is a tent, SNWBANKTWR200 a bank's tower.
    static constexpr std::string_view kWords[] = {"FLAG", "BANNER", "BANR", "BNR", "PENNANT", "TAPEST"};
    if (std::ranges::none_of(kWords, [&](std::string_view word) { return actor.find(word) != std::string_view::npos; }))
        return {};
    return cloth_sheet(mesh);
}

} // namespace hailstone::assets
