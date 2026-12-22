// The stretch of a line of sight that can hold the zone edge's fog at all (shaders/zone_fog.frag marches only that;
// render/zone_fog.h). Also compiled by the CPU regression tests with GLM (tests/zone_fog_test.cpp).
#ifndef HAILSTONE_ZONE_FOG_SPAN_GLSL
#define HAILSTONE_ZONE_FOG_SPAN_GLSL

// Round the camera there is never fog (render::kZoneFogClear).
const float kClear = 300.0f;

// The first and last distance along `dir` (unit length) from a camera `camera_z` high at which there can be fog: none
// within kClear, nor within `clear` across the ground (render::ZoneFogClear), nor above `z_top`, the highest the bank
// reaches anywhere. No fog at all where the first is not before the last. `reach`: where the march ends.
vec2 zone_fog_span(vec3 dir, float camera_z, float z_top, float clear, float reach) {
    float from = max(kClear, clear / max(length(vec2(dir.x, dir.y)), 1e-4f));
    float to = reach;
    if (camera_z > z_top) {
        if (dir.z >= 0.0f) return vec2(reach, reach); // level or up from over the bank: none
        from = max(from, (camera_z - z_top) / -dir.z);
    } else if (dir.z > 0.0f) {
        to = min(to, (z_top - camera_z) / dir.z);
    }
    return vec2(from, to);
}

#endif
