// The maths the volumetric clouds' sky mask runs on (shaders/cloud_mask.comp, shaders/clouds.comp): the clouds are
// marched only in the tiles of their image where the zone's depth pre-pass left sky. Also compiled by the CPU
// regression tests with GLM (tests/clouds_test.cpp).
#ifndef HAILSTONE_CLOUD_MASK_GLSL
#define HAILSTONE_CLOUD_MASK_GLSL

// The cloud texels on each side of a mask tile: the local size of clouds.comp and cloud_mask.comp.
const int kCloudTileSide = 8;
// Half a step of a sampler's 8-bit bilinear weight: a texel weighing less than this is not read.
const float kCloudBilinearStep = 1.0f / 512.0f;

// The tiles over a cloud image of `clouds` texels, the last ones possibly cut by the edge.
ivec2 cloud_tiles(ivec2 clouds) { return (clouds + kCloudTileSide - 1) / kCloudTileSide; }

// The scene pixels under cloud texel `texel`: x, y the first, z, w one past the last. The cloud image lies bottom-up
// against the scene, whose viewport flips y.
ivec4 cloud_texel_pixels(ivec2 texel, ivec2 clouds, ivec2 scene) {
    int up = clouds.y - 1 - texel.y;
    return ivec4(texel.x * scene.x / clouds.x, up * scene.y / clouds.y,
                 ((texel.x + 1) * scene.x + clouds.x - 1) / clouds.x, ((up + 1) * scene.y + clouds.y - 1) / clouds.y);
}

// The tiles of the texels a bilinear read of the cloud image at `uv` weighs: x, y the first, z, w the last (the same
// inside a tile).
ivec4 cloud_history_tiles(vec2 uv, ivec2 clouds) {
    vec2 at = uv * vec2(clouds) - 0.5f;
    ivec2 lo = clamp(ivec2(floor(at + kCloudBilinearStep)), ivec2(0), clouds - 1) / kCloudTileSide;
    ivec2 hi = clamp(ivec2(ceil(at - kCloudBilinearStep)), ivec2(0), clouds - 1) / kCloudTileSide;
    return ivec4(lo.x, lo.y, hi.x, hi.y);
}

#endif
