#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef HAILSTONE_HALF
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif

// The scene target (linear) into the swapchain: ambient occlusion, exposure, tonemap, encode, dither
// (render/vk_context.h SceneOptions).

layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform usampler2D ao_map;   // shaders/ao.frag: the term and its depth (ao_pack.glsl)
layout(set = 0, binding = 2) uniform sampler2D depth_map; // the scene's depth (sample 0)
layout(set = 0, binding = 3) uniform sampler2D bloom_map; // shaders/bloom_up.frag: the sum of 6 levels, half size
layout(set = 0, binding = 6) uniform sampler2D shafts_map; // shaders/sun_shafts.frag, quarter size
#ifdef HAILSTONE_FAR_STEADY
// The calm distance beside SMAA (shaders/far_steady.glsl).
layout(set = 0, binding = 4) uniform sampler2D far_history; // shaders/far_history.frag's picture of this frame
layout(set = 0, binding = 5) uniform sampler2D fog_half;    // shaders/zone_fog.frag: the fog past the zone's edge
#endif

#ifdef HAILSTONE_FUSED_FOG
layout(set = 0, binding = 7) uniform sampler2D fog; // shaders/zone_fog.frag, half size
#endif

layout(push_constant) uniform Push {
    float exposure; // linear scale
    uint tonemap;   // 0 none, 1 AgX, 2 ACES, 3 soft (render::Tonemap)
    uint flags;
    uint frame;
    // view depth = y / (d + x); z: view depth from which kFog lays on the zone's fog, or with HAILSTONE_FAR_STEADY the one
    // the edge's fog begins at, negative: none; w: far
    vec4 depth;
    vec4 grade;     // brightness, contrast, gamma (render/vk_context.h SceneOptions); w: the bloom's share
    vec4 sun;       // the shafts (render/vk_context.h SunShafts): the sun's UV, strength (0 none)
    vec4 sun_color; // their light, linear; w: the contact shadows' sun, negative: alpha is no share (render/contact_sun.h)
    vec4 offset;    // the scene's place on the image (xy, pixels; /viewport), tan half field of view (zw)
    vec4 mood;      // the colour grade (render/atmosphere.h ColorGrade): rgb a tint before the tonemap, w saturation
    uvec4 zone_effects;
} pc;

layout(location = 0) out vec4 o_color;

const uint kEncodeOutput = 2u;
const uint kDither = 4u;
const uint kAo = 8u;
const uint kLightingPlus = 32u;
const uint kBlur = 16u;
const uint kAoTerm = 128u; // the viewer's --ao-term: the filtered AO term alone
const uint kAoHalf = 64u; // the AO image is half size (display.ao_half)
const uint kFog = 256u; // the zone's fog is laid over here (post_fused.frag alone)
#ifdef HAILSTONE_FAR_STEADY
// The calm distance's history pass left the near pixels out (render/far_skip.h): the history is cleared there, so
// its colour comes from the scene's own texel.
const uint kFarSkipped = 512u;
#endif

#include "ao_blur.glsl"
#include "classic_light.glsl"
#include "half.glsl"

float view_depth(float d) { return ao_view_depth(d, pc.depth.xy); }

