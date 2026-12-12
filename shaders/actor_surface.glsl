// The same material table and texture tracks for a character and its shadow silhouettes.
#ifndef __cplusplus
struct ActorSurface {
    vec4 params; // shininess, gloss, environment strength, coverage UV scale
    uvec4 slots; // native normal, environment/Lava2 normal, flags, coverage/second diffuse/banner cloth tint
    vec4 slide; // authored colour and alpha UV velocities
    vec4 tint;  // flags 256: an M2 batch's colour and alpha this frame
    vec4 uv_u;  // flags 256: its texture coordinates' transform, row by row
    vec4 uv_v;
};
layout(std430, set = 0, binding = 1) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
    ActorSurface surfaces[];
} lighting;
#endif

vec2 actor_color_uv(ActorSurface surface, vec2 uv, float seconds) {
    if ((surface.slots.z & 256u) != 0u) {
        vec3 p = vec3(uv, 1.0f);
        return vec2(dot(vec3(surface.uv_u), p), dot(vec3(surface.uv_v), p));
    }
    if ((surface.slots.z & (32u | 64u)) != 0u)
        return uv + vec2(surface.slide.x, surface.slide.y) * seconds;
    return uv;
}

vec2 actor_alpha_uv(ActorSurface surface, vec2 uv, float seconds) {
    if ((surface.slots.z & 32u) != 0u) return uv + vec2(surface.slide.z, surface.slide.w) * seconds;
    return actor_color_uv(surface, uv, seconds);
}

#ifndef __cplusplus
float actor_shadow_alpha(sampler2D image, uint index, vec2 uv) {
    ActorSurface surface = lighting.surfaces[index];
    if ((surface.slots.z & (64u | 1024u)) != 0u) return 1.0;
    // The animated tint multiplies both alpha and the threshold in actor.frag. Hidden parts are skipped on CPU.
    return texture(image, actor_alpha_uv(surface, uv, lighting.time.w)).a;
}
#endif
