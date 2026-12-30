#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_HALF
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
#ifdef HAILSTONE_SHADOW_LEVEL_ZERO
#extension GL_EXT_texture_shadow_lod : require
#endif

#include "texture_indexing.glsl"

#include "lighting.glsl"
#include "coverage.glsl"
#include "weather.glsl"
#include "zone_surface.glsl"
#include "detail_fade.glsl"
#include "ao_share.glsl"

// Zone geometry pixels by the original's effect:
//   0 classic region effects (RegionC1 / RegionOld*): texture x lit colour
//   1 heightmap terrain tiles (Terrain_NoDetail, _1Detail .. _3Detail)
//   2 RegionWaterFall   3 RegionLava (and Lava2)   4 RegionTerrain (EQG .ter)
//   5 RegionWater (and LavaH), without the environment reflection
//   6 a classic region's detail pass (RegionOldDetailSingle / RegionOldDetailPalette): texture x lit colour,
//     alpha the pass's vertex alpha (v_color2.a), the texture's alpha not read

#include "zone_textures.glsl"
layout(set = 2, binding = 0) uniform sampler2DArrayShadow shadow_map; // render/vk_context.h shadow_set
layout(set = 2, binding = 1) uniform sampler2D scene_color; // VkContext::begin_translucent's copies (kWaterCopies)
layout(set = 2, binding = 2) uniform sampler2D scene_depth;
#ifndef HAILSTONE_OPENGL
layout(set = 2, binding = 3) uniform sampler2DArray water_map; // the shadow map's depths: the water map's
#else
#define water_map 1.0
#endif
layout(set = 2, binding = 4) uniform sampler2DArrayShadow point_map; // the zone lights' cubes (render/point_shadows.h)

layout(set = 1, binding = 0) uniform Scene {
    mat4 view_proj;
    vec4 fog_color;
    vec4 fog;        // start, end, k = fmod(a_fTime, 100) in seconds, density
    vec4 camera_pos;
    SCENE_LIGHTING_FIELDS
#ifdef HAILSTONE_FAR_STEADY
    vec4 far_jitter; // zone.vert's
#endif
} scene;

#ifdef HAILSTONE_FAR_STEADY
#include "far_steady.glsl"
layout(location = 14) in float v_far; // zone.vert
#endif

#define TERRAIN_LAMP_GRID
#define LAMP_GRID_SET 1
#include "light_grid.glsl"

layout(push_constant) uniform Push {
    uvec4 tex;
    uvec4 tex2;   // slot 4, mode, flags, a texture pack's maps (normal slot | roughness slot << 16; 0 = none)
    vec4 params;  // alpha_ref, opacity, coverage scale, a texture pack's height map slot (relief)
    vec4 slide;
    vec4 extra;
    vec4 extra2;
    vec4 extra3;
    vec4 extra4; // water: the reflection colour (rgb) and amount (a)
} pc;

layout(location = 0) in vec2 v_uv_in;
layout(location = 1) in vec4 v_light;
layout(location = 2) in vec3 v_world;
layout(location = 3) in vec2 v_uv2;
layout(location = 4) in vec4 v_color;
layout(location = 5) in vec4 v_color2;
layout(location = 6) in vec3 v_normal;
layout(location = 7) in float v_fog; // oFog (zone.vert)
layout(location = 8) in vec3 v_point; // the MPL point light term (in v_light; modern light), or the classic detail
                                      // layer's light for ground that reads its layers itself (plain classic)
layout(location = 9) in vec3 v_rest; // the plants at rest, as the lights' shadow cubes hold them (point_shadow_at)
layout(location = 10) flat in vec3 v_flat; // zone.vert: x a level of detail's fades, yz the ground's detail layers

#ifdef HAILSTONE_SCENE_MOTION
layout(location = 11) in vec4 v_now;
layout(location = 12) in vec4 v_then;
#endif
layout(location = 13) in vec4 v_tangent; // zone.vert: the mesh's tangent frame (lighting.glsl tangent_frame)

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 1) out vec2 o_motion;   // the opaque pass's (render/vk_context.h SceneOutput)
layout(location = 2) out float o_reactive; // the blended and additive passes' (water, glass, glows)

#include "motion.glsl"
#endif

// The zone's light in a pass of its own (render/zone_light_pass.h, ZoneRenderer::draw_light). kLightOnly: this
// pipeline writes the pixel's modern light without the sun's direct term (modern_light) and nothing else, over the
// depth pre-pass at a coarser shading rate, built from zone_light.frag (this file without the sample mask write,
// HAILSTONE_ZONE_LIGHT). It has no discard and writes no sample mask (the pre-pass made those cuts, and a sample mask
// would hold some drivers' rate at 1 x 1). kLightFetched: this one reads that light at its pixel
// (zone_light) and adds the sun's direct term and its shadow at full rate (fetched_light).
// With both constants false, the same mask-free build also shades solid opaque draws in full. Their depth
// can be tested and written before lighting because no pixel can be discarded (ZoneRenderer::depth_is_solid).
layout(constant_id = 2) const bool kLightOnly = false;
layout(constant_id = 3) const bool kLightFetched = false;

#ifdef HAILSTONE_TILE
#define GROUND_RINGS_SET 2
#include "ground_rings.glsl"

// The plain surfaces' pipelines (render/zone_draw_plan.h zone_plain_surface): the classic effect lit in the modern
// lighting with none of kRareSurface, no texture pack's maps, no height map and no weather, which most of a zone's
// pixels are. The compiler leaves out what they cannot reach. The same picture as without it.
layout(constant_id = 5) const bool kPlainSurface = false;
#define SURFACE(plain, any) (kPlainSurface ? (plain) : (any))
#elif defined(HAILSTONE_ZONE_PLAIN)
// The plain surfaces' own builds (render/zone_plain_build.h): the same choice fixed on, without the tile build's
// ground rings.
const bool kPlainSurface = true;
#define SURFACE(plain, any) (kPlainSurface ? (plain) : (any))
#elif defined(HAILSTONE_ZONE_CLASSIC)
// Classic's short build (render/zone_plain_build.h): the plain classic surfaces, lit as Classic lights them.
const bool kPlainSurface = true;
#define SURFACE(plain, any) (kPlainSurface ? (plain) : (any))
#else
#define SURFACE(plain, any) (any)
#endif

const uint kUnlit = 1u;
const uint kNoFog = 2u;
const uint kWaterSurface = 8u; // render/zone_renderer.h Liquid
const uint kLavaSurface = 16u;
const uint kWaterCopies = 32u;
const uint kNormalMap = 64u;   // render/zone_renderer.cpp: slot 1 is a tangent-space normal map (modern)
const uint kSpecular = 128u;   // a sun highlight: extra.x shininess, extra.y gloss
const uint kReflective = 256u; // the sky reflected: extra.z strength
const uint kMolten = 512u;     // RegionLava whose texture's name says lava or magma: drawn as lava (modern)
const uint kEnergy = 1024u;    // RegionLavaH (harbingers' towers): drawn as lava (modern)
const uint kEnvMap = 2048u;    // water: slot 2 is its own environment, an octahedral map (a "noswap" cube)
const uint kFlagLodFade = 4096u; // a level of detail: extra3 its band (coverage.glsl lod_fade_samples)
const uint kPackedNormal = 131072u; // CBGG1/CBSG1: RG normal, B glow, A gloss
const uint kGlow = 262144u;         // blue channel of slot 1
const uint kAdditiveGlow = 524288u; // AddAlpha surfaces emit into modern HDR
const uint kMplCoverage = 4194304u; // classic effect mode only, slot 4
const uint kNaturalGround = 8388608u;
const uint kGroundLayers = 16777216u; // the ground shows its detail layers itself (ground_layers)
const uint kLandSplat = 2097152u;   // render/zone_renderer.cpp: the land's rock (slot 1) and sand (slot 2) by v_uv2

vec4 tex(uint i, vec2 uv) { return ZONE_SAMPLE(i, uv); }

// The light of the pixel: classic, the lit vertex colour v0 (display values); modern, the linear HDR light.
bool g_modern;
vec3 g_light;
// The luminance of g_light's ambient part: the light pass leaves it in its alpha (kLightOnly), the colour pass
// reads it there and modern_light sets it for the one-pass draws.
float g_ambient = 0.0;
float g_shadow = 1.0; // the sun's or moon's shadow (modern)
// The texture coordinates the pixel reads: v_uv_in, moved by a texture pack's height map (relief) where it has one.
vec2 v_uv;
float g_relief_shadow = 1.0; // the relief's own shadow from the sun or moon (relief)

// A surface colour (display values) under the pixel's light.
vec3 lit(vec3 albedo) { return g_modern ? to_linear(albedo) * g_light : albedo * g_light; }
// A colour the surface gives off itself (lava): in the modern mode brighter than lit white, so it blooms.
vec3 emit(vec3 c) { return g_modern ? to_linear(c) * 2.5 : c; }

// The zone's lights at a pixel, in two parts: `display`, half the MPL passes' sum (game::point_light_term, colour x
// 0.5, each saturating on its own) as the base the zone's builders balanced their interiors with, and `pools`, the
// modern lights' bright centres (light_pool, linear), so a torch lights a round pool around it. Both stop
// where something stands between the light and the pixel (the lights with a shadow cube, point_shadow_at). `counted` is
// what all the lights give the pixel as game::point_light_term weighs them (display values), the share of the baked
// colour that is theirs; `blocked` is the part of it that stops where something stands in the way, for the baked
// colour, which counts the light without what stands in its way, to give back.
// `wrap` softens the facing term (foliage).
void zone_point_lights(vec3 p, vec3 n, float wrap, out vec3 display, out vec3 pools, out vec3 counted,
                       out vec3 blocked) {
    display = vec3(0.0);
    pools = vec3(0.0);
    counted = vec3(0.0);
    blocked = vec3(0.0);
    uvec2 cell = lamp_cell(p);
    for (uint i = 0u; i < cell.y; ++i) {
        uint index = LIGHT_INDEX(cell.x + i);
        PointLightGpu l = LAMP_LIGHT(index);
        float r = l.position_radius.w;
        vec3 d = l.position_radius.xyz - p;
        float d2 = dot(d, d);
        float falloff = 1.0 - min(d2 / (r * r), 1.0);
        if (falloff <= 0.0) continue;
        float facing = clamp((dot(n, d * inversesqrt(max(d2, 1e-6))) + wrap) / (1.0 + wrap), 0.0, 1.0);
        if (facing <= 0.0) continue; // every term below is x facing: its shadow need not be looked up
        int entry = LAMP_SHADOW(index);
        float shadow = point_shadow_at(point_map, scene.point_shadow_params, entry, l.position_radius, v_rest, n);
        // This frame's linear colour and flicker (zone_lamps.comp).
        vec4 lamp = LAMP_CONSTANT(index).zone;
        float f = lamp.a * shadow;
        counted += l.color.rgb * facing * falloff;
        blocked += l.color.rgb * facing * falloff * (1.0 - shadow);
        display += min(l.color.rgb * 0.25 * facing * falloff * f, vec3(0.5));
        pools += lamp.rgb * 3.0 * facing * light_pool(d2, r) * f;
    }
}

// The modern light (render/scene_lighting.h): the vertex colour as baked light, its alpha weighing the sky's share
// (as the classic region shader weighs the ambient and the sun), the zone's lights.wld lights as the classic MPL term
// sums them (per pixel from the light grid; per vertex, v_point, without one), the sun or moon, and the dynamic
// point lights (the light the player carries, the spells') per pixel, shadowed. Characters and objects take the zone's lights per pixel.
// `n` is the surface's, for the shadows; `sn` the one it is shaded with (a texture pack's normal map, else n).
float value_noise(vec2 p);

bool enhanced() { return scene.bounce.w > 0.5; }

layout(set = 3, binding = 0) uniform sampler2D cloud_shade;
#ifndef HAILSTONE_OPENGL
// The light pass's target (kLightFetched; render/zone_renderer.h light_shade_sets_); for the other pipelines a
// stand-in. WebGL has no light pass and already uses all 16 fragment samplers without this one.
layout(set = 3, binding = 1) uniform sampler2D zone_light;
#endif

float cloud_light_at(vec3 p) {
    if (scene.directional.w < 1.5 || scene.to_light.z <= 0.02) return 1.0;
    vec3 relative = p - scene.camera_pos.xyz;
    vec2 uv = 0.5 + (relative.xy - relative.z * scene.to_light.xy / max(scene.to_light.z, 0.1)) / 6000.0;
    float edge = max(abs(uv.x - 0.5), abs(uv.y - 0.5));
    float weight = (1.0 - smoothstep(0.4, 0.5, edge)) * smoothstep(0.02, 0.18, scene.to_light.z);
    return mix(1.0, textureLod(cloud_shade, uv, 0.0).r, 0.35 * weight);
}

