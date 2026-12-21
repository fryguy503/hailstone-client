#version 450
#extension GL_GOOGLE_include_directive : require
#include "classic_light.glsl"

layout(location = 0) in vec3 position;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 normal_sky;

layout(push_constant) uniform Draw {
    mat4 transform;
    vec4 ambient, special, bounce, directional;
} draw;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;

void main() {
    gl_Position = draw.transform * vec4(position, 1.0);
    v_uv = uv;
    vec3 dn = vec3(draw.ambient.w, draw.special.w, draw.bounce.w);
    vec3 rgb = classic_region_light(color.rgb, normal_sky.w, normal_sky.xyz, draw.ambient.rgb,
                                    draw.special.rgb, draw.bounce.rgb, draw.directional.rgb, dn);
    v_color = vec4(rgb, color.a);
}
