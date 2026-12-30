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
#include "carried_even.glsl"
#include "coverage.glsl"
#include "weather.glsl"
#include "preview_alpha.glsl"
#include "zone_surface.glsl"
#include "actor_lava.glsl"
#include "ao_share.glsl"

// pc.material.z: the 12-bit native armor surface index, bit 12 unlit, bit 13 no fog.
#include "actor_view.glsl"

#include "actor_textures.glsl"
#if !defined(HAILSTONE_ACTOR_IMAGES) && !defined(HAILSTONE_OPENGL)
layout(set = 0, binding = 3) uniform sampler2D textures[];
#endif

// The additive pass (render/actor_renderer.cpp): its motion is kept only where it adds something to see
// (SceneOutput::MotionReactiveWhereSeen blends it by o_motion's alpha).
layout(constant_id = 2) const bool kAdditive = false;
layout(constant_id = 3) const bool kPreview = false;
// Character Lamp Light, Fast (render/actor_lamps.h, the scene's Fast pipelines): the zone's lamps from the draw's
// record (actor_lamps.glsl) instead of every lamp at every pixel (local_lamps).
layout(constant_id = 4) const bool kLampSum = false;
// Scene light reach: a lamp out of reach is skipped before the carried lamp's evenness.
layout(constant_id = 7) const bool kLampFirst = false;

layout(set = 1, binding = 0) uniform sampler2DArrayShadow shadow_map; // render/vk_context.h shadow_set
#ifndef HAILSTONE_OPENGL
layout(set = 1, binding = 3) uniform sampler2DArray water_map;        // its depths: the water map's
#else
#define water_map 1.0
#endif
layout(set = 1, binding = 4) uniform sampler2DArrayShadow point_map;  // the zone lights' cubes (render/point_shadows.h)

#include "actor_surface.glsl"
#define LAMP_GRID_CAMERA actor_view.camera_pos.xyz
#include "light_grid.glsl"
#include "local_light.glsl"
#include "actor_lamps.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_world;
layout(location = 2) in float v_light;
layout(location = 3) in float v_fog; // oFog (actor.vert)
layout(location = 4) in vec3 v_normal;

#ifdef HAILSTONE_SCENE_MOTION
layout(location = 5) in vec4 v_now;
layout(location = 6) in vec4 v_then;
#endif
layout(location = 7) in vec2 v_uv2;
layout(location = 8) in vec4 v_tangent; // actor.vert: the mesh's tangent frame (lighting.glsl tangent_frame)

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(constant_id = 5) const bool kClearGroundMark = false;
layout(location = 1) out vec4 o_motion;   // the opaque and blended passes' (render/vk_context.h SceneOutput); blue
                                          // the depth, which only the blended pass writes (MotionReactive)
layout(location = 2) out float o_reactive; // the blended and additive passes'

#define MOTION_SET 1
#include "motion.glsl"
#endif

#include "equipment_surface.glsl"

// Armor Minimum Brightness's gain: how many times the light on armour must grow for `shown` (the armour's blurred
// colour times its light, see main) to reach `level` in luminance; 1 when it already does, at most
// kArmorBrightnessMaxGain so a nearly black piece is not blown up. render::armor_brightness_gain mirrors it.
float armor_brightness_gain(vec3 shown, float level) {
    return clamp(level / max(dot(shown, vec3(0.2126, 0.7152, 0.0722)), 1e-4), 1.0, 32.0);
}

float lava2_light(vec3 n, vec3 world_light, vec3 molten_normal) {
    vec3 t, b;
    vec3 tangent_light = vec3(0.0, 0.0, dot(n, world_light));
    if (actor_surface_frame(n, t, b)) tangent_light.xy = vec2(dot(t, world_light), dot(b, world_light));
    float len = length(tangent_light);
    if (len > 1e-6) tangent_light /= len;
    return actor_lava2_light(molten_normal, tangent_light);
}

vec3 material_tint(uint argb) {
    if ((argb >> 24) == 0u) return vec3(1.0);
    return vec3(float((argb >> 16) & 0xffu), float((argb >> 8) & 0xffu), float(argb & 0xffu)) / 255.0;
}

