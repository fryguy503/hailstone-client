// The flora's and the lawn's shadow (flora.frag, lawn.frag, after their Lighting block).
#ifdef HAILSTONE_OPENGL
// The OpenGL module (render/opengl/backend.cpp): the sun's shadow map, an array of one layer, which the host's cascade
// matrices already land in the quarters of.
uniform sampler2DArrayShadow shadow_atlas;
#define BLADE_SHADOW_TAP(uv, layer, ref) texture(shadow_atlas, vec4(uv, 0.0, ref))
#else
layout(set = 1, binding = 0) uniform sampler2DArrayShadow shadow_map; // render/vk_context.h shadow_set
#define BLADE_SHADOW_TAP(uv, layer, ref) texture(shadow_map, vec4(uv, layer, ref))
#endif

// The sun's shadow at a blade: shadow_visibility's cascade and fade with one hardware-filtered comparison (grass is
// small and drawn by the thousand; its 3 x 3 grid would cost nine).
float blade_shadow(vec3 p) {
    if (lighting.shadow_params.x < 0.5) return 1.0;
    vec4 splits = lighting.shadow_splits;
    float depth = dot(p - lighting.shadow_origin.xyz, lighting.shadow_forward.xyz);
    int c = depth < splits.x ? 0 : depth < splits.y ? 1 : depth < splits.z ? 2 : depth < splits.w ? 3 : 4;
    if (c > 3) return 1.0;
    vec4 s = lighting.shadow_view_proj[c] * vec4(p + vec3(0.0, 0.0, lighting.shadow_texel[c] * 1.5), 1.0);
    vec3 q = s.xyz / s.w;
    float lit = BLADE_SHADOW_TAP(q.xy * 0.5 + 0.5, float(c), q.z);
    return mix(lit, 1.0, smoothstep(splits.w * 0.85, splits.w, depth));
}
