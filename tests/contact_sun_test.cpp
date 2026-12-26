// The contact shadows' own sun direction: render/contact_sun.h packs it, contact_sun_ray (shaders/indirect.glsl,
// compiled here as C++ with GLM) unpacks it into the march's space, where y is down.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec3.hpp>

#include "render/contact_sun.h"

namespace contact_sun_test {
using glm::abs;
using glm::clamp;
using glm::dot;
using glm::min;
using glm::normalize;
using glm::vec3;
using uint = glm::uint;
#include "../shaders/ao_share.glsl"
#include "../shaders/indirect.glsl"
} // namespace contact_sun_test

namespace {

using contact_sun_test::contact_alpha;
using contact_sun_test::contact_darkening;
using contact_sun_test::contact_sun_ray;
using hailstone::render::pack_contact_sun;

constexpr float kMostDegrees = 0.1f;
constexpr float kHighestPacked = 16777216.0f; // 2^24

// The angle in degrees between the unpacked ray and the view direction it came from.
float round_trip_error(const glm::vec3& to_sun_view) {
    const float packed = pack_contact_sun(to_sun_view);
    REQUIRE(packed >= 1.0f);
    REQUIRE(packed <= kHighestPacked);
    REQUIRE(packed == std::floor(packed));
    const glm::vec3 want = glm::normalize(glm::vec3(to_sun_view.x, -to_sun_view.y, to_sun_view.z));
    const glm::vec3 got = contact_sun_ray(packed);
    // atan2 keeps its accuracy at small angles, where acos of the dot product does not.
    return glm::degrees(std::atan2(glm::length(glm::cross(want, got)), glm::dot(want, got)));
}

} // namespace

TEST_CASE("contact sun: no direction packs to 0") { CHECK(pack_contact_sun(glm::vec3(0.0f)) == 0.0f); }

TEST_CASE("contact sun: the axes come back, up as up") {
    const glm::vec3 axes[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const glm::vec3& axis : axes) {
        CAPTURE(axis.x);
        CAPTURE(axis.y);
        CAPTURE(axis.z);
        CHECK(round_trip_error(axis) < kMostDegrees);
    }
    // Straight up in view space is towards negative y in the march's space.
    CHECK(contact_sun_ray(pack_contact_sun({0, 1, 0})).y < -0.999f);
    // Straight ahead folds into the last corner: the highest value there is.
    CHECK(pack_contact_sun({0, 0, -1}) == kHighestPacked);
}

TEST_CASE("contact sun: every direction comes back within a tenth of a degree") {
    constexpr int kCount = 20000;
    constexpr float kGoldenAngle = 2.39996323f;
    float worst = 0.0f;
    for (int i = 0; i < kCount; ++i) { // a Fibonacci sphere
        const float z = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kCount;
        const float r = std::sqrt(1.0f - z * z);
        const float a = kGoldenAngle * static_cast<float>(i);
        const float length = 0.25f + static_cast<float>(i % 7); // the length does not matter
        worst = std::max(worst, round_trip_error(glm::vec3(r * std::cos(a), r * std::sin(a), z) * length));
    }
    CHECK(worst < kMostDegrees);
}

TEST_CASE("contact sun: the shadow takes only of the direct light, by the scene's alpha") {
    // The alpha is read back by the share it was written with.
    CHECK(contact_sun_test::kContactDirectShare == contact_sun_test::kAoDirectShare);
    CHECK(contact_darkening(1.0f, 0.76f) == doctest::Approx(0.25f)); // full sun: as before
    CHECK(contact_darkening(1.0f, 1.0f) == 0.0f);                    // all ambient
    CHECK(contact_darkening(1.0f, 0.0f) == doctest::Approx(0.25f));  // never more than before
    CHECK(contact_darkening(0.5f, 0.76f) == doctest::Approx(0.125f));
    CHECK(contact_darkening(1.0f, 0.88f) == doctest::Approx(0.125f));
    CHECK(contact_darkening(1.0f, 1.5f) == 0.0f);
}

TEST_CASE("contact sun: a negative sun says the scene's alpha is not a share") {
    constexpr float kSun = 5.0f;
    CHECK(contact_alpha(kSun, 0.76f) == 0.76f);
    CHECK(contact_alpha(-kSun, 0.76f) == 0.0f);
    CHECK(contact_alpha(-kSun, 1.0f) == 0.0f);
    CHECK(contact_darkening(1.0f, contact_alpha(-kSun, 1.0f)) == doctest::Approx(0.25f));
    // post.frag marches by abs(), so the negated number gives the same ray.
    const float packed = pack_contact_sun({0, 1, 0});
    CHECK(contact_sun_ray(std::abs(-packed)) == contact_sun_ray(packed));
    CHECK(contact_alpha(0.0f, 0.76f) == 0.76f); // no sun stays no sun
    CHECK(contact_alpha(-0.0f, 0.76f) == 0.76f);
}
