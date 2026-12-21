#version 450
#extension GL_GOOGLE_include_directive : require
#include "classic_light.glsl"
#include "rhi_foliage.glsl"

layout(constant_id = 1) const bool modern = false;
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
layout(location = 2) out vec3 v_world;
layout(location = 3) out vec4 v_normal_sky;
layout(location = 4) flat out float v_kind;

void main() {
    gl_Position = draw.transform * vec4(position, 1.0);
    v_uv = uv;
    v_world = position;
    v_normal_sky = normal_sky;
    v_kind = modern ? draw.directional.w : 0.0;
    if (v_kind == 5.0 && draw.special.y != 0.0) {
        moveFoliage(v_world, v_normal_sky, uv, draw.ambient, draw.special);
        gl_Position = draw.transform * vec4(v_world, 1.0);
    }
    if (v_kind == 10.0 || v_kind == 26.0) {
        vec4 p = vec4(position, 1.0);
        vec3 n = v_normal_sky.xyz;
        v_world = vec3(dot(draw.ambient, p), dot(draw.special, p), dot(draw.bounce, p));
        v_normal_sky.xyz = vec3(dot(draw.ambient.xyz, n), dot(draw.special.xyz, n), dot(draw.bounce.xyz, n));
    }
    if (v_kind > 0.0) {
        v_color = color;
        return;
    }
    vec3 dn = vec3(draw.ambient.w, draw.special.w, draw.bounce.w);
    vec3 rgb = classic_region_light(color.rgb, normal_sky.w, normal_sky.xyz, draw.ambient.rgb,
                                    draw.special.rgb, draw.bounce.rgb, draw.directional.rgb, dn);
    v_color = vec4(rgb, color.a);
}