// The picture's colour comes from kPicture.
#ifdef HAILSTONE_FAR_STEADY
#include "far_steady.glsl"
#include "far_skip_tap.glsl"
// The history holds every pixel: the far ones averaged with their AO, any other with its own colour.
#define kPicture far_history
// The share of pixel p the AO may darken.
float scene_share(ivec2 p) {
    float z = view_depth(texelFetch(depth_map, p, 0).r);
    return far_ao_share(texelFetch(scene, p, 0).a) * far_fog_through(fog_half, p, z, pc.depth.z);
}
// One tap of the distance blur at `uv`, in rgb. Without kFarSkipped it is the history's sample. With it, a skipped
// history texel is (0,0,0,0), where without the skip it would hold the scene's own colour with alpha 0; the scene is
// RGBA16F as the history is, so those RGB values are the same bits. A tap with no alpha 0 among its four texels is
// the history's sample, and all four 0 the scene's (the same bilinear sample). Only a mixed tap rebuilds the four
// texels by hand: the scene where the history's alpha is 0, clamped to the edge, weighted as the sampler rounds the
// place (far_skip_place).
vec3 far_blur_tap(vec2 uv) {
    if ((pc.flags & kFarSkipped) == 0u) return textureLod(far_history, uv, 0.0).rgb;
    vec4 alpha = textureGather(far_history, uv, 3);
    if (all(notEqual(alpha, vec4(0.0)))) return textureLod(far_history, uv, 0.0).rgb;
    if (all(equal(alpha, vec4(0.0)))) return textureLod(scene, uv, 0.0).rgb;
    vec2 size = vec2(textureSize(scene, 0));
    vec2 pos = far_skip_place(uv, size);
    ivec2 base = ivec2(floor(pos));
    vec2 f = pos - vec2(base);
    // textureGather's order: (0, 1), (1, 1), (1, 0), (0, 0).
    const ivec2 offsets[4] = ivec2[](ivec2(0, 1), ivec2(1, 1), ivec2(1, 0), ivec2(0, 0));
    const vec4 weights = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
    ivec2 hi = textureSize(scene, 0) - 1;
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 q = clamp(base + offsets[i], ivec2(0), hi);
        vec4 h = texelFetch(far_history, q, 0);
        sum += (h.a == 0.0 ? texelFetch(scene, q, 0).rgb : h.rgb) * weights[i];
    }
    return sum;
}
#else
#define kPicture scene
#endif

// The filtered AO at pixel p, whose depth `d` is a surface's (above 0), from whichever AO image this frame drew.
float filtered_ao(ivec2 p, float d) {
    return (pc.flags & kAoHalf) != 0u ? blurred_ao_half(ao_map, p, view_depth(d), pc.depth.xy)
                                      : blurred_ao(ao_map, p, pc.depth.xy);
}

// The depth texel under view texel `p`. Under the temporal upscaler this pass runs at the view's size while the
// depth stays at the scene's; otherwise the two are the same.
ivec2 depth_texel(ivec2 p) {
    vec2 scale = vec2(textureSize(depth_map, 0)) / vec2(textureSize(scene, 0));
    return ivec2((vec2(p) + 0.5) * scale);
}

real3 linear_to_srgb(vec3 linear) {
    real3 c = real3(clamp(linear, 0.0, 1.0));
    return mix(c * real(12.92), real(1.055) * pow(c, real3(1.0 / 2.4)) - real(0.055),
               greaterThan(c, real3(0.0031308)));
}

// For an SRGB swapchain, which encodes what is written again.
real3 srgb_to_linear(real3 c) {
    return mix(c / real(12.92), pow(max((c + real(0.055)) / real(1.055), real(0.0)), real3(2.4)),
               greaterThan(c, real3(0.04045)));
}

