#version 450
#extension GL_GOOGLE_include_directive : require

// Hailstone's lawn (lawn.vert): a blade's colour is the ground's at its root (so the carpet meets the ground it grows
// from), shaded down there, brighter and a touch warmer towards the tip. Modern: lit from above and through the
// blade (the sun or moon through its shadow, a little more when the light is behind it), the vertex's other light,
// into the haze. Classic: the scene's one light.
// Only the isometric camera's cut throws pixels away; the plain pipeline has no discard at all, since a shader that may
// discard writes its depth late and blades then hide each other less well.

#include "lighting.glsl"
#include "ao_share.glsl"

// The isometric camera's cut acts (render::lawn_needs_cut). The Direct3D 12 module's build keeps the default.
layout(constant_id = 0) const bool kCut = true;

// render/scene_lighting.h SceneLighting.
layout(std430, set = 0, binding = 0) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
} lighting;

layout(std430, set = 0, binding = 1) readonly buffer Frame {
    vec4 classic;
    vec4 params;
    vec4 pushers[8];
    vec4 player; // unused here: OpenGL links the stages only when both declare the same block
} frame;

#include "blade_shadow.glsl"

layout(location = 0) in vec3 v_light;
layout(location = 1) in vec3 v_world;
layout(location = 2) in vec3 v_normal;
layout(location = 3) flat in vec3 v_ground;
layout(location = 4) in float v_up;
layout(location = 5) flat in float v_shade;
layout(location = 8) in vec3 v_blade;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 6) in vec4 v_now;
layout(location = 7) in vec4 v_then;
#endif

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 1) out vec2 o_motion; // the plants' own motion in the wind (render/vk_context.h SceneOutput)

#define MOTION_SET 1
#include "motion.glsl"
#endif

void main() {
#ifdef HAILSTONE_SCENE_MOTION
    o_motion = motion_uv(v_now, v_then);
#endif
    // The last segment ends in a single vertex with side zero.
    // Recover the transverse coordinate before taking derivatives.
    float side = v_blade.x / max(v_blade.y, 0.01);
    float resolved = 1.0 - smoothstep(0.12, 0.65, fwidth(side));
    // The isometric camera's cut (game/iso_occlusion.h).
    if (kCut && reveal_discard(v_world, gl_FragCoord.xy, lighting.reveal_origin, lighting.reveal_axis, lighting.reveal_shape,
                       lighting.reveal_roof))
        discard;
    float up = clamp(v_up, 0.0, 1.0);
    // From three pixels wide down to about one, a blade's end loses the tip's light: it is hit in one frame and missed in
    // the next, which SMAA cannot steady, and a bright one shimmers.
    up = mix(up, min(up, 0.35), smoothstep(0.65, 1.5, fwidth(side)));
    // Keep the ground hue but soften saturation and contrast as
    // individual blades become too small to resolve.
    float distant = v_blade.z;
    vec3 ground = to_linear(v_ground);
    float lum = max(dot(ground, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
    ground = max(mix(vec3(lum), ground, mix(0.98, 0.74, distant)), vec3(0.0));
    ground *= clamp(lum, 0.045, 0.1) / lum;
    // Towards the tip: brighter, and warmer (less blue).
    vec3 albedo = ground * mix(0.85, 1.35, up) * mix(vec3(1.0), vec3(1.06, 1.04, 0.8), up * up) * v_shade;
    float roots = mix(0.42, 1.0, smoothstep(0.0, 0.72, up));
    roots = mix(roots, 0.88, distant);
    albedo = mix(albedo, ground, 0.55 * distant);
    if (frame.classic.w < 0.5) {
        o_color = vec4(classic_output(albedo * roots * v_light), 1.0); // alpha: all of it the AO's (ao_share.glsl)
        return;
    }
    // A blade's light is soft: its face's normal turned most of the way up (the lawn is lit as the ground under it,
    // not blade by blade), and some of the light that falls on its back comes through.
    vec3 face = normalize(v_normal);
    // Keep the fold's left and right consistent when viewed from behind.
    float across = dot(vec2(-face.y, face.x), lighting.to_light.xy);
    if (dot(face, lighting.camera.xyz - v_world) < 0.0) face = -face;
    vec3 n = normalize(mix(face, vec3(0.0, 0.0, 1.0), 0.7));
    float ndl = max(dot(n, lighting.to_light.xyz), 0.0);
    float through = max(dot(-face, lighting.to_light.xyz), 0.0) * 0.35 * up;
    vec3 transmission = vec3(through);
    if (lighting.detail.y > 0.5) {
        transmission *= vec3(1.38, 1.23, 0.78);
        albedo *= mix(vec3(0.96, 1.02, 0.98), vec3(1.09, 1.01, 0.86), smoothstep(0.9, 1.18, v_shade));
    }
    // Two faces meet at a pale central rib. Filter it away as the
    // blade narrows to a pixel, including at its pointed end.
    float fold = (1.0 - distant) * resolved;
    float rib = 1.0 - smoothstep(0.0, 0.14, abs(side));
    albedo *= 1.0 + fold * (0.25 * rib - 0.12 * side * side);
    ndl *= 1.0 + fold * 0.36 * across * (smoothstep(-0.15, 0.15, side) - 0.5);
    ndl = mix(ndl, max(lighting.to_light.z, 0.0), distant * 0.8);
    transmission *= 1.0 - 0.7 * distant;
    vec3 sun = (ndl * 0.85 + transmission) * blade_shadow(v_world);
    vec3 light = (v_light + lighting.light.rgb * sun) * roots;
    vec3 surface = albedo * max(light, vec3(lighting.params.w));
    o_color = vec4(apply_haze(surface, v_world, lighting.camera, lighting.haze, lighting.haze_color, lighting.to_light,
                              lighting.light, lighting.detail, lighting.time.x),
                   1.0);
    // The vertex's light and the floor's part are the ambient. OpenGL's multisampled scene keeps the cutout's
    // coverage in the alpha (frame.params.y > 1: the samples it was drawn with), about 1 inside a blade, so the AO
    // darkens all of its light there as before.
    vec3 floored = max(light, vec3(lighting.params.w));
#ifdef HAILSTONE_OPENGL
    if (frame.params.y <= 1.0)
#endif
        o_color.a = ao_light_share(ao_luminance(v_light * roots + (floored - light)), ao_luminance(floored), surface,
                                   g_haze_through, o_color.rgb);
}