// Integrate sunlit air along the view ray. The same cascades as direct light
// stop scattering behind trees and walls, even when the sun is off screen.
vec3 scattered_sun(vec3 p) {
    vec3 ray = p - scene.camera_pos.xyz;
    float dist = length(ray);
    if (dist < 1.0 || scene.shadow_params.x < 0.5 || scene.to_light.z <= 0.0) return vec3(0);
    ray /= dist;
    float phase = pow(max(dot(ray, scene.to_light.xyz), 0.0), 5.0);
    if (phase < 0.02) return vec3(0);
    float span = min(dist, scene.shadow_splits.w);
    float jitter = caustic_hash(gl_FragCoord.xy);
    float lit_air = 0.0;
    for (int i = 0; i < 6; ++i) {
        vec3 q = scene.camera_pos.xyz + ray * ((float(i) + jitter) * span / 6.0);
        // Air already integrates six samples. One hardware comparison per step suffices.
        float z = dot(q - scene.shadow_origin.xyz, scene.shadow_forward.xyz);
        vec4 splits = scene.shadow_splits;
        int layer = z < splits.x ? 0 : z < splits.y ? 1 : z < splits.z ? 2 : 3;
        vec4 s = scene.shadow_view_proj[layer] * vec4(q, 1.0);
        vec3 ndc = s.xyz / s.w;
        float lit = SHADOW_COMPARE(shadow_map, vec4(ndc.xy * 0.5 + 0.5, float(layer), ndc.z));
        lit_air += cloud_light_at(q) * mix(lit, 1.0, smoothstep(splits.w * 0.85, splits.w, z));
    }
    return scene.light.rgb * (0.025 * phase * (1.0 - exp(-span * 0.009)) * lit_air / 6.0);
}

// The sun's (or moon's) facing term under its shadow, which it leaves in g_shadow: modern_light's.
float sun_facing(vec3 n, vec3 sn, bool foliage) {
    float ndl = dot(sn, scene.to_light.xyz);
    // Alpha-tested leaves and grass let light through: wrapped, never fully dark on the far side.
    ndl = foliage ? clamp(ndl * 0.6 + 0.4, 0.0, 1.0) : max(ndl, 0.0);
    g_shadow = shadow_visibility(shadow_map, water_map, scene.shadow_splits, scene.shadow_texel,
                                 scene.shadow_params, scene.shadow_origin, scene.shadow_forward, v_world, n) *
               g_relief_shadow;
    if (enhanced()) {

        if (foliage) {
            vec3 eye = scene.camera_pos.xyz - v_world;
            float through = max(dot(-eye, scene.to_light.xyz) / max(length(eye), 0.01), 0.0);
            ndl += 0.18 * through * through * max(-dot(sn, scene.to_light.xyz), 0.0);
        }
    }
    g_shadow *= cloud_light_at(v_world);
    return ndl * g_shadow;
}

// The light pass (kLightOnly) leaves the sun's direct term out: ndl 0 adds an exact 0 below, so the rest is summed as
// in one pass; fetched_light adds the term at full rate.
vec3 modern_light(vec3 n, vec3 sn, bool foliage) {
    float a = v_color.a;
    float ndl = kLightOnly ? 0.0 : sun_facing(n, sn, foliage);
    // The baked colour, the special ambient and the zone's lights add as the classic shader adds them, in display
    // values: converted after the sum, dim interiors keep the brightness their builders gave them. The zone's lights
    // are taken per pixel when the grid has them (else the MPL vertex term).
    vec3 points = v_point, pools = vec3(0.0), counted = vec3(0.0), blocked = vec3(0.0);
    if (LAMP_DIMS.x > 0u) zone_point_lights(v_world, sn, foliage ? 0.5 : 0.0, points, pools, counted, blocked);
    // The baked colour in two parts. Its rest, what is left once the lights it counts are taken out (never below a
    // third of it): the ambient and, outdoors, the sun its builders put in it. Its lamps' part, less what the shadows
    // take back. By day both stay as they were baked; by night (and indoors, less so) they fade to scene.sky.w and
    // scene.ground.w of themselves (render::Daylight::baked, baked_lamps), and the half MPL term with the lamps', so
    // the lamps are not counted three times over and the moon, the sky and the pools round the lamps light the zone:
    // dark between the lamps, never black (the rest's share and the sky).
    vec3 rest = max(v_color.rgb - counted, v_color.rgb * 0.33);
    vec3 lamps = max(v_color.rgb - blocked, v_color.rgb * 0.33) - rest;
    vec3 baked = rest * scene.sky.w + max(lamps, vec3(0.0)) * scene.ground.w;
    // An uncoloured mesh (no baked light: every vertex the loader's opaque white, as an EQG placement without lighting
    // data) is lit as the doors and characters are, by the sky, the sun and the lights: its white would add a full
    // display white of baked light, glaring beside the ground.
    if (all(greaterThan(v_color, vec4(0.998)))) baked = vec3(0.0);
    // Under water, the light through the waves.
    float water_sun, water_sky;
    underwater_light(water_map, scene.cover, scene.cover_params, v_world, scene.to_light, scene.time.x, water_sun,
                     water_sky);
    // The pools as strong as the lamps shine (render::Daylight::lamp_light, display.baked_lamp_light).
    vec3 bounced = ray_bounce(v_world, sn);
    // The ambient light: the baked light, the special ambient, the sky's share and the bounced light; the pools,
    // lamps, the sun and the dynamic lights are direct.
    vec3 baked_ambient = baked + scene.special_ambient.rgb;
    vec3 sky = hemisphere(sn, scene.sky.rgb, scene.ground.rgb) * water_sky;
    float interior = scene.detail.x > 0.5 ? 1.0 - scene.detail.z * clamp(a, 0.0, 1.0) : 0.0;
    vec3 baked_glow = baked_to_linear(baked) * 0.10;
    if (kScenePass == 0) {
        vec3 ambient = baked_to_linear(baked_ambient) + a * (sky + scene.vision.rgb) + bounced;
        if (scene.detail.x > 0.5) ambient += baked_glow * interior;
        g_ambient = ao_luminance(ambient);
    }
    // The light adds in the colour's own order so its bits stay as they were.
    vec3 light = pools * scene.vision.w + baked_to_linear(baked_ambient + points * scene.ground.w) +
                 a * (sky + scene.light.rgb * ndl * water_sun + scene.vision.rgb);
    if (scene.detail.x > 0.5)
        light += (baked_glow + pools * scene.vision.w * 0.08) * interior;
    // The dynamic lights, stopped where something stands in their way (the carried light and the brightest spells
    // have shadow cubes of their own; render/point_shadows.h set_dynamic).
    // Each with this frame's linear colour (zone_lamps.comp).
    int count = int(scene.params.z + 0.5);
    vec3 carried_sum = vec3(0.0), carried_top = vec3(0.0);
    FOR_SCENE_LIGHTS(true, v_world, count)
        add_prepared_scene_light(light, carried_sum, carried_top, scene.carried, i, scene.lights[i],
                                 scene_light_reach(scene, i), v_world, sn, foliage ? 0.5 : 0.0, point_map,
                                 scene.point_shadow_params, v_rest, n);
    return light + bounced + carried_light_total(carried_sum, carried_top, scene.carried);
}

#ifndef HAILSTONE_OPENGL
// The colour pass over the light pass (kLightFetched): the light that pass left at this pixel, and the sun's (or
// moon's) direct term with its shadow added here, as modern_light weighs it. Summed in another order than one pass
// sums it: the picture differs from one pass's in the last bits of the float.
vec3 fetched_light(vec3 n, vec3 sn, bool foliage) {
    float water_sun, water_sky;
    underwater_light(water_map, scene.cover, scene.cover_params, v_world, scene.to_light, scene.time.x, water_sun,
                     water_sky);
    vec4 fetched = texelFetch(zone_light, ivec2(gl_FragCoord.xy), 0);
    if (kScenePass == 0) g_ambient = fetched.a;
    vec3 rest = fetched.rgb;
    return rest + v_color.a * (scene.light.rgb * sun_facing(n, sn, foliage) * water_sun);
}
#endif

// ---- The modern lighting's water and lava ----

float view_depth(float d) { return scene.screen.y / (d + scene.screen.x); }

// A world point on the screen (UV, the viewport is flipped) and its view depth.
vec2 screen_uv(vec3 p, out float depth) {
    vec4 c = scene.view_proj * vec4(p, 1.0);
    depth = c.w;
    vec2 ndc = c.xy / max(c.w, 1e-4);
    return vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

float value_noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1, 0)), u.x), mix(hash12(i + vec2(0, 1)), hash12(i + vec2(1, 1)), u.x), u.y);
}

// Value noise (0..1) with its gradient: x the value, yz d/dp. Quintic, so the gradient is smooth too.
vec3 noise_grad(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    float a = hash12(i), b = hash12(i + vec2(1, 0)), c = hash12(i + vec2(0, 1)), d = hash12(i + vec2(1, 1));
    float k = a - b - c + d;
    return vec3(a + (b - a) * u.x + (c - a) * u.y + k * u.x * u.y, du * (vec2(b - a, c - a) + k * u.yx));
}

// The waves' slope (dh/dx, dh/dy) at a point. Twelve waves from 18 units long down to half a unit, their directions
// spread up to about 70 degrees either side of the wind (SceneLighting::wind; a light breeze when there is none), a
// few running across it, each with its own phase, all about as steep (long ones in step would band). So the crests are not ruled lines,
// the plane they run over is warped up to ten units by slow noise, and the short ripples gather in drifting patches
// (gusts on the surface) and calm between them. Two layers of drifting noise add the fine chop. The wind's strength
// raises all of it. Each wave fades out once it is under four pixels long (no shimmer in the distance).
vec2 wave_slope(vec2 p, float t, float footprint) {
    vec2 wind = dot(scene.wind.xy, scene.wind.xy) > 1e-4 ? normalize(scene.wind.xy) : vec2(0.8, 0.6);
    vec2 across = vec2(-wind.y, wind.x);
    float strength = 0.55 + 0.7 * scene.wind.z;
    // The warp: up to ten units, changing over some thirty, so even the long crests bend and break up.
    vec2 q = p + 10.0 * vec2(value_noise(p * 0.033 + vec2(t * 0.01, 3.1)), value_noise(p * 0.031 + vec2(7.7, -t * 0.012)));
    float gust = smoothstep(0.25, 0.8, value_noise(p * 0.035 - wind * t * 0.06));
    vec2 slope = vec2(0.0);
    for (int i = 0; i < 12; ++i) {
        float fi = float(i);
        float len = 18.0 * pow(0.73, fi);
        // Spread about the wind by the golden angle's fractions; every fourth runs across it.
        float angle = (fract(fi * 0.618034 + 0.31) - 0.5) * 2.4 + ((i & 3) == 3 ? 1.4 : 0.0);
        vec2 d = wind * cos(angle) + across * sin(angle);
        float k = 6.2831853 / len;
        float fade = 1.0 - smoothstep(0.25, 1.0, footprint * 4.0 / len);
        if (fade <= 0.0) continue;
        float steep = 0.05 * pow(0.95, fi) * mix(1.0, mix(0.35, 1.6, gust), smoothstep(8.0, 2.0, len));
        float phase = k * dot(d, q) - sqrt(16.0 * k) * t + hash12(vec2(fi, 17.0)) * 6.2831853;
        slope += d * (steep * cos(phase) * fade);
    }
    // The fine chop: noise drifting with the wind and across it, under a unit and a half across.
    float chop = (1.0 - smoothstep(0.1, 0.5, footprint)) * mix(0.3, 1.0, gust);
    if (chop > 0.0) {
        vec3 a = noise_grad(p * 0.9 + wind * t * 0.8);
        vec3 b = noise_grad(p * 1.7 - across * t * 0.6 + 13.0);
        slope += (a.yz * 0.9 + b.yz * 1.7) * 0.012 * chop;
    }
    return slope * strength;
}

// The sky seen in direction r, where the screen does not show it: the haze's colour at the horizon, deepening
// overhead towards the sky light's hue at about the horizon's brightness, with the sun's glow in the haze round it.
vec3 sky_reflection(vec3 r) {
    vec3 horizon = scene.haze.z > 0.5 ? scene.haze_color.rgb : to_linear(scene.fog_color.rgb);
    float h = dot(horizon, vec3(0.2126, 0.7152, 0.0722)), s = dot(scene.sky.rgb, vec3(0.2126, 0.7152, 0.0722));
    vec3 zenith = s > 1e-5 ? scene.sky.rgb * (h * 0.8 / s) : horizon;
    vec3 c = mix(horizon, mix(horizon, zenith, 0.75), pow(smoothstep(0.0, 0.7, r.z), 0.6));
    float sun = max(dot(r, scene.to_light.xyz), 0.0);
    return c + scene.light.rgb * (pow(sun, 8.0) * 0.06 + pow(sun, 64.0) * 0.12) * min(h * 8.0, 1.0);
}

