#include "render/cloth_room.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <unordered_map>

#include "assets/zone.h"
#include "assets/zone_flora.h"

namespace hailstone::render {
namespace {

// The mesh without its cloth (assets::Mesh::cloth).
assets::Mesh without_cloth(const assets::Mesh& mesh) {
    assets::Mesh out = mesh;
    if (mesh.cloth.size() != mesh.vertices.size()) return out;
    const auto moves = [&](std::uint32_t v) { return v < mesh.cloth.size() && mesh.cloth[v]; };
    for (const auto& part : mesh.parts)
        for (std::size_t i = part.first_index, end = std::min(i + part.index_count, out.indices.size()); i + 3 <= end;
             i += 3)
            if (moves(mesh.indices[i]) && moves(mesh.indices[i + 1]) && moves(mesh.indices[i + 2]))
                out.indices[i] = std::numeric_limits<std::uint32_t>::max(); // cover_triangles leaves it out
    return out;
}

// Level and upwards: twelve low, twelve at 35 degrees, eight at 60 and one straight up.
std::array<glm::vec3, 33> sky_rays() {
    std::array<glm::vec3, 33> out;
    std::size_t n = 0;
    const auto ring = [&](int count, float height, float turn) {
        const float up = glm::radians(height);
        for (int i = 0; i < count; ++i) {
            const float at = (static_cast<float>(i) + turn) / static_cast<float>(count) * glm::radians(360.0f);
            out[n++] = {std::cos(at) * std::cos(up), std::sin(at) * std::cos(up), std::sin(up)};
        }
    };
    ring(12, 12.0f, 0.0f);
    ring(12, 35.0f, 0.5f);
    ring(8, 60.0f, 0.0f);
    out[n] = {0.0f, 0.0f, 1.0f};
    return out;
}

} // namespace

ClothSurroundings::ClothSurroundings(const assets::Zone& zone) {
    glm::vec2 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
    for (const auto& p : zone.placements) {
        const auto mesh = zone.objects.find(p.actor);
        const glm::vec2 at(p.transform[3]);
        if (mesh == zone.objects.end() || mesh->second.cloth.empty()) continue;
        if (!(std::abs(at.x) + std::abs(at.y) < 1e5f)) continue;
        low = glm::min(low, at);
        high = glm::max(high, at);
    }
    for (const auto& mesh : zone.terrain) {
        if (mesh.cloth.size() != mesh.vertices.size()) continue;
        for (std::size_t v = 0; v < mesh.cloth.size(); ++v) {
            const glm::vec2 at(mesh.vertices[v].position);
            if (!mesh.cloth[v] || !(std::abs(at.x) + std::abs(at.y) < 1e5f)) continue;
            low = glm::min(low, at);
            high = glm::max(high, at);
        }
    }
    if (low.x > high.x) return;
    constexpr float kMargin = kClothSight + 64.0f; // a cloth hangs a little off its placement's point
    low_ = low - kMargin;
    const glm::vec2 size = high + kMargin - low_;
    cell_ = std::max(32.0f, std::max(size.x, size.y) / 256.0f);
    cells_ = glm::ivec2(glm::floor(size / cell_)) + 1;

    std::vector<glm::vec3> found;
    for (const auto& mesh : zone.terrain) {
        assets::cover_triangles(mesh.cloth.empty() ? mesh : without_cloth(mesh), nullptr, false, found);
        keep(found);
    }
    std::unordered_map<const assets::Mesh*, assets::Mesh> still;
    for (const auto& p : zone.placements) {
        const auto object = zone.objects.find(p.actor);
        if (object == zone.objects.end()) continue;
        const assets::Mesh* mesh = &object->second;
        if (!mesh->cloth.empty()) {
            const auto [entry, fresh] = still.try_emplace(mesh);
            if (fresh) entry->second = without_cloth(*mesh);
            mesh = &entry->second;
        }
        assets::cover_triangles(*mesh, &p.transform, false, found);
        keep(found);
    }

    // The cells' lists: counted, then filled.
    const auto each_cell = [&](std::size_t triangle, auto&& visit) {
        const glm::vec2 a(corners_[triangle * 3]), b(corners_[triangle * 3 + 1]), c(corners_[triangle * 3 + 2]);
        const glm::vec2 last(cells_ - 1);
        const glm::ivec2 from(glm::clamp((glm::min(a, glm::min(b, c)) - low_) / cell_, glm::vec2(0.0f), last));
        const glm::ivec2 to(glm::clamp((glm::max(a, glm::max(b, c)) - low_) / cell_, glm::vec2(0.0f), last));
        for (int y = from.y; y <= to.y; ++y)
            for (int x = from.x; x <= to.x; ++x) visit(static_cast<std::size_t>(y * cells_.x + x));
    };
    const std::size_t triangles = corners_.size() / 3;
    starts_.assign(static_cast<std::size_t>(cells_.x) * static_cast<std::size_t>(cells_.y) + 1, 0);
    for (std::size_t t = 0; t < triangles; ++t) each_cell(t, [&](std::size_t cell) { ++starts_[cell + 1]; });
    for (std::size_t i = 1; i < starts_.size(); ++i) starts_[i] += starts_[i - 1];
    list_.resize(starts_.back());
    auto next = starts_;
    for (std::size_t t = 0; t < triangles; ++t)
        each_cell(t, [&](std::size_t cell) { list_[next[cell]++] = static_cast<std::uint32_t>(t); });
}

void ClothSurroundings::keep(std::vector<glm::vec3>& triangles) {
    const glm::vec2 high = low_ + glm::vec2(cells_) * cell_;
    for (std::size_t i = 0; i + 3 <= triangles.size(); i += 3) {
        const glm::vec3 least = glm::min(triangles[i], glm::min(triangles[i + 1], triangles[i + 2]));
        const glm::vec3 most = glm::max(triangles[i], glm::max(triangles[i + 1], triangles[i + 2]));
        // Written so that a corner that is no number leaves it out.
        if (!(most.x >= low_.x && most.y >= low_.y && least.x <= high.x && least.y <= high.y)) continue;
        if (!std::isfinite(glm::dot(most - least, glm::vec3(1.0f)))) continue;
        corners_.insert(corners_.end(), triangles.begin() + static_cast<std::ptrdiff_t>(i),
                        triangles.begin() + static_cast<std::ptrdiff_t>(i + 3));
    }
    triangles.clear();
}

float ClothSurroundings::hit(const glm::vec3& from, const glm::vec3& direction, float reach) const {
    const glm::vec2 at = (glm::vec2(from) - low_) / cell_;
    if (list_.empty() || !(at.x >= 0.0f && at.y >= 0.0f && at.x < static_cast<float>(cells_.x) &&
                           at.y < static_cast<float>(cells_.y)))
        return reach;
    glm::ivec2 cell(at), step(0);
    // The distances to and between the cells' sides.
    glm::vec2 next(std::numeric_limits<float>::infinity()), stride = next;
    for (glm::length_t k = 0; k < 2; ++k) {
        if (std::abs(direction[k]) < 1e-6f) continue;
        step[k] = direction[k] > 0.0f ? 1 : -1;
        stride[k] = cell_ / std::abs(direction[k]);
        const float inside = at[k] - static_cast<float>(cell[k]);
        next[k] = (direction[k] > 0.0f ? 1.0f - inside : inside) * stride[k];
    }
    float best = reach, entered = 0.0f;
    while (entered < best && cell.x >= 0 && cell.y >= 0 && cell.x < cells_.x && cell.y < cells_.y) {
        const auto index = static_cast<std::size_t>(cell.y * cells_.x + cell.x);
        for (std::uint32_t i = starts_[index]; i < starts_[index + 1]; ++i) {
            const glm::vec3* corner = &corners_[std::size_t{list_[i]} * 3];
            const glm::vec3 side1 = corner[1] - corner[0], side2 = corner[2] - corner[0];
            const glm::vec3 p = glm::cross(direction, side2);
            const float det = glm::dot(side1, p);
            if (!(std::abs(det) > 1e-9f)) continue;
            const glm::vec3 offset = from - corner[0], q = glm::cross(offset, side1);
            const float u = glm::dot(offset, p) / det, v = glm::dot(direction, q) / det;
            if (u < 0.0f || v < 0.0f || u + v > 1.0f) continue;
            const float distance = glm::dot(side2, q) / det;
            if (distance >= 0.0f && distance < best) best = distance;
        }
        const glm::length_t k = next.x <= next.y ? 0 : 1;
        entered = next[k];
        next[k] += stride[k];
        cell[k] += step[k];
    }
    return best;
}

ClothRoom ClothSurroundings::room(const FlagCloth& flag, const glm::mat4& transform) const {
    ClothRoom out;
    const glm::vec3 fly = glm::mat3(transform) * flag.fly;
    const float level = glm::length(glm::vec2(fly));
    const float height = flag.length * glm::length(glm::vec3(transform[2]));
    if (flag.added.empty() || !(level > 0.0f) || !(height > 0.0f)) return out;
    const glm::vec3 across(-fly.y / level, fly.x / level, 0.0f), face(-flag.fly.y, flag.fly.x, 0.0f);
    glm::vec3 middle(0.0f);
    const std::size_t original = flag.mesh.vertices.size() - flag.added.size();
    for (std::size_t i = original; i < flag.mesh.vertices.size(); ++i) {
        const auto& v = flag.mesh.vertices[i];
        const glm::vec3 at(transform * glm::vec4(v.position, 1.0f));
        middle += at / static_cast<float>(flag.added.size());
        // The other side of the cloth has the same points. By the bar it hardly moves, and the bar is in the way.
        const float s = flag.share(v.position);
        if (glm::dot(v.normal, face) < 0.0f || s < 0.12f) continue;
        const float moves = height * s * (1.3f - 0.3f * s); // banner_wave's `grow`
        const auto spare = [&](const glm::vec3& way) { return 0.8f * hit(at, way, 1.25f * kClothSwing * moves) / moves; };
        out.front = std::min(out.front, spare(across));
        out.back = std::min(out.back, spare(-across));
    }
    // Seen from just in front of it, on the side with more room.
    const float side = out.front >= out.back ? 1.0f : -1.0f;
    const glm::vec3 eye = middle + across * side * std::min(1.0f, 0.5f * std::max(out.front, out.back) * height);
    static const auto rays = sky_rays();
    const auto clear =
        std::ranges::count_if(rays, [&](const glm::vec3& way) { return hit(eye, way, kClothSight) >= kClothSight; });
    out.open = 0.2f + 0.8f * std::min(1.0f, static_cast<float>(clear) / (0.25f * static_cast<float>(rays.size())));
    return out;
}

} // namespace hailstone::render
