#version 450

// God rays, at a quarter of the scene's size: from the pixel toward the sun, 40 steps over the sky cover
// (shaders/sky_cover.frag), adding the light of the open sky near the sun (a glow round it) and fading with each step;
// what blocks the sky (trees, walls) leaves dark gaps, the shafts between them. post.frag adds the result in the
// sun's colour.

layout(set = 0, binding = 0) uniform sampler2D cover; // bilinear, clamped

layout(push_constant) uniform Push {
    vec4 sun; // the sun's UV, the image's aspect (width / height)
} pc;

layout(location = 0) out float o_shafts;

const int kSteps = 40;
const float kDecay = 0.97;
const float kGlowFalloff = 30.0;
// A step whose glow is under this changes the sum by less than half a step of 8 bits: no read.
const float kMinGlow = 1.0 / 4096.0;

void main() {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(cover, 0));
    vec2 delta = (pc.sun.xy - uv) / float(kSteps);
    vec2 s = uv + delta * 0.5; // the same for every pixel: the soft cover hides the steps
    float sum = 0.0, decay = 1.0;
    for (int i = 0; i < kSteps; ++i) {
        if (s.x >= 0.0 && s.y >= 0.0 && s.x <= 1.0 && s.y <= 1.0) {
            vec2 off = (s - pc.sun.xy) * vec2(pc.sun.z, 1.0);
            float glow = exp(-dot(off, off) * kGlowFalloff);
            if (glow >= kMinGlow) sum += textureLod(cover, s, 0.0).r * glow * decay;
        }
        decay *= kDecay;
        s += delta;
    }
    o_shafts = sum / float(kSteps);
}
