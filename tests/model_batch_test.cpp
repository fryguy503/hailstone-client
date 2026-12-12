// app/model_batch.h: the camera fitted to a look for its picture.

#include <doctest/doctest.h>

#include <cmath>
#include <utility>

#include <glm/glm.hpp>

#include "app/model_batch.h"

using hailstone::app::batch_part_takes;
using hailstone::app::batch_view_direction;
using hailstone::app::parse_batch_part;
using hailstone::app::fit_distance;

TEST_CASE("model batch: the camera stands back far enough to see the whole sphere, by the narrower half-angle") {
    // A 90 degree view both ways (tangent 1): the sphere touches the view at radius / sin(45 degrees).
    CHECK(fit_distance(1.0f, 1.0f, 1.0f, 1.0f) == doctest::Approx(std::sqrt(2.0f)));
    // The narrower of the two half-angles decides it, and the distance grows with the radius and the margin.
    CHECK(fit_distance(1.0f, 2.0f, 1.0f, 1.0f) == doctest::Approx(fit_distance(1.0f, 1.0f, 1.0f, 1.0f)));
    CHECK(fit_distance(10.0f, 1.0f, 1.0f, 1.0f) == doctest::Approx(10.0f * std::sqrt(2.0f)));
    CHECK(fit_distance(1.0f, 1.0f, 1.0f, 1.1f) > fit_distance(1.0f, 1.0f, 1.0f, 1.0f));
    // A sphere at that distance stays inside the view: the angle to its edge is the half-angle.
    const float d = fit_distance(3.0f, 0.5f, 0.75f, 1.0f);
    CHECK(std::asin(3.0f / d) == doctest::Approx(std::atan(0.5f)));
    // Nothing breaks on a model with no size or a view with no width.
    CHECK(std::isfinite(fit_distance(0.0f, 1.0f, 1.0f)));
    CHECK(std::isfinite(fit_distance(1.0f, 0.0f, 0.0f)));
}

TEST_CASE("model batch: the view comes from in front, round to one side and a little above") {
    const glm::vec3 front = batch_view_direction(0.0f);
    CHECK(glm::length(front) == doctest::Approx(1.0f));
    CHECK(front.x > 0.7f);  // in front of a model facing +X
    CHECK(front.y > 0.3f);  // round to its left
    CHECK(front.z > 0.2f);  // above
    // Turning the model turns the view with it.
    const glm::vec3 turned = batch_view_direction(glm::radians(90.0f));
    CHECK(turned.x == doctest::Approx(-front.y).epsilon(1e-4));
    CHECK(turned.y == doctest::Approx(front.x).epsilon(1e-4));
    CHECK(turned.z == doctest::Approx(front.z));
}

TEST_CASE("model batch: --batch-part K/N shares the list, every job in one share and one only") {
    CHECK(parse_batch_part("2/4") == std::pair{2, 4});
    CHECK(parse_batch_part("1/1") == std::pair{1, 1});
    for (const char* bad : {"", "4", "0/4", "5/4", "1/0", "1/65", "a/4", "2/4x", "-1/4", "2/", "/4"}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_batch_part(bad));
    }
    // Four shares of 10 jobs: each job in exactly one, taking turns (sizes 3, 3, 2, 2).
    int counts[4] = {0, 0, 0, 0};
    for (std::size_t i = 0; i < 10; ++i) {
        int takers = 0;
        for (int k = 1; k <= 4; ++k)
            if (batch_part_takes(i, k, 4)) {
                ++takers;
                ++counts[k - 1];
            }
        CHECK(takers == 1);
    }
    CHECK(counts[0] == 3);
    CHECK(counts[1] == 3);
    CHECK(counts[2] == 2);
    CHECK(counts[3] == 2);
    CHECK(batch_part_takes(1, 2, 4));
    CHECK_FALSE(batch_part_takes(1, 1, 4));
    // One share: everything.
    for (std::size_t i = 0; i < 5; ++i) CHECK(batch_part_takes(i, 1, 1));
}