// Where a direction lies in an octahedral map (assets::octahedral_uv).
vec2 octahedral_uv(vec3 d) {
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    vec2 p = d.z >= 0.0 ? d.xy : (1.0 - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return p * 0.5 + 0.5;
}

// What a water reflects where the screen does not show it: its material's own environment (kEnvMap: a cave's, a
// volcano's), else the sky.
vec3 water_environment(vec3 r, uint flags) {
    if ((flags & kEnvMap) != 0u) return to_linear(ZONE_LOD(pc.tex.z, octahedral_uv(r), 0.5).rgb);
    return sky_reflection(normalize(vec3(r.xy, max(r.z, 0.02))));
}

// The sky as the frame drew it in direction r (a direction, at infinity), when the screen holds it there unhidden:
// the clouds, the sun and the stars the water should mirror. The weight is 0 off the screen or behind the world, and
// fades towards the screen's edges.
float screen_sky(vec3 r, out vec3 color) {
    color = vec3(0.0);
    vec4 c = scene.view_proj * vec4(r, 0.0);
    if (c.w <= 1e-4) return 0.0;
    vec2 ndc = c.xy / c.w;
    vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    vec2 edge = min(uv, 1.0 - uv);
    if (min(edge.x, edge.y) <= 0.0) return 0.0;
    if (textureLod(scene_depth, uv, 0.0).r > 0.0) return 0.0;
    color = textureLod(scene_color, uv, 0.0).rgb;
    return smoothstep(0.0, 0.1, min(edge.x, edge.y));
}

// Screen-space reflection: marches r from p over the opaque depth until it passes just behind a surface. The weight
// fades towards the screen's edges, and is 0 when nothing was hit.
float trace_reflection(vec3 p, vec3 r, out vec3 color) {
    color = vec3(0.0);
    float t = 1.0, prev = 0.0;
    for (int i = 0; i < 40; ++i) {
        float w;
        vec2 uv = screen_uv(p + r * t, w);
        if (w <= 0.5 || uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) return 0.0;
        float d = textureLod(scene_depth, uv, 0.0).r;
        if (d > 0.0 && w > view_depth(d)) {
            if (w - view_depth(d) < max(t - prev, 2.0) * 2.0) {
                // Close the gap between the last step in front and this one behind.
                float lo = prev, hi = t;
                for (int j = 0; j < 5; ++j) {
                    float mid = 0.5 * (lo + hi);
                    vec2 m = screen_uv(p + r * mid, w);
                    float md = textureLod(scene_depth, m, 0.0).r;
                    if (md > 0.0 && w > view_depth(md)) hi = mid; else lo = mid;
                }
                uv = screen_uv(p + r * hi, w);
                if (enhanced()) {
                    // Reject a ray that crossed a silhouette rather than the surface.
                    float hit = textureLod(scene_depth, uv, 0.0).r;
                    float thickness = 0.2 + 0.006 * w;
                    if (hit <= 0.0 || abs(w - view_depth(hit)) > thickness) return 0.0;
                }
                color = textureLod(scene_color, uv, 0.0).rgb;
                vec2 edge = min(uv, 1.0 - uv);
                return smoothstep(0.0, 0.08, min(edge.x, edge.y));
            }
        }
        prev = t;
        t = t * 1.15 + 1.0;
    }
    return 0.0;
}

// The water: the floor seen through it, coloured and dimmed by the depth of water in between, the sky and the scene
// reflected by Fresnel, the sun's glint on moving waves, and foam where it is shallow. `albedo` is the water's own
// colour (linear); alpha matters only without the copies (ZonePhase::All), where the original's blend stays.
vec3 modern_water(vec3 albedo, inout float alpha, uint flags, vec3 tint) {
    float t = scene.time.x;
    vec3 to_eye = scene.camera_pos.xyz - v_world;
    float dist = length(to_eye);
    vec3 view = to_eye / max(dist, 1e-4);
    bool below = view.z < 0.0;
    float footprint = length(fwidth(v_world.xy));
    // From below, the waves are flattened: at the grazing angles there they band.
    vec3 n = normalize(vec3(-wave_slope(v_world.xy, t, footprint) * (below ? 0.25 : 1.0), 1.0));
    if (scene.detail.w > 0.0 && dist < 80.0) {
        vec2 wake = vec2(0.0);
        for (int i = 0; i < int(scene.detail.w); ++i) {
            vec4 m = scene.marks[i];
            vec2 d = v_world.xy - m.xy;
            if (m.w > 1.7 || abs(v_world.z - m.z) > 3.0 || dot(d, d) > 144.0) continue;
            float r = max(length(d), 0.001);
            float wave = r - m.w * 5.5;
            float envelope = (1.0 - smoothstep(0.0, 1.7, m.w)) * exp(-wave * wave * 0.85);
            wake += d / r * (sin(wave * 6.0) * envelope * 0.12);
        }
        n = normalize(n + vec3(wake * (1.0 - smoothstep(0.12, 0.55, footprint)), 0.0));
    }
    vec3 nv_n = below ? -n : n;
    float nv = clamp(dot(nv_n, view), 0.0, 1.0);
    float fresnel = below ? 0.0 : 0.02 + 0.98 * pow(1.0 - nv, 5.0);

    // The water's colour where it is deep: its albedo under the light of the surface.
    vec3 deep = albedo * g_light * 0.5;
    vec3 color = deep;
    vec3 seen = deep;     // what lies behind the surface
    float vertical = 1e4; // the depth of water under the pixel
    float rise = 1.0;     // how steeply the floor rises under the surface (depth per unit across)
    bool copies = (flags & kWaterCopies) != 0u;
    if (copies) {
        vec2 uv = gl_FragCoord.xy * scene.screen.zw;
        float surface = 1.0 / gl_FragCoord.w;
        float d0 = texture(scene_depth, uv).r;
        float floor0 = d0 > 0.0 ? view_depth(d0) : 1e5;
        float thick = max(floor0 - surface, 0.0);
        // A foreground silhouette also clamps to zero thickness. Ignore slopes across it,
        // keeping the other axis for a real bank. Fine derivatives pair the same two pixels
        // for both the floor depth and the foreground flag.
        vec2 floor_sample = vec2(thick * abs(view.z), float(floor0 < surface));
        vec2 dx = dFdxFine(floor_sample);
        vec2 dy = dFdyFine(floor_sample);
        vec2 slope = vec2(dx.y == 0.0 ? dx.x : 0.0, dy.y == 0.0 ? dy.x : 0.0);
        rise = length(slope) / max(footprint, 1e-3);
        vec2 ruv = uv + n.xy * 0.05 * clamp(thick / 12.0, 0.0, 1.0) * clamp(30.0 / dist, 0.2, 1.0);
        float d1 = texture(scene_depth, ruv).r;
        float floor1 = d1 > 0.0 ? view_depth(d1) : 1e5;
        if (floor1 < surface) { ruv = uv; floor1 = floor0; } // the bent ray met something in front of the water
        thick = max(floor1 - surface, 0.0);
        vertical = thick * abs(view.z);
        seen = texture(scene_color, ruv).rgb;
        if (below) {
            // From under the water: the sky through Snell's window overhead (the light from above bent into a cone
            // about 97 degrees across), the sun bright in it; outside the window the water mirrors itself. The
            // absorption on the way to the eye is the underwater haze's (render::set_underwater).
            vec3 r = refract(-view, nv_n, 1.33);
            float window = dot(r, r) > 0.0 ? smoothstep(0.0, 0.3, r.z) : 0.0;
            vec3 above = scene.sky.rgb * 1.6 + scene.light.rgb * pow(max(dot(r, scene.to_light.xyz), 0.0), 48.0) * 4.0;
            // The mirror shows the water itself: its colour, darker (as shaders/underwater.frag carries it on).
            vec3 mirror = scene.haze.z > 1.5 ? scene.haze_color.rgb * 0.55 : deep;
            color = mix(mirror, above * mix(vec3(1.0), albedo * 2.0, 0.25), window);
        } else {
            // Absorption along the path, stronger for the colours the water is not.
            vec3 absorb = (1.0 - clamp(albedo * 2.0, 0.0, 1.0)) * 0.09 + 0.012;
            vec3 transmit = exp(-absorb * min(thick, 400.0));
            color = mix(deep, seen, transmit);
        }
    }
    if (!below) {
        vec3 r = reflect(-view, n);
        r.z = max(r.z, 0.02);
        r = normalize(r);
        vec3 reflected = water_environment(r, flags);
        if (copies) {
            if ((flags & kEnvMap) == 0u) {
                vec3 sky;
                float ws = screen_sky(r, sky);
                reflected = mix(reflected, sky, ws);
            }
            if (scene.special_ambient.w > 0.0 && abs(v_world.z - scene.direction.w) < 0.5) {
                float clip_w;
                vec2 uv = screen_uv(v_world, clip_w) + n.xy * 0.02;
                vec4 mirror = ZONE_LOD(uint(scene.special_ambient.w), clamp(uv, 0.002, 0.998), 0.0);
                // Premultiplied against transparent black. Leave the sky in uncovered pixels.
                reflected = reflected * (1.0 - mirror.a) + mirror.rgb * 4.0;
            }
            vec3 hit;
            float w = trace_reflection(v_world + vec3(0.0, 0.0, 0.05), r, hit);
            reflected = mix(reflected, hit, w);
        }
        // An EQG material's reflection colour (bloodfalls' falls reflect blood red).
        color = mix(color, reflected * tint, fresnel);
        // The sun's glint: sharp, bright enough to bloom.
        float spec = pow(max(dot(r, scene.to_light.xyz), 0.0), 400.0) * 40.0 +
                     pow(max(dot(r, scene.to_light.xyz), 0.0), 60.0) * 1.0;
        color += scene.light.rgb * spec * g_shadow;
    }
    // Foam where the water is shallow, broken up by two drifting layers of noise, out as far as the shore is seen (it
    // must not draw itself in ahead of the player). The band widens with the pixel's footprint so a far shore keeps a
    // line a few pixels thick, and where the noise would shimmer the foam settles to its average.
    float band = clamp(footprint * 2.0, 4.0, 10.0);
    // Only where the floor rises to the surface (a beach, a bank, the foot of a wall): a shallow pool with a level
    // floor stays clear.
    float shore = (1.0 - smoothstep(0.0, band, vertical)) * (1.0 - smoothstep(1500.0, 3000.0, dist)) *
                  smoothstep(0.015, 0.1, rise);
    if (shore > 0.0 && !below) {
        float f = value_noise(v_world.xy * 0.9 + vec2(t * 0.15, t * 0.05)) * 0.6 +
                  value_noise(v_world.xy * 2.3 - vec2(t * 0.1, -t * 0.12)) * 0.4;
        float near = smoothstep(0.8 - shore * 0.45, 0.95 - shore * 0.4, f);
        float foam = mix(0.25, near, 1.0 - smoothstep(0.4, 2.0, footprint)) * shore;
        color = mix(color, g_light * 0.75, foam * 0.6);
    }
    // A soft edge: the last half unit of depth fades into what is under it.
    if (copies && !below) color = mix(seen, color, smoothstep(0.0, 0.5, vertical));
    if (!copies) alpha = max(alpha, fresnel);
    return color;
}

// Water on a steep surface (an EQG RegionWater mesh draped over a fall: bloodfalls): a thin sheet running down, not
// a level body. `wn` is the class's two scrolling normal samples (tangent space), which ripple it; it shows its own
// colour lit as a surface, the sky and the scene by Fresnel (in the material's tint), the sun's glint, and lets a
// little of what is behind it through.
vec3 falling_water(vec3 albedo, vec3 surface, vec3 wn, vec3 tint, uint flags) {
    vec3 view = normalize(scene.camera_pos.xyz - v_world);
    vec3 g = normalize(v_normal);
    if (dot(g, view) < 0.0) g = -g; // two-sided
    // The ripples on a frame from the screen derivatives (the meshes carry no tangents).
    vec3 dp1 = dFdx(v_world), dp2 = dFdy(v_world);
    vec2 duv1 = dFdx(v_uv), duv2 = dFdy(v_uv);
    vec3 t = cross(dp2, g) * duv1.x + cross(g, dp1) * duv2.x, b = cross(dp2, g) * duv1.y + cross(g, dp1) * duv2.y;
    float s = max(dot(t, t), dot(b, b));
    vec3 n = s > 1e-20
        ? normalize((t * wn.x + b * wn.y) * inversesqrt(s) * frame_side(dp1, dp2, g) * 0.6 + g * max(wn.z, 0.3))
        : g;
    float nv = clamp(dot(n, view), 0.0, 1.0);
    float fresnel = 0.04 + 0.96 * pow(1.0 - nv, 5.0);
    vec3 r = reflect(-view, n);
    vec3 reflected = water_environment(r, flags);
    // The diffuse map running down it streaks the sheet.
    float streak = dot(surface, vec3(0.299, 0.587, 0.114)) / max(dot(albedo, vec3(0.299, 0.587, 0.114)), 1e-3);
    vec3 color = albedo * g_light * 0.6 * clamp(streak, 0.4, 1.8);
    if ((flags & kWaterCopies) != 0u) {
        if ((flags & kEnvMap) == 0u) {
            vec3 sky;
            float ws = screen_sky(r, sky);
            reflected = mix(reflected, sky, ws);
        }
        vec2 uv = gl_FragCoord.xy * scene.screen.zw + n.xy * 0.01;
        color = mix(texture(scene_color, uv).rgb * albedo * 2.0, color, 0.75);
    }
    color = mix(color, reflected * tint, max(fresnel, 0.15));
    float spec = pow(max(dot(r, scene.to_light.xyz), 0.0), 120.0) * 6.0;
    return color + scene.light.rgb * spec * g_shadow * tint;
}

// Two octaves of value noise, 0..1.
float fbm2(vec2 p) { return value_noise(p) * 0.65 + value_noise(p * 2.13 + 7.1) * 0.35; }

// Whether a texture's colour is a fire's (red over green over blue): lava, magma, embers.
bool warm(vec3 c) { return c.r > c.g * 1.15 && c.g >= c.b * 0.9 && c.r > 0.25; }

// The light molten rock gives off at a heat h (0 cooling .. 1 at its hottest): deep red through orange to yellow, as
// a body's glow runs, brighter than lit white so it blooms (linear).
vec3 molten_glow(float h) {
    vec3 c = mix(vec3(0.3, 0.015, 0.0), vec3(1.0, 0.22, 0.015), smoothstep(0.0, 0.55, h));
    c = mix(c, vec3(1.0, 0.6, 0.18), smoothstep(0.55, 1.0, h));
    return c * (0.3 + 3.7 * h * h);
}

// Lava (modern): its heat from how bright the texture is, churned by slow noise drifting with the flow at `p` (world
// units / 22, or the texture's for a wall), so plates of dark crust break and close over the molten rock and hot
// seams run between them; the hot parts glow (bloom), the crust is dark rock lit by the scene, warmed near the heat.
// A fire-coloured texture glows in the colours of heat; another colour (green or violet "lava") glows in its own hue.
// `molten` is how much of the surface is the class's molten layer (1 - the crust mask).
vec3 modern_lava(vec3 texel, float molten, vec2 p) {
    float t = scene.time.x;
    float luma = dot(texel, vec3(0.299, 0.587, 0.114));
    float churn = fbm2(p + vec2(t * 0.02, -t * 0.013));
    float seams = 1.0 - abs(fbm2(p * 2.7 - vec2(t * 0.035, t * 0.021)) * 2.0 - 1.0);
    float open = smoothstep(0.3, 0.72, churn); // 0 under a crust plate, 1 where it has broken open
    float heat = smoothstep(0.25, 0.85, luma) * mix(0.4, 1.15, open) + pow(seams, 6.0) * 0.5 * (1.0 - 0.5 * open);
    heat = clamp(max(heat, molten * smoothstep(0.1, 0.5, luma)), 0.0, 1.0);
    // A slow throb, out of step across the surface.
    heat *= 0.92 + 0.08 * sin(t * 1.1 + value_noise(p * 0.5) * 6.2831853);
    bool fire = warm(texel);
    vec3 glow = fire ? molten_glow(heat) : to_linear(texel) * (0.4 + 3.6 * heat * heat);
    // The crust: dark basalt (a fire-coloured texture's own colour is the heat's, not the rock's) lit by the scene,
    // warmed from below as it gets hotter.
    vec3 rock = fire ? mix(vec3(0.07, 0.06, 0.06), texel * 0.45, heat) : texel * mix(0.5, 1.0, heat);
    vec3 crust = lit(rock) + glow * 0.25;
    return mix(crust, glow, smoothstep(0.2, 0.65, heat));
}

// The weather on the ground (shaders/weather.glsl): snow on the level surfaces, the rain's soak, and water standing
// in the low spots. A cut-out surface (`cutout`: leaves, fronds, grates) has no surface for water to stand on, and its
// normals are a crown's or a card's, mostly facing up: no puddles or snow and a lighter soak, or a generated tree's
// crown takes the sky's colour or turns white.
vec3 weathered(vec3 color, vec3 n, bool cutout) {
    vec3 dpx = dFdx(v_world), dpy = dFdy(v_world);
    float footprint = length(abs(dpx) + abs(dpy));
    float open = sky_open(shadow_map, scene.cover, scene.cover_params, scene.shadow_params.y, v_world + n * 0.5);
    if (open <= 0.0) return color;
    vec3 horizon = scene.haze.z > 0.5 ? scene.haze_color.rgb : to_linear(scene.fog_color.rgb);
    vec3 view = normalize(scene.camera_pos.xyz - v_world);
    vec4 weather = scene.weather;
    if (scene.detail.y > 0.5 && weather.z < 0.1) {
        // Exposed stone dries before shelter and hollows. Keep both endpoints.
        float dry = 0.24 * g_shadow * max(scene.to_light.z, 0.0) + 0.20 * (value_noise(v_world.xy * 0.16) - 0.5);
        weather.xw -= dry * weather.xw * (1.0 - weather.xw) * 2.0;
    }
    if (cutout) weather.y = 0.0;
    color = weather_surface(color, lit(vec3(0.88, 0.9, 0.94)), v_world, n, view, weather, open, horizon, scene.sky.rgb,
                            cutout ? 0.3 : 1.0);
    if (cutout || weather.w <= 0.0) return color;
    vec3 face = cross(dpx, dpy);
    float face_len = length(face);
    face = face_len > 1e-12 ? face / face_len : n;
    return puddle_surface(color, v_world, n, face, view, weather, open, horizon, scene.sky.rgb, scene.time.x,
                          footprint, scene.to_light.xyz, scene.light.rgb * g_shadow);
}

// A texture pack's height map (red, 1 the top; render/zone_renderer.cpp height_slot) seen in relief: the texture
// coordinates moved to where the view ray meets the height field below the surface (parallax occlusion mapping), and
// the field's own shadow from the sun or moon. The frame is the texture coordinates' gradients along the surface,
// from the screen derivatives (the meshes have no tangents). Hailstone's own: the original draws flat textures.
// The relief's depth (world units; an EQ unit is about a foot), and the distances it fades out between.
const float kReliefDepth = 0.6;
const float kReliefNear = 120.0, kReliefFar = 260.0;
const float kReliefShadow = 0.8; // the most of the sun a relief's own shadow takes
float relief_height(uint slot, vec2 uv, vec2 dx, vec2 dy) {
    return ZONE_GRAD(slot, uv, dx, dy).r;
}
void relief(uint slot, vec3 n) {
    vec3 dp1 = dFdx(v_world), dp2 = dFdy(v_world);
    vec2 duv1 = dFdx(v_uv_in), duv2 = dFdy(v_uv_in);
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    float det = dot(dp1, dp2perp);
    if (!(abs(det) > 1e-12)) return;
    // The gradients of u and v along the surface: texture coordinates per world unit.
    vec3 gu = (dp2perp * duv1.x + dp1perp * duv2.x) / det;
    vec3 gv = (dp2perp * duv1.y + dp1perp * duv2.y) / det;
    vec3 to_eye = scene.camera_pos.xyz - v_world;
    float dist = length(to_eye);
    vec3 view = to_eye / max(dist, 1e-4);
    float ndv = dot(n, view);
    // Faded out far off (too small to see, and costly) and at grazing angles (where the steps show).
    float fade = (1.0 - smoothstep(kReliefNear, kReliefFar, dist)) * smoothstep(0.05, 0.3, ndv);
    if (fade <= 0.0) return;
    float depth = kReliefDepth * fade;
    // How far the texture coordinates move over the relief's whole depth, along the view ray.
    vec3 across = (view - n * ndv) / max(ndv, 0.15);
    vec2 run = vec2(dot(across, gu), dot(across, gv)) * depth;
    int steps = int(mix(24.0, 8.0, ndv));
    float layer = 1.0 / float(steps);
    float d = 0.0, prev_d = 0.0; // the ray's depth under the top, 0..1
    float h = relief_height(slot, v_uv_in, duv1, duv2), prev_h = h;
    for (int i = 0; i < 32 && i < steps && d < 1.0 - h; ++i) {
        prev_d = d;
        prev_h = h;
        d += layer;
        h = relief_height(slot, v_uv_in - run * d, duv1, duv2);
    }
    // Between the last step above the field and the first below it.
    float below = (1.0 - h) - d, above = (1.0 - prev_h) - prev_d;
    float t = abs(below - above) > 1e-5 ? below / (below - above) : 0.0;
    float hit = mix(d, prev_d, clamp(t, 0.0, 1.0));
    v_uv = v_uv_in - run * hit;
    // The field's shadow: up from the hit toward the light, shadowed by what rises over the ray.
    vec3 l = scene.to_light.xyz;
    float ndl = dot(n, l);
    if (ndl <= 0.0 || hit <= 0.0) return;
    vec2 run_l = vec2(dot((l - n * ndl) / max(ndl, 0.15), gu), dot((l - n * ndl) / max(ndl, 0.15), gv)) * depth;
    // Soft: what rises over the ray further from the hit shadows it less (a penumbra), and a relief's shadow never
    // takes all the sun (a small stone's whole shadow read as a hole in the ground).
    float over = 0.0;
    for (int i = 1; i <= 8; ++i) {
        float up = hit * float(i) / 8.0;
        float hh = relief_height(slot, v_uv + run_l * up, duv1, duv2);
        over = max(over, (hh - (1.0 - (hit - up))) * (1.0 - float(i) / 9.0));
    }
    g_relief_shadow = 1.0 - clamp(over * 4.0, 0.0, 1.0) * kReliefShadow * fade;
}

vec3 mapped_normal(vec3 n, vec4 surface, bool packed_channels) {
    vec3 dp1 = dFdx(v_world), dp2 = dFdy(v_world);
    vec2 duv1 = dFdx(v_uv), duv2 = dFdy(v_uv);
    vec3 m = zone_surface_normal(surface, packed_channels);
    // The mesh's own frame where its triangle has one (assets/mesh_tangents.h); else the screen derivatives'.
    vec3 t, b;
    if (!tangent_frame(n, v_tangent, t, b)) {
        vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
        t = dp2perp * duv1.x + dp1perp * duv2.x;
        b = dp2perp * duv1.y + dp1perp * duv2.y;
        float scale = max(dot(t, t), dot(b, b));
        if (!(scale > 1e-20)) return n;
        float inv = inversesqrt(scale) * frame_side(dp1, dp2, n); // lighting.glsl frame_side
        t *= inv;
        b *= inv;
    }
    vec3 mapped = t * m.x + b * m.y + n * m.z;
    float l = length(mapped);
    return l > 1e-6 ? mapped / l : n;
}

// The specular classes' highlight of the sun (Blinn-Phong at the material's shininess, its gloss as the strength) and
// the reflective classes' sky (in place of their environment map), both in the open sky's share of the vertex.
vec3 surface_shine(vec3 n, uint flags, float gloss) {
    vec3 view = normalize(scene.camera_pos.xyz - v_world);
    vec3 shine = vec3(0.0);
    if ((flags & kSpecular) != 0u) {
        vec3 h = normalize(view + scene.to_light.xyz);
        float ndl = max(dot(n, scene.to_light.xyz), 0.0);
        float power = max(pc.extra.x, 1.0);
        shine += scene.light.rgb * g_shadow * ndl * pow(max(dot(n, h), 0.0), power) * gloss * (power + 8.0) / 25.0;
    }
    if ((flags & kReflective) != 0u) {
        vec3 r = reflect(-view, n);
        float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(n, view), 0.0, 1.0), 5.0);
        shine += sky_reflection(normalize(vec3(r.xy, max(r.z, 0.02)))) * min(pc.extra.z, 1.0) * mix(0.25, 1.0, fresnel);
    }
    return shine * v_color.a;
}

