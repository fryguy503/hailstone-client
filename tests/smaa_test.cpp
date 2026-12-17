// SMAA's settings, when it runs, and the reference's textures (render/smaa.h).
#include <doctest/doctest.h>

#include <cstddef>

#include "render/smaa.h"

namespace reference {
#include "../third_party/smaa/AreaTex.h"
#include "../third_party/smaa/SearchTex.h"
} // namespace reference

using namespace hailstone::render;

namespace {
constexpr std::size_t kRgba = 4;
constexpr std::uint32_t kOneSample = 1;
constexpr std::uint32_t kFourSamples = 4;
} // namespace

TEST_CASE("SMAA: display.smaa's values") {
    CHECK(parse_smaa_preset("off") == SmaaPreset::Off);
    CHECK(parse_smaa_preset("low") == SmaaPreset::Low);
    CHECK(parse_smaa_preset("medium") == SmaaPreset::Medium);
    CHECK(parse_smaa_preset("high") == SmaaPreset::High);
    CHECK(parse_smaa_preset("ultra") == SmaaPreset::Ultra);
    CHECK(parse_smaa_preset("Ultra") == SmaaPreset::Ultra);
    CHECK(parse_smaa_preset("on") == kDefaultSmaaPreset);
    CHECK(kDefaultSmaaPreset == SmaaPreset::High);
    CHECK_FALSE(parse_smaa_preset(""));
    CHECK_FALSE(parse_smaa_preset("4x"));
    for (SmaaPreset p : {SmaaPreset::Off, SmaaPreset::Low, SmaaPreset::Medium, SmaaPreset::High, SmaaPreset::Ultra})
        CHECK(parse_smaa_preset(smaa_preset_name(p)) == p);
}

TEST_CASE("SMAA: only on one sample and without a temporal upscaler") {
    CHECK(smaa_running(SmaaPreset::High, kOneSample, Upscaler::Fsr1) == SmaaPreset::High);
    CHECK(smaa_running(SmaaPreset::Low, kOneSample, Upscaler::Fsr1) == SmaaPreset::Low);
    CHECK(smaa_running(SmaaPreset::Off, kOneSample, Upscaler::Fsr1) == SmaaPreset::Off);
    // MSAA already smooths the edges.
    CHECK(smaa_running(SmaaPreset::High, kFourSamples, Upscaler::Fsr1) == SmaaPreset::Off);
    // So do the temporal upscalers, an upscaler provider among them.
    CHECK(smaa_running(SmaaPreset::High, kOneSample, Upscaler::Taa) == SmaaPreset::Off);
    CHECK(smaa_running(SmaaPreset::High, kOneSample, Upscaler::Fsr3) == SmaaPreset::Off);
    CHECK(smaa_running(SmaaPreset::Ultra, kOneSample, Upscaler::External) == SmaaPreset::Off);
}

TEST_CASE("SMAA: the vendored textures have the reference's sizes") {
    // Area: 160 x 560 texels of two bytes (R8G8); search: 64 x 16 of one (R8), as SMAA.hlsl's
    // SMAA_AREATEX_PIXEL_SIZE and SMAA_SEARCHTEX_PACKED_SIZE expect.
    CHECK(AREATEX_WIDTH == 160);
    CHECK(AREATEX_HEIGHT == 560);
    CHECK(sizeof(reference::areaTexBytes) == std::size_t{160} * 560 * 2);
    CHECK(SEARCHTEX_WIDTH == 64);
    CHECK(SEARCHTEX_HEIGHT == 16);
    CHECK(sizeof(reference::searchTexBytes) == std::size_t{64} * 16);
}

TEST_CASE("SMAA: the textures as RGBA8 keep the reference's bytes") {
    const hailstone::assets::Image area = smaa_area_image();
    REQUIRE(area.mips.size() == 1);
    CHECK(area.width == kSmaaAreaWidth);
    CHECK(area.height == kSmaaAreaHeight);
    REQUIRE(area.mips[0].size() == std::size_t{kSmaaAreaWidth} * kSmaaAreaHeight * kRgba);
    std::size_t area_mismatches = 0;
    for (std::size_t i = 0; i < std::size_t{kSmaaAreaWidth} * kSmaaAreaHeight; ++i) {
        const auto* texel = &area.mips[0][i * kRgba];
        if (texel[0] != std::byte{reference::areaTexBytes[i * 2]} ||
            texel[1] != std::byte{reference::areaTexBytes[i * 2 + 1]} || texel[2] != std::byte{0} ||
            texel[3] != std::byte{0})
            ++area_mismatches;
    }
    CHECK(area_mismatches == 0);

    const hailstone::assets::Image search = smaa_search_image();
    REQUIRE(search.mips.size() == 1);
    CHECK(search.width == kSmaaSearchWidth);
    CHECK(search.height == kSmaaSearchHeight);
    REQUIRE(search.mips[0].size() == std::size_t{kSmaaSearchWidth} * kSmaaSearchHeight * kRgba);
    std::size_t search_mismatches = 0;
    for (std::size_t i = 0; i < std::size_t{kSmaaSearchWidth} * kSmaaSearchHeight; ++i) {
        const auto* texel = &search.mips[0][i * kRgba];
        if (texel[0] != std::byte{reference::searchTexBytes[i]} || texel[1] != std::byte{0} ||
            texel[2] != std::byte{0} || texel[3] != std::byte{0})
            ++search_mismatches;
    }
    CHECK(search_mismatches == 0);
}
