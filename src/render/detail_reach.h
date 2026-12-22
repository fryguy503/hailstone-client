#pragma once

#include <algorithm>
#include <limits>

#include <glm/vec2.hpp>

// How far a classic region's detail layers show (shaders/zone.vert mode 6), worked out on the CPU so that the
// layers that are wholly past it are not drawn.
namespace hailstone::render {

// The x, y box the batches of a chunk span; the default is never far.
struct DetailBox {
    glm::vec2 min{-std::numeric_limits<float>::max()};
    glm::vec2 max{std::numeric_limits<float>::max()};
};

inline constexpr float kDetailReach = 600.0f, kDetailFogReach = 1.414f; // zone.vert, mode 6
inline constexpr float kDetailMargin = 1.0f; // the CPU's and the GPU's rounding; costs nothing

// The box round both: never farther from any eye than either of them.
inline DetailBox join_detail(const DetailBox& a, const DetailBox& b) {
    return {{std::min(a.min.x, b.min.x), std::min(a.min.y, b.min.y)},
            {std::max(a.max.x, b.max.x), std::max(a.max.y, b.max.y)}};
}

// How far the eye is outside the box along x plus along y, as the shader measures it.
inline float detail_distance(const DetailBox& box, glm::vec2 eye) {
    return std::max(box.min.x - eye.x, 0.0f) + std::max(eye.x - box.max.x, 0.0f) +
           std::max(box.min.y - eye.y, 0.0f) + std::max(eye.y - box.max.y, 0.0f);
}

// Whether any vertex of a chunk with this box can have alpha above 0. A NaN draws.
inline bool detail_shows(const DetailBox& box, glm::vec2 eye, float fog_end) {
    const float reach = std::min(kDetailReach, fog_end * kDetailFogReach) + kDetailMargin;
    return !(detail_distance(box, eye) >= reach);
}

} // namespace hailstone::render
