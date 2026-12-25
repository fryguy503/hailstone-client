// render/ground_levels.h: the level of the smoothed ground a block is drawn at.
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <glm/gtc/matrix_transform.hpp>

#include "render/ground_levels.h"

using namespace hailstone::render;

namespace {

constexpr float kPixels = 3116.0f; // a unit at distance 1 in the live view, 3840 x 2053
const GroundCell kCell{{{0, 0, 0}, {128, 128, 10}}, {0.2f, 0.94f}, 0.0f};

// The level from `distance` units beside the block.
std::uint8_t level_at(float distance, std::uint8_t last, float limit = kGroundPixelError,
                      const GroundCell& cell = kCell) {
    return ground_level(cell, {128.0f + distance, 64.0f, 5.0f}, kPixels, limit, last);
}

} // namespace

TEST_CASE("ground levels: pixels per unit is the projection's vertical scale, however the camera is turned") {
    const float fov = glm::radians(40.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(10, 20, 30), glm::vec3(-5, 3, 8), glm::vec3(0, 0, 1));
    const glm::mat4 view_proj = glm::perspective(fov, 16.0f / 9.0f, 1.0f, 1000.0f) * view;
    CHECK(pixels_per_unit(view_proj, 2000.0f) == doctest::Approx(1000.0f / std::tan(fov * 0.5f)));
}

TEST_CASE("ground levels: a level shows from where its error covers less than the limit") {
    // Coarser holds from 623 and 2929 units, at 0.9 of the limit from 693 and 3255.
    CHECK(level_at(690, 0) == 0);
    CHECK(level_at(695, 0) == 1);
    CHECK(level_at(3250, 1) == 1);
    CHECK(level_at(3260, 1) == 2);
    // The level drawn before stays down to the limit itself.
    CHECK(level_at(625, 1) == 1);
    CHECK(level_at(620, 1) == 0);
    CHECK(level_at(2935, 2) == 2);
    CHECK(level_at(2925, 2) == 1);
}

TEST_CASE("ground levels: a larger limit goes coarser nearer, none at all draws level 0") {
    CHECK(level_at(400, 0, 2.0f) == 1);
    CHECK(level_at(1700, 0, 2.0f) == 2);
    CHECK(level_at(100000, 0, 0.0f) == 0);
}

TEST_CASE("ground levels: a block stays at level 0 inside its least distance and with the eye in its box") {
    GroundCell near = kCell;
    near.min_coarse = 800.0f;
    CHECK(level_at(799, 2, kGroundPixelError, near) == 0);
    CHECK(level_at(801, 0, kGroundPixelError, near) == 1);
    // Detail layers fade by the distance over the ground: height alone does not let the block go coarser.
    CHECK(ground_level(near, {64, 64, 900}, kPixels, kGroundPixelError, 0) == 0);
    CHECK(ground_level(kCell, {64, 64, 900}, kPixels, kGroundPixelError, 0) == 1);
    const GroundCell flat{kCell.box, {0.0f, 0.0f}, 0.0f};
    CHECK(ground_level(flat, {64, 64, 5}, kPixels, kGroundPixelError, 0) == 0);
    CHECK(level_at(1, 0, kGroundPixelError, flat) == 2);
}

TEST_CASE("ground levels: what is not a number draws level 0") {
    constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
    CHECK(ground_level(kCell, {kNan, 64, 5}, kPixels, 1.0f, 0) == 0);
    CHECK(ground_level(kCell, {5000, 64, 5}, kNan, 1.0f, 0) == 0);
    CHECK(ground_level(kCell, {5000, 64, 5}, kPixels, kNan, 0) == 0);
    CHECK(ground_level(kCell, {5000, 64, 5}, 0.0f, 1.0f, 0) == 0);
    const GroundCell broken{kCell.box, {kNan, kNan}, 0.0f};
    CHECK(level_at(5000, 0, 1.0f, broken) == 0);
}

TEST_CASE("ground levels: each block of a frame is chosen from the level it was drawn at before") {
    // A view whose picture gives kPixels a unit at distance 1 (pixels_per_unit): row 1's scale on 2 x 1558 rows.
    glm::mat4 view_proj(1.0f);
    constexpr float kHeight = 2.0f * 1558.0f;
    REQUIRE(pixels_per_unit(view_proj, kHeight) == doctest::Approx(1558.0f));
    view_proj[1][1] = 2.0f;
    REQUIRE(pixels_per_unit(view_proj, kHeight) == doctest::Approx(kPixels));
    const std::array cells{kCell, kCell};
    // Both 660 units away: under 0.9 of the limit for level 1, over the limit itself.
    std::array<std::uint8_t, 2> levels{0, 1};
    const glm::vec3 eye{128.0f + 660.0f, 64.0f, 5.0f};
    CHECK(choose_ground_levels(cells, eye, view_proj, kHeight, kGroundPixelError, levels) == 0);
    CHECK(levels[0] == 0); // not yet coarser
    CHECK(levels[1] == 1); // stays where it was
    // Far off both go to level 2; with no picture both to level 0.
    CHECK(choose_ground_levels(cells, {128.0f + 5000.0f, 64.0f, 5.0f}, view_proj, kHeight, kGroundPixelError,
                               levels) == 2);
    CHECK(levels == std::array<std::uint8_t, 2>{2, 2});
    choose_ground_levels(cells, eye, view_proj, 0.0f, kGroundPixelError, levels);
    CHECK(levels == std::array<std::uint8_t, 2>{0, 0});
    // Fewer levels than blocks (or the other way round): only those both have are chosen.
    std::array<std::uint8_t, 1> one{0};
    choose_ground_levels(cells, {128.0f + 5000.0f, 64.0f, 5.0f}, view_proj, kHeight, kGroundPixelError, one);
    CHECK(one[0] == 2);
}