vec3 terrain_corner(uint slot, ivec2 corner, vec2 uv, vec2 dx, vec2 dy) {
    vec4 frame = terrain_transform(corner);
    vec2 at = terrain_turn(frame, uv) + frame.zw;
    return ZONE_GRAD(slot, at, terrain_turn(frame, dx), terrain_turn(frame, dy)).rgb;
}

vec3 terrain_detail(uint slot, vec2 uv, bool meadow) {
    if (!meadow && !enhanced() && scene.detail.x < 0.5) return tex(slot, uv).rgb;
    // Ease towards broader mips before the far field shimmers. Keep cutout coverage unchanged.
    float far_mix = smoothstep(90.0, 420.0, distance(v_world, scene.camera_pos.xyz));
    if (meadow) {
        // Equilateral triangles avoid long diagonal bands. Each shared edge
        // samples the same two corners. Rotate the gradients with the UVs.
        vec2 grid = mat2(1.0, 0.0, -0.57735027, 1.15470054) * v_world.xy * 0.083;
        ivec2 cell = ivec2(floor(grid));
        vec2 f = fract(grid);
        float side = step(1.0, f.x + f.y);
        vec3 w = abs(vec3(1.0 - f.x - f.y, f.x - side, f.y - side));
        if (side > 0.5) w.yz = w.zy;
        w *= w;
        w /= dot(w, vec3(1.0));
        vec2 dx = dFdx(uv) * exp2(far_mix), dy = dFdy(uv) * exp2(far_mix);
        // Write out the three samples so FXC needs no indexable local array.
        return w.x * terrain_corner(slot, cell + ivec2(int(side)), uv, dx, dy) +
               w.y * terrain_corner(slot, cell + ivec2(1, 0), uv, dx, dy) +
               w.z * terrain_corner(slot, cell + ivec2(0, 1), uv, dx, dy);
    }
    if (scene.detail.x > 0.5) {
        // Triangular lattice with shared random offsets at each corner. Use
        // gradients from the original UVs so crossing a cell never blurs a mip.
        vec2 grid = v_world.xy * 0.043;
        vec2 cell = floor(grid), f = fract(grid);
        float side = step(1.0, f.x + f.y);
#ifdef HAILSTONE_FXC
        // The three corners written out (Direct3D 12's build): FXC keeps a loop over a local array, in indexable
        // memory, at each of this function's places.
        vec3 w = abs(vec3(1.0 - f.x - f.y, f.x - side, f.y - side));
        if (side > 0.5) w.yz = w.zy;
        w *= w;
        w /= dot(w, vec3(1.0));
        vec2 dx = dFdx(uv) * exp2(far_mix), dy = dFdy(uv) * exp2(far_mix);
        const mat2 jitter = mat2(0.273, 0.413, 0.677, 0.317);
        return w.x * ZONE_GRAD(slot, uv + fract((cell + side) * jitter), dx, dy).rgb +
               w.y * ZONE_GRAD(slot, uv + fract((cell + vec2(1, 0)) * jitter), dx, dy).rgb +
               w.z * ZONE_GRAD(slot, uv + fract((cell + vec2(0, 1)) * jitter), dx, dy).rgb;
#else
        vec2 corners[3] = vec2[3](cell + side, cell + vec2(1, 0), cell + vec2(0, 1));
        vec3 w = abs(vec3(1.0 - f.x - f.y, f.x - side, f.y - side));
        if (side > 0.5) w.yz = w.zy;
        w *= w;
        w /= dot(w, vec3(1.0));
        vec2 dx = dFdx(uv) * exp2(far_mix), dy = dFdy(uv) * exp2(far_mix);
        vec3 result = vec3(0.0);
        for (int i = 0; i < 3; ++i) {
            vec2 shift = fract(corners[i] * mat2(0.273, 0.413, 0.677, 0.317));
            result += w[i] * ZONE_GRAD(slot, uv + shift, dx, dy).rgb;
        }
        return result;
#endif
    }
    vec3 base = ZONE_SAMPLE_BIAS(slot, uv, far_mix).rgb;
    vec2 rotated = mat2(0.6, 0.8, -0.8, 0.6) * uv * 0.72;
    float w = smoothstep(0.25, 0.75, value_noise(v_world.xy * 0.026));
    return mix(base, ZONE_SAMPLE_BIAS(slot, rotated, far_mix).rgb, w * mix(0.65, 0.32, far_mix));
}

