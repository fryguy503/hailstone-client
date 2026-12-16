#pragma once

#include <glm/mat4x4.hpp>

namespace hailstone::render {

inline glm::mat4 water_reflection(float height) {
    glm::mat4 mirror(1.0f);
    mirror[2][2] = -1.0f;
    mirror[3][2] = 2.0f * height;
    return mirror;
}

} // namespace hailstone::render
