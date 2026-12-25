#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#include "texture_indexing.glsl"

#ifdef HAILSTONE_OPENGL
// The block as object_mirror.vert declares it: the two stages of one program must agree on every member.
layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color;
    vec4 fog;
    vec4 camera_pos;
    uint texture_index;
    uint instance;
} pc;
#define daylight_height fog_color // the same vec4
#else
layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 daylight_height;
    vec4 fog;
    vec4 camera_pos;
    uint texture_index;
} pc;
#endif
#include "object_textures.glsl"
layout(location = 0) in vec2 v_uv;
layout(location = 1) in float v_height;
layout(location = 0) out vec4 result;

void main() {
    vec4 texel = texture(OBJECT_BASE(nonuniformEXT(pc.texture_index)), v_uv);
    if (v_height < 0.0 || texel.a < pc.fog.z) discard;
    result = vec4(texel.rgb * texel.rgb * pc.daylight_height.rgb * 0.25, 1.0);
}
