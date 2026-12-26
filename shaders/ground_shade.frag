#version 450
#extension GL_GOOGLE_include_directive : require

#include "ao_half.glsl"
#include "ground_shade.glsl"

// The soft shade under characters, drawn at the AO image's size and multiplied into an image cleared to 1, which
// ao.frag multiplies into its term: the position is rebuilt from the depth of the scene pixel the AO texel stands for, as
// ao.frag does it.

layout(set = 0, binding = 0) uniform sampler2D depth_map;

layout(push_constant) uniform Push {
    vec4 projection; // tan_half_x, tan_half_y, depth terms (view depth = w / (d + z))
    vec4 up;         // the world's up in view space; w: 0 at full size, 1 at half size
} pc;

layout(location = 0) flat in vec4 i_feet;
layout(location = 1) flat in vec4 i_shape;
layout(location = 0) out float o_shade;

void main() {
    ivec2 size = textureSize(depth_map, 0);
    ivec2 texel = ivec2(gl_FragCoord.xy);
    ivec2 p = pc.up.w > 0.0 ? ao_half_pixel(texel, size) : texel;
    float depth = texelFetch(depth_map, p, 0).r;
    if (depth <= 0.0) discard; // the sky
    float z = pc.projection.w / (depth + pc.projection.z);
    vec2 ndc = (vec2(p) + 0.5) / vec2(size) * 2.0 - 1.0;
    vec3 rel = vec3(ndc.x * pc.projection.x * z, -ndc.y * pc.projection.y * z, -z) - i_feet.xyz;
    float above = dot(rel, pc.up.xyz);
    float across = sqrt(max(dot(rel, rel) - above * above, 0.0));
    o_shade = clamp(1.0 - i_shape.y * ground_shade_occlusion(i_feet.w, i_shape.x, across, above), 0.0, 1.0);
}
