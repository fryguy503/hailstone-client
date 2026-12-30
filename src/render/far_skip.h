#pragma once

// The calm distance's history pass skips the pixels too near for it (shaders/far_history.frag): its depth test's
// depth at a view depth of kFarStart * kFarSkipMargin * corner, in reverse Z. Always on where the pass runs, except
// where the zone's edge blur reads the history's neighbours by plain sampling (vk_context.cpp, shaders/post.frag).

#include <glm/glm.hpp>

namespace hailstone::render {

// The marks lie past kFarStart from the eye, whose view depth is at least kFarStart * corner. The margin below that
// keeps the small variations a jittered pixel's depth may have from cutting a marked pixel.
inline constexpr float kFarSkipMargin = 0.99f;

// The reverse-Z depth of the history pass's triangle (post.vert gives z 0): view depth = y / (d + x).
float far_skip_depth(float corner, glm::vec2 depth_terms);

// Where the sampler puts a bilinear tap at `uv` in texels of a `size` picture, rounded to 1/256 texel: the basis texel
// and the share of shaders/far_skip_tap.glsl, for working out a mixed tap of the distance blur again.
glm::vec2 far_skip_place(glm::vec2 uv, glm::vec2 size);

} // namespace hailstone::render
