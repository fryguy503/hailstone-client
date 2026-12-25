#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_LAYERED
#extension GL_ARB_shader_viewport_layer_array : require
#endif

#include "lighting.glsl"
#include "zone_motion.glsl"

// Zone geometry into one face of a light's shadow cube (render/zone_renderer.cpp draw_point_shadow): the light and
// its radius in slide, the face in tex2.w, kPointShadowFaceScale and kPointShadowNear in extra.xy. Wind stays
// at rest. Animated scenery is drawn over the cache at the same pose as the scene.
// HAILSTONE_LAYERED (zone_point_shadow_layer.vert): one rendering holds several faces, and the draw picks its layer
// (VkContext::begin_point_shadow_layers), in tex2.z.

layout(push_constant) uniform Push {
    uvec4 tex;
    uvec4 tex2; // slot 4, mode, the layer, face
    vec4 params; // alpha_ref, ...
    vec4 slide;  // the light, its radius
    vec4 extra;  // the face scale, the near distance
    vec4 extra2;
    vec4 extra3;
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 12) in vec4 in_normal_row1;
layout(location = 8) in vec4 in_row0; // an instanced model's placement (zone.vert)
layout(location = 9) in vec4 in_row1;
layout(location = 10) in vec4 in_row2;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_from_light;

void main() {
    v_uv = in_uv;
    const int motion = vertex_motion(in_normal_row1.w);
    v_from_light = instance_point(motion_point(in_position, motion, 0), in_row0, in_row1, in_row2) - pc.slide.xyz;
    gl_Position = point_shadow_clip(v_from_light, pc.tex2.w, pc.extra.x, pc.slide.w);
#ifdef HAILSTONE_LAYERED
    gl_Layer = int(pc.tex2.z);
#endif
#ifdef HAILSTONE_CLIP_Y_UP
    // The Direct3D 12 module's (cmake/D3D12Shaders.cmake): its clip space has y up where Vulkan's has it down, so
    // the face's rows land where Vulkan's do, as its readers look them up (lighting.glsl point_shadow_at).
    gl_Position.y = -gl_Position.y;
#endif
}
