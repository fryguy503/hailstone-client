#include <doctest/doctest.h>

#include <cmath>
#include <set>
#include <utility>

#include "render/clouds.h"
#include "render/rhi.h"

#include <glm/common.hpp>
#include <glm/vec4.hpp>

// The sky mask's layout (shaders/cloud_mask.glsl), compiled as C++ with GLM.
namespace cloud_mask_test {
using glm::ceil;
using glm::clamp;
using glm::floor;
using glm::ivec2;
using glm::ivec4;
using glm::vec2;
#include "../shaders/cloud_mask.glsl"
} // namespace cloud_mask_test

using namespace hailstone::render;

TEST_CASE("Volumetric clouds: the cover by sky and storm") {
    const CloudCover normal = cloud_cover(1, 0.0f);
    const CloudCover desert = cloud_cover(2, 0.0f);
    const CloudCover cottony = cloud_cover(4, 0.0f);
    // A few clouds over the desert, more over the normal sky, most over the cottony one; none overcast.
    CHECK(desert.coverage < normal.coverage);
    CHECK(normal.coverage < cottony.coverage);
    CHECK(cottony.coverage < 1.0f);
    CHECK(normal.darkness == 0.0f);
    // Any other sky index is taken as the normal one.
    CHECK(cloud_cover(7, 0.0f).coverage == normal.coverage);

    // A full storm closes every sky over, thicker, flatter and dark at its base, whatever it was before.
    for (int sky : {1, 2, 4}) {
        const CloudCover storm = cloud_cover(sky, 1.0f);
        CHECK(storm.coverage == doctest::Approx(1.0f));
        CHECK(storm.density > cloud_cover(sky, 0.0f).density);
        CHECK(storm.type < cloud_cover(sky, 0.0f).type);
        CHECK(storm.darkness > 0.5f);
    }
    // In between it eases, and out of range it is held to 0..1.
    const CloudCover half = cloud_cover(1, 0.5f);
    CHECK(half.coverage > normal.coverage);
    CHECK(half.coverage < 1.0f);
    CHECK(cloud_cover(1, 3.0f).coverage == doctest::Approx(1.0f));
    CHECK(cloud_cover(1, -1.0f).coverage == normal.coverage);
}

TEST_CASE("Volumetric clouds: half the scene's size, rounded up") {
    CHECK(cloud_extent(1920, 1080) == glm::uvec2(960, 540));
    CHECK(cloud_extent(1281, 721) == glm::uvec2(641, 361));
    CHECK(cloud_extent(1, 1) == glm::uvec2(1, 1));
    CHECK(cloud_extent(0, 0) == glm::uvec2(1, 1));
    // No more texels than a 4K screen's where that is asked for, in the scene's shape.
    CHECK(cloud_extent(5120, 2764) == glm::uvec2(2560, 1382));
    CHECK(cloud_extent(3840, 2160, kCloudTexels4K) == glm::uvec2(1920, 1080));
    CHECK(cloud_extent(1281, 721, kCloudTexels4K) == glm::uvec2(641, 361));
    for (const glm::uvec2 scene : {glm::uvec2(5120, 2764), glm::uvec2(3841, 2160), glm::uvec2(2764, 5120), glm::uvec2(7680, 4320)}) {
        const glm::uvec2 most = cloud_extent(scene.x, scene.y, kCloudTexels4K);
        CHECK(most.x * most.y <= kCloudTexels4K);
        CHECK(most.x * most.y > kCloudTexels4K * 99 / 100);
        CHECK(static_cast<float>(most.x) / static_cast<float>(most.y) ==
              doctest::Approx(static_cast<float>(scene.x) / static_cast<float>(scene.y)).epsilon(0.002));
    }
    CHECK(cloud_extent(5120, 2, 1) == glm::uvec2(50, 1)); // a side is never nothing
}

TEST_CASE("Volumetric clouds: every pixel of a 2x2 block is marched once in four frames") {
    std::set<std::uint32_t> seen;
    for (std::uint64_t f = 0; f < 4; ++f) seen.insert(cloud_update_slot(f));
    CHECK(seen == std::set<std::uint32_t>{0, 1, 2, 3});
    for (std::uint64_t f = 0; f < 64; ++f) CHECK(cloud_update_slot(f) == cloud_update_slot(f + 4));
    // The Bayer order: the first two diagonal to each other.
    CHECK(cloud_update_slot(0) == 0);
    CHECK(cloud_update_slot(1) == 3);
}

