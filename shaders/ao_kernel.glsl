// Dimensionless AO kernel. Also compiled by the CPU regression tests with GLM's float operations.
#ifndef HAILSTONE_AO_KERNEL_GLSL
#define HAILSTONE_AO_KERNEL_GLSL

float ao_kernel_radius(float radius, float pixel_radius, float view_depth, float tan_half_y, float height) {
    return min(radius, pixel_radius * 2.0f * view_depth * tan_half_y / height);
}

// How dark the AO is. The falloff and the curve are fitted on the CPU (tests/ao_kernel_test.cpp) to the open corner
// of a floor and a tall wall, where a wall within the radius hides 48 % of the sky at its foot and 7 % at three
// quarters of the radius.

// The curve's slope at no occlusion: steeper shows the 8-bit steps and the pattern.
const float kAoToneSlope = 3.0f;
// One grey for every surface, for the light it throws back into its own creases (Jimenez et al. 2016).
const float kAoBounceAlbedo = 0.3f;
// The occlusion against that fit: a little darker than the sky alone would make it, so creases read in the game.
const float kAoDarkness = 1.3f;

// The weight of a sample at `a` (0..1) of the radius from its pixel: 1 - a^8, as ao_tone_sample falls off.
float ao_tone_weight(float a) {
    float a4 = a * a * a * a;
    return max(1.0f - a4 * a4, 0.0f);
}

// One spiral sample's occlusion, 0..1: full over most of the radius.
float ao_tone_sample(vec3 offset, vec3 normal, float radius, float bias) {
    float distance2 = dot(offset, offset);
    // Ignore almost coplanar samples. Unlike n.v / |v|^2, this angular term cannot grow as samples get closer.
    float cosine = (dot(offset, normal) - bias) * inversesqrt(max(distance2, 1e-8f));
    float horizon = clamp((cosine - 0.1f) / 0.9f, 0.0f, 1.0f);
    return ao_tone_weight(sqrt(distance2) / radius) * horizon;
}

// The visibility of one turn of the spiral from its mean occlusion per sample, before bounce and darkness. It is
// steep where there is little occlusion and levels off where there is much.
float ao_tone_curve(float mean) {
    float x = kAoToneSlope * mean;
    return 1.0f - x * inversesqrt(1.0f + x * x);
}

// The visibility with the light bounced between the surfaces around added: never darker than `visible`.
float ao_tone_bounce(float visible) {
    float a = 2.0404f * kAoBounceAlbedo - 0.3324f;
    float b = -4.7951f * kAoBounceAlbedo + 0.6417f;
    float c = 2.7552f * kAoBounceAlbedo + 0.6903f;
    return max(visible, ((visible * a + b) * visible + c) * visible);
}

// The visibility for the horizon AO's cosine-weighted visibility. `darkness`: 1 as it comes, 0 none, 2 twice the
// occlusion.
float ao_tone_horizon(float visible, float darkness) {
    return clamp(1.0f - (1.0f - ao_tone_bounce(visible)) * darkness, 0.0f, 1.0f);
}

// The visibility for the spiral's mean occlusion per sample.
float ao_tone_spiral(float mean, float darkness) { return ao_tone_horizon(ao_tone_curve(mean), darkness); }

// The spiral at the picture's edge. The most the samples inside the picture stand in for those outside it: with less
// than a third of the weight seen, a few samples would decide the whole term.
const float kAoEdgeMaxFill = 3.0f;

// What the sum of the samples inside the picture is multiplied by: `seen` their weight, `all` every sample's.
float ao_edge_fill(float seen, float all) { return all / max(seen, all / kAoEdgeMaxFill); }

// How much of the occlusion a surface `view_depth` units away keeps: the fade in the distance starts at half of
// `fade_end` (render/ao_view.h) and ends there.
float ao_far_fade(float view_depth, float fade_end) {
    float start = fade_end * 0.5f;
    float t = clamp((view_depth - start) / max(fade_end - start, 1e-3f), 0.0f, 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

// The surface normal is taken from two pixels on each side (after Wu, "Improved normal reconstruction from depth",
// 2020). Which side of one axis holds the pixel's surface: true for the left (lower coordinate). The raw depth values
// at -2, -1, 0, +1, +2 pixels: on a plane they are linear in the picture, so each side's line carried on to the pixel
// meets its depth if that side lies on the same surface. 0 is the sky or outside the picture: a side whose next
// pixel is that is never chosen while the other has a surface.
bool ao_normal_left(float left2, float left1, float centre, float right1, float right2) {
    if (right1 <= 0.0f) return left1 > 0.0f;
    if (left1 <= 0.0f) return false;
    return abs(2.0f * left1 - left2 - centre) <= abs(2.0f * right1 - right2 - centre);
}

// The horizon AO's solid occluders count in full up to this share of the squared radius (the grass one from 0.2).
const float kAoSolidFalloffStart = 0.5f;

// How much of the occlusion a surface `view_depth` units from the camera keeps. Close up the pixel cap shrinks the
// kernel to about a tenth of the depth, small enough to find every fold of a low-poly face (an erudite's brow
// groove, the cheeks) that its smoothed normals hide; so the AO fades out between 12 and 4 units.
float ao_close_fade(float view_depth) {
    float t = clamp((view_depth - 4.0f) / 8.0f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Grass under GTAO. A blade a pixel wide in front of a pixel would hide as much of its sky as a wall does, so the
// shading flipped every time a blade crossed a sample: the lawn shimmered. Where the depth keeps turning back between
// a pixel's samples, an occluder's distance in front of the surface counts this many times over, which fades it out.
const float kAoThinAhead = 8.0f;

// Whether the depth turned back between two steps along a direction, by more than a twentieth of the kernel both ways.
bool ao_turns(float last_step, float this_step, float radius) {
    return last_step * this_step < 0.0f && min(abs(last_step), abs(this_step)) > 0.05f * radius;
}

// How far a pixel is taken as grass, from its turns over all directions. A lone post or edge gives one or so.
float ao_thin_share(float turns) { return smoothstep(0.5f, 2.5f, turns); }

// Integral of the cosine-weighted visible arc on one side of a GTAO slice.
// The opposite side uses the opposite signed horizon angle.
float ao_arc(float h, float n) {
    h = clamp(h, n - 1.57079633f, n + 1.57079633f);
    return 0.25f * (cos(n) - cos(2.0f * h - n) + 2.0f * h * sin(n));
}

#endif
