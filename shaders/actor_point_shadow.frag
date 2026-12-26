#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

#include "lighting.glsl"
#include "actor_surface.glsl"
#include "texture_indexing.glsl"

// Characters into a light's shadow cube (actor_point_shadow.vert): their distance from the light over its radius;
// alpha-tested parts (hair, cloaks) cast the shape of their texture.

#include "actor_view.glsl"

#include "actor_textures.glsl"
#if !defined(HAILSTONE_ACTOR_IMAGES) && !defined(HAILSTONE_OPENGL)
layout(set = 0, binding = 3) uniform sampler2D textures[];
#endif

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_from_light;

void main() {
    if (pc.material.x > 0.0 &&
        actor_shadow_alpha(ACTOR_IMAGE(pc.texture_index), uint(pc.material.z), v_uv) < pc.material.x)
        discard;
    float dist = length(v_from_light);
    if (dist < pc.material.y) discard;
    gl_FragDepth = dist / actor_view.fog_color.w;
}
