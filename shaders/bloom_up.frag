#version 450
#extension GL_GOOGLE_include_directive : require

// Bloom, the way up: the smaller level, spread by a 3 x 3 tent, added onto this one (the pipeline blends ONE, ONE).

layout(set = 0, binding = 0) uniform sampler2D source; // the level below, half this size

layout(push_constant) uniform Push {
    vec2 texel;  // one texel of the source, in UV
    vec2 target; // one pixel of the level drawn, in UV
    uint first;  // reading the scene
} pc;

layout(location = 0) out vec4 o_color;

#include "bloom_filter.glsl"

void main() { o_color = vec4(bloom_spread(gl_FragCoord.xy * pc.target, pc.texel), 1.0); }
