#include "render/far_skip.h"

#include <glm/common.hpp>
#include <glm/integer.hpp>

namespace hailstone::render {

namespace far_skip_maths {
using glm::abs;
using glm::clamp;
using glm::floor;
using glm::smoothstep;
#include "../../shaders/far_steady.glsl"
#include "../../shaders/far_skip_tap.glsl"
} // namespace far_skip_maths

float far_skip_depth(float corner, glm::vec2 depth_terms) {
    const float z = far_skip_maths::kFarStart * kFarSkipMargin * corner;
    return glm::clamp(depth_terms.y / z - depth_terms.x, 0.0f, 1.0f);
}

glm::vec2 far_skip_place(glm::vec2 uv, glm::vec2 size) { return far_skip_maths::far_skip_place(uv, size); }

} // namespace hailstone::render
