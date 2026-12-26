#version 450

// The sun shafts' first pass (shaders/sun_shafts.frag): per pixel of a quarter-size image, the share of the 4 x 4
// depth texels under it that are sky (reverse Z: the sky is left at 0).

layout(set = 0, binding = 0) uniform sampler2D depth_map; // the scene's depth (sample 0), nearest

layout(location = 0) out float o_cover;

const float kBlock = 4.0; // the depth texels a side under one texel (render::shafts_extent)

// The sky texels of the 2 x 2 round the corner between texels at `corner`.
float sky_texels(vec2 corner) {
#ifdef HAILSTONE_OPENGL
    // textureGather came after GLSL 3.30 and ES 3.00.
    ivec2 last = textureSize(depth_map, 0) - 1, b = min(ivec2(corner), last), a = min(ivec2(corner) - 1, last);
    vec4 d = vec4(texelFetch(depth_map, a, 0).r, texelFetch(depth_map, ivec2(b.x, a.y), 0).r,
                  texelFetch(depth_map, ivec2(a.x, b.y), 0).r, texelFetch(depth_map, b, 0).r);
#else
    vec4 d = textureGather(depth_map, corner / vec2(textureSize(depth_map, 0)));
#endif
    return dot(vec4(lessThanEqual(d, vec4(0.0))), vec4(1.0));
}

void main() {
    vec2 base = floor(gl_FragCoord.xy) * kBlock;
    float sky = sky_texels(base + vec2(1.0, 1.0)) + sky_texels(base + vec2(3.0, 1.0))
              + sky_texels(base + vec2(1.0, 3.0)) + sky_texels(base + vec2(3.0, 3.0));
    o_cover = sky / (kBlock * kBlock);
}
