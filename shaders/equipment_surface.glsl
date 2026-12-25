// Common to held and dropped EQG equipment. Include after declaring the material samplers and varyings.
#ifndef ACTOR_TEXTURE
#define ACTOR_TEXTURE(i) textures[i] // the objects' (object.frag); the characters' is actor_textures.glsl
#endif
bool actor_surface_frame(vec3 n, out vec3 t, out vec3 b) {
    vec3 dp1 = dFdx(v_world), dp2 = dFdy(v_world);
    vec2 duv1 = dFdx(v_uv), duv2 = dFdy(v_uv);
    // The mesh's own frame where its triangle has one (assets/mesh_tangents.h); else the screen derivatives'.
    if (tangent_frame(n, v_tangent, t, b)) return true;
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    t = dp2perp * duv1.x + dp1perp * duv2.x;
    b = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = max(dot(t, t), dot(b, b));
    if (!(scale > 1e-20)) return false;
    float inv = inversesqrt(scale) * frame_side(dp1, dp2, n); // +u, +v under Vulkan's window y
    t *= inv;
    b *= inv;
    return true;
}

vec3 armor_normal_vector(vec3 n, vec3 m) {
    vec3 t, b;
    // No tangent frame (collapsed UVs, a helper pixel): the surface's own normal. Not n * m.z, which a map's
    // negative z (lava's dark blue, an RGB map's low blue) would turn to face away.
    if (!actor_surface_frame(n, t, b)) return n;
    return t * m.x + b * m.y + n * m.z;
}

// In Lava2, Normal0 stores the body normal's RG, B illumination and A gloss with Z fixed to 0.8.
vec3 armor_normal(vec3 n, vec4 texel, bool packed_channels, bool lava2) {
    vec3 tangent_normal = zone_surface_normal(texel, packed_channels);
    if (lava2) tangent_normal.z = 0.8;
    vec3 mapped = armor_normal_vector(n, tangent_normal);
    float len = length(mapped);
    return len > 1e-6 ? mapped / len : n;
}

vec2 armor_environment_uv(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-6);
    vec2 p = d.z >= 0.0 ? d.xy : (1.0 - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return p * 0.5 + 0.5;
}

vec3 equipment_shine(vec4 params, uvec4 slots, vec3 n, vec3 view, float sun, float gloss) {
    vec3 shine = vec3(0.0);
    if ((slots.z & 1u) != 0u) {
        vec3 halfway = view + lighting.to_light.xyz;
        float len = length(halfway);
        vec3 h = len > 1e-6 ? halfway / len : n;
        float power = params.x;
        if (lighting.detail.x > 0.5) {
            // GGX, Smith visibility and Schlick Fresnel on authored glossy parts.
            float nv = max(dot(n, view), 0.001);
            float nl = max(dot(n, lighting.to_light.xyz), 0.0);
            float nh = clamp(dot(n, h), 0.0, 1.0);
            float a = clamp(sqrt(2.0 / (power + 2.0)) + (1.0 - gloss) * 0.2, 0.065, 1.0);
            float a2 = a * a;
            float d = 1.0 + (a2 - 1.0) * nh * nh;
            float distribution = a2 / (3.141593 * d * d);
            float visibility = 0.5 / max(nl * mix(nv, 1.0, a) + nv * mix(nl, 1.0, a), 0.001);
            float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(view, h), 0.0, 1.0), 5.0);
            shine += lighting.light.rgb * sun * nl * distribution * visibility * fresnel * gloss;
        } else shine += lighting.light.rgb * sun * max(dot(n, lighting.to_light.xyz), 0.0) *
                 pow(max(dot(n, h), 0.0), power) * gloss * (power + 8.0) / 25.0;
    }
    if ((slots.z & 2u) != 0u && slots.y != 0u) {
        vec3 r = reflect(-view, n);
        float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(n, view), 0.0, 1.0), 5.0);
        vec3 environment = to_linear(textureLod(ACTOR_TEXTURE(slots.y), armor_environment_uv(r), 0.5).rgb);
        shine += environment * min(params.z, 1.0) * mix(0.25, 1.0, fresnel);
    }
    return shine;
}
