// The half-size AO image (display.ao_half): one packed texel (shaders/ao_pack.glsl) for every scene row and every other
// column, odd rows one pixel to the right (texel t stands for pixel (2 * t.x + (t.y & 1), t.y), kept inside the scene).
// With one texel per 2 x 2 block every other row was never worked out, so a crease one row high (under a stair) came
// and went as the camera moved. ao.frag turns its spiral by the texel's cell of the 4 x 4 pattern, so every 4 x 4
// block of texels holds all 16 turns once, and the filter that brings the image back to full size averages the 4 x 4
// texels around each pixel. Also compiled by the CPU regression tests with GLM (tests/ao_half_test.cpp).
#ifndef HAILSTONE_AO_HALF_GLSL
#define HAILSTONE_AO_HALF_GLSL

#include "ao_pack.glsl"

// The 4 x 4 pattern that turns ao.frag's spiral: its side, and the mask that wraps a coordinate onto it.
const int kAoPatternSide = 4;
const int kAoPatternMask = 3;
// The 4 x 4 block the filter reads.
const int kAoHalfBlockTexels = 16;
// The texels before the pixel on each axis: the block starts 2 texels back (4 or 3 pixels across, 2 rows).
const int kAoHalfBlockBack = 2;
// The weight "no occlusion" (a term of 1) takes in the filter. The 16 turns only cancel when every texel counts by
// its depth alone, so this stays far below a texel at the pixel's depth: one such texel moves the result by at most
// 0.026 of an 8-bit step, sixteen by under 0.002. It decides only where every texel is far from the pixel (more
// than about a quarter of its depth: a thin near thing whose own pixels were not among the texels, in front of a
// far wall), which then takes no occlusion rather than the wall's; and the sum is never a division by zero.
const float kAoHalfNoOcclusionWeight = 1e-4f;

// The half-size image for a scene of `full_size`: a texel for every row and every other column, the last one on an
// odd row possibly cut by the edge.
ivec2 ao_half_size(ivec2 full_size) { return ivec2((full_size.x + 1) / 2, full_size.y); }

// The scene pixel texel `texel` stands for: every row and every other column, odd rows one pixel to the right, kept
// inside a scene of `full_size` (the last texel of an odd row would lie outside).
ivec2 ao_half_pixel(ivec2 texel, ivec2 full_size) {
    ivec2 p = ivec2(2 * texel.x + (texel.y & 1), texel.y);
    return ivec2(p.x < full_size.x ? p.x : full_size.x - 1, p.y < full_size.y ? p.y : full_size.y - 1);
}

// The 4 x 4 pattern's index for a coordinate (ao.frag's bayer table); negative coordinates wrap as positive ones do.
int ao_pattern_cell(ivec2 cell) { return (cell.x & kAoPatternMask) + (cell.y & kAoPatternMask) * kAoPatternSide; }

// The first texel of the 4 x 4 block the filter reads for scene pixel `pixel`: texels b .. b + 3 on each axis. On
// every row they lie at -2, -1, 0, +1 pixels; across, by the parity of the pixel and of the texel's row: an even
// pixel on an even texel row -4, -2, 0, +2 and an odd one -3, -1, +1, +3, on an odd texel row an even pixel -3,
// -1, +1, +3 and an odd one -2, 0, +2, +4. The block may start before the image or run past it; the reader clamps.
ivec2 ao_half_block(ivec2 pixel) {
    return ivec2(((pixel.x + 1) >> 1) - kAoHalfBlockBack, pixel.y - kAoHalfBlockBack);
}

#endif
