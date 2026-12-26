// The share of a pixel the ambient occlusion may darken (shaders/ao_share.glsl), which the scene's shaders keep in
// the alpha.
#include <doctest/doctest.h>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

namespace ao_share_test {
using glm::clamp;
using glm::dot;
using glm::vec3;
#include "../shaders/ao_share.glsl"
} // namespace ao_share_test

namespace {

using namespace ao_share_test;

const vec3 kWhite(1.0f);
const vec3 kClear(1.0f); // no haze and no water
constexpr float kTolerance = 1e-4f;

// The share of a white surface shown as it is lit: `ambient` of its light is ambient.
float open_share(float ambient) { return ao_light_share(ambient, 1.0f, kWhite, kClear, kWhite); }

} // namespace

TEST_CASE("ao share: ambient light is the AO's, other light in part") {
    CHECK(open_share(1.0f) == doctest::Approx(1.0f).epsilon(kTolerance));
    CHECK(open_share(0.0f) == doctest::Approx(0.6f).epsilon(kTolerance));
    CHECK(open_share(0.5f) == doctest::Approx(0.8f).epsilon(kTolerance));
    // No light at all on the surface: nothing to tell apart.
    CHECK(ao_light_share(0.0f, 0.0f, kWhite, kClear, kWhite) == doctest::Approx(1.0f).epsilon(kTolerance));
}

TEST_CASE("ao share: haze over the surface is not the AO's") {
    // Half of the surface comes through and the haze adds as much again: the pixel is as bright as before.
    const vec3 through(0.5f);
    const float hazed = ao_light_share(0.5f, 1.0f, kWhite, through, kWhite);
    CHECK(hazed == doctest::Approx(0.5f * open_share(0.5f)).epsilon(kTolerance));
}

TEST_CASE("ao share: water that absorbs the light does not count twice") {
    const vec3 through(0.2f, 0.5f, 0.6f);
    CHECK(ao_light_share(0.5f, 1.0f, kWhite, through, kWhite * through) ==
          doctest::Approx(open_share(0.5f)).epsilon(kTolerance));
}

TEST_CASE("ao share: a share between 0 and 1") {
    CHECK(ao_light_share(1.0f, 1.0f, kWhite, kClear, vec3(0.0f)) == 1.0f);
    CHECK(ao_light_share(1.0f, 1.0f, vec3(4.0f), kClear, kWhite) == 1.0f); // shown darker than lit
    CHECK(ao_light_share(2.0f, 1.0f, kWhite, kClear, kWhite) == 1.0f);
    CHECK(ao_light_share(-1.0f, 1.0f, kWhite, kClear, kWhite) == doctest::Approx(0.6f).epsilon(kTolerance));
    CHECK(ao_light_share(1.0f, 1.0f, vec3(0.0f), kClear, kWhite) == 0.0f);
}

TEST_CASE("ao share: added light hides the AO behind it") {
    CHECK(ao_added_cover(vec3(0.0f)) == 0.0f);
    CHECK(ao_added_cover(vec3(0.15f)) == doctest::Approx(0.5f).epsilon(kTolerance));
    float before = 0.0f;
    for (float light : {0.01f, 0.15f, 1.0f, 10.0f}) {
        const float cover = ao_added_cover(vec3(light));
        CHECK(cover > before);
        CHECK(cover < 1.0f);
        before = cover;
    }
}
