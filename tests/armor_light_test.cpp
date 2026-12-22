// Armor Minimum Brightness and Dye Boost (docs/graphics.md "Armor minimum brightness and dye boost"): the push
// block's part flags the shaders read, the minimum brightness's gain, and the dye boost on armour tints.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>

#include "assets/model.h"
#include "render/actor_surface.h"

using namespace hailstone::render;

namespace {

std::string read_shader(const char* name) {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/") + name, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::uint32_t luma(std::uint32_t argb) {
    const auto r = static_cast<float>((argb >> 16) & 0xffu), g = static_cast<float>((argb >> 8) & 0xffu),
               b = static_cast<float>(argb & 0xffu);
    return static_cast<std::uint32_t>(0.2126f * r + 0.7152f * g + 0.0722f * b + 0.5f);
}

} // namespace

TEST_CASE("armor light: the part flags carry the fog and the armour in separate bits") {
    CHECK(actor_part_flags(false, false) == 0.0f);
    CHECK(actor_part_flags(true, false) == 1.0f);
    CHECK(actor_part_flags(false, true) == 2.0f);
    CHECK(actor_part_flags(true, true) == 3.0f);
    // The shaders read them as bits: the fog range by bit 0 (no longer "w != 0", which an armour piece drawn
    // without fog would have passed), the armour by bit 1.
    CHECK(read_shader("actor_view.glsl").find("(uint(pc.material.w) & 1u) != 0u") != std::string::npos);
    CHECK(read_shader("actor.frag").find("(uint(pc.material.w) & 2u) != 0u") != std::string::npos);
}

TEST_CASE("armor light: which Luclin body pieces are armour") {
    using hailstone::assets::luclin_armor_piece;
    // Variant 00: the clothing layer over the skin, never bare skin or the face.
    CHECK(luclin_armor_piece(false, true, false));
    CHECK_FALSE(luclin_armor_piece(false, false, false)); // bare skin: no layer to mark the armour
    CHECK_FALSE(luclin_armor_piece(true, true, false));   // the head's layers are the face's
    CHECK_FALSE(luclin_armor_piece(true, false, false));
    // An armour variant on: plate or Velious armour as one texture without a tint layer, a helm on the head.
    CHECK(luclin_armor_piece(false, false, true));
    CHECK(luclin_armor_piece(false, true, true));
    CHECK(luclin_armor_piece(true, false, true));
    CHECK(luclin_armor_piece(true, true, true));
}

TEST_CASE("armor light: attached IT models are armour, hair and facial attachments are not") {
    using hailstone::assets::armor_attachment;
    CHECK(armor_attachment("IT6000"));  // a Luclin body's breastplate
    CHECK(armor_attachment("IT7217"));  // a shoulder pad
    CHECK(armor_attachment("IT240"));   // a helm
    CHECK_FALSE(armor_attachment("IT"));
    CHECK_FALSE(armor_attachment("ITEM1"));
    CHECK_FALSE(armor_attachment("HIM_HAIR_01"));
    CHECK_FALSE(armor_attachment("DRM_FACIALATT_02"));
    CHECK_FALSE(armor_attachment("0"));
    CHECK_FALSE(armor_attachment(""));
}

TEST_CASE("armor light: the minimum brightness gain lifts dark armour just to the level") {
    // Grey armour shown at 0.05 with a level of 0.2 needs 4 times the light; shown at 0.3 it needs none.
    CHECK(armor_brightness_gain(glm::vec3(0.05f), 0.2f) == doctest::Approx(4.0f));
    CHECK(armor_brightness_gain(glm::vec3(0.3f), 0.2f) == doctest::Approx(1.0f));
    // A level of 0 (off) never changes the light, and a black piece is held to the most gain.
    CHECK(armor_brightness_gain(glm::vec3(0.01f), 0.0f) == doctest::Approx(1.0f));
    CHECK(armor_brightness_gain(glm::vec3(0.0f), 0.5f) == doctest::Approx(kArmorBrightnessMaxGain));
    // Luminance, not one channel: a dark red (0.1, 0, 0) is shown at 0.02126.
    CHECK(armor_brightness_gain(glm::vec3(0.1f, 0.0f, 0.0f), 0.2126f) == doctest::Approx(10.0f));
    // The shader's copy uses the same weights and the same most gain.
    const std::string frag = read_shader("actor.frag");
    CHECK(frag.find("dot(shown, vec3(0.2126, 0.7152, 0.0722)), 1e-4), 1.0, 32.0)") != std::string::npos);
    CHECK(kArmorBrightnessMaxGain == 32.0f);
}

