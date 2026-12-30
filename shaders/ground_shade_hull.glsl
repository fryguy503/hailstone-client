// The octagonal prism around a character's shade (shaders/ground_shade.vert): everything outside it has
// ground_shade_occlusion 0. Included by ground_shade.vert, and compiled by the CPU tests with GLM
// (tests/ground_shade_test.cpp).
#ifndef HAILSTONE_GROUND_SHADE_HULL_GLSL
#define HAILSTONE_GROUND_SHADE_HULL_GLSL

#include "ground_shade.glsl"

// The sides' corners against their middle (cos(pi / 8)): a ring corner lies farther from the axis than a side face.
const float kGroundShadeHullSideCos = 0.9238795325112867f;
// A ring vertex turns an eighth of the way round the axis.
const float kGroundShadeHullTurn = 0.7853981633974483f;
const int kGroundShadeHullSides = 8;
// Six corners a side (two triangles); a cap is a six-triangle fan (18 corners).
const int kGroundShadeHullSideCorners = kGroundShadeHullSides * 6;
const int kGroundShadeHullCapCorners = 6 * 3;
const int kGroundShadeHullCorners = kGroundShadeHullSideCorners + 2 * kGroundShadeHullCapCorners;

// Half an AO texel at the prism's farthest point: an AO texel stands for a scene pixel beside its own centre
// (shaders/ao_half.glsl), so the prism grows by that much to cover every texel its shade can reach.
float ground_shade_hull_margin(float tan_half_x, float tan_half_y, float width, float height, vec3 feet, float reach) {
    return max(tan_half_x / width, tan_half_y / height) * (length(feet) + 2.0f * reach);
}

// Corner `v` (0 .. 83) of the prism around `feet` in view space, its sides `margin` out from the shade's reach:
// the 16 side triangles, then the top cap fan and the bottom cap fan. `axis` is the world's up in view space, `e1`
// and `e2` across it with e1 x e2 = axis; ring vertex i lies kGroundShadeHullTurn * i round the axis from e1
// towards e2, so each triangle's corners run counter-clockwise seen from outside the prism.
vec3 ground_shade_hull_corner(int v, vec3 feet, float radius, float height, float margin, vec3 axis, vec3 e1, vec3 e2) {
    const float reach = kGroundShadeReachRadii * ground_shade_radius(radius, height) + margin;
    const float ring_radius = reach / kGroundShadeHullSideCos;
    const float low = -kGroundShadeNoneBelow - margin;
    const float high = kGroundShadeNoneAbove + margin;
    int ring = 0;
    float up = low;
    if (v < kGroundShadeHullSideCorners) {
        const int face = v / 6;
        const int k = v - face * 6;
        const int next = (face + 1) % kGroundShadeHullSides;
        ring = k == 1 || k == 2 || k == 4 ? next : face;
        up = k == 2 || k == 4 || k == 5 ? high : low;
    } else if (v < kGroundShadeHullSideCorners + kGroundShadeHullCapCorners) {
        const int corner = v - kGroundShadeHullSideCorners;
        const int tri = corner / 3;
        const int k = corner - tri * 3;
        ring = k == 0 ? 0 : tri + k;
        up = high;
    } else {
        const int corner = v - (kGroundShadeHullSideCorners + kGroundShadeHullCapCorners);
        const int tri = corner / 3;
        const int k = corner - tri * 3;
        ring = k == 0 ? 0 : tri + 3 - k;
        up = low;
    }
    const float angle = kGroundShadeHullTurn * float(ring);
    return feet + axis * up + ring_radius * (cos(angle) * e1 + sin(angle) * e2);
}

#endif
