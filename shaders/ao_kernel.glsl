// Dimensionless AO kernel. Also compiled by the CPU regression tests with GLM's float operations.
#ifndef HAILSTONE_AO_KERNEL_GLSL
#define HAILSTONE_AO_KERNEL_GLSL

float ao_kernel_radius(float radius, float pixel_radius, float view_depth, float tan_half_y, float height) {
    return min(radius, pixel_radius * 2.0f * view_depth * tan_half_y / height);
}

float ao_sample(vec3 offset, vec3 normal, float radius, float bias) {
    float distance2 = dot(offset, offset);
    float falloff = max(1.0f - distance2 / (radius * radius), 0.0f);
    // Ignore almost coplanar samples. Unlike n.v / |v|^2, this angular term cannot grow as samples get closer.
    float cosine = (dot(offset, normal) - bias) * inversesqrt(max(distance2, 1e-8f));
    float horizon = clamp((cosine - 0.1f) / 0.9f, 0.0f, 1.0f);
    return falloff * falloff * falloff * horizon;
}

float ao_visibility(float sum, float intensity, float samples) {
    return clamp(1.0f - sum * intensity / samples, 0.0f, 1.0f);
}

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
