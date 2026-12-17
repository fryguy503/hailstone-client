#version 450
#extension GL_GOOGLE_include_directive : require

// SMAA's second pass (shaders/smaa_common.glsl): the blending weights of the edges smaa_edges.frag found, from the
// reference's area and search textures (render/smaa.h). SMAA 1x: no subsample indices.

layout(set = 0, binding = 0) uniform sampler2D edges_tex;
layout(set = 0, binding = 1) uniform sampler2D area_tex;
layout(set = 0, binding = 2) uniform sampler2D search_tex;

#include "smaa_common.glsl"

layout(location = 0) out vec4 o_weights;

void main() {
    vec2 texcoord = smaa_texcoord(vec2(0.0));
    vec2 pixcoord;
    vec4 offset[3];
    SMAABlendingWeightCalculationVS(texcoord, pixcoord, offset);
    o_weights = SMAABlendingWeightCalculationPS(texcoord, pixcoord, offset, edges_tex, area_tex, search_tex, vec4(0.0));
}
