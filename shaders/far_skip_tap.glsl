// The sampler's place of a bilinear tap in the calm distance's distance blur (shaders/post.frag, render/far_skip.h):
// in texels of a `size` picture, rounded to 1/256 texel as the hardware's bilinear weights are. Vulkan only. Also
// compiled by the CPU tests with GLM.
#ifndef HAILSTONE_FAR_SKIP_TAP_GLSL
#define HAILSTONE_FAR_SKIP_TAP_GLSL

#ifdef __cplusplus
using glm::floor;
using glm::vec2;
#endif

// `uv` the tap's texture coordinate, `size` the picture's size in texels. floor is the basis texel, the rest the share.
vec2 far_skip_place(vec2 uv, vec2 size) {
    return floor((uv * size - 0.5f) * 256.0f + 0.5f) / 256.0f;
}

#endif