vec3 actor_haze(vec3 color) {
    // The scene behind an additive draw already contains the scattered light. Only attenuate the contribution
    // from the actor, so a black texel on a wing or glow card still adds zero.
    vec4 haze_color = kAdditive ? vec4(0.0) : lighting.haze_color;
    vec4 haze_light = kAdditive ? vec4(0.0) : lighting.light;
    return apply_haze(color, v_world, lighting.camera, lighting.haze, haze_color, lighting.to_light, haze_light, lighting.detail, lighting.time.x);
}

vec3 actor_classic_fog(vec3 color) {
    vec3 fog_color = kAdditive ? vec3(0.0) : actor_view.fog_color.rgb;
    return to_linear(mix(fog_color, color, v_fog));
}

#ifdef HAILSTONE_OPENGL
// GLSL 3.30 has neither textureQueryLod nor textureQueryLevels.
float actor_lod(vec2 uv) {
    vec2 texels = uv * vec2(textureSize(actor_t0, 0));
    vec2 dx = dFdx(texels), dy = dFdy(texels);
    return 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-12));
}
float actor_levels(sampler2D map) {
    ivec2 size = textureSize(map, 0);
    return floor(log2(max(float(max(size.x, size.y)), 1.0))) + 1.0;
}
#define ACTOR_COLOUR_LOD(slot, uv) actor_lod(uv)
#define ACTOR_LEVELS(map) actor_levels(map)
#else
#define ACTOR_COLOUR_LOD(slot, uv) textureQueryLod(ACTOR_COLOUR(slot), uv).x
#define ACTOR_LEVELS(map) float(textureQueryLevels(ACTOR_SAMPLED(map)))
#endif

// The armour's colour blurred for Armor Minimum Brightness: a mip three levels above the smallest (4 x 4 texels for
// any size), the piece's own colour without its fine pattern.
vec3 armor_blurred(ACTOR_MAP map, vec2 uv) {
    return textureLod(ACTOR_SAMPLED(map), uv, max(ACTOR_LEVELS(map) - 3.0, 0.0)).rgb;
}

// HAILSTONE_SOLID (actor_solid.frag): the opaque parts without an alpha test. Without a discard or a sample mask, a
// GPU with tile memory finds the nearest solid surface before it shades.

