#include "render/bone_boxes.h"

#include <cmath>
#include <limits>
#include <unordered_map>

#include "assets/character.h"

namespace hailstone::render {

std::vector<BoneBox> bone_boxes(std::span<const assets::SkinnedVertex> vertices) {
    std::vector<BoneBox> boxes;
    std::unordered_map<std::uint16_t, std::size_t> indices;
    for (const auto& v : vertices) {
        // Weights of zero or more in actor.vert put the result in the convex hull of the transformed boxes. Their sum
        // need not be one: it scales the position's w too, so the division takes it out again. The first weight
        // always counts there, the others only above zero.
        if (!(v.weights.x >= 0.0f)) return {};
        bool influenced = false;
        for (std::size_t k = 0; k < v.bones.size(); ++k) {
            const float weight = v.weights[static_cast<glm::length_t>(k)];
            if (std::isnan(weight)) return {};
            if (!(weight > 0.0f)) continue;
            influenced = true;
            const auto bone = v.bones[k];
            const auto [it, added] = indices.try_emplace(bone, boxes.size());
            if (added) {
                boxes.push_back({bone, v.position, v.position});
            } else {
                auto& box = boxes[it->second];
                box.lo = glm::min(box.lo, v.position);
                box.hi = glm::max(box.hi, v.position);
            }
        }
        if (!influenced) return {};
    }
    return boxes;
}

std::optional<Box> posed_box(std::span<const BoneBox> boxes, std::span<const glm::mat4> bones, float margin) {
    if (boxes.empty()) return std::nullopt;
    Box out{glm::vec3(std::numeric_limits<float>::max()), glm::vec3(-std::numeric_limits<float>::max())};
    for (const auto& box : boxes) {
        if (box.bone >= bones.size()) return std::nullopt;
        const auto& m = bones[box.bone];
        const auto center = glm::vec3(m * glm::vec4((box.hi + box.lo) * 0.5f, 1.0f));
        const auto half = (box.hi - box.lo) * 0.5f;
        const auto extent = glm::abs(glm::vec3(m[0])) * half.x + glm::abs(glm::vec3(m[1])) * half.y +
                            glm::abs(glm::vec3(m[2])) * half.z;
        const auto lo = center - extent, hi = center + extent;
        // glm::min and max pass a NaN by: test each box.
        if (!std::isfinite(glm::dot(lo, lo)) || !std::isfinite(glm::dot(hi, hi))) return std::nullopt;
        out.min = glm::min(out.min, lo);
        out.max = glm::max(out.max, hi);
    }
    out.min -= glm::vec3(margin);
    out.max += glm::vec3(margin);
    return out;
}

} // namespace hailstone::render
