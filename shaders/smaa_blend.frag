#version 450
#extension GL_GOOGLE_include_directive : require

// SMAA's third pass (shaders/smaa_common.glsl): each pixel mixed with the neighbour its weights name, into the
// swapchain (or, below a render scale of 100, FSR 1's source). The picture is read through its sRGB view, so the
// mix is in linear light as the reference asks; the result is encoded again where the target does not do it.

layout(set = 0, binding = 0) uniform sampler2D color_tex;
layout(set = 0, binding = 1) uniform sampler2D blend_tex;

#include "smaa_common.glsl"

layout(location = 0) out vec4 o_color;

const uint kEncodeOutput = 2u; // as post.frag's: the target is UNORM

vec3 linear_to_srgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, greaterThan(c, vec3(0.0031308)));
}

void main() {
    vec2 texcoord = smaa_texcoord(pc.offset.xy);
    vec4 offset;
    SMAANeighborhoodBlendingVS(texcoord, offset);
    vec3 c = SMAANeighborhoodBlendingPS(texcoord, offset, color_tex, blend_tex).rgb;
    if ((pc.flags & kEncodeOutput) != 0u) c = linear_to_srgb(c);
    o_color = vec4(c, 1.0);
}