// The ground's detail layers in its own pixel (kGroundLayers), so the ground under them is lit once: what drawing
// each layer over it (mode 6) gives. The modern lighting reads them here, in linear light (`ground` linear; `bare`
// what is left of it, `strongest` the largest weight, below 0: no layer shows); the classic lighting reads them at
// the end of main (`classic_ground_layers`), as the scene holds its values. The Direct3D 12 module
// (HAILSTONE_ZONE_IMAGES) reads the same table (rhi::Zone::ground_layers, t2 space3).
#ifndef HAILSTONE_OPENGL // its ground's layers are draws of their own: no table
struct GroundLayer { // render/ground_layers.h
    vec4 box;        // min x, min y, max x, max y
    uint slot;
    float uv_scale;
    uint pad0, pad1;
};
layout(std430, set = 3, binding = 2) readonly buffer GroundLayers { GroundLayer layers[]; } ground_table;
#endif

// pack_ground_layers undone.
uvec3 ground_layer_numbers(vec2 numbers) {
    uvec2 n = uvec2(numbers);
    return uvec3(n.x & 0xffffu, (n.x >> 16) | ((n.y >> 16) << 8), n.y & 0xffffu);
}

#ifdef HAILSTONE_FXC
// A layer's slot comes from its triangle (v_flat), not the draw: read with the real non-uniform mark, which
// zone_textures.glsl takes off every other read in this build (NonUniformResourceIndex in Direct3D 12's).
#undef nonuniformEXT
vec4 zone_texture_varying(uint i, vec2 uv) { return ZONE_SAMPLE(i, uv); }
#define nonuniformEXT(i) (i)

// One layer of ground_layers, its corner weight `corner` (Direct3D 12's build).
void ground_layer(uint number, float corner, inout vec3 ground, inout float bare, inout float strongest) {
    GroundLayer l = ground_table.layers[number];
    float fade = detail_fade(l.box.xy, l.box.zw, scene.camera_pos.xy, scene.fog.y);
    if (fade <= 0.0) return;
    float weight = corner * fade;
    ground = mix(ground, to_linear(zone_texture_varying(l.slot, v_uv * l.uv_scale).rgb), weight);
    bare *= 1.0 - weight;
    strongest = max(strongest, weight);
}
#endif

#ifdef HAILSTONE_OPENGL
vec3 ground_layers(vec3 ground, out float bare, out float strongest) {
    bare = 1.0;
    strongest = -1.0;
    return ground;
}
#else
vec3 ground_layers(vec3 ground, out float bare, out float strongest) {
    bare = 1.0;
    strongest = -1.0;
    uvec3 numbers = ground_layer_numbers(v_flat.yz);
#ifdef HAILSTONE_FXC
    // The three layers written out: FXC keeps a loop's indexed vectors in indexable memory.
    if (numbers.x != 0u) {
        ground_layer(numbers.x, v_color2.x, ground, bare, strongest);
        if (numbers.y != 0u) {
            ground_layer(numbers.y, v_color2.y, ground, bare, strongest);
            if (numbers.z != 0u) ground_layer(numbers.z, v_color2.z, ground, bare, strongest);
        }
    }
#else
    for (int i = 0; i < 3 && numbers[i] != 0u; ++i) {
        GroundLayer l = ground_table.layers[numbers[i]];
        float fade = detail_fade(l.box.xy, l.box.zw, scene.camera_pos.xy, scene.fog.y);
        // Both conditions are the same over the whole triangle, so its pixels' differences still pick the mip level.
        if (fade <= 0.0) continue;
        float weight = v_color2[i] * fade;
        ground = mix(ground, to_linear(tex(l.slot, v_uv * l.uv_scale).rgb), weight);
        bare *= 1.0 - weight;
        strongest = max(strongest, weight);
    }
#endif
    return ground;
}
#endif

// A classic layer's colour `c` (display values) as the scene holds it: linear, or as it is in the Direct3D 12
// module's classic scene (HAILSTONE_DISPLAY_CLASSIC), which holds display values and where mode 6 blended them there.
vec3 classic_layer_value(vec3 c) {
#ifdef HAILSTONE_DISPLAY_CLASSIC
    return c;
#else
    return to_linear(c);
#endif
}

#ifdef HAILSTONE_OPENGL
vec3 classic_ground_layers(vec3 ground, vec3 light, bool fogged, out float strongest) {
    strongest = -1.0;
    return ground;
}
#else
#ifdef HAILSTONE_FXC
// One layer of classic_ground_layers, its corner weight `corner` (Direct3D 12's build).
void classic_ground_layer(uint number, float corner, vec3 light, bool fogged, inout vec3 ground,
                          inout float strongest) {
    GroundLayer l = ground_table.layers[number];
    float fade = detail_fade(l.box.xy, l.box.zw, scene.camera_pos.xy, scene.fog.y);
    if (fade <= 0.0) return;
    float weight = corner * fade;
    vec3 c = zone_texture_varying(l.slot, v_uv * l.uv_scale).rgb * light;
    if (fogged) c = mix(scene.fog_color.rgb, c, v_fog);
    ground = mix(ground, classic_layer_value(c), weight);
    strongest = max(strongest, weight);
}
#endif

// The same layers in the classic lighting, as mode 6 drew them: lit in display values by `light` and mixed with the
// fog there, then blended over the finished ground pixel by weight x fade.
vec3 classic_ground_layers(vec3 ground, vec3 light, bool fogged, out float strongest) {
    strongest = -1.0;
    uvec3 numbers = ground_layer_numbers(v_flat.yz);
#ifdef HAILSTONE_FXC
    // The three layers written out: FXC keeps a loop's indexed vectors in indexable memory.
    if (numbers.x != 0u) {
        classic_ground_layer(numbers.x, v_color2.x, light, fogged, ground, strongest);
        if (numbers.y != 0u) {
            classic_ground_layer(numbers.y, v_color2.y, light, fogged, ground, strongest);
            if (numbers.z != 0u) classic_ground_layer(numbers.z, v_color2.z, light, fogged, ground, strongest);
        }
    }
#else
    for (int i = 0; i < 3 && numbers[i] != 0u; ++i) {
        GroundLayer l = ground_table.layers[numbers[i]];
        float fade = detail_fade(l.box.xy, l.box.zw, scene.camera_pos.xy, scene.fog.y);
        if (fade <= 0.0) continue;
        float weight = v_color2[i] * fade;
        vec3 c = tex(l.slot, v_uv * l.uv_scale).rgb * light;
        if (fogged) c = mix(scene.fog_color.rgb, c, v_fog);
        ground = mix(ground, classic_layer_value(c), weight);
        strongest = max(strongest, weight);
    }
#endif
    return ground;
}
#endif

// Classic paths are painted into the grass. Preserve their centre lines and break
// up only the transition where a wider footprint picks up the opposite colour.
const uint kClassicGround = 1u << 28;
const uint kPaintedPath = 1u << 29;

float ground_contact(vec3 p) {
    if (pc.tex.w == 0u) return 0.0;
    // render::ground_contacts stores centre within cell, height and reach.
    vec2 grid = (p.xy - pc.extra4.xy) / 16.0;
    ivec2 origin = ivec2(floor(grid - 0.5));
    ivec2 size = ZONE_SIZE(pc.tex.w, 0);
    float result = 0.0;
    for (int i = 0; i < 4; ++i) {
        ivec2 cell = origin + ivec2(i & 1, i >> 1);
        if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, size))) continue;
        vec4 base = ZONE_FETCH(pc.tex.w, cell, 0);
        if (base.w == 0.0) continue;
        float r = length(grid - vec2(cell) - base.xy) * 2.0 / base.w;
        float dz = abs(p.z - (pc.extra4.z + pc.extra4.w * base.z));
        result = max(result, (1.0 - smoothstep(0.25, 1.0, r)) * (1.0 - smoothstep(3.0, 8.0, dz)));
    }
    return result;
}

float grass_weight(vec3 c) {
    return smoothstep(-0.015, 0.055, c.g - max(c.r, c.b * 1.12));
}

vec3 classic_ground(vec3 base, vec3 n, uint flags) {
    vec2 p = v_world.xy;
    vec2 dx = dFdx(p), dy = dFdy(p);
    float facing = smoothstep(0.48, 0.88, n.z);
    float near_weight = 1.0 - smoothstep(85.0, 240.0, distance(v_world, scene.camera_pos.xyz));
    if (facing <= 0.0) return base;
    float patchiness = fbm2(p * 0.043);
    float tuft = value_noise(p * 0.39 + patchiness * 2.0);
    vec3 soil = base;
    float green = grass_weight(base);
    if ((flags & kPaintedPath) != 0u) {
        // A local average spanning several source texels softens sharp painted edges.
        // Stop before the footprint grows across the whole trail in the distance.
        vec3 local = ZONE_LOD(pc.tex.x, v_uv_in, 2.8).rgb;
        float border = smoothstep(0.04, 0.48, abs(green - grass_weight(local)));
        soil = mix(base, local, near_weight * border * (0.35 + 0.5 * tuft));
    } else {
        // A second scale on plain grass, masked out of stone and soil on mixed tiles.
        const mat2 turn = mat2(0.8, 0.6, -0.6, 0.8);
        vec3 other = ZONE_GRAD(pc.tex.x, turn * p * 0.073, turn * dx * 0.073, turn * dy * 0.073).rgb;
        soil = mix(base, other, green * grass_weight(other) * smoothstep(0.22, 0.78, patchiness) * 0.68);
    }
    float mottling = patchiness - 0.5;
    soil *= 1.0 + vec3(0.52, 0.29, 0.14) * mottling + (tuft - 0.5) * 0.15 * near_weight;
    if (near_weight > 0.0) {
        // Retain only the fine luminance of a smaller repeat. Remove its broad colour so
        // painted paths cannot reappear as little stripes across the original trail.
        vec2 fine = p * 0.18 + patchiness * 0.23;
        vec3 sample_rgb = ZONE_GRAD(pc.tex.x, fine, dx * 0.18, dy * 0.18).rgb;
        vec3 mean = ZONE_LOD(pc.tex.x, fine, 2.6).rgb;
        float grit = dot(sample_rgb - mean, vec3(0.3, 0.59, 0.11));
        float pixels = max(length(dx), length(dy)) * 0.18 * float(ZONE_SIZE(pc.tex.x, 0).x);
        soil *= 1.0 + near_weight * (1.0 - smoothstep(1.0, 4.0, pixels)) * clamp(1.35 * grit, -0.17, 0.17);
        float roots = near_weight * ground_contact(v_world) * (0.8 + 0.4 * tuft);
        soil *= 1.0 - roots * vec3(0.16, 0.36, 0.32);
    }
    return mix(base, soil, facing);
}

// No height map on these WLD materials. Measure the painted stone against its neighbourhood
// so that broad baked shadows do not become holes. The pale joints in cobbled paving sit low.
const uint kClassicRelief = 1u << 26;
const uint kPaleMortar = 1u << 27;
const vec3 kHeightLuma = vec3(0.2126, 0.7152, 0.0722);

vec2 timber_coord(vec2 p) {
    p.x += 2.4 * value_noise(p * vec2(0.09, 0.032));
    return p;
}

float inferred_height(uint slot, vec2 p, vec2 texel, float reference, bool wood, bool pale) {
    if (wood) {
        vec2 q = timber_coord(p);
        return 0.68 * value_noise(q * vec2(1.0, 0.082)) + 0.32 * value_noise(q * vec2(2.7, 0.26));
    }
    float y = dot(ZONE_LOD(slot, p * texel, pale ? 1.65 : 1.35).rgb, kHeightLuma);
    float rise = pale ? reference - y : y - reference;
    return pale ? smoothstep(-0.105, 0.008, rise) : smoothstep(-0.115, 0.055, rise);
}

