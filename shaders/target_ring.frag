#version 450
#extension GL_GOOGLE_include_directive : require

// The target ring (render/target_ring_renderer.h; docs/graphics.md "The target ring"), Hailstone's look: a soft band
// in the con colour with a halo, dashes on an inner track turning round it, a notch outside it where the target faces,
// the sweep in from outside on a new target and the pulse while attacking (game::target_ring_look).
//
// Reconstruct the ground from the world before actors. The live depth test then hides the ring behind
// actors, even when viewed straight down onto a level surface such as a shoulder or a mount's back.

layout(set = 0, binding = 2) uniform sampler2D scene_depth;

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 camera_msaa;
    vec4 screen;
    vec4 haze;
    vec4 forward;
} pc;

layout(location = 0) in vec3 v_world;
layout(location = 1) flat in vec3 v_normal;
layout(location = 2) flat in vec4 v_feet;
layout(location = 3) flat in vec4 v_color;
layout(location = 4) flat in vec4 v_shape;
layout(location = 5) flat in vec4 v_cues;

layout(location = 0) out vec4 o_color;
#ifdef HAILSTONE_SCENE_MOTION
layout(location = 2) out float o_reactive; // the temporal upscaler's reactive mask (shaders/reactive.glsl)
#endif

#include "reactive.glsl"

#include "ring_look.glsl"

// The depth it writes is reverse Z, as the scene's. The portable scene (Direct3D 12, HAILSTONE_CONVENTIONAL_DEPTH)
// clears to 1 and tests less or equal: there it writes 1 - that. scene_depth is reverse Z in both (the Direct3D 12
// module's copy is rhi_reverse.frag's); the OpenGL module's copy is the scene's own depth, turned round as it is read.
#ifdef HAILSTONE_CONVENTIONAL_DEPTH
#define RING_DEPTH(d) (1.0 - (d))
#else
#define RING_DEPTH(d) (d)
#endif
#ifdef HAILSTONE_OPENGL
#define SCENE_DEPTH(uv) (1.0 - texture(scene_depth, uv).r)
#else
#define SCENE_DEPTH(uv) texture(scene_depth, uv).r
#endif

vec3 to_linear(vec3 c) {
    c = max(c, vec3(0.0)); // as lighting.glsl's; FXC warns of a pow of a negative value (X3571) without it
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}

void main() {
    vec3 cam = pc.camera_msaa.xyz;
    vec3 ray = v_world - cam;
    float ray_d = dot(ray, pc.forward.xyz);
    vec2 suv = gl_FragCoord.xy * pc.screen.zw;
    float sd = SCENE_DEPTH(suv);
    bool has_scene = sd > 0.0; // reverse Z: the sky is 0
    float scene_d = has_scene ? pc.screen.y / (sd + pc.screen.x) : 1e9;
    vec3 p = cam + ray * (scene_d / max(ray_d, 1e-4));
    // The surface's slope from the neighbouring pixels, before any pixel of the quad is discarded.
    vec3 n = cross(dFdx(p), dFdy(p));
#ifdef HAILSTONE_OPENGL
    float bias = pc.camera_msaa.w; // one depth step on the classic D24 surface, zero on the floating-point one
#else
    // The snapshot uses sample zero. On sloping ground the other samples can be nearer by up to
    // one pixel's depth change. Cap the allowance at 0.05 world units across depth discontinuities.
    float bias = pc.camera_msaa.w * min(fwidth(sd), 0.05 * (sd + pc.screen.x) / max(scene_d, 1e-4));
#endif
    float level = abs(n.z) / max(length(n), 1e-6);

    // The far faces only: each pixel once.
    if (dot(v_normal, ray) < 0.0 || ray_d <= 1e-4) discard;

    float range = v_shape.w;
    vec3 at;
    float shown = pc.forward.w > 0.0 ? v_cues.z : 1.0;
    if (has_scene && abs(p.z - v_feet.z) < range && level > 0.5) {
        at = p;
        gl_FragDepth = RING_DEPTH(min(sd + bias, 1.0));
    } else {
        if (abs(ray.z) < 1e-5) discard;
        float k = (v_feet.z - cam.z) / ray.z;
        if (k <= 0.0) discard;
        at = cam + ray * k;
        gl_FragDepth = RING_DEPTH(clamp(pc.screen.y / (k * ray_d) - pc.screen.x, 0.0, 1.0));
    }
    if (shown <= 0.0) discard;

    vec2 cover = ring_cover(at.xy - v_feet.xy, v_feet, v_shape, v_cues);
    float alpha = clamp(cover.y, 0.0, 1.0) * v_color.a * shown;
    if (alpha < 1e-3) discard;
    vec3 light = ring_light(to_linear(v_color.rgb), v_cues, cover);
    alpha *= ring_through_haze(at - cam, pc.haze);
    o_color = vec4(light * alpha, alpha);
#ifdef HAILSTONE_SCENE_MOTION
    o_reactive = reactive_of(o_color);
#endif
}
