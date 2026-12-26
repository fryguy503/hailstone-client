// The AO's maths (shaders/ao_kernel.glsl), compiled as C++ with GLM: how dark it is, summed as ao.frag's spiral does
// over an open corner (a floor and a tall wall, seen at 45 degrees so both faces are in view), the picture's edge,
// the side a normal is taken from and the fade in the distance (render/ao_view.h).
#include <doctest/doctest.h>

#include <array>
#include <cmath>

#include <glm/common.hpp>
#include <glm/exponential.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec3.hpp>

#include "render/ao_view.h"

namespace ao_kernel_maths_test {
using glm::abs;
using glm::clamp;
using glm::cos;
using glm::dot;
using glm::inversesqrt;
using glm::max;
using glm::min;
using glm::sin;
using glm::smoothstep;
using glm::sqrt;
using glm::vec3;
#include "../shaders/ao_kernel.glsl"
} // namespace ao_kernel_maths_test

namespace {

using namespace ao_kernel_maths_test;
using hailstone::render::ao_fade_end;

constexpr float kRadius = 4.0f;
constexpr float kBias = 0.05f;
constexpr int kSamples = 12; // ao.frag's spiral
constexpr float kTurns = 7.0f;
constexpr int kPatternTurns = 16;
constexpr float kTau = 6.2831853f;
constexpr float kHalfRoot = 0.70710678f; // the sine of the camera's 45 degrees
constexpr float kTolerance = 0.08f;

// The point of the scene at screen offset (w across the corner, u along the wall) from the pixel, the wall `wall`
// units from it.
vec3 corner_point(float u, float w, float wall) {
    float across = 2.0f * kHalfRoot * w;
    if (across <= wall) return vec3(across, 0.0f, u);
    float depth = wall / kHalfRoot - w;
    return vec3(wall, kHalfRoot * (w - depth), u);
}

// The mean occlusion per sample of the floor's pixel, with the spiral turned by the pattern's turn `turn`.
float mean_occlusion(float wall, int turn) {
    float sum = 0.0f;
    for (int i = 0; i < kSamples; ++i) {
        float a = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSamples);
        float theta = (a * kTurns + static_cast<float>(turn) / static_cast<float>(kPatternTurns)) * kTau;
        vec3 offset = corner_point(std::sin(theta) * kRadius * a, std::cos(theta) * kRadius * a, wall);
        sum += ao_tone_sample(offset, vec3(0.0f, 1.0f, 0.0f), kRadius, kBias);
    }
    return sum / static_cast<float>(kSamples);
}

// The terms of the 16 turns averaged, as the post pass's filter does with finished terms.
template <typename Curve> float filtered(float wall, Curve curve) {
    float total = 0.0f;
    for (int turn = 0; turn < kPatternTurns; ++turn) total += curve(mean_occlusion(wall, turn));
    return total / static_cast<float>(kPatternTurns);
}

struct Corner {
    float wall; // units from the pixel to the wall
    float sky;  // the share of the sky the pixel sees, counting walls within the radius
};

constexpr std::array<Corner, 5> kCorner{{{0.1f, 0.52f}, {0.5f, 0.58f}, {1.0f, 0.66f}, {2.0f, 0.80f}, {3.0f, 0.93f}}};

} // namespace

TEST_CASE("AO tone: the spiral shades an open corner by the sky it hides, with the darkness") {
    for (const Corner& corner : kCorner) {
        CAPTURE(corner.wall);
        const float want = 1.0f - kAoDarkness * (1.0f - ao_tone_bounce(corner.sky));
        const float got = filtered(corner.wall, [](float mean) { return ao_tone_spiral(mean, kAoDarkness); });
        CHECK(std::abs(got - want) <= kTolerance);
    }
}

TEST_CASE("AO tone: a flat floor stays unshaded and more occlusion is never lighter") {
    CHECK(ao_tone_sample(vec3(1.0f, 0.0f, 0.0f), vec3(0.0f, 1.0f, 0.0f), kRadius, kBias) == 0.0f);
    CHECK(ao_tone_spiral(0.0f, kAoDarkness) == 1.0f);
    constexpr float kStep = 0.001f;
    float last = 1.0f;
    for (int i = 1; i <= 1000; ++i) {
        float visible = ao_tone_spiral(static_cast<float>(i) * kStep, kAoDarkness);
        CHECK(visible <= last);
        CHECK(last - visible <= 3.0f * kAoDarkness * kStep);
        last = visible;
    }
    CHECK(last >= 0.0f);
}