// Trace a short view ray in source texels. Both lighting passes use the same hit and
// surface gradient. Keep the geometry normal for shadow bias and the mesh for depth.
vec3 classic_relief(uint flags, vec3 n, out float cavity) {
    cavity = 1.0;
    uint slot = pc.tex.x;
    vec2 size = vec2(ZONE_SIZE(slot, 0));
    vec2 texel = 1.0 / size;
    vec2 p = v_uv_in * size;
    vec2 dx = dFdx(p), dy = dFdy(p);
    vec3 x = dFdx(v_world), y = dFdy(v_world);
    vec3 px = cross(y, n), py = cross(n, x);
    float det = dot(x, px);
    if (!(abs(det) > 1e-12)) return n;
    vec3 gu = (px * dx.x + py * dy.x) / det;
    vec3 gv = (px * dx.y + py * dy.y) / det;
    float density = max(length(gu), length(gv));
    if (!(density > 1e-4)) return n;
    vec3 eye = scene.camera_pos.xyz - v_world;
    float dist = length(eye);
    vec3 view = eye / max(dist, 1e-4);
    float facing = dot(n, view);
    bool wood = ((flags >> 13) & 3u) == 1u;
    bool pale = (flags & kPaleMortar) != 0u;
    float footprint = max(length(dx), length(dy));
    float fade = smoothstep(0.12, 0.42, facing) * (1.0 - smoothstep(28.0, 75.0, dist));
    fade *= wood ? 1.0 - smoothstep(0.12, 0.35, footprint) : 1.0 - smoothstep(0.5, 1.3, footprint);
    if (fade <= 0.0) return n;

    // Bound the depth in both world units and texels for differently scaled or stretched art.
    float depth = fade * (wood ? min(0.022, 0.29 / density) : min(0.145, 1.45 / density));
    vec2 run = vec2(dot(view, gu), dot(view, gv)) * depth / max(facing, 0.4);
    float ref = wood ? 0.0 : dot(ZONE_LOD(slot, v_uv_in, 3.25).rgb, kHeightLuma);
    float stepDepth = wood ? 0.25 : 0.125;
    float t = 0.0;
    float gap = 1.0 - inferred_height(slot, p, texel, ref, wood, pale);
    for (int i = 0; i < 8 && gap > 0.0; ++i) {
        float next = t + stepDepth;
        float remaining = 1.0 - next - inferred_height(slot, p - next * run, texel, ref, wood, pale);
        t = remaining > 0.0 ? next : t + stepDepth * gap / (gap - remaining);
        gap = remaining;
    }
    p -= t * run;
    v_uv = p * texel;
    float radius = wood ? 0.22 : 1.1;
    vec2 du = vec2(radius, 0.0), dv = du.yx;
    float u = inferred_height(slot, p + du, texel, ref, wood, pale) -
              inferred_height(slot, p - du, texel, ref, wood, pale);
    float v = inferred_height(slot, p + dv, texel, ref, wood, pale) -
              inferred_height(slot, p - dv, texel, ref, wood, pale);
    vec3 slope = (u * gu + v * gv) * (0.5 * depth / radius);
    cavity = 1.0 - (wood ? 0.14 : 0.38) * fade * t * t;
    return normalize(n - slope / max(1.0, length(slope)));
}

// Original WLD diffuse maps only. Work in source texels so the finish follows a rotated beam
// and stays fixed on a model. Suppress each octave before it shrinks below two screen pixels.
float grain_band(vec2 p, float footprint) {
    return (value_noise(p) - 0.5) * (1.0 - smoothstep(0.20, 0.50, footprint));
}

vec3 classic_detail(vec3 base, uint kind, uint slot, vec2 uv) {
    vec2 size = vec2(ZONE_SIZE(slot, 0));
    vec2 p = uv * size;
    float footprint = max(length(dFdx(v_uv_in) * size), length(dFdy(v_uv_in) * size));
    float amount = 1.0 - smoothstep(0.35, 0.95, footprint);
    if (amount <= 0.0) return base;

    // A wider mip supplies only local contrast. Bound the correction at painted edges
    // and scale all channels together to keep coloured stone and timber in the same palette.
    vec3 broad = ZONE_LOD(slot, uv, 1.75).rgb;
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    float contrast = dot(base - broad, luma);
    float lift = clamp(contrast * 0.82, -0.075, 0.075) * (1.0 - smoothstep(0.10, 0.32, abs(contrast)));
    float detail;
    if (kind == 1u) {
        // Reuse the original wood's fine contrast at quarter scale. Subtract
        // its local mean so board outlines and baked shadows stay at full size.
        float fine = 1.0 - smoothstep(0.09, 0.23, footprint);
        if (fine > 0.0) {
            vec3 sample_rgb = ZONE_LOD(slot, uv * 4.0, 0.0).rgb;
            vec3 mean = ZONE_LOD(slot, uv * 4.0, 1.65).rgb;
            lift += fine * timber_contrast(dot(sample_rgb, luma), dot(mean, luma));
        }
        // Bend long fibres together, with finer pores between them.
        p = timber_coord(p);
        detail = 0.24 * grain_band(p * vec2(1.0, 0.082), footprint)
               + 0.26 * grain_band(p * vec2(2.7, 0.26), footprint * 2.7)
               + 0.13 * grain_band(p * 3.6, footprint * 3.6);
    } else {
        vec2 r = mat2(0.8, 0.6, -0.6, 0.8) * p;
        detail = 0.20 * grain_band(r * 0.67, footprint * 0.67)
               + 0.30 * grain_band(p * 1.7, footprint * 1.7)
               + 0.23 * grain_band(r * 3.3, footprint * 3.3);
        if (kind == 3u) detail *= 0.68;
        if (kind == 2u && footprint < 0.65) {
            // Follow the relief hit, but fade using the original mesh footprint.
            vec2 du = vec2(1.35 / size.x, 0.0), dv = vec2(0.0, 1.35 / size.y);
            vec4 ring = vec4(dot(ZONE_LOD(slot, uv - du, 0.0).rgb, luma),
                             dot(ZONE_LOD(slot, uv + du, 0.0).rgb, luma),
                             dot(ZONE_LOD(slot, uv - dv, 0.0).rgb, luma),
                             dot(ZONE_LOD(slot, uv + dv, 0.0).rgb, luma));
            float close = 1.0 - smoothstep(0.18, 0.65, footprint);
            lift = mix(lift, masonry_gain(dot(base, luma), ring), 0.62 * close);
            detail *= 1.0 - 0.20 * close;
        }
    }
    return clamp(base * (1.0 + amount * (lift + detail)), 0.0, 1.0);
}

#if defined(HAILSTONE_TILE) || defined(HAILSTONE_ZONE_PLAIN) || defined(HAILSTONE_ZONE_CLASSIC)
const uint kRareSurface = kUnlit | kWaterSurface | kLavaSurface | kWaterCopies | kNormalMap | kSpecular | kReflective |
                          kPackedNormal | kGlow | kAdditiveGlow | kMplCoverage | kLandSplat | kClassicRelief;
#endif