TEST_CASE("Volumetric clouds: a workgroup covers its texels once, the marched ones first") {
    using namespace cloud_mask_test;
    CHECK(static_cast<std::uint32_t>(kCloudGroupWidth) == rhi::kCloudGroupWidth);
    CHECK(static_cast<std::uint32_t>(kCloudGroupHeight) == rhi::kCloudGroupHeight);
    for (int slot = 0; slot < 4; ++slot) {
        std::set<std::pair<int, int>> texels;
        for (int i = 0; i < 128; ++i) {
            const ivec2 at = cloud_group_texel(ivec2(3, 5), i, slot);
            CHECK(at / ivec2(kCloudGroupWidth, kCloudGroupHeight) == ivec2(3, 5));
            texels.emplace(at.x, at.y);
            CHECK(((at.x & 1) + 2 * (at.y & 1) == slot) == (i < 32)); // clouds.comp's `fresh`
        }
        CHECK(texels.size() == 128);
    }
}

TEST_CASE("Volumetric clouds: a texel behind the world is marched once in sixteen frames") {
    using namespace cloud_mask_test;
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            int marched = 0;
            for (int frame = 16; frame < 32; ++frame)
                if (cloud_hidden_turn(ivec2(x, y), frame) &&
                    cloud_update_slot(static_cast<std::uint64_t>(frame)) == static_cast<std::uint32_t>((x & 1) + 2 * (y & 1)))
                    ++marched;
            CHECK(marched == 1);
        }
    // A quarter of the workgroups at a time, so no frame has more of them than another.
    for (int frame = 0; frame < 64; ++frame) {
        int groups = 0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) groups += cloud_hidden_turn(ivec2(x * 16, y * 8), frame) ? 1 : 0;
        CHECK(groups == 4);
    }
}

TEST_CASE("Volumetric clouds: the history is kept while the sky moves slowly") {
    CloudHistoryKey last{glm::normalize(glm::vec3(0.3f, -0.5f, 0.8f)), 0.2f, glm::vec2(10.0f, -4.0f)};
    CloudHistoryKey now = last;
    CHECK_FALSE(cloud_history_stale(last, now));
    // A frame's worth of wind and storm.
    now.wind += cloud_wind_step(1.0f / 60.0f, now.storm);
    now.storm += 0.001f;
    CHECK_FALSE(cloud_history_stale(last, now));
    // The clock jumping (the sun turned by a tenth of a radian), the storm jumping, the wind wrapping round.
    CloudHistoryKey jump = last;
    jump.to_light = glm::normalize(glm::vec3(0.3f, -0.5f, 0.8f) + glm::vec3(0.0f, 0.1f, 0.0f));
    CHECK(cloud_history_stale(last, jump));
    jump = last;
    jump.storm = 0.5f;
    CHECK(cloud_history_stale(last, jump));
    jump = last;
    jump.wind = glm::vec2(600.0f, 0.0f);
    CHECK(cloud_history_stale(last, jump));
    // A broken light direction is a jump, not kept history.
    jump = last;
    jump.to_light = glm::vec3(std::nanf(""));
    CHECK(cloud_history_stale(last, jump));
}

TEST_CASE("Volumetric clouds: the wind drifts east, faster in a storm, and never jumps") {
    const glm::vec2 fair = cloud_wind_step(1.0f, 0.0f);
    CHECK(fair.y < 0.0f); // east is -Y
    CHECK(glm::length(fair) == doctest::Approx(kCloudWindSpeed));
    CHECK(glm::length(cloud_wind_step(1.0f, 1.0f)) == doctest::Approx(2.0f * kCloudWindSpeed));
    // A long stall moves it no more than a second's worth; a clock going back, or none, not at all.
    CHECK(glm::length(cloud_wind_step(30.0f, 0.0f)) == doctest::Approx(kCloudWindSpeed));
    CHECK(cloud_wind_step(-1.0f, 0.0f) == glm::vec2(0.0f));
    CHECK(cloud_wind_step(std::nanf(""), 0.0f) == glm::vec2(0.0f));
}

