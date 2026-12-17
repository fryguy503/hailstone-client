#version 450
#extension GL_GOOGLE_include_directive : require

// SMAA's first pass (shaders/smaa_common.glsl): the luma edges of the post pass's picture, read through its UNORM
// view, so in gamma space as the reference asks. A pixel without an edge is discarded (its target is cleared to 0).

layout(set = 0, binding = 0) uniform sampler2D color_tex;

#include "smaa_common.glsl"

layout(location = 0) out vec2 o_edges;

void main() {
    vec2 texcoord = smaa_texcoord(vec2(0.0));
    vec4 offset[3];
    SMAAEdgeDetectionVS(texcoord, offset);
    o_edges = SMAALumaEdgeDetectionPS(texcoord, offset, color_tex);
}
