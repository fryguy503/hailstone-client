#version 450
#extension GL_GOOGLE_include_directive : require

// Bloom (render/vk_context.h SceneOptions bloom), the way down: each level is the one above at half size, by the
// 13-tap filter of Jimenez's "Next generation post processing in Call of Duty: Advanced Warfare" (2014). The first
// level, read from the scene, weighs its five groups by 1 / (1 + luma) (Karis), so single very bright pixels do not
// flicker as the camera moves.

layout(set = 0, binding = 0) uniform sampler2D source;

layout(push_constant) uniform Push {
    vec2 texel;  // one texel of the source, in UV
    vec2 target; // one pixel of the level drawn, in UV
    uint first;  // reading the scene
} pc;

layout(location = 0) out vec4 o_color;

#include "bloom_filter.glsl"

void main() {
    o_color = vec4(bloom_smaller(gl_FragCoord.xy * pc.target, pc.texel, pc.first != 0u, vec4(0.0, 0.0, 0.0, 1.0)), 1.0);
}
