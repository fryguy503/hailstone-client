// The modern sky's single scattering in an Earth-like atmosphere, Rayleigh and Mie, marched along the view ray with
// the sunlight marched in to each step (after Nishita et al. 1993; the constants are Bruneton and Neyret's), and the
// mapping of the small table it is kept in (shaders/sky_lut.comp, read by shaders/atmosphere.frag; after Hillaire,
// "A Scalable and Production Ready Sky and Atmosphere Rendering Technique", 2020). The table keeps the two sums
// without their phase functions, which are applied at each pixel, so the glow round the sun stays sharp.
// render/atmosphere.cpp sky_radiance is the same model on the CPU. Also compiled by the CPU regression tests with GLM
// (tests/sky_lut_test.cpp).
#ifndef HAILSTONE_SKY_SCATTER_GLSL
#define HAILSTONE_SKY_SCATTER_GLSL

#ifdef __cplusplus
#define SKY_OUT(type) type&
#else
#define SKY_OUT(type) out type
#endif

const float kPi = 3.14159265f;
const float kPlanet = 6360e3f;
const float kTop = 6420e3f;
const vec3 kRayleigh = vec3(5.8e-6f, 13.5e-6f, 33.1e-6f);
// Ozone's absorption, carried with the Rayleigh density (render/atmosphere.cpp kOzone): without it single scattering
// leaves the horizon and the twilight sky green-yellow.
const vec3 kOzone = vec3(2.0e-6f, 5.6e-6f, 0.25e-6f);
const float kRayleighHeight = 8000.0f;
const float kMie = 21e-6f;
const float kMieHeight = 1200.0f;
const float kMieG = 0.76f;
// The sun's strength, scaled so the midday sky overhead is about the modern light's sky ambient
// (render/scene_lighting.cpp daylight).
const float kSun = 12.0f;

// Distance along the ray (from inside the sphere) to where it leaves a sphere about the planet's centre.
float exit_sphere(vec3 o, vec3 d, float r) {
    float b = dot(o, d);
    float c = dot(o, o) - r * r;
    return -b + sqrt(max(b * b - c, 0.0f));
}

// Whether the ray meets the planet in front of it.
bool hits_planet(vec3 o, vec3 d) {
    float b = dot(o, d);
    float c = dot(o, o) - kPlanet * kPlanet;
    return b < 0.0f && b * b - c > 0.0f;
}

// The sunlight scattered towards the eye along `dir` with the sun at `sun` (both unit, z up), Rayleigh and Mie apart
// and without their phase functions; `mie_scale` the haze in the air.
void sky_sums(vec3 dir, vec3 sun, float mie_scale, SKY_OUT(vec3) rayleigh, SKY_OUT(vec3) mie) {
    vec3 o = vec3(0.0f, 0.0f, kPlanet + 50.0f);
    float len = exit_sphere(o, dir, kTop);
    const int kSteps = 16;
    const int kLightSteps = 6;
    float seg = len / float(kSteps);
    vec3 sum_r = vec3(0.0f), sum_m = vec3(0.0f);
    float depth_r = 0.0f, depth_m = 0.0f;
    for (int i = 0; i < kSteps; ++i) {
        vec3 p = o + dir * (seg * (float(i) + 0.5f));
        float h = length(p) - kPlanet;
        float hr = exp(-h / kRayleighHeight) * seg;
        float hm = exp(-h / kMieHeight) * seg;
        depth_r += hr;
        depth_m += hm;
        if (hits_planet(p, sun)) continue; // in the planet's shadow
        float light_len = exit_sphere(p, sun, kTop);
        float lseg = light_len / float(kLightSteps);
        float light_r = 0.0f, light_m = 0.0f;
        for (int j = 0; j < kLightSteps; ++j) {
            vec3 q = p + sun * (lseg * (float(j) + 0.5f));
            float hq = max(length(q) - kPlanet, 0.0f);
            light_r += exp(-hq / kRayleighHeight) * lseg;
            light_m += exp(-hq / kMieHeight) * lseg;
        }
        vec3 tau = (kRayleigh + kOzone) * (depth_r + light_r) + kMie * mie_scale * 1.1f * (depth_m + light_m);
        vec3 att = exp(-tau);
        sum_r += att * hr;
        sum_m += att * hm;
    }
    rayleigh = kSun * sum_r * kRayleigh;
    mie = kSun * sum_m * kMie * mie_scale;
}

