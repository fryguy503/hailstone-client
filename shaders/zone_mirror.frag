#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#include "texture_indexing.glsl"

layout(push_constant) uniform Push { mat4 vp; vec4 plane_slot; vec4 daylight; } pc;
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_color;
layout(location = 2) in float v_height;
layout(location = 0) out vec4 result;

void main() {
    vec3 albedo = texture(textures[nonuniformEXT(uint(pc.plane_slot.y))], v_uv).rgb;
    if (v_height < 0) discard;
    vec3 light = pc.daylight.rgb * mix(vec3(0.4), v_color, 0.6);
    result = vec4(albedo * albedo * light * 0.25, 1.0);
}
