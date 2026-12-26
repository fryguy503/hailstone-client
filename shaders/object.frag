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
#include "ao_share.glsl"

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 fog_color; // a: fog density
    vec4 fog; // start, end, alpha_ref, opacity
    vec4 camera_pos; // w: classic brightness or modern shininess and gloss
    uint texture_index;
    uint instance;
    uint maps; // a texture pack's normal map slot | roughness map slot << 16 (0 = none)
    uint flags; // low 4 bits: unlit, no fog, placement preview. Upper bits: render/object_surface.h
} pc;

#include "object_textures.glsl"

layout(set = 1, binding = 0) uniform sampler2DArrayShadow shadow_map; // render/vk_context.h shadow_set
#ifndef HAILSTONE_OPENGL
layout(set = 1, binding = 3) uniform sampler2DArray water_map;        // its depths: the water map's
#else
#define water_map 1.0
#endif
layout(set = 1, binding = 4) uniform sampler2DArrayShadow point_map;  // the zone lights' cubes (render/point_shadows.h)

// render/scene_lighting.h SceneLighting.
layout(std430, set = 0, binding = 1) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
} lighting;
#include "light_grid.glsl"
#include "local_light.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_world;
layout(location = 2) in float v_fog; // oFog (object.vert)
layout(location = 3) in vec3 v_normal;

#ifdef HAILSTONE_SCENE_MOTION
layout(location = 4) in vec4 v_now;
layout(location = 5) in vec4 v_then;
#endif
layout(location = 6) in vec4 v_tangent; // object.vert: the mesh's tangent frame (lighting.glsl tangent_frame)

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 1) out vec2 o_motion;   // the opaque pass's (render/vk_context.h SceneOutput)
layout(location = 2) out float o_reactive; // the blended and additive passes'

#include "motion.glsl"
#endif

#include "equipment_surface.glsl"

#ifdef HAILSTONE_TILE
#define GROUND_RINGS_SET 1
#include "ground_rings.glsl"
#endif

// What a classic result is stored as: linear, as the Vulkan scene takes it; the Direct3D 12 module's classic scene holds
// display values (lighting.glsl classic_output), so there it stays as it is.
#ifdef HAILSTONE_DISPLAY_CLASSIC
#define CLASSIC_STORE(c) (c)
#else
#define CLASSIC_STORE(c) to_linear(c)
#endif

#ifdef HAILSTONE_OPENGL
// GLSL 3.30 has no unpackHalf2x16 (WebGL 2's has): the two halves of a word by hand, for the finite values a half holds here.
float object_half_to_float(uint h) {
    uint e = (h >> 10) & 31u, m = h & 1023u;
    float v = e == 0u ? float(m) * exp2(-24.0) : exp2(float(e) - 15.0) * (1.0 + float(m) / 1024.0);
    return (h & 32768u) != 0u ? -v : v;
}
#define OBJECT_HALVES(v) vec2(object_half_to_float((v) & 65535u), object_half_to_float((v) >> 16))
#else
#define OBJECT_HALVES(v) unpackHalf2x16(v)
#endif

