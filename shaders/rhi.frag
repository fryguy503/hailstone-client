#version 450
#extension GL_GOOGLE_include_directive : require

layout(constant_id = 0) const bool cutout = false;
layout(constant_id = 1) const bool modern = false;
layout(set = 0, binding = 0) uniform sampler2D diffuse;
layout(set = 1, binding = 0, std140) uniform Environment { vec4 env[64]; };
layout(set = 1, binding = 1) uniform sampler2D shadowMap;
layout(set = 1, binding = 2) uniform sampler2D mirrorMap;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec3 v_world;
layout(location = 3) in vec4 v_normal_sky;
layout(location = 4) flat in float v_kind;
layout(location = 0) out vec4 o_color;

float readShadow(vec2 uv) { return texture(shadowMap, uv).r; }
vec3 readMirror(vec2 uv) { return texture(mirrorMap, uv).rgb; }
vec3 readWaterAverage() { return textureLod(diffuse, vec2(0.5), 14.0).rgb; }
vec3 readScene(vec2 uv) { return vec3(0.0); }
#include "rhi_shared.glsl"

void main() {
    vec4 sampled = texture(diffuse, v_uv);
    if (cutout && sampled.a * v_color.a < 0.5) discard;
    o_color = modern && v_kind > 0.0 ? shadeSurface(sampled, v_color, v_world, v_normal_sky, v_kind)
                                      : sampled * v_color;
}
