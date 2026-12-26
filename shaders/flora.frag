#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

#include "texture_indexing.glsl"

// The flora (render/flora_renderer.h, flora.vert): the picture cut out at half alpha. Modern: the sun or moon through
// its shadow (so the grass in a tree's shadow darkens with the ground), the vertex's other light, a little darker at
// the roots, into the haze. Classic: the scene's one light.

#include "lighting.glsl"
#include "ao_share.glsl"
#ifndef HAILSTONE_OPENGL
#include "coverage.glsl"
#endif

// render/scene_lighting.h SceneLighting.
layout(std430, set = 0, binding = 0) readonly buffer Lighting {
    SCENE_LIGHTING_FIELDS
} lighting;

layout(std430, set = 0, binding = 1) readonly buffer Frame {
    vec4 classic;
    vec4 params;
    vec4 pushers[8];
} frame;

#ifdef HAILSTONE_FLORA_TEXTURES
// The Direct3D 12 module (render/d3d12/flora_pipelines.inc): a fixed number of pictures and one sampler, as shader
// model 5.1 takes them.
layout(set = 0, binding = 2) uniform texture2D flora_images[HAILSTONE_FLORA_TEXTURES];
layout(set = 0, binding = 3) uniform sampler flora_sampler;
#define FLORA_TEXTURE(slot, uv) texture(sampler2D(flora_images[nonuniformEXT(slot)], flora_sampler), uv)
#elif defined(HAILSTONE_OPENGL)
// The OpenGL module draws one picture's plants at a time: its shaders cannot choose a texture by number.
uniform sampler2D picture;
#define FLORA_TEXTURE(slot, uv) texture(picture, uv)
#else
layout(set = 0, binding = 2) uniform sampler2D textures[];
#define FLORA_TEXTURE(slot, uv) texture(textures[nonuniformEXT(slot)], uv)
#endif

#include "blade_shadow.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec3 v_light;
layout(location = 2) in vec3 v_world;
layout(location = 3) flat in vec3 v_tint;
layout(location = 4) flat in uint v_texture;
layout(location = 5) in float v_root;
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
    // The isometric camera's cut (game/iso_occlusion.h).
    if (reveal_discard(v_world, gl_FragCoord.xy, lighting.reveal_origin, lighting.reveal_axis, lighting.reveal_shape,
                       lighting.reveal_roof))
        discard;
    vec4 c = FLORA_TEXTURE(v_texture, v_uv);
    // Thin silhouettes get fractional coverage rather than flickering between
    // fully opaque and absent as the wind moves a blade across a pixel.
#ifdef HAILSTONE_OPENGL
    // No sample mask in GLSL 3.30: over more than one sample the module turns alpha-to-coverage on, and the colour's
    // alpha is the coverage (coverage.glsl alpha_coverage).
    float covered = 1.0;
    if (frame.params.y > 1.0) covered = clamp((c.a - 0.5) / clamp(fwidth(c.a), 1e-4, 0.05) + 0.5, 0.0, 1.0);
    else if (c.a < 0.5) discard;
#define FLORA_ALPHA covered
#else
    gl_SampleMask[0] = -1;
    if (frame.params.y > 1.0) {
        gl_SampleMask[0] = coverage_sample_mask(alpha_coverage(c.a, 0.5), gl_FragCoord.xy, int(frame.params.y));
    } else if (c.a < 0.5) discard;
#define FLORA_ALPHA 1.0
#endif
    vec3 albedo = to_linear(c.rgb) * v_tint;
    if (frame.classic.w < 0.5) {
        o_color = vec4(classic_output(albedo * v_light), FLORA_ALPHA);
        // Classic: the whole pixel is the AO's (ao_share.glsl). OpenGL's multisampled scene keeps the cutout's
        // coverage in the alpha (about 1 inside a plant), so the AO darkens all of its light there as before.
#ifdef HAILSTONE_OPENGL
        if (frame.params.y <= 1.0)
#endif
            o_color.a = 1.0;
        return;
    }
    // Lit from above and through the blade: the alpha-tested plants' wrapped light (object.frag).
    float ndl = clamp(lighting.to_light.z * 0.6 + 0.4, 0.0, 1.0) * blade_shadow(v_world);
    float roots = mix(0.65, 1.0, clamp(v_root, 0.0, 1.0));
    vec3 light = (v_light + lighting.light.rgb * ndl) * roots;
    vec3 surface = albedo * max(light, vec3(lighting.params.w));
    o_color = vec4(apply_haze(surface, v_world, lighting.camera, lighting.haze, lighting.haze_color, lighting.to_light,
                              lighting.light, lighting.detail, lighting.time.x),
                   FLORA_ALPHA);
    // The vertex's light and the floor's part are the ambient. OpenGL's multisampled scene keeps the cutout's
    // coverage in the alpha (frame.params.y > 1: the samples it was drawn with), about 1 inside a plant, so the AO
    // darkens all of its light there as before.
    vec3 floored = max(light, vec3(lighting.params.w));
#ifdef HAILSTONE_OPENGL
    if (frame.params.y <= 1.0)
#endif
        o_color.a = ao_light_share(ao_luminance(v_light * roots + (floored - light)), ao_luminance(floored), surface,
                                   g_haze_through, o_color.rgb);
}
