#ifndef HAILSTONE_ZONE_SURFACE_GLSL
#define HAILSTONE_ZONE_SURFACE_GLSL

// Sharpen transitions inside the local brightness range. A peak or trough
// already outside its neighbours must not get a brighter or darker rim.
float masonry_gain(float center, vec4 ring) {
    float lo = min(min(ring.x, ring.y), min(ring.z, ring.w));
    float hi = max(max(ring.x, ring.y), max(ring.z, ring.w));
    float mean = dot(ring, vec4(0.25f));
    float delta = clamp((center - mean) * 0.95f, min(lo - center, 0.0f), max(hi - center, 0.0f));
    float edge = 1.0f - smoothstep(0.35f, 0.72f, hi - lo);
    return clamp(delta / (center + 0.035f), -0.21f, 0.21f) * edge;
}

// Limit the gain in dark timber and suppress strong painted edges.
float timber_contrast(float sample_luma, float mean_luma) {
    float delta = (sample_luma - mean_luma) / (mean_luma + 0.06f);
    return clamp(delta * 0.68f, -0.13f, 0.13f) * (1.0f - smoothstep(0.26f, 0.65f, abs(delta)));
}

// One transform per world lattice point. Quarter turns preserve integer
// texture repeats where an EQG tile resets its detail coordinates.
vec4 terrain_transform(ivec2 corner) {
    uint h = uint(corner.x) * 73856093u ^ uint(corner.y) * 19349663u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    float sign_axis = (h & 1u) == 0u ? 1.0f : -1.0f;
    vec2 axis = (h & 2u) == 0u ? vec2(sign_axis, 0.0f) : vec2(0.0f, sign_axis);
    return vec4(axis, float((h >> 2) & 32767u) / 32768.0f, float(h >> 17) / 32768.0f);
}

vec2 terrain_turn(vec4 frame, vec2 p) {
    return vec2(frame.x * p.x - frame.y * p.y, frame.y * p.x + frame.x * p.y);
}

// Transfer weight only where two layers already meet. Pure texels
// remain pure and non-normalized author weights retain their total.
float terrain_transfer(float a, float b, float noise) {
    if (a <= 0.0f || b <= 0.0f) return 0.0f;
    return clamp(noise, -1.0f, 1.0f) * 0.56f * a * b / (a + b);
}

// MPL materials modulate the diffuse with a separately scaled coverage texture (SModel_Bump/Full).
vec3 surface_coverage_color(vec3 diffuse, vec3 coverage) {
    return clamp(2.0f * diffuse * coverage, 0.0f, 1.0f);
}

// SModelLava / SkinMeshLava: the scrolling secondary is lit by 1+bump; the primary alpha mixes in its lit colour.
vec3 surface_lava_color(vec3 primary_lit, vec3 secondary, float primary_alpha, float bump) {
    return mix(secondary * (1.0f + clamp(bump, 0.0f, 1.0f)), primary_lit, clamp(primary_alpha, 0.0f, 1.0f));
}

// EQG CBGG1/CBSG1/CBSGE1 channels: RG tangent normal with fixed Z=0.9, B added to ambient, A gloss in place of
// e_fGloss0 (checked in the player's SkinMeshCBSG1/CBSGE1 compiled shaders).
// Also compiled by the CPU regression tests with GLM's float operations (tests/lighting_test.cpp).
vec3 zone_surface_normal(vec4 texel, bool packed_channels) {
    return packed_channels ? vec3(texel.x * 2.0f - 1.0f, texel.y * 2.0f - 1.0f, 0.9f) : vec3(texel) * 2.0f - 1.0f;
}

// The highlight's strength: the material's e_fGloss0 (`fallback`), or for a packed map its alpha in place of it.
float zone_surface_gloss(vec4 texel, bool packed_channels, float fallback) {
    return packed_channels ? clamp(texel.w, 0.0f, 1.0f) : fallback;
}

// Modern light sources live above display white, as additive particles do: the gain is render::kParticleGlow's
// (render/particle_renderer.h; tests/lighting_test.cpp keeps them equal). Classic keeps the authored intensity.
float zone_emission_gain(bool modern) { return modern ? 2.5f : 1.0f; }

// `albedo` is linear in modern lighting, display RGB in classic. Emission is independent of baked light, sky share
// and shadow visibility; a missing/black glow mask adds nothing. The classic intensity 1 is not confirmed.
vec3 zone_surface_glow(vec3 albedo, float mask, bool modern) {
    return albedo * (clamp(mask, 0.0f, 1.0f) * zone_emission_gain(modern));
}

#endif
