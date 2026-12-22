#version 450

// The sun shafts' first pass (shaders/sun_shafts.frag): per pixel of a quarter-size image, the share of the 4 x 4
// depth texels under it that are sky (reverse Z: the sky is left at 0).

layout(set = 0, binding = 0) uniform sampler2D depth_map; // the scene's depth (sample 0), nearest

layout(location = 0) out float o_cover;

const float kBlock = 4.0; // the depth texels a side under one texel (render::shafts_extent)

// The sky texels of the 2 x 2 round the corner between texels at `corner`.
float sky_texels(vec2 corner) {
    vec4 d = textureGather(depth_map, corner / vec2(textureSize(depth_map, 0)));
    return dot(vec4(lessThanEqual(d, vec4(0.0))), vec4(1.0));
}

void main() {
    vec2 base = floor(gl_FragCoord.xy) * kBlock;
    float sky = sky_texels(base + vec2(1.0, 1.0)) + sky_texels(base + vec2(3.0, 1.0))
              + sky_texels(base + vec2(1.0, 3.0)) + sky_texels(base + vec2(3.0, 3.0));
    o_cover = sky / (kBlock * kBlock);
}
