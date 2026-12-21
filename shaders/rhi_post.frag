#version 450
#extension GL_GOOGLE_include_directive : require

layout(set = 1, binding = 0, std140) uniform Environment { vec4 env[64]; };
layout(set = 1, binding = 2) uniform sampler2D sceneMap;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 1, binding = 1) uniform sampler2D depthMap;
float readShadow(vec2 uv) { return texture(depthMap, uv).r; }
vec3 readMirror(vec2 uv) { return vec3(0.0); }
vec3 readWaterAverage() { return vec3(0.0); }
vec3 readScene(vec2 uv) { return texture(sceneMap, uv).rgb; }
#include "rhi_shared.glsl"

void main() {
    o_color = vec4(finishScene(v_uv), 1.0);
}