// The sky's light from sky_sums' two parts, `mu` the cosine of the angle between the view and the sun.
vec3 sky_phases(vec3 rayleigh, vec3 mie, float mu) {
    float phase_r = 3.0f / (16.0f * kPi) * (1.0f + mu * mu);
    float g2 = kMieG * kMieG;
    float phase_m = 3.0f / (8.0f * kPi) * ((1.0f - g2) * (1.0f + mu * mu)) /
                    ((2.0f + g2) * pow(abs(1.0f + g2 - 2.0f * kMieG * mu), 1.5f));
    return rayleigh * phase_r + mie * phase_m;
}

// The sunlight left after the air between here and space along `sun` (0 below the horizon): the sun disc's colour.
vec3 sun_transmittance(vec3 sun, float mie_scale) {
    vec3 o = vec3(0.0f, 0.0f, kPlanet + 50.0f);
    if (hits_planet(o, sun)) return vec3(0.0f);
    float len = exit_sphere(o, sun, kTop);
    const int kSteps = 8;
    float seg = len / float(kSteps);
    float depth_r = 0.0f, depth_m = 0.0f;
    for (int i = 0; i < kSteps; ++i) {
        float h = length(o + sun * (seg * (float(i) + 0.5f))) - kPlanet;
        depth_r += exp(-h / kRayleighHeight) * seg;
        depth_m += exp(-h / kMieHeight) * seg;
    }
    return exp(-((kRayleigh + kOzone) * depth_r + kMie * mie_scale * 1.1f * depth_m));
}

// ---- The table ----

// Across: the cosine of the view's bearing from the sun's (the sums are even about it, so they are smooth in it).
// Down: the view's height, its square root, so the rows crowd towards the horizon.
const ivec2 kSkyLutSize = ivec2(64, 128);
// The lowest view the sky is worked out for (dir.z): below it the ray is taken just above the horizon.
const float kSkyMinZ = 0.002f;

// The sun turned to bearing 0, as the table is made with it.
vec3 sky_lut_sun(vec3 sun) { return vec3(sqrt(sun.x * sun.x + sun.y * sun.y), 0.0f, sun.z); }

// The view direction texel `texel` holds, for the sun of sky_lut_sun.
vec3 sky_lut_direction(ivec2 texel) {
    float u = float(texel.x) / float(kSkyLutSize.x - 1);
    float v = float(texel.y) / float(kSkyLutSize.y - 1);
    float foot = sqrt(kSkyMinZ);
    float root = foot + v * (1.0f - foot);
    float z = min(root * root, 1.0f);
    float across = sqrt(max(1.0f - z * z, 0.0f));
    float c = 2.0f * u - 1.0f;
    return vec3(across * c, across * sqrt(max(1.0f - c * c, 0.0f)), z);
}

// The texture coordinate of view `dir` (unit, z at least 0) with the sun at `sun`: the ends of the mapping lie on the
// outer texels' centres.
vec2 sky_lut_coord(vec3 dir, vec3 sun) {
    float view_len = sqrt(dir.x * dir.x + dir.y * dir.y);
    float sun_len = sqrt(sun.x * sun.x + sun.y * sun.y);
    float c = 0.0f;
    if (view_len >= 1e-5f && sun_len >= 1e-5f) c = (dir.x * sun.x + dir.y * sun.y) / (view_len * sun_len);
    float foot = sqrt(kSkyMinZ);
    float u = clamp((c + 1.0f) * 0.5f, 0.0f, 1.0f);
    float v = clamp((sqrt(max(dir.z, 0.0f)) - foot) / (1.0f - foot), 0.0f, 1.0f);
    return vec2((u * float(kSkyLutSize.x - 1) + 0.5f) / float(kSkyLutSize.x),
                (v * float(kSkyLutSize.y - 1) + 0.5f) / float(kSkyLutSize.y));
}

#endif
