// The half-size AO image (display.ao_half): one packed texel (shaders/ao_pack.glsl) per 2 x 2 block of scene pixels,
// texel t standing for the block's top-left pixel 2t, which is always inside the scene. ao.frag turns its spiral by
// the texel's cell of the 4 x 4 pattern, so every 4 x 4 block of texels holds all 16 turns once, and the filter that
// brings the image back to full size averages the 4 x 4 texels around each pixel. Also compiled by the CPU regression
// tests with GLM (tests/ao_half_test.cpp).
#ifndef HAILSTONE_AO_HALF_GLSL
#define HAILSTONE_AO_HALF_GLSL

#include "ao_pack.glsl"

// The 4 x 4 pattern that turns ao.frag's spiral: its side, and the mask that wraps a coordinate onto it.
const int kAoPatternSide = 4;
const int kAoPatternMask = 3;
// The 4 x 4 block the filter reads.
const int kAoHalfBlockTexels = 16;
// The texels before the pixel on each axis: the block starts 2 texels (4 or 3 pixels) back.
const int kAoHalfBlockBack = 2;
// The weight "no occlusion" (a term of 1) takes in the filter. The 16 turns only cancel when every texel counts by
// its depth alone, so this stays far below a texel at the pixel's depth: one such texel moves the result by at most
// 0.026 of an 8-bit step, sixteen by under 0.002. It decides only where every texel is far from the pixel (more
// than about a quarter of its depth: a thin near thing whose own pixels were not among the texels, in front of a
// far wall), which then takes no occlusion rather than the wall's; and the sum is never a division by zero.
const float kAoHalfNoOcclusionWeight = 1e-4f;

// The half-size image for a scene of `full_size`: every 2 x 2 block, the last one possibly cut by the edge.
ivec2 ao_half_size(ivec2 full_size) { return ivec2((full_size.x + 1) / 2, (full_size.y + 1) / 2); }

// The scene pixel texel `texel` stands for: the top-left pixel of its 2 x 2 block.
ivec2 ao_half_pixel(ivec2 texel) { return ivec2(2 * texel.x, 2 * texel.y); }

// The 4 x 4 pattern's index for a coordinate (ao.frag's bayer table); negative coordinates wrap as positive ones do.
int ao_pattern_cell(ivec2 cell) { return (cell.x & kAoPatternMask) + (cell.y & kAoPatternMask) * kAoPatternSide; }

// The first texel of the 4 x 4 block the filter reads for scene pixel `pixel`: texels b .. b + 3 on each axis, which
// lie at -4, -2, 0, +2 pixels from an even coordinate and at -3, -1, +1, +3 from an odd one. The block may start
// before the image or run past it; the reader clamps.
ivec2 ao_half_block(ivec2 pixel) {
    return ivec2(((pixel.x + 1) >> 1) - kAoHalfBlockBack, ((pixel.y + 1) >> 1) - kAoHalfBlockBack);
}

// The filtered term for a pixel `centre_z` deep (view depth) from the block's 16 packed texels, in any order: a box
// over the texels, each counted by how alike its depth is to the pixel's (ao_texel_weight), with no occlusion taking
// part at kAoHalfNoOcclusionWeight. No surface texel at all gives exactly 1.
float ao_half_filter(uint texels[kAoHalfBlockTexels], float centre_z, vec2 terms) {
    float sum = kAoHalfNoOcclusionWeight;
    float weight = kAoHalfNoOcclusionWeight;
    for (int i = 0; i < kAoHalfBlockTexels; ++i) {
        float w = ao_texel_weight(texels[i], centre_z, terms);
        sum += ao_unpack_term(texels[i]) * w;
        weight += w;
    }
    return sum / weight;
}

#endif
