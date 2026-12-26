// Contact shadows by the sun or moon itself, and one bounce of diffuse light (post.frag, temporal_prep.frag).
// tests/contact_sun_test.cpp compiles the functions above the `__cplusplus` guard with GLM.

// The direction to the light in position_at()'s space (x right, y DOWN, z towards the viewer) from what
// render/contact_sun.h packed (view space, y up): 1 + x + 4096 y of its octahedral map. Not for 0 (no light).
vec3 contact_sun_ray(float packed_sun) {
    uint v = uint(packed_sun) - 1u;
    float x = float(v & 4095u) / 4095.0f * 2.0f - 1.0f;
    float y = float(v >> 12u) / 4095.0f * 2.0f - 1.0f;
    float z = 1.0f - abs(x) - abs(y);
    if (z < 0.0f) { // the half away from the viewer is folded over the corners
        float folded = (1.0f - abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        y = (1.0f - abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = folded;
    }
    return normalize(vec3(x, -y, z));
}

// The share of a pixel's direct light in full sun, about, and the share of direct light the AO darkens all the same
// (shaders/ao_share.glsl's kAoDirectShare): the scene's alpha is that plus the rest times the ambient part.
const float kContactFullSun = 0.6f;
const float kContactDirectShare = 0.6f;

// The share of the pixel's colour a contact shadow takes away, from the scene's alpha: a quarter of `shade` in full
// sun, less where the light is more ambient.
float contact_darkening(float shade, float alpha) {
    float direct = clamp((1.0f - alpha) / (1.0f - kContactDirectShare), 0.0f, 1.0f);
    return shade * 0.25f * min(direct / kContactFullSun, 1.0f);
}

// The alpha contact_darkening gets. A negative `packed_sun` says the scene's alpha is not a share (OpenGL with MSAA:
// it is coverage there): no ambient share then, and the sun is abs(packed_sun).
float contact_alpha(float packed_sun, float alpha) { return packed_sun < 0.0f ? 0.0f : alpha; }

#ifndef __cplusplus
// Positions in view space with y down. Sample depth at its own resolution, even
// when the scene has already passed through the temporal upscaler.
vec3 position_at(vec2 uv) {
    float z = view_depth(textureLod(depth_map, uv, 0.0).r);
    return vec3((2.0 * uv - 1.0) * pc.offset.zw * z, -z);
}

vec3 near_delta(vec2 uv, vec2 step_uv, vec3 P) {
    vec3 a = position_at(uv + step_uv) - P;
    vec3 b = P - position_at(uv - step_uv);
    return abs(a.z) < abs(b.z) ? a : b;
}

// `packed_sun`: render/contact_sun.h, 0 none. `alpha`: the scene's at this pixel.
vec3 indirect_light(ivec2 p, vec3 c, float far_plane, float phase, int taps, float packed_sun, float alpha) {
    vec2 uv = (vec2(p) + 0.5) / vec2(textureSize(scene, 0));
    vec3 P = position_at(uv);
    if (-P.z >= min(far_plane, 320.0)) return c;
    vec2 pixel = 1.0 / vec2(textureSize(depth_map, 0));
    vec3 n = cross(near_delta(uv, vec2(pixel.x, 0), P), near_delta(uv, vec2(0, pixel.y), P));
    n *= inversesqrt(max(dot(n,n), 1e-18));
    if (dot(n, P) > 0.0) n = -n;
    vec3 bounce = vec3(0);
    // One diffuse bounce from already lit surfaces in a six-unit neighbourhood.
    vec2 radius = min(vec2(0.075), 3.0 / (-P.z * pc.offset.zw));
    for (int i = 0; i < taps; ++i) {
        float a = phase + 2.39996 * float(i);
        vec2 q = uv + vec2(cos(a), sin(a)) * radius * (float(i+1) / float(taps));
        if (any(lessThan(q, vec2(0))) || any(greaterThan(q, vec2(1)))) continue;
        vec3 delta = position_at(q) - P;
        float d2 = max(dot(delta,delta), 1e-5);
        float weight = max(dot(n, delta) * inversesqrt(d2) - 0.08, 0.0) * max(1.0 - d2/36.0, 0.0);
        // A closer surface between the taps occludes the bounce. Compare
        // against the perspective-correct depth at the screen midpoint.
        if (pc.sun.w > 0.5 && weight > 0.0) {
            float z = P.z + delta.z;
            float mid = 2.0 * P.z * z / (P.z + z);
            float blocker = position_at((uv + q) * 0.5).z - mid;
            weight *= 1.0 - smoothstep(0.12, 0.48, blocker);
        }
        bounce += min(textureLod(scene, q, 0.0).rgb, vec3(2)) * weight;
    }
    // Towards the light; zero marches nothing.
    vec3 L = packed_sun > 0.0 ? contact_sun_ray(packed_sun) : vec3(0);
    float shade = 0.0;
    for (int j = 1; j <= 8 && dot(n, L) > 0.0; ++j) {
        vec3 S = P + n * 0.025 + L * (float(j) * 0.12);
        if (S.z >= -0.01) break;
        vec2 q = 0.5 - S.xy / (2.0 * S.z * pc.offset.zw);
        if (any(lessThan(q, vec2(0))) || any(greaterThan(q, vec2(1)))) break;
        float gap = position_at(q).z - S.z;
        if (gap > 0.025 && gap < 0.24) {
            shade = max(dot(n, L), 0.0) * (1.0 - float(j) / 9.0);
            break;
        }
    }
    return c + (1.0 - smoothstep(160.0, 320.0, -P.z)) *
               (bounce * (0.32 / float(taps)) * sqrt(clamp(c, 0.0, 1.0)) - c * contact_darkening(shade, alpha));
}
#endif // __cplusplus
