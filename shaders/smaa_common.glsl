// What the three SMAA passes share (render/vk_context.cpp draw_smaa; docs/graphics.md "SMAA"): their push constants
// and the reference shader (third_party/smaa/SMAA.hlsl) in its GLSL mode. cmake/Shaders.cmake compiles the first two
// passes once per preset (SMAA_PRESET_LOW .. ULTRA); the third does not depend on it.
//
// Each pass computes in its fragment shader what the reference's vertex shaders compute (the texture coordinate
// and the offsets): every pass is a full-screen triangle of shaders/post.vert, and the swapchain pass's viewport is
// flipped, so the pixel's own place is the one coordinate all of them agree on.

layout(push_constant) uniform Push {
    vec4 metrics; // 1 / width, 1 / height, width, height of the picture SMAA works on (SMAA_RT_METRICS)
    vec4 offset;  // smaa_blend.frag: the 3D view's place on the image it draws into (xy, pixels; /viewport)
    uint flags;   // smaa_blend.frag: kEncodeOutput
    uint pad0;
    uint pad1;
    uint pad2;
} pc;

#define SMAA_RT_METRICS pc.metrics
#ifdef HAILSTONE_OPENGL
#define SMAA_GLSL_3 // no fused multiply-add there
#else
#define SMAA_GLSL_4
#endif
#define SMAA_INCLUDE_VS 1
#define SMAA_INCLUDE_PS 1
#include "SMAA.hlsl"

// The texture coordinate of this pixel's centre in the picture SMAA works on, `origin` its first pixel's place.
vec2 smaa_texcoord(vec2 origin) { return (gl_FragCoord.xy - origin) * SMAA_RT_METRICS.xy; }