TEST_CASE("armor light: a translucent clothing edge leaves the underlying skin at its original light") {
    // Classic lighting. Half coverage, 0.05 cloth raised to 0.2 over 0.5 skin. Scaling the mixed pixel by the
    // interpolated gain instead gives 0.6875, brighter than either surface.
    const float gain = armor_brightness_gain(glm::vec3(0.05f), 0.2f);
    const auto edge = [gain](float skin, float coverage) {
        return glm::mix(skin, 0.05f, coverage) + 0.05f * (coverage * (gain - 1.0f));
    };
    CHECK(edge(0.5f, 0.0f) == doctest::Approx(0.5f));
    CHECK(edge(0.5f, 0.5f) == doctest::Approx(0.35f));
    CHECK(edge(0.5f, 1.0f) == doctest::Approx(0.2f));

    // Modern mixes the textures in sRGB before converting to linear. With 0.1 clothing over
    // 0.5 skin, the extra light is half the linear difference between 0.2 and 0.1.
    const auto linear = [](float c) { return std::pow((c + 0.055f) / 1.055f, 2.4f); };
    const float modern_gain = armor_brightness_gain(glm::vec3(linear(0.1f)), linear(0.2f));
    const float shaded = linear(glm::mix(0.5f, 0.1f, 0.5f)) + linear(0.1f) * (0.5f * (modern_gain - 1.0f));
    CHECK(shaded == doctest::Approx(0.08477993f));

    const auto frag = read_shader("actor.frag");
    CHECK(frag.find("armor_extra = to_linear(armor_color) * light * (armor_share * (gain - 1.0))") != std::string::npos);
    CHECK(frag.find("shaded = to_linear(base) * light + armor_extra") != std::string::npos);
    CHECK(frag.find("surface_lava_color(to_linear(base) * (light + bump * lighting.light.rgb) + armor_extra,") !=
          std::string::npos);
    CHECK(frag.find("color += armor_color * light * v_light * (armor_share * (gain - 1.0))") != std::string::npos);
}

TEST_CASE("dye boost: off, untinted and already bright tints are left as they are") {
    CHECK(boosted_dye(0xff321919u, 0) == 0xff321919u);
    CHECK(boosted_dye(0x00321919u, 100) == 0x00321919u); // no tint
    CHECK(boosted_dye(0xffc0a080u, 50) == 0xffc0a080u); // luminance over 64
    CHECK(boosted_dye(0xff000000u, 100) == 0xff000000u); // black: nothing to scale
}

TEST_CASE("dye boost: a dark dye rises to the target luminance, its hue kept") {
    // 50, 25, 25 (luminance ~30) at 50 %: up to 64, about 2.1 times.
    const std::uint32_t boosted = boosted_dye(0xff321919u, 50);
    CHECK((boosted >> 24) == 0xffu);
    const auto r = (boosted >> 16) & 0xffu, g = (boosted >> 8) & 0xffu, b = boosted & 0xffu;
    CHECK(r == 106u);
    CHECK(g == 53u);
    CHECK(b == 53u);
    CHECK(luma(boosted) == 64u);
}

TEST_CASE("dye boost: never more than four times, and no channel past 255") {
    // 10, 5, 5 at 100 % would want 128 / 6 = 21 times: four.
    const std::uint32_t four = boosted_dye(0xff0a0505u, 100);
    CHECK(((four >> 16) & 0xffu) == 40u);
    CHECK(((four >> 8) & 0xffu) == 20u);
    CHECK((four & 0xffu) == 20u);
    // A saturated red stops where red reaches 255.
    const std::uint32_t red = boosted_dye(0xffc00000u, 100);
    CHECK(((red >> 16) & 0xffu) == 255u);
    CHECK(((red >> 8) & 0xffu) == 0u);
    CHECK((red & 0xffu) == 0u);
}