// HAILSTONE_SOLID (object_solid.frag, DeviceCaps::tile_memory): the parts that keep every pixel, on a GPU that finds the
// nearest solid surface before it shades. A discard or a sample mask would turn that off, so it has neither.
void main() {
#ifndef HAILSTONE_SOLID
    // The isometric camera's cut (game/iso_occlusion.h).
    if (reveal_discard(v_world, gl_FragCoord.xy, lighting.reveal_origin, lighting.reveal_axis, lighting.reveal_shape,
                       lighting.reveal_roof))
        discard;
#endif
    vec4 tex = texture(OBJECT_BASE(pc.texture_index & 0xffffu), v_uv);
    float out_alpha;
    bool kept = alpha_test(tex.a, pc.fog.z, pc.fog.w, out_alpha);
#ifndef HAILSTONE_SOLID
    if (!kept) discard;
    // Multisampled, the alpha test's coverage is written as samples, never by fixed-function alpha-to-coverage
    // (coverage.glsl alpha_coverage_samples; actor.frag).
    gl_SampleMask[0] = alpha_coverage_samples(out_alpha, gl_FragCoord.xy);
#endif
    uvec4 slots = uvec4(pc.texture_index >> 16, pc.flags >> 16, (pc.flags >> 4) & 15u, 0u);
    bool packed_channels = (slots.z & 4u) != 0u;
    bool glowing = (slots.z & 8u) != 0u;
    vec4 native_surface = slots.x != 0u && (lighting.params.x > 0.5 || glowing)
        ? texture(OBJECT_NATIVE(slots.x), v_uv) : vec4(0.0);
    vec3 color;
    float ao_ambient = 0.0, ao_total = 0.0; // the modern light on the surface (ao_share.glsl)
    vec3 ao_lit = vec3(0.0);
    if ((pc.flags & 1u) != 0u) {
        color = to_linear(tex.rgb);
#ifdef HAILSTONE_DISPLAY_CLASSIC
        if (lighting.params.x <= 0.5) color = tex.rgb; // the classic scene's display values (CLASSIC_STORE)
#endif
        if ((pc.flags & 2u) == 0u)
            color = lighting.params.x > 0.5
                ? apply_haze(color, v_world, lighting.camera, lighting.haze, lighting.haze_color,
                             lighting.to_light, lighting.light, lighting.detail, lighting.time.x)
                : CLASSIC_STORE(mix(pc.fog_color.rgb, tex.rgb, v_fog));
    } else if (lighting.params.x > 0.5) {
        // Modern (render/scene_lighting.h): lit like the zone around it, per pixel, with the nearby point lights;
        // alpha-tested plants let the light through.
        float len = length(v_normal);
        vec3 n = len > 1e-6 ? v_normal / len : vec3(0.0, 0.0, 1.0);
        // As on a held model, a missing native map falls back to the pack. The geometric
        // normal still places the shadows.
        uint normal_slot = pc.maps & 0xffffu, rough_slot = pc.maps >> 16;
        vec3 sn = slots.x != 0u ? armor_normal(n, native_surface, packed_channels, false)
                  : normal_slot != 0u ? PACK_NORMAL_T(n, v_tangent, v_world, v_uv, texture(OBJECT_NORMAL(normal_slot), v_uv).rg * 2.0 - 1.0) : n;
        float ndl = dot(sn, lighting.to_light.xyz);
        ndl = pc.fog.z > 0.0 ? clamp(ndl * 0.6 + 0.4, 0.0, 1.0) : max(ndl, 0.0);
        float sun = shadow_visibility(shadow_map, water_map, lighting.shadow_splits, lighting.shadow_texel,
                                 lighting.shadow_params, lighting.shadow_origin, lighting.shadow_forward, v_world, n);
        ndl *= sun;
        float water_sun, water_sky;
        underwater_light(water_map, lighting.cover, lighting.cover_params, v_world, lighting.to_light, lighting.time.x,
                         water_sun, water_sky);
        // The baked light of the place it stands in, and how much of the sky reaches it there.
        float sky_share;
        vec3 placed = probe_light(local_probe(v_world), lighting.sky.w, sky_share);
        if (lighting.detail.x > 0.5) water_sun *= sky_share;
        // The shared terms, so the ambient sum and the colour's light do not each work them out.
        vec3 sky_light = hemisphere(sn, lighting.sky.rgb, lighting.ground.rgb) * (water_sky * sky_share);
        vec3 special_light = to_linear(lighting.special_ambient.rgb);
        vec3 light = sky_light + placed + lighting.light.rgb * ndl * water_sun + special_light + lighting.vision.rgb;
        bool grid = LAMP_DIMS.x != 0u;
        if (grid) light += local_lamps(v_world, n, sn, 0.0);
        int count = int((grid ? lighting.params.z : lighting.params.y) + 0.5);
        vec3 carried_sum = vec3(0.0), carried_top = vec3(0.0);
        // With the zone's grid bound, this frame's linear colours are there too (add_prepared_scene_light).
        FOR_SCENE_LIGHTS(grid, v_world, count) {
            if (grid)
                add_prepared_scene_light(light, carried_sum, carried_top, lighting.carried, i, lighting.lights[i],
                                         scene_light_reach(lighting, i), v_world, sn, 0.0, point_map,
                                         lighting.point_shadow_params, v_world, n);
            else
                add_modern_scene_light(light, carried_sum, carried_top, lighting.carried, i, lighting.lights[i],
                                       scene_light_reach(lighting, i), v_world, sn, 0.0, point_map,
                                       lighting.point_shadow_params, v_world, n);
        }
        vec3 bounce = ray_bounce(v_world, sn);
        light += bounce;
        light += carried_light_total(carried_sum, carried_top, lighting.carried);
        vec3 ao_unfloored = light;
        light = max(light, vec3(lighting.params.w));
        if (kScenePass == 0) {
            ao_ambient = ao_luminance(sky_light + placed + special_light + lighting.vision.rgb + bounce +
                                      (light - ao_unfloored));
            ao_total = ao_luminance(light);
        }
        vec3 surface = to_linear(tex.rgb) * light;
        if (kScenePass == 0) ao_lit = surface;
        if (pc.maps != 0u && slots.x == 0u && (slots.z & 1u) == 0u)
            surface += pack_specular(sn, normalize(lighting.camera.xyz - v_world), lighting.to_light.xyz,
                                     lighting.light.rgb * (sun * water_sun),
                                     rough_slot != 0u ? mix(0.5, 1.0, texture(OBJECT_ROUGH(rough_slot), v_uv).r) : 0.85);
        if ((slots.z & 3u) != 0u) {
            vec4 params = vec4(OBJECT_HALVES(floatBitsToUint(pc.camera_pos.w)), float((pc.flags >> 8) & 255u) / 255.0, 0.0);
            vec3 delta = lighting.camera.xyz - v_world;
            float distance_to_eye = length(delta);
            vec3 view = distance_to_eye > 1e-6 ? delta / distance_to_eye : sn;
            surface += equipment_shine(params, slots, sn, view, sun * water_sun,
                                       zone_surface_gloss(native_surface, packed_channels, params.y));
        }
        // The weather (shaders/weather.glsl): snow on the roofs, ledges and boughs, the rain's soak; no puddles.
        if (lighting.weather.x > 0.0 || lighting.weather.y > 0.0) {
            float open = sky_open(shadow_map, lighting.cover, lighting.cover_params, lighting.shadow_params.y, v_world + n * 0.5);
            if (open > 0.0) {
                vec3 horizon = lighting.haze.z > 0.5 ? lighting.haze_color.rgb : to_linear(pc.fog_color.rgb);
                vec3 ao_dry = surface;
                surface = weather_surface(surface, to_linear(vec3(0.88, 0.9, 0.94)) * light,
                                          v_world, sn, normalize(lighting.camera.xyz - v_world), lighting.weather, open,
                                          horizon, lighting.sky.rgb, 1.0);
                // Snow and soak change the light: scale the lit part by the luminance's ratio, as the zone does.
                if (kScenePass == 0) ao_lit *= ao_luminance(surface) / max(ao_luminance(ao_dry), 1e-6);
            }
        }
        if (glowing) surface += zone_surface_glow(to_linear(tex.rgb), native_surface.b, true);
        color = (pc.flags & 2u) == 0u
            ? apply_haze(surface, v_world, lighting.camera,
                         lighting.haze, lighting.haze_color, lighting.to_light, lighting.light, lighting.detail, lighting.time.x) : surface;
        color += underwater_shafts(water_map, lighting.cover, lighting.cover_params, lighting.camera.xyz, v_world,
                                   lighting.to_light, lighting.light, lighting.haze_color.rgb, lighting.time.x,
                                   caustic_hash(gl_FragCoord.xy));
    } else {
        vec3 classic = tex.rgb * pc.camera_pos.w;
        if (glowing) classic += zone_surface_glow(tex.rgb, native_surface.b, false);
        color = CLASSIC_STORE(mix(pc.fog_color.rgb, classic, v_fog));
    }
    uint placement = (pc.flags >> 2u) & 3u;
    if (placement != 0u) {
        vec3 marker = placement == 1u ? vec3(0.04, 0.8, 0.16) : vec3(0.85, 0.035, 0.02);
        color = mix(color, marker, 0.6);
        if (kScenePass == 0) ao_lit *= 0.4; // what the marker leaves of it
    }
    o_color = vec4(color, out_alpha);
#ifdef HAILSTONE_SCENE_MOTION
    o_motion = motion_uv(v_now, v_then);
    o_reactive = reactive_of(o_color);
#endif
    // The reactive mask above reads the cover's alpha.
    if (kScenePass == 2) {
        // Additive: what this draw adds over the scene hides that much of the AO behind it.
        o_color.a = ao_added_cover(color);
    } else if (kScenePass == 0) {
#ifdef HAILSTONE_OPENGL
        // OpenGL's multisampled scene keeps coverage in the colour's alpha (coverage.glsl kAlphaToCoverage): about
        // 1 inside a surface, so the AO darkens all of its light there as before.
        if (!kAlphaToCoverage)
#endif
            o_color.a = (pc.flags & 1u) != 0u ? 0.0
                        : lighting.params.x <= 0.5
                            ? 1.0
                            : ao_light_share(ao_ambient, ao_total, ao_lit, g_haze_through, color);
    }
#ifdef HAILSTONE_TILE
    float ring_mark;
    o_color = with_ground_rings(o_color, v_world, pc.camera_pos.xyz, lighting.params.x > 0.5 ? lighting.haze : vec4(0.0),
                                false, ring_mark);
#ifdef HAILSTONE_SCENE_MOTION
    if (kGroundRings == 1) o_reactive = ring_mark;
#endif
#endif
}