// AgX (Troy Sobotka), the minimal fit by Benjamin Wrensch: linear Rec.709 in, linear Rec.709 out.
vec3 agx_contrast(vec3 x) {
    vec3 x2 = x * x;
    vec3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

vec3 agx(vec3 c) {
    const mat3 inset = mat3(0.842479062253094, 0.0423282422610123, 0.0423756549057051,
                            0.0784335999999992, 0.878468636469772, 0.0784336,
                            0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const mat3 outset = mat3(1.19687900512017, -0.0528968517574562, -0.0529716355144438,
                             -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
                             -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    const float min_ev = -12.47393;
    const float max_ev = 4.026069;
    c = inset * c;
    c = clamp(log2(max(c, vec3(1e-10))), min_ev, max_ev);
    c = (c - min_ev) / (max_ev - min_ev);
    c = agx_contrast(c);
    // A little more saturation than the base look ("punchy"), so warm lamplight and skies keep their colour.
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = max(luma + 1.2 * (c - luma), vec3(0.0));
    c = outset * c;
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

// ACES filmic, Narkowicz's fit.
vec3 aces(vec3 c) {
    return clamp(c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
}

float hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// God rays (shaders/sun_shafts.frag, marched at a quarter of the scene's size) in the sun's colour.
vec3 sun_shafts(ivec2 p) {
    vec2 uv = (vec2(p) + 0.5) / vec2(textureSize(scene, 0));
    return pc.sun_color.rgb * pc.sun.z * texture(shafts_map, uv).r;
}

vec3 zone_color_effects(vec3 color) {
    uint effects = pc.zone_effects.x;
    vec4 strength = vec4(effects & 255u, (effects >> 8) & 255u, (effects >> 16) & 255u, effects >> 24) / 255.0;
    const vec3 mono = vec3(0.2125, 0.7154, 0.0721);
    if (strength.x > 0.0)
        color = mix(color, vec3(dot(color, mono)), strength.x);
    if (strength.y > 0.0) {
        uint tint = pc.zone_effects.z;
        vec3 tint_rgb = vec3((tint >> 16) & 255u, (tint >> 8) & 255u, tint & 255u) / 255.0;
        color = mix(color, dot(color, mono) * tint_rgb, strength.y);
    }
    if (strength.z > 0.0) {
        vec3 highlight = max(vec3(0.0), color * (1.5625 * color + 1.0) - 5.0);
        color = mix(color, highlight / (highlight + 10.0), strength.z);
    }
    if (strength.w > 0.0)
        color = mix(color, 1.0 - clamp(color, 0.0, 1.0), strength.w);
    return color;
}

#include "indirect.glsl"

#ifdef HAILSTONE_FUSED_FOG
#include "zone_fog_over.glsl"
#endif

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy - pc.offset.xy);
    if ((pc.flags & kAoTerm) != 0u) {
        // White where nothing is occluded and over the sky; stored as the term itself, whatever the swapchain's
        // format: no exposure, tonemap, grade, dither, bloom, blur or shafts.
        float term = 1.0;
        if ((pc.flags & kAo) != 0u) {
            float d = texelFetch(depth_map, p, 0).r;
            if (d > 0.0) term = filtered_ao(p, d);
        }
        real3 t = real3(term);
        o_color = vec4((pc.flags & kEncodeOutput) == 0u ? srgb_to_linear(t) : t, 1.0);
        return;
    }
    // Its a: the share of the pixel the AO may darken.
#ifdef HAILSTONE_FAR_STEADY
    vec4 history = texelFetch(kPicture, p, 0);
    vec3 own_colour = history.rgb;
    if ((pc.flags & kFarSkipped) != 0u && history.a == 0.0) own_colour = texelFetch(scene, p, 0).rgb;
    vec4 pixel = vec4(own_colour, scene_share(p));
#else
    vec4 pixel = texelFetch(scene, p, 0);
#endif
    vec3 c = pixel.rgb;
    if ((pc.flags & kBlur) != 0u) {
        // The distance softens: up to 1.75 pixels at the far plane, from a quarter of the way out. Not the sky: its
        // stars would smear into blobs.
        float d = texelFetch(depth_map, depth_texel(p), 0).r;
        float z = d > 0.0 ? view_depth(d) : 0.0;
        float r = smoothstep(0.25, 1.0, z / pc.depth.w) * 1.75;
        if (r > 0.2) {
            vec2 size = vec2(textureSize(scene, 0));
            vec2 uv = (vec2(p) + 0.5) / size;
            vec3 sum = c;
#ifdef HAILSTONE_FAR_STEADY
            for (int i = 0; i < 6; ++i) {
                float a = float(i) * 1.0471976 + 0.5;
                sum += far_blur_tap(uv + vec2(cos(a), sin(a)) * r / size);
            }
#else
            for (int i = 0; i < 6; ++i) {
                float a = float(i) * 1.0471976 + 0.5;
                sum += textureLod(kPicture, uv + vec2(cos(a), sin(a)) * r / size, 0.0).rgb;
            }
#endif
            c = sum / 7.0;
        }
    }
#ifdef HAILSTONE_FUSED_FOG
    // On the pixel instead of in a pass over the scene (zone_fog_up.frag), which would read and write all of it.
    if ((pc.flags & kFog) != 0u) {
        vec4 over = zone_fog_over(p, pc.depth.xyz);
        // Match zone_fog_up.frag's discard and both blend factors. Fog hides the AO share along with the surface.
        if (over.a < 0.999) {
            c = c * over.a + over.rgb;
            pixel.a *= over.a;
        }
    }
#endif
    // (Under the temporal upscaler temporal_prep.frag applied it, at the scene's size, and kAo is not set.)
    if ((pc.flags & kAo) != 0u) {
        float d = texelFetch(depth_map, p, 0).r;
        // The scene's alpha is the share of the pixel the AO may darken.
#ifdef HAILSTONE_FAR_STEADY
        // A pixel of the history's own (a not 0) holds the AO already.
        if (texelFetch(far_history, p, 0).a != 0.0) d = 0.0;
#endif
        if (d > 0.0) c *= mix(1.0, filtered_ao(p, d), pixel.a);
    }
    if ((pc.flags & kLightingPlus) != 0u && texelFetch(depth_map, depth_texel(p), 0).r > 0.0)
        c = indirect_light(p, c, pc.depth.w, 0.0, 10, abs(pc.sun_color.w),
                           contact_alpha(pc.sun_color.w, pixel.a));
    if (pc.grade.w > 0.0) {
        vec2 uv = (vec2(p) + 0.5) / vec2(textureSize(scene, 0));
        c = mix(c, texture(bloom_map, uv).rgb / 6.0, pc.grade.w);
    }
    if (pc.sun.z > 0.0) c += sun_shafts(p);
    if (pc.zone_effects.y != 0u) {
        vec2 size = vec2(textureSize(scene, 0));
        vec2 uv = (vec2(p) + 0.5) / size;
        float strength = float(pc.zone_effects.y) / 255.0;
        vec2 radius = 3.0 * strength / size;
        vec3 around = texture(kPicture, uv + vec2(radius.x, 0.0)).rgb + texture(kPicture, uv - vec2(radius.x, 0.0)).rgb
                    + texture(kPicture, uv + vec2(0.0, radius.y)).rgb + texture(kPicture, uv - vec2(0.0, radius.y)).rgb;
        c = mix(c, (c + around) / 5.0, strength);
    }
    if (pc.zone_effects.x != 0u) c = zone_color_effects(c);
    c *= pc.exposure * pc.mood.rgb;
    if (pc.tonemap == 1u) c = agx(c);
    else if (pc.tonemap == 2u) c = aces(c);
    else if (pc.tonemap == 3u) c = soft_highlights(c);
    real3 shown = linear_to_srgb(c);
    // The grade's saturation, round the pixel's own grey.
    shown = clamp(mix(real3(dot(shown, real3(0.2126, 0.7152, 0.0722))), shown, real(pc.mood.w)), real(0.0), real(1.0));
    // The player's grade, in display values: gamma, then contrast around mid grey, then brightness.
    shown = pow(shown, real3(1.0 / pc.grade.z));
    shown = clamp((shown - real(0.5)) * real(pc.grade.y) + real(0.5) + real(pc.grade.x), real(0.0), real(1.0));
    if ((pc.flags & kDither) != 0u) {
        // Triangular noise of +-1 step of 8 bits, moving each frame.
        vec2 p = gl_FragCoord.xy + float(pc.frame % 64u) * vec2(17.0, 29.0);
        shown += real((hash(p) + hash(p + 71.3) - 1.0) / 255.0);
    }
    // An SRGB swapchain encodes it again.
    if ((pc.flags & kEncodeOutput) == 0u) shown = srgb_to_linear(shown);
    o_color = vec4(shown, 1.0);
}
