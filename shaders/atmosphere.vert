#version 450
#extension GL_GOOGLE_include_directive : require

// The modern sky (render/sky_renderer.cpp): one triangle over the screen at the far plane (reverse Z: depth 0). The
// sunlight left along the sun's and the moon's directions is the same for every pixel, so it is worked out here.

#include "sky_scatter.glsl"

// The head of shaders/atmosphere.frag's block.
layout(push_constant) uniform Push {
    mat4 inverse_view_proj;
    vec4 to_sun; // w: haze in the air (Mie scale)
    vec4 params;
    vec4 haze;
    vec4 to_moon;
} pc;

layout(location = 0) out vec2 v_ndc;
#ifndef HAILSTONE_SKY_MARCH_ONLY
layout(location = 1) flat out vec3 v_sun_light;
layout(location = 2) flat out vec3 v_moon_light;
#endif

void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2)) * 2.0 - 1.0;
    v_ndc = p;
#ifndef HAILSTONE_SKY_MARCH_ONLY
    v_sun_light = sun_transmittance(normalize(pc.to_sun.xyz), pc.to_sun.w);
    v_moon_light = sun_transmittance(normalize(pc.to_moon.xyz), pc.to_sun.w);
#endif
    gl_Position = vec4(p, 0.0, 1.0);
}
