#version 450
#extension GL_GOOGLE_include_directive : require

// The fog past the zone's edge (render/zone_fog.h) over the scene: shaders/zone_fog.frag's half-size result
// (zone_fog_over.glsl), blended: rgb the fog's light added, the scene times a.

layout(set = 0, binding = 0) uniform sampler2D depth_map; // the scene's depth (sample 0), reverse Z
layout(set = 0, binding = 1) uniform sampler2D fog;       // zone_fog.frag's: texel q along scene pixel 2q's line

layout(push_constant) uniform Push {
    vec4 depth; // x, y: view depth = y / (d + x); z: the view depth up to which nothing is fogged
} pc;

layout(location = 0) out vec4 o_color;

#include "zone_fog_over.glsl"

void main() {
    vec4 c = zone_fog_over(ivec2(gl_FragCoord.xy), pc.depth.xyz);
    if (c.a >= 0.999) discard; // nothing to add
    o_color = c;
}
