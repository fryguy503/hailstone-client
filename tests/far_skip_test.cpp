// The calm distance's history pass skips the pixels too near for it (render/far_skip.h): the depth its depth test
// compares against, in reverse Z.

#include <glm/common.hpp>
#include <glm/glm.hpp>

#include <doctest/doctest.h>

#include "render/far_skip.h"

using namespace hailstone::render;

namespace {

constexpr float kTolerance = 1e-4f;
constexpr float kNear = 1.0f;
constexpr float kFar = 1000.0f;
constexpr float kOtherNear = 60.0f;
constexpr float kCorner = 0.45f;
// kFarStart * kFarSkipMargin at the screen's corner (corner 1) and at kCorner.
constexpr float kCornerViewDepth = 118.8f;
constexpr float kSecondViewDepth = 53.46f;
// Beside kCornerViewDepth: just too near the history, and far enough for it.
constexpr float kTooNear = 118.7f;
constexpr float kFarEnough = 118.9f;

glm::vec2 depth_terms(float near_plane, float far_plane) {
    return {near_plane / (far_plane - near_plane), far_plane * near_plane / (far_plane - near_plane)};
}

// The reverse-Z depth of a point at view depth `z` (view depth = y / (d + x)).
float depth_at(float z, glm::vec2 terms) { return terms.y / z - terms.x; }

// The view depth a reverse-Z depth `d` stands for.
float view_depth_of(float d, glm::vec2 terms) { return terms.y / (d + terms.x); }

// The history pass's depth test is GREATER_OR_EQUAL: the fragment's depth is `threshold` and the stored depth is
// depth_at(z).
bool passes(float threshold, float z, glm::vec2 terms) { return threshold >= depth_at(z, terms); }

} // namespace

TEST_CASE("far skip: the depth test's depth lies just before the calm distance's first mark") {
    const glm::vec2 terms = depth_terms(kNear, kFar);
    CHECK(terms.x == doctest::Approx(1.0f / 999.0f));
    CHECK(terms.y == doctest::Approx(1000.0f / 999.0f));

    const float at_corner = far_skip_depth(1.0f, terms);
    CHECK(view_depth_of(at_corner, terms) == doctest::Approx(kCornerViewDepth).epsilon(kTolerance));
    CHECK(at_corner == doctest::Approx(0.0074250f).epsilon(kTolerance));

    const float at_other_corner = far_skip_depth(kCorner, terms);
    CHECK(view_depth_of(at_other_corner, terms) == doctest::Approx(kSecondViewDepth).epsilon(kTolerance));
}

TEST_CASE("far skip: the depth is clamped to 0..1") {
    const glm::vec2 terms = depth_terms(kOtherNear, kFar);
    CHECK(far_skip_depth(kCorner, terms) == 1.0f);
    const glm::vec2 short_far = depth_terms(kNear, 100.0f);
    CHECK(far_skip_depth(1.0f, short_far) == 0.0f);
}

TEST_CASE("far skip: the sampler's place of a tap is rounded to 1/256 texel") {
    const glm::vec2 size(1024.0f, 512.0f);
    const auto place = [&](float x, float y) { return far_skip_place(glm::vec2(x, y) / size, size); };
    const glm::vec2 first = place(100.75f, 50.5f);
    CHECK(first.x == doctest::Approx(100.25f).epsilon(1e-5f));
    CHECK(first.y == doctest::Approx(50.0f).epsilon(1e-5f));
    CHECK(place(100.501f, 50.5f).x == doctest::Approx(100.0f).epsilon(1e-5f));
    CHECK(place(100.503f, 50.5f).x == doctest::Approx(100.00390625f).epsilon(1e-5f));
    CHECK(place(0.2f, 50.5f).x == doctest::Approx(-0.30078125f).epsilon(1e-5f));
}

TEST_CASE("far skip: a point just before the depth is rejected, one past it passes") {
    const glm::vec2 terms = depth_terms(kNear, kFar);
    const float threshold = far_skip_depth(1.0f, terms);
    CHECK_FALSE(passes(threshold, kTooNear, terms));
    CHECK(passes(threshold, kFarEnough, terms));
    CHECK(passes(threshold, kCornerViewDepth, terms));
}
