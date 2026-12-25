#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_LAYERED
#extension GL_ARB_shader_viewport_layer_array : require
#endif

#include "lighting.glsl"

// Characters into one face of a light's shadow cube (render/actor_renderer.cpp draw_point_shadow): actor.vert's
// skinning; the light and its radius in fog_color, the face in tint, kPointShadowFaceScale in camera_pos.x.
// The fragment shader takes the draw's near distance (render::actor_shadow_near) from the push block's material.y.
// HAILSTONE_LAYERED (actor_point_shadow_layer.vert): one rendering holds several faces, and the draw picks its layer
// (VkContext::begin_point_shadow_layers), in texture2.

#include "actor_view.glsl"

#ifdef HAILSTONE_OPENGL
#include "actor_bones.glsl"
#else
layout(std430, set = 0, binding = 0) readonly buffer Bones {
    mat4 bones[];
};
#endif

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in uvec4 in_bones;
layout(location = 4) in vec4 in_weights;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_from_light;

#ifndef HAILSTONE_OPENGL
// A bone, its index held inside the buffer: the device has no robustBufferAccess, so a model whose bone index ran past
// its palette (the loaders check them) would read past the buffer's end, which some drivers fault on.
mat4 bone_at(uint i) {
    return bones[min(i, uint(bones.length()) - 1u)];
}
#endif

void main() {
    mat4 bone = bone_at(pc.bone_offset + in_bones.x) * in_weights.x;
    if (in_weights.y > 0.0) bone += bone_at(pc.bone_offset + in_bones.y) * in_weights.y;
    if (in_weights.z > 0.0) bone += bone_at(pc.bone_offset + in_bones.z) * in_weights.z;
    if (in_weights.w > 0.0) bone += bone_at(pc.bone_offset + in_bones.w) * in_weights.w;
    v_uv = in_uv;
    v_from_light = (bone * vec4(in_position, 1.0)).xyz - actor_view.fog_color.xyz;
    gl_Position = point_shadow_clip(v_from_light, pc.tint, actor_view.camera_pos.x, actor_view.fog_color.w);
#ifdef HAILSTONE_LAYERED
    gl_Layer = int(pc.texture2);
#endif
#ifdef HAILSTONE_CLIP_Y_UP
    // The Direct3D 12 module's (cmake/D3D12Shaders.cmake): its clip space has y up where Vulkan's has it down, so
    // the face's rows land where Vulkan's do, as its readers look them up (lighting.glsl point_shadow_at).
    gl_Position.y = -gl_Position.y;
#endif
}
