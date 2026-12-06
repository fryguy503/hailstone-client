#ifndef HAILSTONE_ACTOR_LAVA_GLSL
#define HAILSTONE_ACTOR_LAVA_GLSL

// SkinMeshLava2 scrolls Diffuse1 and Normal1 independently of the body maps.
vec4 actor_lava2_uvs(vec2 uv, vec4 slide, float time) {
    return vec4(uv, uv) + slide * time;
}

vec3 actor_lava2_normal(vec2 channels) {
    return normalize(vec3(2.0f * channels - vec2(1.0f), 0.9f));
}

// The stock material biases its tangent-space light toward the visible molten surface.
float actor_lava2_light(vec3 normal, vec3 light) {
    vec3 tilted = normalize(vec3(light.x, light.y + 0.3f, abs(light.z) + 0.4f));
    return 2.0f * clamp(dot(normal, tilted), 0.0f, 1.0f);
}

vec3 actor_lava2_color(vec3 body, vec3 molten, float body_mask, float molten_light) {
    return mix(molten * molten_light, body, clamp(body_mask, 0.0f, 1.0f));
}

#endif
