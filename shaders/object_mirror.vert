#version 450

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color;
    vec4 fog; // alpha_ref in z
    vec4 camera_pos;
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
layout(location = 1) out float v_height;

void main() {
    v_uv = in_uv;
    vec4 world = (OBJECT_MODEL * vec4(in_position, 1.0));
    v_height = world.z - pc.fog_color.w;
    gl_Position = pc.view_proj * world;
}
