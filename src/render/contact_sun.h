#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <glm/glm.hpp>

namespace hailstone::render {

// The direction to the sun or moon in view space (x right, y up, z towards the viewer) in one float for the post
// passes' push constants (contact_sun_ray in shaders/indirect.glsl unpacks it); 0 for none (a zero vector). Its
// octahedral map, 12 bits each way, as 1 + x + 4096 y: whole numbers up to 2^24, all exact in a float. The vector
// need not be of length 1.
// The OpenGL module negates it for post.frag when the scene is multisampled: the scene's alpha is then coverage, not the
// share contact shadows go by (contact_alpha in shaders/indirect.glsl). 0 stays no sun.
inline float pack_contact_sun(const glm::vec3& to_sun_view) {
    if (to_sun_view == glm::vec3(0.0f)) return 0.0f;
    const glm::vec3 n = to_sun_view / (std::abs(to_sun_view.x) + std::abs(to_sun_view.y) + std::abs(to_sun_view.z));
    glm::vec2 e(n.x, n.y);
    if (n.z < 0.0f) // the half away from the viewer folds over the corners
        e = glm::vec2((1.0f - std::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f),
                      (1.0f - std::abs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f));
    constexpr float kTopLevel = 4095.0f;
    const auto level = [](float v) {
        return static_cast<std::uint32_t>(std::lround(std::clamp(v * 0.5f + 0.5f, 0.0f, 1.0f) * kTopLevel));
    };
    return static_cast<float>(1u + level(e.x) + 4096u * level(e.y));
}

} // namespace hailstone::render
