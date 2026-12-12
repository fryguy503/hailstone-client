#version 450
#extension GL_GOOGLE_include_directive : require

// Skinned character models: every vertex follows up to four bones. The bone matrices
// already include the instance's position, heading and scale.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color; // a: fog density
    vec4 fog; // start, end, alpha_ref, opacity
    vec4 camera_pos; // w: surface index and material flags (fragment shader)
    uint texture_index;
    uint bone_offset;
    uint tint; // 0xAARRGGBB; high byte 0 = none
    uint texture2; // SkinMeshLuclin's second texture (s_SamplerDiffuse1); 0xffffffff = none
} pc;

layout(std430, set = 0, binding = 0) readonly buffer Bones {
    mat4 bones[];
};

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in uvec4 in_bones;
layout(location = 4) in vec4 in_weights;
layout(location = 5) in vec2 in_uv2;
layout(location = 6) in vec4 in_tangent; // assets/mesh_tangents.h, in the skin space: xyz u, w handedness; 0: none

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec3 v_world;
layout(location = 2) out float v_light;
layout(location = 3) out float v_fog;
layout(location = 4) out vec3 v_normal; // world space (the modern lighting, actor.frag)
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 5) out vec4 v_now;    // the motion (shaders/motion.glsl): this frame's place, unjittered
layout(location = 6) out vec4 v_then;   // and the last frame's
#endif
layout(location = 7) out vec2 v_uv2;
layout(location = 8) out vec4 v_tangent; // world space (lighting.glsl tangent_frame)

#ifdef HAILSTONE_SCENE_MOTION
#define MOTION_SET 1
#include "motion.glsl"

// The last frame's bones sit kPrevBones after this frame's (render/actor_renderer.h kMaxBones).
const uint kPrevBones = 65536u;
#endif

// A bone, its index held inside the buffer: the device has no robustBufferAccess, so a model whose bone index ran past
// its palette (the loaders check them) would read past the buffer's end, which some drivers fault on.
mat4 bone_at(uint i) {
    return bones[min(i, uint(bones.length()) - 1u)];
}

mat4 skin(uint base) {
    mat4 bone = bone_at(base + in_bones.x) * in_weights.x;
    if (in_weights.y > 0.0) bone += bone_at(base + in_bones.y) * in_weights.y;
    if (in_weights.z > 0.0) bone += bone_at(base + in_bones.z) * in_weights.z;
    if (in_weights.w > 0.0) bone += bone_at(base + in_bones.w) * in_weights.w;
    return bone;
}

// The effects' fog (RegionC1 vs_1_1): per
// vertex, f = clamp((|eye - pos| - FogStart) FogRangeInv fFogRange, 0, fFogRange)
// with FogRangeInv = 1 / (end - start), fFogRange = 10, and
// oFog = exp(-(f FogDensity)^2) (1: no fog); the pixel is lerp(fog, colour, oFog).
float fog_factor(vec3 p) {
    float dist = length(pc.camera_pos.xyz - p);
    float range_inv = 1.0 / max(pc.fog.y - pc.fog.x, 1.0);
    float f = clamp((dist - pc.fog.x) * range_inv * 10.0, 0.0, 10.0);
    float x = f * pc.fog_color.a;
    return exp(-(x * x));
}

void main() {
    // One bone (WLD, weights 1,0,0,0) or up to four (EQG).
    mat4 bone = skin(pc.bone_offset);
    vec4 world = bone * vec4(in_position, 1.0);
#ifdef HAILSTONE_SCENE_MOTION
    if (temporal.info.x > 0.0)
        motion_clips(world.xyz, (skin(pc.bone_offset + kPrevBones) * vec4(in_position, 1.0)).xyz, v_now, v_then);
    else
        v_now = v_then = vec4(0.0, 0.0, 0.0, 1.0);
#endif
    vec3 n = mat3(bone) * in_normal;
    float len = length(n);
    n = len > 1e-6 ? n / len : vec3(0.0, 0.0, 1.0);
    // The classic lighting's shape (actor.frag): a soft key light from above, so a body lit by a flat ambient
    // still reads as round (0.7 .. 1).
    v_light = 0.85 + 0.15 * dot(n, normalize(vec3(0.4, 0.3, 0.85)));
    v_normal = n;
    // The tangent skinned as the normal is; its handedness turned where the skin mirrors (assets::add_character_tangents
    // stored it against the vertex's own skin).
    vec3 t = mat3(bone) * in_tangent.xyz;
    v_tangent = abs(in_tangent.w) > 0.5 && dot(t, t) > 0.0
        ? vec4(normalize(t), determinant(mat3(bone)) < 0.0 ? -in_tangent.w : in_tangent.w)
        : vec4(0.0);
    v_uv = in_uv;
    v_uv2 = in_uv2;
    v_world = world.xyz;
    v_fog = fog_factor(world.xyz);
    gl_Position = pc.view_proj * world;
}
