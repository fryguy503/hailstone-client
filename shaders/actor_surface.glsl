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
#ifdef HAILSTONE_OPENGL
// OpenGL 3.3 and WebGL 2 have no storage buffers: the module binds each draw's surface and lamp record in Instances
// and only SceneLighting in Lighting.
struct ActorLampRecord {
    uvec4 header;
    vec4 harmonics[9];
    uvec4 lamps[4];
    vec4 shares[4];
};
layout(std140) uniform Instances {
    ActorSurface actor_surface;
    ActorLampRecord actor_lamp;
};
layout(std430, set = 0, binding = 1) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
} lighting;
#define ACTOR_SURFACE(i) actor_surface
#else
layout(std430, set = 0, binding = 1) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
    ActorSurface surfaces[];
} lighting;
#define ACTOR_SURFACE(i) lighting.surfaces[i]
#endif
#endif

// Additional scattered sunlight, in linear space. The softer materials
// return their own colour, even at grazing angles. No view-dependent rim.
vec3 actor_material_light(ActorSurface surface, vec3 base, float nl, float nh) {
    int kind = int((surface.slots.z >> 11u) & 7u);
    float diffuse = clamp(nl, 0.0f, 1.0f);
    float h = clamp(nh, 0.0f, 1.0f);
    if (kind == 1) return base * (0.055f * diffuse);
    if (kind == 2) return (base + vec3(0.15f)) * (0.17f * diffuse * pow(h, 18.0f));
    if (kind == 3) return (base + vec3(0.25f)) * (0.52f * diffuse * pow(h, 56.0f));
    float wrap = clamp((nl + 0.45f) / 1.45f, 0.0f, 1.0f) - diffuse;
    if (kind == 4) return base * vec3(0.36f, 0.16f, 0.09f) * wrap;
    if (kind == 5) return base * (0.25f * wrap + 0.08f * diffuse * h);
    return vec3(0.0f);
}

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

// A missing material map is common on fur, hair and cloth. Only an authored
// gloss or a pack roughness map warrants a sky reflection. Keep the broad
// sky approximation faint at grazing angles, especially on rough surfaces.
float actor_sky_weight(ActorSurface surface, float gloss, float pack_roughness, float facing) {
    if ((surface.slots.z & 2u) != 0u) return 0.0f; // equipment_shine uses its own environment
    float smoothness = (surface.slots.z & 1u) != 0u ? clamp(gloss, 0.0f, 1.0f) : 1.0f - pack_roughness;
    float edge = 1.0f - clamp(facing, 0.0f, 1.0f);
    float edge2 = edge * edge;
    return smoothness * smoothness * (0.04f + 0.24f * edge2 * edge2 * edge);
}

#ifndef __cplusplus
#include "actor_textures.glsl"
float actor_shadow_alpha(ACTOR_MAP image, uint index, vec2 uv) {
    ActorSurface surface = ACTOR_SURFACE(index);
    if ((surface.slots.z & (64u | 1024u)) != 0u) return 1.0;
    // The animated tint multiplies both alpha and the threshold in actor.frag. Hidden parts are skipped on CPU.
    return texture(ACTOR_SAMPLED(image), actor_alpha_uv(surface, uv, lighting.time.w)).a;
}
#endif