TEST_CASE("Volumetric clouds: marched after the depth pre-pass only where it can tell where sky shows") {
    CHECK(cloud_mask_usable(true, 1, false));
    CHECK_FALSE(cloud_mask_usable(false, 1, false)); // no pre-pass
    CHECK_FALSE(cloud_mask_usable(true, 4, false));  // MSAA
    CHECK_FALSE(cloud_mask_usable(true, 1, true));   // the clouds' ground shadow is wanted first
}

TEST_CASE("Volumetric clouds: the sky mask's tiles and the pixels under them") {
    using namespace cloud_mask_test;
    CHECK(cloud_tiles(ivec2(1920, 1027)) == ivec2(240, 129));
    CHECK(cloud_tiles(ivec2(1, 1)) == ivec2(1, 1));
    // The image lies bottom-up against the scene: its first row is under the scene's last.
    CHECK(cloud_texel_pixels(ivec2(0, 0), ivec2(960, 540), ivec2(1920, 1080)) == ivec4(0, 1078, 2, 1080));
    CHECK(cloud_texel_pixels(ivec2(959, 539), ivec2(960, 540), ivec2(1920, 1080)) == ivec4(1918, 0, 1920, 2));
    // An odd height: every scene row is under some texel, and no texel reaches past the scene.
    const ivec2 scene(5, 2053), clouds(3, 1027);
    int reached = scene.y; // the rows from here down are covered
    for (int y = 0; y < clouds.y; ++y) {
        const ivec4 px = cloud_texel_pixels(ivec2(0, y), clouds, scene);
        CHECK(px.w >= reached);
        CHECK(px.y >= 0);
        CHECK(px.w <= scene.y);
        reached = px.y;
    }
    CHECK(reached == 0);
}

TEST_CASE("Volumetric clouds: the tiles a history read weighs") {
    using namespace cloud_mask_test;
    const ivec2 clouds(32, 32);
    // At a texel's centre, inside a tile: one tile.
    CHECK(cloud_history_tiles(vec2(3.5f / 32.0f), clouds) == ivec4(0, 0, 0, 0));
    // At the centre of a tile's last texel the next tile weighs nothing.
    CHECK(cloud_history_tiles(vec2(7.5f / 32.0f, 3.5f / 32.0f), clouds) == ivec4(0, 0, 0, 0));
    // Between two tiles on one axis, and at a corner of four.
    CHECK(cloud_history_tiles(vec2(8.0f / 32.0f, 3.5f / 32.0f), clouds) == ivec4(0, 0, 1, 0));
    CHECK(cloud_history_tiles(vec2(8.0f / 32.0f), clouds) == ivec4(0, 0, 1, 1));
    // Clamped at the image's border.
    CHECK(cloud_history_tiles(vec2(0.0f), clouds) == ivec4(0, 0, 0, 0));
    CHECK(cloud_history_tiles(vec2(1.0f), clouds) == ivec4(3, 3, 3, 3));
}


TEST_CASE("Volumetric clouds: the mask is left out where nearly all sky is open, with a hysteresis") {
    CloudMaskChoice choice;
    CHECK(choice.take()); // masked until a count says otherwise
    choice.counted(0.11f);
    CHECK(choice.take());
    choice.counted((kCloudMaskOnShare + kCloudMaskOffShare) / 2.0f); // between the two: as it was
    CHECK(choice.take());
    choice.counted(0.6f);
    // Off: only every kCloudMaskProbeFrames-th frame is masked, to count again.
    for (int round = 0; round < 2; ++round) {
        for (std::uint32_t i = 1; i < kCloudMaskProbeFrames; ++i) CHECK_FALSE(choice.take());
        CHECK(choice.take());
    }
    choice.counted((kCloudMaskOnShare + kCloudMaskOffShare) / 2.0f);
    CHECK_FALSE(choice.take());
    choice.counted(0.3f);
    CHECK(choice.take());
    CHECK(choice.take());
}
