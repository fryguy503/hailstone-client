#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

#include "texture_indexing.glsl"

// Particles (render/particle_renderer.cpp). Classic: texture x colour, in the light the CPU gave (1, or the glow
// for the additive ones), blended as the pipeline says. Modern: premultiplied for the one sorted stream, an additive
// particle with alpha 0 (params.w under the calm distance); it fades where it meets the scene
// (VkContext::begin_translucent's depth copy) and close to the eye, and into the haze: smoke and dust towards the
// haze's colour, light by what reaches the eye.

#include "lighting.glsl"
#include "preview_alpha.glsl"

#ifdef HAILSTONE_OPENGL
// OpenGL 3.3 and WebGL 2 have no sampler arrays indexed by a slot: each batch binds up to eight textures and picks by slot.
uniform sampler2D particle_t0, particle_t1, particle_t2, particle_t3, particle_t4, particle_t5, particle_t6, particle_t7;
uniform uvec4 particle_slots[2];
vec4 PARTICLE_GRAD(uint i, vec2 uv, vec2 dx, vec2 dy) {
    if (i == particle_slots[0].x) return textureGrad(particle_t0, uv, dx, dy);
    if (i == particle_slots[0].y) return textureGrad(particle_t1, uv, dx, dy);
    if (i == particle_slots[0].z) return textureGrad(particle_t2, uv, dx, dy);
    if (i == particle_slots[0].w) return textureGrad(particle_t3, uv, dx, dy);
    if (i == particle_slots[1].x) return textureGrad(particle_t4, uv, dx, dy);
    if (i == particle_slots[1].y) return textureGrad(particle_t5, uv, dx, dy);
    if (i == particle_slots[1].z) return textureGrad(particle_t6, uv, dx, dy);
    return textureGrad(particle_t7, uv, dx, dy);
}
#else
#ifdef HAILSTONE_PARTICLE_IMAGES
// The Direct3D 12 module (render/d3d12/particle_pipelines.inc, cmake/D3D12Shaders.cmake): a fixed array of images and
// one sampler, as shader model 5.1 takes them.
layout(set = 0, binding = 0) uniform texture2D particle_images[HAILSTONE_PARTICLE_IMAGES];
layout(set = 0, binding = 1) uniform sampler particle_sampler;
#define PARTICLE_TEXTURE(i) sampler2D(particle_images[nonuniformEXT(i)], particle_sampler)
#else
layout(set = 0, binding = 0) uniform sampler2D textures[];
#define PARTICLE_TEXTURE(i) textures[nonuniformEXT(i)]
#endif
#define PARTICLE_GRAD(i, uv, dx, dy) textureGrad(PARTICLE_TEXTURE(i), uv, dx, dy)
#endif
layout(set = 1, binding = 2) uniform sampler2D scene_depth; // render/vk_context.h shadow_set: the depth copy

// The scene's depth here is reverse Z; the Direct3D 12 module's (HAILSTONE_CONVENTIONAL_DEPTH) clears to 1 and tests
// less or equal, so its fragment's depth is turned round first. scene_depth is reverse Z in both (the module's copy is
// rhi_reverse.frag's).
#ifdef HAILSTONE_CONVENTIONAL_DEPTH
#define FRAGMENT_DEPTH (1.0 - gl_FragCoord.z)
#else
#define FRAGMENT_DEPTH gl_FragCoord.z
#endif

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 screen; // SceneLighting::screen (modern)
    // x: 1 modern, y: 1 transparent preview, z: softer smoke intersections, w: the cover an additive particle that
    // adds light leaves with the calm distance on (render/particle_renderer.h kParticleMarkCover), else 0
    vec4 params;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) flat in uint v_texture; // bit 31: additive (modern); 30, 29: repeats across, up and down
layout(location = 3) in vec4 v_shade;        // rgb the light (linear), w the depth it fades over (modern)
layout(location = 4) in vec4 v_haze;         // rgb the haze in front of it, w how much of it shows through

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 2) out float o_reactive; // the temporal upscaler's reactive mask (shaders/reactive.glsl)
#endif

#include "reactive.glsl"

void main() {
    // A repeating texture (an extension's scrolled mesh layer) wrapped here, the sampler clamping every other; the
    // unwrapped coordinates' gradients keep the seam from picking the smallest mip.
    bvec2 wrap = bvec2((v_texture & 0x40000000u) != 0u, (v_texture & 0x20000000u) != 0u);
    vec2 uv = mix(v_uv, fract(v_uv), vec2(wrap));
    vec4 c = PARTICLE_GRAD(v_texture & 0x0fffffffu, uv, dFdx(v_uv), dFdy(v_uv)) * v_color;
    if ((v_texture & 0x10000000u) != 0u) c.a *= 1.0 - smoothstep(0.0, 0.5, length(uv - 0.5));
    vec3 light = to_linear(c.rgb) * v_shade.rgb; // the scene target is linear
    if (pc.params.x < 0.5) {
        o_color = vec4(classic_output(light), c.a);
        if (pc.params.y > 0.5 && (v_texture & 0x80000000u) != 0u)
            o_color = preview_additive_particle(light * c.a);
#ifdef HAILSTONE_SCENE_MOTION
        o_reactive = reactive_of(o_color);
#endif
        return;
    }
    // Soft where it meets the scene and as it nears the eye (reverse Z: view depth = y / (d + x)).
    float sd = texture(scene_depth, gl_FragCoord.xy * pc.screen.zw).r;
    float behind = sd > 0.0 ? pc.screen.y / (sd + pc.screen.x) : 1e6;
    float own = pc.screen.y / (FRAGMENT_DEPTH + pc.screen.x);
    float soft = smoothstep(0.0, 1.0, clamp((behind - own) / v_shade.w, 0.0, 1.0)) *
                 clamp((own - 1.0) / max(v_shade.w, 1.0), 0.0, 1.0);
    if (pc.params.z > 0.5 && (v_texture & 0x80000000u) == 0u)
        soft *= smoothstep(0.0, 1.0, (behind - own) / (v_shade.w * 1.6));
    float a = c.a * soft;
    if ((v_texture & 0x80000000u) != 0u)
        o_color = vec4(light * v_haze.w * a, 0.0);
    else
        o_color = vec4(mix(v_haze.rgb, light, v_haze.w) * a, a);
#ifdef HAILSTONE_SCENE_MOTION
    o_reactive = reactive_of(o_color);
#endif
    // After o_reactive, which keeps alpha 0. The cover takes the mark (far_steady.glsl) off what the light falls on,
    // so the history does not trail it.
    if ((v_texture & 0x80000000u) != 0u && a > 0.0) o_color.a = pc.params.w;
}
