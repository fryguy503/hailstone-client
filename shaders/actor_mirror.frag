#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#include "texture_indexing.glsl"

// Characters into the water's reflection (render/actor_renderer.cpp draw_reflection, with actor_mirror.vert):
// dynamic_mirror.frag's colour with the characters' constants (actor_view.glsl). The objects keep dynamic_mirror.frag.

#include "actor_view.glsl"

#include "actor_textures.glsl"
#if !defined(HAILSTONE_ACTOR_IMAGES) && !defined(HAILSTONE_OPENGL)
layout(set = 0, binding = 3) uniform sampler2D textures[];
#endif
layout(location = 0) in vec2 v_uv;
layout(location = 1) in float v_height;
layout(location = 0) out vec4 result;

void main() {
    vec4 texel = texture(ACTOR_COLOUR(nonuniformEXT(pc.texture_index)), v_uv);
    if (v_height < 0.0 || texel.a < pc.material.x) discard;
    // actor_view.fog_color: the daylight, and the water's height.
    result = vec4(texel.rgb * texel.rgb * actor_view.fog_color.rgb * 0.25, 1.0);
}