void main() {
#ifndef HAILSTONE_ZONE_LIGHT
    // The isometric camera's cut (game/iso_occlusion.h). The depth pre-pass (zone_depth.frag) must discard every pixel
    // this shader discards, here and at the alpha test below: the colour pass over it tests depth equal and writes
    // none (tests/depth_prepass_test.cpp checks the two call the same discard helpers).
    // (kLightOnly: none; its equal depth test keeps the pre-pass's cuts.)
    if (!kLightOnly && reveal_discard(v_world, gl_FragCoord.xy, scene.reveal_origin, scene.reveal_axis,
                                      scene.reveal_shape, scene.reveal_roof))
        discard;
    // A level of detail in its fade into the next (render/lod_bands.h): each sample shows one of the two. Its mask
    // is combined with the alpha test below, as in zone_depth.frag.
    int lod_samples = lod_fade_samples((pc.tex2.z & kFlagLodFade) != 0u, v_flat.x, pc.extra3, gl_FragCoord.xy);
    if (!kLightOnly && lod_samples == 0) discard;
#endif
    uint mode = SURFACE(0u, pc.tex2.y);
    uint flags = SURFACE(pc.tex2.z & ~kRareSurface, pc.tex2.z);
    bool unlit = SURFACE(false, (flags & kUnlit) != 0u);
#ifdef HAILSTONE_ZONE_LIGHT
    // Both users of this build draw only opaque Modern scenery (in_depth_prepass). Leave the blended
    // materials out so the solid pipeline does not carry the water march or its scene texture bindings.
    g_modern = true;
#elif defined(HAILSTONE_ZONE_CLASSIC)
    g_modern = false;
#else
    g_modern = SURFACE(true, scene.params.x > 0.5);
#endif
    float len = length(v_normal);
    vec3 n = len > 1e-6 ? v_normal / len : vec3(0.0, 0.0, 1.0);
    v_uv = v_uv_in;
    uint height_slot = SURFACE(0u, uint(pc.params.w + 0.5));
    if (height_slot != 0u && g_modern && !unlit && mode == 0u && (flags & (kWaterSurface | kLavaSurface)) == 0u)
        relief(height_slot, n);
    // The EQG materials' normal maps (modern): on the mesh's tangent frame (assets/mesh_tangents.h), or where its
    // triangle has none the position's and the texture coordinates' screen derivatives', the map's green along +v as
    // Direct3D's maps have it.
    bool has_surface = mode == 0u && (flags & kNormalMap) != 0u && !unlit;
    bool packed_surface = (flags & kPackedNormal) != 0u;
    vec4 surface = has_surface && (g_modern || (flags & kGlow) != 0u) ? tex(pc.tex.y, v_uv) : vec4(0.5, 0.5, 1.0, 1.0);
    if (g_modern && has_surface) n = mapped_normal(n, surface, packed_surface);
    // A texture pack's maps, on the classic effect in the modern lighting.
    uint pack_maps = SURFACE(0u, pc.tex2.w);
    uint normal_slot = pack_maps & 0xffffu, rough_slot = pack_maps >> 16;
    bool mapped = g_modern && !unlit && mode == 0u && (flags & (kWaterSurface | kLavaSurface)) == 0u;
    vec3 sn = mapped && normal_slot != 0u ? PACK_NORMAL_T(n, v_tangent, v_world, v_uv_in, tex(normal_slot, v_uv).rg * 2.0 - 1.0) : n;
    if (enhanced() && pc.params.x > 0.0 && normal_slot != 0u)
        sn = normalize(mix(sn, n, smoothstep(35.0, 150.0, distance(scene.camera_pos.xyz, v_world)) * 0.85));
    if (scene.detail.x > 0.5 && mapped && normal_slot != 0u && pc.params.x <= 0.0)
        sn = normalize(mix(sn, n, smoothstep(75.0, 300.0, distance(scene.camera_pos.xyz, v_world)) * 0.55));
    float cavity = 1.0;
    if (mapped && (flags & kClassicRelief) != 0u) sn = classic_relief(flags, n, cavity);
    if (unlit) g_light = vec3(1.0);
#ifndef HAILSTONE_OPENGL
    else if (g_modern && kLightFetched) g_light = fetched_light(n, sn, pc.params.x > 0.0);
#endif
    else if (g_modern) g_light = modern_light(n, sn, pc.params.x > 0.0);
    else if (scene.ambient.w > 0.5) {
        // The smooth classic lighting: the region light per pixel, so the sun shades a large triangle evenly and its
        // saturation follows the pixel, not the corners. A mesh without normals (none to light) takes none here too.
        float a = mode == 6u ? 1.0 : v_color.a;
        g_light = classic_region_light(v_color.rgb, a, len > 1e-6 ? n : vec3(0.0), scene.ambient.rgb,
                                       scene.special_ambient.rgb, scene.bounce.rgb, scene.directional.rgb,
                                       scene.direction.xyz) + v_point;
    } else g_light = v_light.rgb; // the lit vertex colour (zone.vert)
    if (kLightOnly) {
        o_color = vec4(g_light, g_ambient);
        return;
    }
#ifdef HAILSTONE_ALL_ZONE_INPUTS
    // Direct3D 12 (cmake/D3D12Shaders.cmake) refuses a pipeline whose pixel shader leaves out some of zone.vert's
    // outputs (zone_depth.frag). HAILSTONE_ZONE_LIGHT's build has no use for these two, the classic lighting's: named
    // here, where the light pass has already returned.
    if (kLightOnly) o_color.r = v_light.x + v_fog;
#endif
    float k = scene.fog.z;
    vec3 color;
    bool ground_fx = g_modern && !unlit && scene.detail.y > 0.5;
    float grain_weight = 0.0;
    if (ground_fx && (mode == 1u || mode == 4u))
        grain_weight = 2.0 * fbm2(v_world.xy * 0.42) - 1.0;
    float alpha;
    vec3 plain = vec3(0.0); // what main shows of the surface under the light, without highlights or glow (ao_share.glsl)
    float bare_ground = 1.0; // the share of the ground its detail layers leave (ground_layers)
    float strongest_layer = -1.0;
    if (mode == 1u) {
        // Terrain_*Detail: rgb = 2 v0 v1 ColorMap (detail blend), a = ColorMap.a.
        vec4 cmap = tex(pc.tex.x, v_uv);
        bool meadow = g_modern && pc.extra.w < 0.0;
        int n = int(abs(pc.extra.w) + 0.5);
        vec3 m = n >= 2 ? tex(pc.tex.y, v_uv).rgb : vec3(0.0);
        if (ground_fx && n == 2) m.g += terrain_transfer(m.g, 1.0 - m.g, grain_weight);
        if (ground_fx && n >= 3) {
            float rg = terrain_transfer(m.r, m.g, grain_weight);
            float gb = terrain_transfer(m.g - rg, m.b, -grain_weight);
            m += vec3(rg, gb - rg, -gb);
        }
        vec3 detail = vec3(1.0);
        if (n == 1) {
            detail = terrain_detail(pc.tex.z, v_uv2 * pc.extra.x, meadow);
        } else if (n == 2) {
            detail = terrain_detail(pc.tex.z, v_uv2 * pc.extra.x, meadow) * (1.0 - m.g) + terrain_detail(pc.tex.w, v_uv2 * pc.extra.y, meadow) * m.g;
        } else if (n >= 3) {
            detail = terrain_detail(pc.tex.z, v_uv2 * pc.extra.x, meadow) * m.r + terrain_detail(pc.tex.w, v_uv2 * pc.extra.y, meadow) * m.g +
                     terrain_detail(pc.tex2.x, v_uv2 * pc.extra.z, meadow) * m.b;
        }
        // Broad patches of lighter, drier ground cross both tile and
        // material boundaries. Keep the overlay's opacity and masks intact.
        if (meadow) {
            vec2 p = v_world.xy * 0.0107;
            float broad = value_noise(p + vec2(13.6, 41.9)) - 0.5;
            float local = value_noise(mat2(0.8, 0.6, -0.6, 0.8) * p * 3.71 + broad) - 0.5;
            detail *= 1.0 + vec3(1.0, 0.87, 0.64) * (0.31 * broad + 0.19 * local);
        }
        // NoDetail is a fixed-function technique (DX6, no pixel shader): ColorMap x v0.
        color = n == 0 ? lit(cmap.rgb) : lit(2.0 * v_color2.rgb * cmap.rgb * detail);
        plain = color;
        alpha = cmap.a;
#ifndef HAILSTONE_ZONE_LIGHT
    } else if (mode == 2u) {
        // RegionWaterFall PS11: rgb = Diffuse0(t0).rgb x v0, a = Diffuse0(t1).a.
        vec2 t0 = v_uv + pc.slide.xy * k;
        vec2 t1 = v_uv + pc.slide.zw * k;
        vec4 c0 = tex(pc.tex.x, t0), c1 = tex(pc.tex.x, t1);
        alpha = c1.a;
        if (g_modern) {
            // The colour and the coverage scroll at different rates, so the colour is often read where the texture
            // is clear (black in most falls) under a sheet the alpha says is there: dark curtains in the water. The
            // colour of the water is the texture's own where it shows, else its average; the sheet is a little
            // brighter where it is thick (white water) and glints.
            vec3 average = ZONE_LOD(pc.tex.x, v_uv, 14.0).rgb /
                           max(ZONE_LOD(pc.tex.x, v_uv, 14.0).a, 0.05);
            vec3 water = (c0.rgb * c0.a + c1.rgb * c1.a + min(average, vec3(1.0)) * 0.15) / (c0.a + c1.a + 0.15);
            color = lit(water) * (1.0 + 0.35 * c0.a * c1.a);
            plain = color;
            vec3 view = normalize(scene.camera_pos.xyz - v_world);
            float rim = pow(1.0 - abs(dot(normalize(v_normal), view)), 3.0);
            color += sky_reflection(vec3(0.0, 0.0, 1.0)) * 0.25 * rim * v_color.a;
        } else {
            color = lit(c0.rgb);
        }
#endif
    } else if (mode == 3u) {
        // RegionLava PS14 with PointLight0 = 0 (single pass):
        // c = Diffuse0(A) v0, rgb = lerp(2 Diffuse1(B), c, Diffuse0(A).a), a = 1.
        vec4 d0 = tex(pc.tex.x, v_uv + pc.slide.xy * k);
        vec3 d1 = tex(pc.tex.y, v_uv + pc.slide.zw * k).rgb;
        // The class draws lava and other slow-moving surfaces (energy, slime, mist): the modern lighting makes a
        // fire-coloured one lava (or one its texture's name calls lava, kMolten).
        vec3 average = ZONE_LOD(pc.tex.x, v_uv, 14.0).rgb;
        if (g_modern && ((flags & kMolten) != 0u || warm(average)))
            color = modern_lava(mix(min(2.0 * d1, vec3(1.0)), d0.rgb, d0.a), 1.0 - d0.a,
                                v_world.xy * 0.045 + (pc.slide.xy + pc.slide.zw) * k * 0.5);
        else {
            color = mix(emit(2.0 * d1), lit(d0.rgb), d0.a);
            plain = lit(d0.rgb) * d0.a;
        }
        alpha = 1.0;
    } else if (mode == 4u) {
        // RegionTerrain PS11: rgb = (Detail1 w.x + Detail2 w.y) 2 Coverage v1 v0, w = UV set 2.
        vec3 d1 = tex(pc.tex.x, v_uv).rgb;
        vec3 d2 = tex(pc.tex.y, v_uv).rgb;
        vec3 cov = tex(pc.tex.z, v_uv * pc.params.z).rgb;
        float shift = terrain_transfer(v_uv2.x, v_uv2.y, grain_weight);
        color = lit((d1 * (v_uv2.x + shift) + d2 * (v_uv2.y - shift)) * 2.0 * cov * v_color.rgb);
        plain = color;
        alpha = 1.0;
#ifndef HAILSTONE_ZONE_LIGHT
    } else if (mode == 5u) {
        // RegionWater PS20 without the cube-map reflection (the scene SkyCube
        // is not built): two scrolling normal samples, Fresnel, the water
        // colours by n.v; a = F x 2.9.
        // The normal map is slot 1 (frames hold the diffuse map when the material has one, else the normal map).
        uint wave_slot = pc.tex.y != 0u ? pc.tex.y : pc.tex.x;
        vec2 uv = v_uv * pc.extra.z;
        vec3 n1 = tex(wave_slot, uv - pc.slide.xy * k).rgb * 2.0 - 1.0;
        vec3 n2 = tex(wave_slot, uv * 2.0 + pc.slide.zw * k).rgb * 2.0 - 1.0;
        vec3 wn = n1 + n2;
        float dist = length(v_world - scene.camera_pos.xyz);
        wn.z += 2.0 * (1.0 - clamp((300.0 - dist) / 300.0, 0.0, 1.0));
        wn = normalize(wn);
        vec3 view = normalize(scene.camera_pos.xyz - v_world);
        float nv = clamp(dot(wn, view), 0.0, 1.0);
        float F = (1.0 - pc.extra.x) * pow(1.0 - nv, pc.extra.y) + pc.extra.x;
        vec3 water = mix(pc.extra2.rgb, pc.extra3.rgb, 1.0 - nv);
        if (g_modern && (flags & kEnergy) != 0u) {
            // RegionLavaH (harbingers' towers): the original's Fresnel bias of 1 makes it opaque, its diffuse map is
            // molten rock: drawn as lava running down the walls, the two scrolling normal samples bending it, its
            // noise taken in the texture's own coordinates (the walls stand upright).
            float t = scene.time.x;
            vec2 bend = (n1.xy + n2.xy) * 0.03;
            vec3 rock = tex(pc.tex.x, uv + bend + vec2(0.0, -t * 0.02)).rgb;
            color = modern_lava(rock, 0.3, uv * 3.0 + bend * 4.0 + vec2(0.0, -t * 0.05));
            alpha = 1.0;
        } else if (g_modern) {
            alpha = clamp(F * 2.9, 0.0, 1.0);
            // The water's colour: its two water colours, or where both are black (bloodfalls) the diffuse map's.
            vec3 albedo = mix(pc.extra2.rgb, pc.extra3.rgb, 0.5);
            if (dot(albedo, vec3(1.0)) < 0.03 && pc.tex.x != pc.tex.y)
                albedo = ZONE_LOD(pc.tex.x, v_uv, 14.0).rgb;
            // The reflection colour, as strong as the material reflects (white, at least half, for plain water).
            vec3 tint = mix(vec3(1.0), pc.extra4.rgb, clamp(pc.extra4.a, 0.0, 1.0));
            // A steep surface is a fall, not a level body of water.
            if (abs(v_normal.z) < 0.6 * max(length(v_normal), 1e-6))
                color = falling_water(to_linear(albedo),
                                      to_linear(pc.tex.x != pc.tex.y ? tex(pc.tex.x, uv - pc.slide.xy * k).rgb : albedo),
                                      normalize(wn), to_linear(tint), flags);
            else
                color = modern_water(to_linear(albedo), alpha, flags, to_linear(tint));
        } else {
            vec3 v_lit = g_light + abs(dot(wn, -scene.direction.xyz)) * scene.directional.rgb;
            color = v_lit * water;
        }
        if ((flags & kEnergy) == 0u) plain = color;
        if (!g_modern) alpha = clamp(F * 2.9, 0.0, 1.0);
    } else if (mode == 6u) {
        // COLOROP MODULATE (texture x diffuse); ALPHAOP MODULATE of TEXTUREFACTOR (0xff) and the diffuse alpha.
        color = lit(tex(pc.tex.x, v_uv).rgb);
        plain = color;
        alpha = v_color2.a;
#endif
    } else {
        // The ray can jump between neighbouring stones. Use the mesh footprint across that edge.
        vec4 t = (flags & kClassicRelief) != 0u && g_modern
                     ? ZONE_GRAD(pc.tex.x, v_uv, dFdx(v_uv_in), dFdy(v_uv_in))
                     : tex(pc.tex.x, v_uv);
        if ((flags & kMplCoverage) != 0u)
            t.rgb = surface_coverage_color(t.rgb, tex(pc.tex2.x, v_uv * pc.params.z).rgb);
        // The land's generated terrain (render/horizon.h): rock on the steep and the high, sand by the water, the edges
        // between broken up by the textures' own light and dark so they do not follow the triangles.
        if ((flags & kLandSplat) != 0u) {
            if (enhanced() || scene.detail.x > 0.5) t.rgb = terrain_detail(pc.tex.x, v_uv, false);
            // The ground's repeat broken up: the texture over itself at a fifteenth of its scale, as a light and dark.
            vec3 ground_average = max(ZONE_LOD(pc.tex.x, v_uv, 14.0).rgb, vec3(0.02));
            t.rgb *= mix(vec3(1.0), clamp(tex(pc.tex.x, v_uv * 0.067).rgb / ground_average, 0.6, 1.5), 0.55);
            // The rock at its own scale (params.z), mapped from all three axes and blended by how the surface faces each
            // (not switched between them: a switch drew a seam along every slope that turned past 45 degrees), twice, the
            // second turned and at another scale, blended by a slow pattern over the world (one repeat of a rock texture
            // with bands in it drew the same bands down every slope), then pulled half way to its own average colour:
            // from afar a slope is its rock's colour more than its pattern. Only where the vertices say some rock or sand
            // may show, with the gradients taken first, so the branch does not upset the mip chosen.
            vec3 rock = t.rgb;
            vec3 sand = t.rgb;
            const vec3 dwx = dFdx(v_world), dwy = dFdy(v_world);
            if (v_uv2.x > 0.1 || v_color2.w > 0.1) {
                float scale = pc.params.z > 0.0 ? pc.params.z : 0.01;
                vec3 an = abs(normalize(v_normal));
                vec3 tw = pow(an, vec3(4.0));
                tw /= max(tw.x + tw.y + tw.z, 1e-4);
                const mat2 turn = mat2(0.799, 0.602, -0.602, 0.799);
                vec3 w2 = vec3(turn * v_world.xy, v_world.z) * 0.63 + vec3(311.0, 173.0, 0.0);
                vec3 w2x = vec3(turn * dwx.xy, dwx.z) * 0.63, w2y = vec3(turn * dwy.xy, dwy.z) * 0.63;
                #define ROCK(w, gx, gy) \
                    (ZONE_GRAD(pc.tex.y, (w).yz * scale, (gx).yz * scale, (gy).yz * scale).rgb * tw.x + \
                     ZONE_GRAD(pc.tex.y, (w).xz * scale, (gx).xz * scale, (gy).xz * scale).rgb * tw.y + \
                     ZONE_GRAD(pc.tex.y, (w).xy * scale, (gx).xy * scale, (gy).xy * scale).rgb * tw.z)
                vec3 rock_a = ROCK(v_world, dwx, dwy);
                vec3 rock_b = ROCK(w2, w2x, w2y);
                #undef ROCK
                float swirl = 0.5 + 0.5 * sin(v_world.x * 0.0017 + 1.3 * sin(v_world.y * 0.0011)) *
                                        sin(v_world.y * 0.0013 + 1.1 * sin(v_world.x * 0.0009));
                rock = mix(rock_a, rock_b, smoothstep(0.25, 0.75, swirl));
                vec3 rock_average = max(ZONE_LOD(pc.tex.y, vec2(0.5), 14.0).rgb, vec3(0.02));
                rock = mix(rock_average, rock, 0.55);
            }
            if (v_uv2.y > 0.05) {
                sand = ZONE_GRAD(pc.tex.z, v_uv, dFdx(v_uv), dFdy(v_uv)).rgb;
                if (pc.tex.z == pc.tex.x) sand = vec3(dot(sand, vec3(0.33))) * vec3(1.55, 1.42, 1.15);
            }
            // The edges broken up by the light and dark between the ground and the rock (none where no rock was taken).
            float grain = v_uv2.x > 0.1 ? dot(t.rgb - rock, vec3(0.33)) : 0.0;
            if (v_uv2.x > 0.1)
                t.rgb = mix(t.rgb, rock, smoothstep(0.35, 0.65, clamp(v_uv2.x + grain * 0.6, 0.0, 1.0)) *
                                             smoothstep(0.1, 0.25, v_uv2.x));
            if (v_uv2.y > 0.05) t.rgb = mix(t.rgb, sand, smoothstep(0.2, 0.8, clamp(v_uv2.y + grain * 0.4, 0.0, 1.0)));
            // The land's spare vertex colour holds runoff, spray, snow and scree. Negative rock
            // weight marks the flat colours of the little buildings and ships instead.
            if (v_uv2.x < 0.0) {
                t = vec4(v_color2.rgb, 1.0);
            } else if (v_uv2.x > 1.5) {
                t.rgb = mix(rock, vec3(dot(rock, vec3(0.3, 0.6, 0.1))), 0.82) * vec3(0.88, 0.83, 0.78);
            } else if (any(greaterThan(v_color2, vec4(0.0)))) {
                float grain_land = fbm2(v_world.xy * 0.057);
                float rubble = smoothstep(0.2, 0.85, v_color2.w + 0.35 * (grain_land - 0.5));
                t.rgb = mix(t.rgb, rock * (0.64 + grain_land * 0.55), rubble);
                float snow = smoothstep(0.15, 0.82, v_color2.z + 0.22 * (grain_land - 0.5));
                t.rgb = mix(t.rgb, vec3(0.81, 0.87, 0.94) * (0.9 + 0.16 * grain_land), snow);
                if (v_color2.r > 0.0 || v_color2.g > 0.0) {
                    float cycle = scene.time.x * (6.28318530718 / 1024.0);
                    float bank = v_color2.r + (grain_land - 0.5) * 0.18;
                    float crest = sin(v_world.z * 0.48 + cycle * 870.0 + grain_land * 6.0);
                    float fall = v_color2.g;
                    vec3 stream = mix(vec3(0.16, 0.36, 0.42), vec3(0.78, 0.9, 0.96),
                                      0.12 + 0.075 * crest + fall * (0.6 + 0.18 * crest));
                    t.rgb = mix(t.rgb, stream, smoothstep(0.45, 0.54, bank));
                    vec2 drift = vec2(cos(cycle * 37.0), sin(cycle * 37.0));
                    float mist = fbm2(v_world.xy * 0.048 + 1.3 * drift);
                    t.rgb = mix(t.rgb, vec3(0.88, 0.95, 1.0), fall * mist * 0.72);
                }
            }
        }
        if (mapped && (flags & kClassicGround) != 0u) t.rgb = classic_ground(t.rgb, n, flags);
        uint grain_kind = (flags >> 13) & 3u; // render/zone_surface.h
        if (g_modern && grain_kind != 0u) t.rgb = classic_detail(t.rgb, grain_kind, pc.tex.x, v_uv);
        if (ground_fx && (flags & kNaturalGround) != 0u) {
            float cover = smoothstep(0.55, 0.9, n.z);
            float broad = fbm2(v_world.xy * 0.027) - 0.5;
            float grain = value_noise(v_world.xy * 0.57) - 0.5;
            t.rgb *= 1.0 + cover * (vec3(0.20, 0.13, 0.065) * broad + 0.055 * grain);
        }
        if (g_modern && (flags & kGroundLayers) != 0u)
            color = ground_layers(to_linear(t.rgb), bare_ground, strongest_layer) * g_light * cavity;
        else
            color = lit(t.rgb) * cavity;
        plain = color;
        alpha = t.a;
        // The sun's or moon's highlight, shadowed, by the sky's share of the light (v_color.a).
        if (mapped && pack_maps != 0u) {
            vec3 V = normalize(scene.camera_pos.xyz - v_world);
            float roughness = rough_slot != 0u ? mix(0.5, 1.0, tex(rough_slot, v_uv).r) : 0.85;
            if (enhanced()) {
                // Broaden highlights when the normals vary within a pixel.
                vec3 dx = dFdx(sn), dy = dFdy(sn);
                roughness = min(1.0, sqrt(roughness * roughness + 0.25 * (dot(dx,dx) + dot(dy,dy))));
                float fresnel = 0.04 + 0.96 * pow(1.0 - clamp(dot(V,sn), 0.0, 1.0), 5.0);
                vec3 environment = hemisphere(reflect(-V,sn), scene.sky.rgb, scene.ground.rgb) * v_color.a;
                color = mix(color, environment, fresnel * (1.0 - roughness));
                plain *= 1.0 - fresnel * (1.0 - roughness);
            }
            color += pack_specular(sn, V, scene.to_light.xyz, scene.light.rgb * (g_shadow * v_color.a), roughness);
        }
#ifndef HAILSTONE_ZONE_LIGHT
        if (g_modern && (flags & kWaterSurface) != 0u) {
            // The texture's average (its last mip) is the water's colour, a little of the texture itself kept.
            vec3 average = ZONE_LOD(pc.tex.x, v_uv, 14.0).rgb;
            color = modern_water(to_linear(mix(average, t.rgb, 0.3)), alpha, flags, vec3(1.0));
            plain = color;
        } else
#endif
        if (g_modern && (flags & kLavaSurface) != 0u) {
            color = modern_lava(t.rgb, 0.0, v_world.xy * 0.045);
            plain = vec3(0.0);
        }
    }
    if (g_modern && !unlit && mode == 0u && (flags & (kSpecular | kReflective)) != 0u)
        color += surface_shine(n, flags, zone_surface_gloss(surface, packed_surface, pc.extra.y));
    if (g_modern && !unlit && (flags & (kWaterSurface | kLavaSurface)) == 0u && mode != 2u && mode != 3u &&
        SURFACE(false, true) &&
        (scene.weather.x > 0.0 || scene.weather.y > 0.0 || scene.weather.w > 0.0)) {
        float dry = ao_luminance(color);
        color = weathered(color, n, pc.params.x > 0.0);
        plain *= ao_luminance(color) / max(dry, 1e-6); // snow, soak and puddles as far as they change the light
    }
    if (scene.detail.w > 0.0 && !unlit && pc.params.x <= 0.0 && n.z > 0.62 &&
        (flags & (kWaterSurface | kLavaSurface | kAdditiveGlow)) == 0u && (mode == 0u || mode == 1u || mode == 4u) &&
        distance(scene.camera_pos.xyz, v_world) < 70.0) {
        for (int i = 0; i < int(scene.detail.w); ++i) {
            vec4 mark = scene.marks[i], axis = scene.mark_axes[i];
            vec3 d = v_world - mark.xyz;
            if (abs(d.z) > 0.65 || dot(d.xy, d.xy) > 9.0) continue;
            float fade = (1.0 - smoothstep(0.2, 0.65, abs(d.z))) * (1.0 - smoothstep(0.0, 4.0, mark.w)) *
                         bare_ground; // the layers lie over the marks
            if (axis.w > 0.5) {
                float r = length(d.xy) / axis.z;
                float ring = r - smoothstep(0.0, 0.5, mark.w);
                color += vec3(0.18, 0.11, 0.05) * exp(-ring * ring * 60.0 - mark.w * 3.0) * fade;
            } else {
                float wet = max(scene.weather.x, scene.weather.y);
                vec2 local = vec2(dot(d.xy, axis.xy), dot(d.xy, vec2(-axis.y, axis.x))) / axis.z;
                float sole = length(local * vec2(0.53, 1.25));
                float print = 1.0 - (1.0 - smoothstep(0.65, 1.0, sole)) * wet * 0.32 * fade;
                color *= print;
                plain *= print;
            }
        }
    }
    // The packed map's glow, after the weather: snow or rain on a glowing crystal does not put it out.
    if (!unlit && mode == 0u && (flags & kGlow) != 0u) {
        vec3 albedo = tex(pc.tex.x, v_uv).rgb;
        color += zone_surface_glow(g_modern ? to_linear(albedo) : albedo, surface.b, g_modern);
    }
    // AddAlpha surfaces (render/zone_surface.h kAdditiveGlow; never set in a full-bright view).
    if (g_modern && (flags & kAdditiveGlow) != 0u) color *= zone_emission_gain(true);
    // No share for what gives its own light, or for the water that is the whole result (it blends the floor itself).
    if (unlit || (flags & (kAdditiveGlow | kWaterCopies)) != 0u) plain = vec3(0.0);
#ifdef HAILSTONE_SCENE_MOTION
    float water_response = 0.35;
    if (scene.detail.x > 0.5)
        water_response = 0.20 + 0.40 * smoothstep(0.05, 0.65, length(fwidth(color)));
#endif
    // Alpha test, GREATEREQUAL against the reference (0 = off), or coverage when multisampled.
    float out_alpha;
    bool keep = alpha_test(alpha, pc.params.x, pc.params.y, out_alpha);
    // The solid draws also use out_alpha, but always cover every sample. Writing a mask even on an unused path
    // can prevent early depth writes and holds RADV's shading rate at 1 x 1 in the light pass.
#ifndef HAILSTONE_ZONE_LIGHT
    if (!keep) discard;
    gl_SampleMask[0] = lod_samples & alpha_coverage_samples(out_alpha, gl_FragCoord.xy);
#endif
    // The modern water over the copies is the whole result (it blends the floor itself).
    if (g_modern && (flags & kWaterCopies) != 0u) out_alpha = 1.0;
    if (g_modern) {
        if (scene.directional.w > 0.5 && !unlit && (flags & kNoFog) == 0u)
            color += scattered_sun(v_world);
        if ((flags & kNoFog) == 0u)
            color = apply_haze(color, v_world, scene.camera, scene.haze, scene.haze_color, scene.to_light, scene.light, scene.detail, scene.time.x);
        color += underwater_shafts(water_map, scene.cover, scene.cover_params, scene.camera.xyz, v_world, scene.to_light,
                                   scene.light, scene.haze_color.rgb, scene.time.x, caustic_hash(gl_FragCoord.xy));
    } else {
        if ((flags & kNoFog) == 0u) color = mix(scene.fog_color.rgb, color, v_fog);
#ifndef HAILSTONE_DISPLAY_CLASSIC
        // The Direct3D 12 module's classic scene holds display values (lighting.glsl classic_output): left as they are.
        color = to_linear(color);
#endif
        if ((flags & kGroundLayers) != 0u) {
            // The detail layers as mode 6 drew them, last over the finished ground (footprints stay under them).
            vec3 layer_light = unlit ? vec3(1.0) : v_point;
            if (!unlit && scene.ambient.w > 0.5)
                layer_light = classic_region_light(v_color.rgb, 1.0, len > 1e-6 ? n : vec3(0.0), scene.ambient.rgb,
                                                   scene.special_ambient.rgb, scene.bounce.rgb, scene.directional.rgb,
                                                   scene.direction.xyz);
            color = classic_ground_layers(color, layer_light, (flags & kNoFog) == 0u, strongest_layer);
        }
    }
    o_color = vec4(color, out_alpha);
#ifdef HAILSTONE_SCENE_MOTION
    o_motion = motion_uv(v_now, v_then);
    // Water is drawn blended but covers what is under it: a full reactive value would leave its waves without any
    // history (shimmering); it takes a little.
    bool watery = mode == 5u || (flags & kWaterSurface) != 0u;
    // A terrain overlay blends by its mask. Bright colour under zero alpha contributes nothing to the scene.
    vec4 visible = mode == 1u ? vec4(color * out_alpha, out_alpha) : o_color;
    o_reactive = reactive_of(visible) * (watery ? water_response : 1.0);
#ifdef HAILSTONE_TILE
    if (kGroundRings == 1) o_reactive = 0.0; // opaque, with the mark of any detail layer or ring below
#endif
    // Ground under a detail layer is marked as the drawn layer marked it (SceneOutput::MotionMark), bare ground not.
    if ((flags & kGroundLayers) != 0u)
        o_reactive = strongest_layer < 0.0 ? 0.0 : reactive_of(vec4(color, strongest_layer));
#endif
    // The reactive mask above reads the colour's own alpha. The classic lighting: the whole pixel.
    if (kScenePass == 0) {
#ifdef HAILSTONE_OPENGL
        // OpenGL's multisampled scene keeps coverage in the colour's alpha (coverage.glsl kAlphaToCoverage): about
        // 1 inside a surface, so the AO darkens all of its light there as before.
        if (!kAlphaToCoverage)
#endif
            o_color.a = g_modern ? ao_light_share(g_ambient, ao_luminance(g_light), plain, g_haze_through, color) : 1.0;
#ifdef HAILSTONE_FAR_STEADY
        if (g_modern && v_far > 0.0) o_color.a = far_mark(o_color.a);
#endif
    } else if (kScenePass == 2) {
        // Additive: what this draw adds over the scene hides that much of the AO behind it.
        o_color.a = ao_added_cover(color);
    }
#ifdef HAILSTONE_TILE
    float ring_mark;
    o_color = with_ground_rings(o_color, v_world, scene.camera_pos.xyz, g_modern ? scene.haze : vec4(0.0),
                                mode == 1u || mode == 6u, ring_mark); // terrain overlays and the regions' details
#ifdef HAILSTONE_SCENE_MOTION
    o_reactive = max(o_reactive, ring_mark);
#endif
#endif
}
