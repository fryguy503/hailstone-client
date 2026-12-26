// The AO's depth mips (after McGuire, Mara and Luebke, "Scalable Ambient Obscurance", HPG 2012): smaller copies of
// the scene's view depth that ao.frag's far samples read, so the samples of neighbouring pixels share texels in the
// texture cache. A texel holds the view depth of one full-size pixel, picked on a rotated grid, never an average:
// a sample read from a mip is still a point of a real surface. No surface (the sky) is stored as 0.
// The levels 1 .. kAoDepthMipLevels lie side by side in one image (shaders/ao_depth_mips.frag), level 1 at x = 0,
// each against the top edge. Also compiled by the CPU tests and VkContext with GLM's integer operations.
#ifndef HAILSTONE_AO_DEPTH_MIPS_GLSL
#define HAILSTONE_AO_DEPTH_MIPS_GLSL

// The levels below the full size. The kernel reaches at most 10 % of the height (ao.frag): 432 pixels at 4320
// lines. Every sample from 64 pixels out reads level 2 (1/4) at the default bias; a lower bias (the viewer's
// --ao-mip-bias) stops here too.
const int kAoDepthMipLevels = 2;
// A sample below 2^bias pixels from its pixel reads the full-size depth: level 1 from 32 pixels, level 2 from 64.
// Measured at 3840 x 2053 (RX 7900 GRE, 16-bit mips, docs/graphics.md "Why bias 5"): the AO pass at half size (the
// earlier layout, one texel per 2 x 2 block) took
// 0.32 ms at bias 7 and 0.20 at 5 in open forest, 0.31 and 0.12 in the Bazaar; at full size 0.65 and 0.58, 0.65 and
// 0.43. The finished picture changed in at most 0.01 % of the pixels by more than 2/255, also while turning. Against
// the converged kernel the AO term's RMSE grew by 1 to 22 % and its 8 to 32 pixel block means by up to 5 times, still
// under half an 8-bit step; at 3 flat surfaces near a crease showed blotches a mip texel wide (neighbouring pixels
// share their far samples, which the 4 x 4 filter cannot average away).
const int kAoMipBias = 5;
// A bias of this or more: every sample reads the full-size depth (the AO before the mips).
const int kAoMipBiasOff = 16;
// The deepest view depth a mip stores: a half float's largest finite value, held exactly. Anything larger would be
// stored as infinity, and infinity times a zero falloff is not a number. Real depths stay under the far plane, which
// the modern lighting extends to at most render::kMaxViewDistance (12000 units; render::extended_far_plane keeps a
// zone's own far plane if that is further, which the clamp covers).
const float kAoMipMaxDepth = 65504.0f;

// What a mip texel stores for depth `d` (reverse Z: 0 is no surface) under the projection's terms: the view depth,
// terms.y / (d + terms.x), as ao.frag's view_pos rebuilds it, finite as a half float; 0 where there is no surface.
float ao_mip_stored_depth(float d, vec2 terms) {
    return d > 0.0f ? min(terms.y / (d + terms.x), kAoMipMaxDepth) : 0.0f;
}

// The level a sample `distance_px` pixels from its pixel reads: 0 below 2^bias pixels, one level up each time the
// distance doubles, at most `max_level` (the viewer's --ao-mip-levels; 0 none) and kAoDepthMipLevels.
int ao_mip_level(float distance_px, int bias, int max_level) {
    if (bias >= kAoMipBiasOff) return 0;
    return clamp(findMSB(int(distance_px)) - bias + 1, 0, clamp(max_level, 0, kAoDepthMipLevels));
}

// Level `level`'s size for a full size of `full_size` (level 0 is the full size): every full-size pixel has a texel,
// so the last row or column of texels may cover pixels past the image.
ivec2 ao_mip_size(int level, ivec2 full_size) {
    return ivec2((full_size.x - 1) >> level, (full_size.y - 1) >> level) + 1;
}

// Where level `level` (1 and up) starts in the mips' image: after the levels above it.
int ao_mip_offset(int level, ivec2 full_size) {
    int x = 0;
    for (int l = 1; l < level; ++l) x += ao_mip_size(l, full_size).x;
    return x;
}

// The mips' image: every level side by side, as tall as level 1.
ivec2 ao_mip_image_size(ivec2 full_size) {
    return ivec2(ao_mip_offset(kAoDepthMipLevels + 1, full_size), ao_mip_size(1, full_size).y);
}

// The texel of level `level` that covers full-size pixel `pixel`.
ivec2 ao_mip_texel(ivec2 pixel, int level) {
    return ivec2(pixel.x >> level, pixel.y >> level);
}

// The full-size pixel whose depth texel `texel` of level `level` holds: McGuire's rotated grid, each level's texel
// taking one of the four below it, (2x + ((y & 1) ^ 1), 2y + ((x & 1) ^ 1)), down to the full size; kept in the
// image where a level's last texels run past it.
ivec2 ao_mip_source_pixel(ivec2 texel, int level, ivec2 full_size) {
    ivec2 p = texel;
    for (int l = 0; l < level; ++l) p = ivec2(2 * p.x + ((p.y & 1) ^ 1), 2 * p.y + ((p.x & 1) ^ 1));
    return min(p, full_size - 1);
}

#endif
