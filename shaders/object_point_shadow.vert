#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_LAYERED
#extension GL_ARB_shader_viewport_layer_array : require
#endif

#include "lighting.glsl"

// Doors and ground objects into one face of a light's shadow cube (render/object_renderer.cpp draw_point_shadow):
// object.vert's model matrix; the light and its radius in fog_color, kPointShadowFaceScale, kPointShadowNear and the
// face in camera_pos.xyz.
// HAILSTONE_LAYERED (object_point_shadow_layer.vert): one rendering holds several faces, and the draw picks its layer
// (VkContext::begin_point_shadow_layers), in camera_pos.w.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color;  // the light, its radius
    vec4 fog;        // alpha_ref in z
    vec4 camera_pos; // the face scale, the near distance, the face, the layer
    uint texture_index;
    uint instance; // index into the model matrices
} pc;

#ifdef HAILSTONE_OPENGL
// No storage buffers: the module binds the part's matrix as a block of its own (render/opengl/object_passes.inc).
layout(std140) uniform Instances { mat4 object_model; };
#define OBJECT_MODEL object_model
#else
layout(std430, set = 0, binding = 0) readonly buffer Instances {
    mat4 models[];
};
#define OBJECT_MODEL models[pc.instance]
#endif

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_from_light;

void main() {
    v_uv = in_uv;
    v_from_light = (OBJECT_MODEL * vec4(in_position, 1.0)).xyz - pc.fog_color.xyz;
    gl_Position = point_shadow_clip(v_from_light, uint(pc.camera_pos.z + 0.5), pc.camera_pos.x, pc.fog_color.w);
#ifdef HAILSTONE_LAYERED
    gl_Layer = int(pc.camera_pos.w + 0.5);
#endif
#ifdef HAILSTONE_CLIP_Y_UP
    // The Direct3D 12 module's (cmake/D3D12Shaders.cmake): its clip space has y up where Vulkan's has it down, so
    // the face's rows land where Vulkan's do, as its readers look them up (lighting.glsl point_shadow_at).
    gl_Position.y = -gl_Position.y;
#endif
}
