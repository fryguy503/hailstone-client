#version 450

// Fast upscale's last pass (SceneOptions::fast_upscale, render/vk_context.cpp begin_overlay): a bilinear sample of the
// scene-sized picture (fsr_rcas.frag's or post.frag's) into the swapchain, with the dither and the encode post.frag
// does when it draws there itself.

layout(set = 0, binding = 0) uniform sampler2D source;

layout(push_constant) uniform Push {
    vec4 sizes;      // xy: unused here; zw: the view's width and height
    vec4 offset;     // the 3D view's place on the image (xy, pixels; /viewport)
    float sharpness; // unused here (fsr_rcas.frag's)
    uint flags;
    uint frame;
    uint pad;
} pc;

layout(location = 0) out vec4 o_color;

const uint kEncodeOutput = 2u; // as post.frag's
const uint kDither = 4u;

float hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    vec2 uv = (gl_FragCoord.xy - pc.offset.xy) / pc.sizes.zw;
    vec3 c = textureLod(source, uv, 0.0).rgb;
    if ((pc.flags & kDither) != 0u) {
        // post.frag's: triangular noise of +-1 step of 8 bits, moving each frame.
        vec2 q = gl_FragCoord.xy + float(pc.frame % 64u) * vec2(17.0, 29.0);
        c += (hash(q) + hash(q + 71.3) - 1.0) / 255.0;
    }
    c = clamp(c, 0.0, 1.0);
    // An SRGB swapchain encodes it again.
    if ((pc.flags & kEncodeOutput) == 0u) c = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
    o_color = vec4(c, 1.0);
}