void main() {
    uint material = uint(pc.material.z);
    bool unlit = (material & 4096u) != 0u, fogged = (material & 8192u) == 0u;
    // In the colour pass the slots' high 16 bits carry a texture pack's maps (render/actor_renderer.cpp).
    uint colour_slot = pc.texture_index & 0xffffu, second_slot = pc.texture2 & 0xffffu;
    uint normal_slot = pc.texture2 >> 16, rough_slot = pc.texture_index >> 16;
    ActorSurface surface = ACTOR_SURFACE(material & 4095u);
    bool waterfall = (surface.slots.z & 32u) != 0u;
    bool lava = (surface.slots.z & 64u) != 0u;
    bool lava2 = (surface.slots.z & 1024u) != 0u;
    bool molten = lava2 && surface.slots.w != 0u;
    bool animated = (surface.slots.z & 256u) != 0u;
    vec2 color_uv = actor_color_uv(surface, v_uv, lighting.time.w);
    vec2 secondary_uv = v_uv + surface.slide.zw * lighting.time.w;
    vec4 tex = texture(ACTOR_COLOUR(colour_slot), color_uv);
    if (waterfall) tex.a = texture(ACTOR_COLOUR(colour_slot), actor_alpha_uv(surface, v_uv, lighting.time.w)).a;
    if (animated) tex *= surface.tint;
    float lava_alpha = tex.a;
    if (lava || lava2) tex.a = 1.0;
    if ((surface.slots.z & 16u) != 0u)
        tex.rgb = surface_coverage_color(tex.rgb, texture(ACTOR_COVERAGE(surface.slots.w), v_uv * surface.params.w).rgb);
    float out_alpha;
    // A cut-out's alpha grows with the mip level sampled (not the original's): the smaller levels average its thin
    // parts below the test's reference, and a model made of them (the Iksar skeleton SKI, Chroma at 192/255, whose
    // DXT5 alpha is no strict cut-out to keep coverage for) faded to specks a few dozen units away.
    float test_alpha = pc.material.x > 0.0
        ? tex.a * (1.0 + max(ACTOR_COLOUR_LOD(colour_slot, v_uv), 0.0) * 0.25)
        : tex.a;
    // An M2 batch's alpha key is times its alpha (CM2SceneRender::SetupMaterial @0x0081FE90), so a cut-out keeps its
    // shape as it fades.
    float alpha_ref = animated ? pc.material.x * surface.tint.a : pc.material.x;
    bool kept = alpha_test(test_alpha, alpha_ref, pc.material.y, out_alpha);
#ifndef HAILSTONE_SOLID
    if (!kept) discard;
    // Multisampled, the alpha test's coverage is written as samples, never by fixed-function alpha-to-coverage: that
    // state with discard is what lost zone geometry on Radeon RX 9070 XT (coverage.glsl alpha_coverage_samples).
    gl_SampleMask[0] = kAlphaToCoverage ? alpha_coverage_samples(out_alpha, gl_FragCoord.xy) : -1;
#endif
#ifdef HAILSTONE_PREVIEW
    // The preview's accepted samples store alpha 1, so resolving does not square coverage.
    if (kAlphaToCoverage) out_alpha = 1.0;
#endif
    vec3 tint = material_tint(pc.tint);
    vec3 base;
    // Armor Minimum Brightness (display.armor_min_brightness, Hailstone's own; SceneLighting::to_light.w): worn armour
    // is never shown darker than this share of white, its blurred colour times its light; the skin as it is.
    // The original lit characters by their own ambient and lights, clamped to 1, without a vertex colour input
    // (RenderEffects/SPL/SkinMesh*.fxo), so dark dyes stayed readable.
    // How much of this texel is armour (render::actor_part_flags bit 1), for Armor Minimum Brightness: a Luclin
    // piece's armour layer where its alpha covers the skin, a classic armour piece whole. armor_blur: the armour's
    // colour there blurred (a small mip, a few texels across the whole texture), so the gain follows the piece's
    // colour and leaves its pattern; its darkest lines stay darker.
    bool armor_part = (uint(pc.material.w) & 2u) != 0u;
    float armor_share = 0.0;
    vec3 armor_color = vec3(0.0);
    vec3 armor_blur = vec3(0.0);
    float armor_level = lighting.to_light.w;
    if ((surface.slots.z & 128u) != 0u) {
        base = tex.rgb * material_tint(surface.slots.w);
        if (second_slot != 0xffffu) {
            vec4 emblem = texture(ACTOR_SECOND(second_slot), v_uv2);
            base = mix(base, emblem.rgb * tint, emblem.a);
        }
    } else if (second_slot != 0xffffu) {
        // SkinMeshLuclin (ps_1_1): lerp(t1.a, t1.rgb * Tint.rgb, t0.rgb), lit after.
        vec4 t1 = texture(ACTOR_SECOND(second_slot), v_uv);
        armor_color = t1.rgb * tint;
        base = mix(tex.rgb, armor_color, t1.a);
        armor_share = armor_part ? t1.a : 0.0;
        if (armor_part && armor_level > 0.0)
            armor_blur = armor_blurred(ACTOR_SECOND_IMAGE(second_slot), v_uv) * tint;
    } else {
        base = tex.rgb * tint; // SkinMeshOld: lit * Tint.rgb
        armor_color = base;
        armor_share = armor_part ? 1.0 : 0.0;
        if (armor_part && armor_level > 0.0) armor_blur = armor_blurred(ACTOR_COLOUR_IMAGE(colour_slot), color_uv) * tint;
    }
    bool packed_channels = (surface.slots.z & 4u) != 0u;
    bool glowing = (surface.slots.z & 8u) != 0u;
    // The classic lighting reads the native map only for its glow (lava takes its own samples below), so a part that
    // does not glow skips the fetch there. Both conditions are uniform across the draw.
    vec4 native_surface = surface.slots.x != 0u && (lighting.params.x > 0.5 || glowing)
                              ? texture(ACTOR_NATIVE(surface.slots.x), v_uv) : vec4(0.0);
    vec3 lava_secondary = lava && surface.slots.w != 0u ? texture(ACTOR_COVERAGE(surface.slots.w), secondary_uv).rgb * tint : base;
    vec3 lava_normal = vec3(0.0);
    if (lava && surface.slots.x != 0u)
        lava_normal = 2.0 * (texture(ACTOR_NATIVE(surface.slots.x), color_uv).rgb +
                             texture(ACTOR_NATIVE(surface.slots.x), secondary_uv).rgb) - 2.0;
    vec3 molten_color = vec3(0.0);
    vec3 molten_normal = vec3(0.0, 0.0, 1.0);
    if (molten) {
        vec4 molten_uv = actor_lava2_uvs(v_uv, surface.slide, lighting.time.w);
        molten_color = texture(ACTOR_COVERAGE(surface.slots.w), molten_uv.xy).rgb * tint;
        if (surface.slots.y != 0u)
            molten_normal = actor_lava2_normal(texture(ACTOR_ENVIRONMENT(surface.slots.y), molten_uv.zw).rg);
    }
    vec3 color;
    float ao_ambient = 0.0, ao_total = 0.0; // the modern light on the surface (ao_share.glsl)
    vec3 ao_lit = vec3(0.0);
    if (unlit) {
        // AddAlpha's authored SELECTARG1 texture colour is independent of scene light, including in previews.
        color = to_linear(base);
        if (fogged)
            color = lighting.params.x > 0.5 ? actor_haze(color) : actor_classic_fog(base);
    } else if (lighting.params.x > 0.5) {
        // Modern (render/scene_lighting.h): the daylight, the special ambient and the nearby point lights, per pixel
        // and wrapped for the rounded bodies, never below the floor so a character stays readable in the dark.
        float len = length(v_normal);
        vec3 n = len > 1e-6 ? v_normal / len : vec3(0.0, 0.0, 1.0);
        // Native armor maps take precedence over the pack; the surface's normal still places the shadows.
        vec3 sn = surface.slots.x != 0u ? armor_normal(n, native_surface, packed_channels, lava2)
            : (normal_slot != 0u ? PACK_NORMAL_T(n, v_tangent, v_world, v_uv, texture(ACTOR_NORMAL(normal_slot), v_uv).rg * 2.0 - 1.0) : n);
        if (lava && surface.slots.x != 0u) {
            vec3 moving_normal = armor_normal_vector(n, lava_normal);
            float moving_length = length(moving_normal);
            sn = moving_length > 1e-6 ? moving_normal / moving_length : n;
        }
        float ndl = clamp((dot(sn, lighting.to_light.xyz) + 0.3) / 1.3, 0.0, 1.0);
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
        if (grid) light += kLampSum ? actor_lamps_summed(v_world, n, sn, 0.4) : local_lamps(v_world, n, sn, 0.4);
        int count = int((grid ? lighting.params.z : lighting.params.y) + 0.5);
        vec3 carried_sum = vec3(0.0), carried_top = vec3(0.0);
        // With the zone's grid bound, this frame's linear colours are there too (add_prepared_scene_light).
        FOR_SCENE_LIGHTS(grid, v_world, count) {
            vec3 lamp_delta = lighting.lights[i].position_radius.xyz - v_world;
            bool reaches = !kLampFirst || dot(lamp_delta, lamp_delta) < scene_light_reach(lighting, i);
            // A carried light (the first lighting.carried.x) right at the character lights it evenly, lighting.carried.w
            // of the way (carried_even.glsl).
            float even = float(i) + 0.5 < lighting.carried.x && reaches
                ? lighting.carried.w * carried_light_evenness(distance(lighting.lights[i].position_radius.xyz, v_world))
                : 0.0;
            if (grid)
                add_prepared_scene_light(light, carried_sum, carried_top, lighting.carried, i, lighting.lights[i],
                                         scene_light_reach(lighting, i), v_world, sn, 0.4, point_map,
                                         lighting.point_shadow_params, v_world, n, even);
            else
                add_modern_scene_light(light, carried_sum, carried_top, lighting.carried, i, lighting.lights[i],
                                       scene_light_reach(lighting, i), v_world, sn, 0.4, point_map,
                                       lighting.point_shadow_params, v_world, n, even);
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
        vec3 armor_extra = vec3(0.0);
        // The skin is already in base. Add only the clothing's extra light at a filtered edge.
        if (armor_share > 0.0 && armor_level > 0.0) {
            float gain = armor_brightness_gain(to_linear(armor_blur) * light, to_linear(vec3(armor_level)).x);
            armor_extra = to_linear(armor_color) * light * (armor_share * (gain - 1.0));
        }
        vec3 shaded = to_linear(base) * light + armor_extra;
        if (kScenePass == 0) ao_lit = shaded;
        if (lava) {
            float bump = clamp(dot(armor_normal_vector(n, lava_normal), lighting.to_light.xyz), 0.0, 1.0);
            shaded = surface_lava_color(to_linear(base) * (light + bump * lighting.light.rgb) + armor_extra,
                                         to_linear(lava_secondary), lava_alpha, bump);
        }
        vec3 view_delta = lighting.camera.xyz - v_world;
        float view_length = length(view_delta);
        vec3 armor_view = view_length > 1e-6 ? view_delta / view_length : sn;
        // An authored specular response or pack map takes precedence.
        if (lighting.detail.y > 0.5 && (surface.slots.z >> 11u) != 0u && (surface.slots.z & 3u) == 0u &&
            normal_slot == 0u && rough_slot == 0u && !kAdditive) {
            vec3 halfway = lighting.to_light.xyz + armor_view;
            float nh = dot(sn, halfway) * inversesqrt(max(dot(halfway, halfway), 1e-6));
            shaded += actor_material_light(surface, to_linear(base), dot(sn, lighting.to_light.xyz), nh) *
                      lighting.light.rgb * (sun * water_sun);
        }
        float gloss = zone_surface_gloss(native_surface, packed_channels, surface.params.y);
        float pack_roughness = rough_slot != 0u ? mix(0.5, 1.0, texture(ACTOR_ROUGH(rough_slot), v_uv).r) : 1.0;
        if (surface.slots.x == 0u && (surface.slots.z & 1u) == 0u && (normal_slot != 0u || rough_slot != 0u))
            shaded += pack_specular(sn, armor_view, lighting.to_light.xyz, lighting.light.rgb * (sun * water_sun),
                                     rough_slot != 0u ? pack_roughness : 0.85);
        if ((lighting.bounce.w > 0.5 || lighting.detail.x > 0.5) && !lava && !lava2 && !kAdditive) {
            float weight = actor_sky_weight(surface, gloss, pack_roughness, dot(sn, armor_view));
            if (weight > 0.0) {
                vec3 reflected = hemisphere(reflect(-armor_view, sn), lighting.sky.rgb, lighting.ground.rgb) * water_sun;
                if (lighting.detail.x > 0.5) reflected += placed * 0.65;
                shaded = mix(shaded, reflected, weight);
                if (kScenePass == 0) ao_lit *= 1.0 - weight;
            }
        }
        shaded += equipment_shine(surface.params, surface.slots, sn, armor_view, sun * water_sun, gloss);
        // The rain's sheen on whoever stands out in it (shaders/weather.glsl), lighter than the ground's; no snow:
        // they move, and drifts fixed in the world would slide over them.
        if (!kAdditive && lighting.weather.x > 0.0) {
            float open = sky_open(shadow_map, lighting.cover, lighting.cover_params, lighting.shadow_params.y, v_world + n * 0.5);
            if (open > 0.0) {
                vec3 horizon = lighting.haze.z > 0.5 ? lighting.haze_color.rgb : to_linear(actor_view.fog_color.rgb);
                vec3 ao_dry = shaded;
                shaded = weather_surface(shaded, shaded, v_world, sn, normalize(lighting.camera.xyz - v_world),
                                          vec4(lighting.weather.x, 0.0, 0.0, 0.0), open, horizon, lighting.sky.rgb, 0.6);
                // Snow and soak change the light: scale the lit part by the luminance's ratio, as the zone does.
                if (kScenePass == 0) ao_lit *= ao_luminance(shaded) / max(ao_luminance(ao_dry), 1e-6);
            }
        }
        if (glowing) shaded += zone_surface_glow(to_linear(base), native_surface.b, true);
        if (molten)
            shaded = actor_lava2_color(shaded, to_linear(molten_color), lava_alpha,
                                       lava2_light(n, lighting.to_light.xyz, molten_normal));
        color = fogged ? actor_haze(shaded) : shaded;
        if (!kAdditive)
            color += underwater_shafts(water_map, lighting.cover, lighting.cover_params, lighting.camera.xyz, v_world,
                                       lighting.to_light, lighting.light, lighting.haze_color.rgb, lighting.time.x,
                                       caustic_hash(gl_FragCoord.xy));
    } else {
        // Classic (render::classic_actor_light, its mirror; not the original's, which is not traced): the region
        // shaders' vertex light for the zone's baked light where the player stands, so a character takes the light of
        // the walls round it; v_light shapes the body.
        float len = length(v_normal);
        vec3 n = len > 1e-6 ? v_normal / len : vec3(0.0, 0.0, 1.0);
        vec3 sn = lava2 && surface.slots.x != 0u ? armor_normal(n, native_surface, packed_channels, true) : n;
        vec3 baked = vec3(0.0);
        float share = 1.0;
        if (lighting.probe.w > 0.5) {
            baked = lighting.probe.rgb;
            share = lighting.probe.w - 1.0;
        }
        vec3 dn = lighting.direction.xyz;
        vec3 light = baked + lighting.special_ambient.rgb +
                     share * (lighting.ambient.rgb + lighting.bounce.rgb * max(dot(sn, dn), 0.0) +
                              lighting.directional.rgb * max(dot(sn, -dn), 0.0));
        light = clamp(light, vec3(0.25), vec3(1.0)); // render::kClassicActorFloor
        color = base * light * v_light;
        if (armor_share > 0.0 && armor_level > 0.0) {
            float gain = armor_brightness_gain(armor_blur * light * v_light, armor_level);
            color += armor_color * light * v_light * (armor_share * (gain - 1.0));
        }
        color = min(color, vec3(1.0));
        if (lava) {
            float bump = clamp(dot(armor_normal_vector(n, lava_normal), -dn), 0.0, 1.0);
            color = surface_lava_color(color + base * bump * lighting.directional.rgb,
                                        lava_secondary, lava_alpha, bump);
        }
        if (glowing) color += zone_surface_glow(base, native_surface.b, false);
        if (molten)
            color = actor_lava2_color(color, molten_color, lava_alpha, lava2_light(n, -dn, molten_normal));
        color = actor_classic_fog(color);
    }
    // An M2 add with alpha (blend 4): the additive pass adds whole, so its alpha scales it here.
    if ((surface.slots.z & 512u) != 0u) color *= out_alpha;
    // Other additive parts (a weapon's rim) add RGB directly. Fade them along with their model.
    else if (kAdditive) color *= 1.0 - float(uint(pc.material.w) >> 2u) / 255.0;
#ifdef HAILSTONE_DISPLAY_CLASSIC
    // The Direct3D 12 module's classic scene holds display values (lighting.glsl classic_output).
    if (lighting.params.x <= 0.5) color = classic_output(color);
#endif
    o_color = vec4(color, kPreview && kAdditive ? preview_additive_alpha(color) : out_alpha);
#ifdef HAILSTONE_SCENE_MOTION
    // Additive, a fragment adds its colour as it is: one that adds little (a glow's faint spread) leaves the motion of
    // what is behind it.
    o_motion = vec4(motion_uv(v_now, v_then), gl_FragCoord.z,
                    kAdditive ? step(0.02, max(color.r, max(color.g, color.b))) : 1.0);
    o_reactive = kClearGroundMark ? 0.0 : reactive_of(o_color);
#endif
    // Last, so o_reactive keeps the cover's alpha. An offscreen preview keeps its coverage and straight alpha.
    if (!kPreview) {
        // Additive: what this draw adds over the scene hides that much of the AO behind it.
        if (kAdditive) {
            o_color.a = ao_added_cover(color);
        } else if (kScenePass == 0) {
#ifdef HAILSTONE_OPENGL
            // OpenGL's multisampled scene keeps coverage in the colour's alpha (coverage.glsl kAlphaToCoverage):
            // about 1 inside a surface, so the AO darkens all of its light there as before.
            if (!kAlphaToCoverage)
#endif
                o_color.a = unlit || lava || lava2 ? 0.0
                            : lighting.params.x <= 0.5
                                ? 1.0
                                : ao_light_share(ao_ambient, ao_total, ao_lit, g_haze_through, color);
        }
    }
}
