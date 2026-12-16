// The AO image's texel (shaders/ao.frag; render/vk_context.h kAoFormat, R32_UINT): the AO term and the scene's
// depth under it in one 32-bit word, so the 4 x 4 filter (shaders/ao_blur.glsl) reads each texel once from one
// image. Also compiled by the CPU regression tests with GLM's float operations (tests/ao_pack_test.cpp).
//
// The low 8 bits hold the term as the R8_UNORM target held it, round(255 x term). The upper 24 bits hold the depth
// value (reverse Z, 0 where there is no surface) as a float without its sign bit (always clear) and without its 7
// lowest mantissa bits, rounded: the exponent and 16 mantissa bits, so the value is kept to within 2^-17 of itself at
// every depth. The view depth the filter rebuilds is terms.y / (d + terms.x) with terms.x >= 0 (ao_view_depth), so it
// is kept to within that share too, 0.00076 % of the depth. The filter's weight falls off over
// 2 % of the depth (kAoEdgeDepthShare); the rounding of two depths moves its exponent by at most 0.00076 (2 x 2^-17
// / 0.02), a weight by under 0.08 %. A fixed-point depth of 24 bits would not do: its steps are even in the depth
// value, so a view depth of 3000 (near plane 1) would be kept to only 0.009 % of itself, and the weights moved by up
// to 1 %.
#ifndef HAILSTONE_AO_PACK_GLSL
#define HAILSTONE_AO_PACK_GLSL

const uint kAoTermBits = 8u;
const uint kAoTermMask = 0xFFu;
const float kAoTermScale = 255.0f;
// The depth's float bits below the 24 kept: rounded off, half of their range added first.
const uint kAoDepthDroppedBits = 7u;
const uint kAoDepthRounding = 64u;
// The smallest normal float's code (0x00800000 >> 7): a surface packs to at least this, so that it unpacks to a
// normal float above 0 even where the GPU flushes denormals to zero. No surface is code 0.
const uint kAoDepthMinSurface = 65536u;
// The filter's falloff: a texel 2 % of the centre's view depth nearer or farther weighs 1 / e.
const float kAoEdgeDepthShare = 0.02f;

// `terms`: view depth = terms.y / (d + terms.x) (reverse Z, FlyCamera::projection).
float ao_view_depth(float d, vec2 terms) { return terms.y / (d + terms.x); }

uint ao_pack(float term, float depth) {
    uint t = uint(floor(clamp(term, 0.0f, 1.0f) * kAoTermScale + 0.5f));
    uint z = 0u;
    if (depth > 0.0f) {
        // A finite positive float's bits are below 0x7F800000: the sum cannot carry past bit 31.
        z = (floatBitsToUint(depth) + kAoDepthRounding) >> kAoDepthDroppedBits;
        if (z < kAoDepthMinSurface) z = kAoDepthMinSurface;
    }
    return (z << kAoTermBits) | t;
}

float ao_unpack_term(uint v) { return float(v & kAoTermMask) / kAoTermScale; }

bool ao_has_surface(uint v) { return (v >> kAoTermBits) != 0u; }

// The depth value (0 for no surface).
float ao_unpack_depth(uint v) { return uintBitsToFloat((v >> kAoTermBits) << kAoDepthDroppedBits); }

// How much a texel `sample_z` deep counts towards the filtered AO of a pixel `centre_z` deep (view depths).
float ao_depth_weight(float sample_z, float centre_z) {
    return exp(-abs(sample_z - centre_z) / (kAoEdgeDepthShare * centre_z));
}

// A packed texel's weight for a pixel `centre_z` deep: 0 without a surface (it is skipped).
float ao_texel_weight(uint v, float centre_z, vec2 terms) {
    if (!ao_has_surface(v)) return 0.0f;
    return ao_depth_weight(ao_view_depth(ao_unpack_depth(v), terms), centre_z);
}

#endif