TEST_CASE("AO tone: the horizon AO's visibility falls with the occlusion, and the bounce lightens") {
    CHECK(ao_tone_horizon(1.0f, kAoDarkness) == 1.0f);
    CHECK(ao_tone_horizon(0.0f, kAoDarkness) == 0.0f);
    CHECK(ao_tone_horizon(0.5f, 1.0f) == doctest::Approx(0.594f).epsilon(0.002));
    float last = 1.0f;
    for (int i = 100; i >= 0; --i) {
        const float visible = ao_tone_horizon(static_cast<float>(i) * 0.01f, kAoDarkness);
        CHECK(visible <= last);
        last = visible;
    }
}

TEST_CASE("AO tone: a sample's weight falls from 1 at the pixel to 0 at the radius") {
    CHECK(ao_tone_weight(0.0f) == 1.0f);
    CHECK(ao_tone_weight(0.5f) == doctest::Approx(0.99609375f));
    CHECK(ao_tone_weight(1.0f) == 0.0f);
    CHECK(ao_tone_weight(1.5f) == 0.0f);
}

TEST_CASE("AO at the picture's edge: the samples seen stand in for the others, at most three times") {
    const float all = 2.4f;
    CHECK(ao_edge_fill(all, all) == doctest::Approx(1.0f));
    CHECK(ao_edge_fill(all * 0.5f, all) == doctest::Approx(2.0f));
    CHECK(ao_edge_fill(all / 3.0f, all) == doctest::Approx(3.0f));
    CHECK(ao_edge_fill(all * 0.1f, all) == doctest::Approx(3.0f));
    CHECK(ao_edge_fill(0.0f, all) == doctest::Approx(3.0f));
}

TEST_CASE("AO normals take the side whose line meets the pixel's depth") {
    const float d = 0.5f, slope = 0.01f;
    // A slope on the left, an edge on the right, and the mirror of it.
    CHECK(ao_normal_left(d - 2 * slope, d - slope, d, 0.9f, 0.9f));
    CHECK_FALSE(ao_normal_left(0.9f, 0.9f, d, d + slope, d + 2 * slope));
    // The nearer neighbour in depth belongs to another, steep surface: the far one still carries on to the pixel.
    CHECK_FALSE(ao_normal_left(d + 0.05f, d + 0.002f, d, d + slope, d + 2 * slope));
    CHECK(ao_normal_left(d - 2 * slope, d - slope, d, d + 0.002f, d + 0.05f));
}

TEST_CASE("AO normals never take the sky while the other side has a surface") {
    const float d = 0.5f;
    CHECK(ao_normal_left(0.9f, 0.9f, d, 0.0f, 0.0f));
    CHECK_FALSE(ao_normal_left(0.0f, 0.0f, d, 0.9f, 0.9f));
    // A side's far pixel may be sky: its next one is still a surface.
    CHECK(ao_normal_left(0.0f, d, d, 0.0f, d));
    CHECK_FALSE(ao_normal_left(d, 0.0f, d, d, 0.0f));
}

TEST_CASE("AO's fade ends at the haze's length, else the far plane, up to 1200") {
    CHECK(ao_fade_end(800.0f, 5000.0f) == 800.0f);
    CHECK(ao_fade_end(1200.0f, 5000.0f) == 1200.0f);
    CHECK(ao_fade_end(5000.0f, 1000.0f) == 1200.0f);
    CHECK(ao_fade_end(0.0f, 1000.0f) == 1000.0f);
    CHECK(ao_fade_end(0.0f, 2400.0f) == 1200.0f);
}

TEST_CASE("AO fades smoothly from 1 to 0 over the second half of its range") {
    CHECK(ao_far_fade(10.0f, 800.0f) == 1.0f);
    CHECK(ao_far_fade(400.0f, 800.0f) == 1.0f);
    CHECK(ao_far_fade(600.0f, 800.0f) == doctest::Approx(0.5f));
    CHECK(ao_far_fade(800.0f, 800.0f) == 0.0f);
    CHECK(ao_far_fade(5000.0f, 800.0f) == 0.0f);
}
