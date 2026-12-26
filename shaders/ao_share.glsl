// The share of a pixel the AO may darken, kept in the scene image's alpha: 1 the whole pixel, 0 none of it. Negative on
// the zone's far ground and buildings with SMAA's calm distance on, where the size is the share (far_steady.glsl). Also
// compiled by the CPU tests with GLM.
#ifndef HAILSTONE_AO_SHARE_GLSL
#define HAILSTONE_AO_SHARE_GLSL

// How far the AO also darkens light that is not ambient.
const float kAoDirectShare = 0.6f;
// The added light whose luminance hides half the AO behind it (ao_added_cover).
const float kAoAddedHalfLight = 0.15f;

float ao_luminance(vec3 c) { return dot(c, vec3(0.2126f, 0.7152f, 0.0722f)); }

// `ambient` and `total`: the luminance of the ambient light and of all the light on the surface. `lit`: the surface
// as that light shows it, without highlights or glow. `through`: what the haze and the water let through of it
// (lighting.glsl g_haze_through). `shown`: the finished pixel.
float ao_light_share(float ambient, float total, vec3 lit, vec3 through, vec3 shown) {
    float part = total > 1e-6f ? clamp(ambient / total, 0.0f, 1.0f) : 1.0f;
    part = kAoDirectShare + (1.0f - kAoDirectShare) * part;
    float whole = ao_luminance(shown);
    return whole > 1e-6f ? clamp(part * ao_luminance(lit * through) / whole, 0.0f, 1.0f) : 1.0f;
}

// How far light added over the scene hides the AO behind it: an additive draw's alpha, its colour being `added`.
float ao_added_cover(vec3 added) {
    float l = ao_luminance(added);
    return l > 0.0f ? l / (l + kAoAddedHalfLight) : 0.0f;
}

#ifndef __cplusplus
// Which pass draws the pixel: 0 opaque (it writes the AO's share to the alpha), 1 blended and 2 additive (their alpha
// is what they add over it). The Vulkan pipelines set it (render/zone_renderer.cpp, actor_renderer.cpp,
// object_renderer.cpp); OpenGL sets the uniform.
#ifdef HAILSTONE_OPENGL
uniform int kScenePass;
#else
layout(constant_id = 6) const int kScenePass = 0;
#endif
#endif

#endif
