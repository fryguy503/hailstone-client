// The maths the volumetric clouds' march and sky mask run on (shaders/clouds.comp, shaders/cloud_mask.comp): the clouds
// are marched only in the tiles of their image where the zone's depth pre-pass left sky, or less often outside the
// tiles where the last frame's depth did. Also compiled by the CPU regression tests with GLM (tests/clouds_test.cpp).
#ifndef HAILSTONE_CLOUD_MASK_GLSL
#define HAILSTONE_CLOUD_MASK_GLSL

// The cloud texels on each side of a mask tile: the local size of cloud_mask.comp.
const int kCloudTileSide = 8;
// A tile's bits: sky shows there, and its texels hold clouds, marched or carried over. A tile without the second was
// left as it was: nothing may be read from it.
const int kCloudTileSky = 1;
const int kCloudTileKept = 2;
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

// The texels a workgroup of clouds.comp covers: two mask tiles side by side (rhi::kCloudGroupWidth, kCloudGroupHeight).
const int kCloudGroupWidth = 16;
const int kCloudGroupHeight = 8;
// The texel of invocation `i` of workgroup `group`; `slot` the texel of a 2x2 block marched this frame
// (render::cloud_update_slot). A GPU runs 32 or 64 invocations in step, each waiting for the slowest: the 32 texels of
// a group that are marched come first, so that they wait for each other and not three in four for the fourth.
ivec2 cloud_group_texel(ivec2 group, int i, int slot) {
    int block = i & 31, at = (slot + (i >> 5)) & 3;
    return group * ivec2(kCloudGroupWidth, kCloudGroupHeight) + ivec2(block & 7, block >> 3) * 2 + ivec2(at & 1, at >> 1);
}
// Whether the workgroup of a texel behind the world has its turn in frame `frame`: one in four has, for the four frames
// that march each of its blocks once.
bool cloud_hidden_turn(ivec2 texel, int frame) {
    return (((frame >> 2) + texel.x / kCloudGroupWidth + texel.y / kCloudGroupHeight) & 3) == 0;
}

#endif
