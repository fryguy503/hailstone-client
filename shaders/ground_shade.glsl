// The maths of the soft shade under characters: two spheres in the body over level
// ground, seen from a point on it. Included by ground_shade.frag, and compiled by the CPU tests with GLM
// (tests/ground_shade_test.cpp); src/render/ground_shade.cpp takes the reach and heights from here.
#ifndef HAILSTONE_GROUND_SHADE_GLSL
#define HAILSTONE_GROUND_SHADE_GLSL

// The sphere radius as a share of the body's height: the body's own radius is kept inside this band.
const float kGroundShadeMinRadius = 0.14f;
const float kGroundShadeMaxRadius = 0.195f;
// The two spheres: centre height as a share of the body's, and the upper one's radius against the lower's.
const float kGroundShadeLowCentre = 0.3f;
const float kGroundShadeHighCentre = 0.65f;
const float kGroundShadeHighRadius = 1.2f;
// Seen from above the shade ends this many radii from the feet, fading from this share of that reach.
const float kGroundShadeReachRadii = 4.0f;
const float kGroundShadeFadeFrom = 0.6f;
// Height above the feet, world units: full to kFullAbove, none from kNoneAbove up (both less for a tiny body,
// by the two shares of its height, so it is not shaded itself), and full down to -kFullBelow, none at -kNoneBelow.
const float kGroundShadeFullAbove = 0.5f;
const float kGroundShadeNoneAbove = 1.5f;
const float kGroundShadeFullAboveShare = 0.15f;
const float kGroundShadeNoneAboveShare = 0.45f;
const float kGroundShadeFullBelow = 1.0f;
const float kGroundShadeNoneBelow = 2.0f;

float ground_shade_radius(float radius, float height) {
    return clamp(radius, kGroundShadeMinRadius * height, kGroundShadeMaxRadius * height);
}

// A sphere's occlusion of level ground `across` from under its centre: n.l R^2 / d^2.
float ground_shade_sphere(float across, float centre_height, float radius) {
    float d2 = across * across + centre_height * centre_height;
    return min(centre_height * inversesqrt(d2) * radius * radius / d2, 1.0f);
}

// The occlusion (0 none) of a body `radius` wide and `height` high at a point `across` from its feet and `above`
// them.
float ground_shade_occlusion(float radius, float height, float across, float above) {
    float r = ground_shade_radius(radius, height);
    float low = ground_shade_sphere(across, kGroundShadeLowCentre * height, r);
    float high = ground_shade_sphere(across, kGroundShadeHighCentre * height, kGroundShadeHighRadius * r);
    float reach = kGroundShadeReachRadii * r;
    float full_up = min(kGroundShadeFullAbove, kGroundShadeFullAboveShare * height);
    float none_up = min(kGroundShadeNoneAbove, kGroundShadeNoneAboveShare * height);
    float level = (1.0f - smoothstep(full_up, none_up, above)) *
                  smoothstep(-kGroundShadeNoneBelow, -kGroundShadeFullBelow, above);
    return (1.0f - (1.0f - low) * (1.0f - high)) *
           (1.0f - smoothstep(kGroundShadeFadeFrom * reach, reach, across)) * level;
}

#endif
