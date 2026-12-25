#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_HALF
#extension GL_EXT_shader_16bit_storage : require
#extension GL_EXT_shader_explicit_arithmetic_types : require
#endif

// FSR 1's edge-adaptive upscale (AMD FidelityFX EASU, third_party/fsr1): the post pass's picture at the render scale
// (display.render_scale), tonemapped and sRGB-encoded as EASU wants it, up to the 3D view's size
// (render/vk_context.cpp begin_overlay).

layout(set = 0, binding = 0) uniform sampler2D source;

layout(push_constant) uniform Push {
    vec4 sizes;  // the source's width and height, the output's width and height (pixels)
    vec4 offset; // unused here (fsr_rcas.frag's)
    float sharpness;
    uint flags;
    uint frame;
    uint pad;
} pc;

layout(location = 0) out vec4 o_color;

#define A_GPU 1
#define A_GLSL 1
#ifdef HAILSTONE_HALF
#define A_HALF 1
#endif
#include "ffx_a.h"

#ifdef HAILSTONE_HALF
#define FSR_EASU_H 1
AH4 FsrEasuRH(AF2 p) { return AH4(textureGather(source, p, 0)); }
AH4 FsrEasuGH(AF2 p) { return AH4(textureGather(source, p, 1)); }
AH4 FsrEasuBH(AF2 p) { return AH4(textureGather(source, p, 2)); }
#endif
#define FSR_EASU_F 1
#ifdef HAILSTONE_OPENGL
// GLSL 3.30 and ES 3.00 have no textureGather (the OpenGL build names it gather_corner): the four texels that meet at
// `uv`, in its order, clamped at the edges.
vec4 gather_corner(sampler2D map, vec2 uv, int channel) {
    ivec2 size = textureSize(map, 0);
    ivec2 high = ivec2(floor(uv * vec2(size) + 0.5));
    ivec2 low = clamp(high - 1, ivec2(0), size - 1);
    high = clamp(high, ivec2(0), size - 1);
    return vec4(texelFetch(map, ivec2(low.x, high.y), 0)[channel], texelFetch(map, high, 0)[channel],
                texelFetch(map, ivec2(high.x, low.y), 0)[channel], texelFetch(map, low, 0)[channel]);
}
#endif
AF4 FsrEasuRF(AF2 p) { return textureGather(source, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(source, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(source, p, 2); }
#include "ffx_fsr1.h"

void main() {
    AU4 con0, con1, con2, con3;
    FsrEasuCon(con0, con1, con2, con3, pc.sizes.x, pc.sizes.y, pc.sizes.x, pc.sizes.y, pc.sizes.z, pc.sizes.w);
#ifdef HAILSTONE_HALF
    AH3 c;
    FsrEasuH(c, AU2(gl_FragCoord.xy), con0, con1, con2, con3);
#else
    AF3 c;
    FsrEasuF(c, AU2(gl_FragCoord.xy), con0, con1, con2, con3);
#endif
    o_color = vec4(c, 1.0);
}
