#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

#include "texture_indexing.glsl"

// Doors and ground objects into a shadow cascade (render/object_renderer.cpp draw_shadow, with object_shadow.vert):
// alpha-tested parts (grates, railings) cast the shape of their texture.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color;
    vec4 fog; // alpha_ref in z
    vec4 camera_pos;
    uint texture_index;
    uint instance;
} pc;

#include "object_textures.glsl"

layout(location = 0) in vec2 v_uv;

void main() {
    if (pc.fog.z > 0.0 && texture(OBJECT_TEXTURE(pc.texture_index), v_uv).a < pc.fog.z) discard;
}
