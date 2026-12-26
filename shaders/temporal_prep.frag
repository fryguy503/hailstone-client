#version 450
#extension GL_GOOGLE_include_directive : require

// The temporal upscaler's inputs at the scene's size (render/vk_context.cpp begin_overlay; docs/graphics.md
// "Temporal upscaling"): the scene with its AO applied (the AO belongs to the lighting, before the resolve, so the
// history smooths its pattern), and each pixel's motion: where the surface it shows was a frame ago, in UV.
//
// The motion is what the draw in front wrote of its own (the object-motion attachment: characters, doors, swaying
// plants and the zone; shaders/motion.glsl) or, where none did (the sky, particles), the camera's, rebuilt from the
// depth (render/temporal.h reprojection). The reactive mask goes on in the colour's alpha: taa_resolve.frag lets the
// history give way where it is high.

layout(set = 0, binding = 0) uniform sampler2D scene;
layout(set = 0, binding = 1) uniform usampler2D ao_map; // shaders/ao.frag: the term and its depth (ao_pack.glsl)
layout(set = 0, binding = 2) uniform sampler2D depth_map;
#ifndef HAILSTONE_CAMERA_MOTION
layout(set = 0, binding = 4) uniform sampler2D object_motion; // kMotionUnset where no draw wrote one
layout(set = 0, binding = 5) uniform sampler2D reactive_map;
#endif

layout(push_constant) uniform Push {
    mat4 reproject; // this frame's clip space (unjittered) to the last frame's
    vec4 depth;     // view depth = y / (d + x); z: unused, pushed 0 (the AO goes by the scene's alpha); w: 0 off, 1 full, 2 half
    vec4 jitter;    // xy: this frame's jitter in NDC (render/temporal.h jitter_ndc); z: motion, w: dilate reactive edges
    vec4 offset;    // far plane (0 disables indirect), phase, tan half field of view
    vec4 sun;       // x: the contact shadows' sun (render/contact_sun.h); w: 1 with world light
} pc;

layout(location = 0) out vec4 o_color;
#ifndef HAILSTONE_CAMERA_MOTION
layout(location = 1) out vec4 o_motion; // blue: a see-through part's depth there (render/vk_context.h kMotionFormat)
#endif

#include "ao_blur.glsl"

float view_depth(float d) { return ao_view_depth(d, pc.depth.xy); }
#include "indirect.glsl"

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 c = texelFetch(scene, p, 0).rgb;
    float d = texelFetch(depth_map, p, 0).r;
    if (pc.depth.w > 0.0 && d > 0.0) {
        float term = pc.depth.w > 1.5 ? blurred_ao_half(ao_map, p, ao_view_depth(d, pc.depth.xy), pc.depth.xy)
                                       : blurred_ao(ao_map, p, pc.depth.xy);
        c *= mix(1.0, term, texelFetch(scene, p, 0).a); // the alpha: the share of the pixel the AO may darken
    }
    // Rotate a shorter kernel. The resolve filters it with the same motion, rejection and clamp as AO.
    if (pc.offset.x > 0.0 && d > 0.0) c = indirect_light(p, c, pc.offset.x, pc.offset.y * 2.39996, 5,
                                                       pc.sun.x, texelFetch(scene, p, 0).a);
#ifdef HAILSTONE_CAMERA_MOTION
    // Camera-only resolve reconstructs motion from depth itself.
    o_color = vec4(c, 0.0);
#else
    bool drawn = pc.jitter.z > 0.5;
    float response = drawn ? texelFetch(reactive_map, p, 0).r : 0.0;
    if (drawn && pc.jitter.w > 0.5) {
        // Back off history just outside moving transparent edges, including
        // particles smaller than a pixel. Never sample beyond the viewport.
        ivec2 hi = textureSize(reactive_map, 0) - 1;
        const ivec2 taps[] = ivec2[](ivec2(1, 0), ivec2(0, 1), ivec2(-1, 0), ivec2(0, -1));
        for (int i = 0; i < 4; ++i)
            response = max(response, 0.45 * texelFetch(reactive_map, clamp(p + taps[i], ivec2(0), hi), 0).r);
    }
    o_color = vec4(c, response);
    vec4 own = drawn ? texelFetch(object_motion, p, 0) : vec4(30000.0, 30000.0, 0.0, 0.0);
    if (own.x < 10000.0) { // render/vk_context.h kMotionUnset (30000) is far above any real motion (a few UV)
        o_motion = vec4(own.xy, own.z, 0.0);
        return;
    }

    // The pixel's centre in NDC (the viewport is flipped: y up), less the jitter: where the surface lies unjittered.
    vec2 size = vec2(textureSize(depth_map, 0));
    vec2 uv = gl_FragCoord.xy / size;
    vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - pc.jitter.xy;
    vec4 prev = pc.reproject * vec4(ndc, d, 1.0);
    if (prev.w <= 1e-6) {
        // Behind last frame's camera: nothing to follow. Far outside the screen, so the resolve drops its history.
        o_motion = vec4(4.0, 4.0, 0.0, 0.0);
        return;
    }
    vec2 moved = prev.xy / prev.w - ndc;
    o_motion = vec4(moved.x * 0.5, -moved.y * 0.5, 0.0, 0.0);
#endif
}
