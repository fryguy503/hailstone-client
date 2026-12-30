// The soft shade under characters: the formula ground_shade.frag uses, compiled as C++ with GLM, and the
// choice of which characters are drawn (render/ground_shade.h).
#include <doctest/doctest.h>

#include <cstddef>
#include <map>
#include <utility>
#include <vector>

#include <glm/common.hpp>
#include <glm/exponential.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/trigonometric.hpp>

#include "render/ground_shade.h"

namespace ground_shade_test {
using glm::clamp;
using glm::cos;
using glm::inversesqrt;
using glm::length;
using glm::max;
using glm::min;
using glm::sin;
using glm::smoothstep;
using glm::vec3;
#include "../shaders/ground_shade.glsl"
#include "../shaders/ground_shade_hull.glsl"
} // namespace ground_shade_test

namespace {

using namespace ground_shade_test;
using hailstone::render::GroundShade;
using hailstone::render::GroundShadeCamera;
using hailstone::render::GroundShadeInstance;

float shade(float radius, float height, float across, float above = 0.0f) {
    return 1.0f - ground_shade_occlusion(radius, height, across, above);
}

// A camera at the origin looking along +X, 90 degrees either way.
GroundShadeCamera camera() {
    return {glm::lookAtRH(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f)), 1.0f, 1.0f, 1.0f};
}

// A body 1 wide and 6 high has sphere radius 1 and reach 4 against a side face; its corners lie 4 / cos(pi / 8) out.
constexpr float kHullRadius = 1.0f;
constexpr float kHullHeight = 6.0f;
constexpr float kHullReach = 4.0f;
constexpr float kHullCorner = 4.32957f;
constexpr float kHullCornerWithMargin = 4.43781f;

// The prism's corners round the origin with the world's up along +z, for the body above and `margin` out.
std::vector<glm::vec3> hull_corners(float margin) {
    std::vector<glm::vec3> corners(static_cast<std::size_t>(kGroundShadeHullCorners));
    for (int i = 0; i < kGroundShadeHullCorners; ++i)
        corners[static_cast<std::size_t>(i)] =
            ground_shade_hull_corner(i, glm::vec3(0.0f), kHullRadius, kHullHeight, margin,
                                     glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f),
                                     glm::vec3(0.0f, 1.0f, 0.0f));
    return corners;
}

// Every corner lies on the ring at `radius` from the axis and at `low` or `high` along it.
void check_hull_corners(const std::vector<glm::vec3>& corners, float radius, float low, float high) {
    int below = 0;
    for (const glm::vec3& corner : corners) {
        CHECK(glm::length(glm::vec2(corner.x, corner.y)) == doctest::Approx(radius).epsilon(1e-4));
        const bool at_low = corner.z == doctest::Approx(low).epsilon(1e-5);
        const bool at_high = corner.z == doctest::Approx(high).epsilon(1e-5);
        CHECK(at_low != at_high);
        below += at_low ? 1 : 0;
    }
    // 16 side triangles, 18 cap corners each.
    CHECK(below == 42);
    CHECK(static_cast<int>(corners.size()) - below == 42);
}

TEST_CASE("ground shade: dark under the body, gone a few radii out") {
    for (float height : {1.0f, 6.0f, 20.0f})
        for (float radius : {0.0f, 1.0f, 8.0f}) {
            CAPTURE(height);
            CAPTURE(radius);
            const float r = ground_shade_radius(radius, height);
            CHECK(shade(radius, height, 0.0f) > 0.45f);
            CHECK(shade(radius, height, 0.0f) < 0.8f);
            CHECK(ground_shade_occlusion(radius, height, 3.0f * r, 0.0f) < 0.1f);
            CHECK(ground_shade_occlusion(radius, height, 4.0f * r, 0.0f) == 0.0f);
            float last = 1.0f;
            for (int i = 0; i <= 40; ++i) {
                const float o = ground_shade_occlusion(radius, height, 0.1f * static_cast<float>(i) * r, 0.0f);
                CHECK(o <= last);
                last = o;
            }
        }
    // A character 6 high and 1 wide.
    CHECK(shade(1.0f, 6.0f, 0.0f) == doctest::Approx(0.626f).epsilon(0.01));
}

TEST_CASE("ground shade: only near the height of the feet") {
    const float level = ground_shade_occlusion(1.0f, 6.0f, 0.0f, 0.0f);
    CHECK(ground_shade_occlusion(1.0f, 6.0f, 0.0f, 0.5f) == doctest::Approx(level));
    CHECK(ground_shade_occlusion(1.0f, 6.0f, 0.0f, -1.0f) == doctest::Approx(level));
    CHECK(ground_shade_occlusion(1.0f, 6.0f, 0.0f, 1.0f) < level);
    CHECK(ground_shade_occlusion(1.0f, 6.0f, 0.0f, 1.5f) == 0.0f);
    CHECK(ground_shade_occlusion(1.0f, 6.0f, 0.0f, -2.0f) == 0.0f);
    // A tiny body is not shaded above its lower half.
    CHECK(ground_shade_occlusion(0.2f, 1.0f, 0.0f, 0.45f) == 0.0f);
}

TEST_CASE("ground shade: a body from a model's rest box") {
    const GroundShade s = hailstone::render::ground_shade_of(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(-0.5f, -2.0f, -3.0f),
                                                             glm::vec3(0.5f, 2.0f, 3.0f), 2.0f, 0.5f);
    CHECK(s.feet == glm::vec3(1.0f, 2.0f, 3.0f));
    CHECK(s.radius == doctest::Approx(1.0f));
    CHECK(s.height == doctest::Approx(6.0f));
}

TEST_CASE("ground shade: only characters in view and near, the nearest first") {
    using hailstone::render::ground_shade_instances;
    using hailstone::render::kGroundShadeMost;
    std::vector<GroundShadeInstance> out;
    const std::vector<GroundShade> some{{{100.0f, 0.0f, -3.0f}, 1.0f, 6.0f},
                                        {{20.0f, 0.0f, -3.0f}, 1.0f, 6.0f},
                                        {{-20.0f, 0.0f, -3.0f}, 1.0f, 6.0f},   // behind
                                        {{20.0f, 200.0f, -3.0f}, 1.0f, 6.0f},  // past 150
                                        {{20.0f, 60.0f, -3.0f}, 1.0f, 6.0f},   // off to the side
                                        {{20.0f, 0.0f, -3.0f}, 1.0f, 0.0f}};   // no body
    ground_shade_instances(camera(), some, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].feet.z == doctest::Approx(-20.0f));
    CHECK(out[1].feet.z == doctest::Approx(-100.0f));

    // Half way through the far fade, half as strong.
    const std::vector<GroundShade> far{{{135.0f, 0.0f, 0.0f}, 1.0f, 6.0f}};
    ground_shade_instances(camera(), far, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].shape.y == doctest::Approx(0.5f));

    // The eye inside the shade's box: still in view.
    const std::vector<GroundShade> under{{{0.0f, 0.0f, -1.0f}, 1.0f, 6.0f}};
    ground_shade_instances(camera(), under, out);
    REQUIRE(out.size() == 1);

    std::vector<GroundShade> crowd;
    for (int i = 0; i < 300; ++i) crowd.push_back({{110.0f - 0.3f * static_cast<float>(i), 0.0f, -3.0f}, 1.0f, 6.0f});
    ground_shade_instances(camera(), crowd, out);
    REQUIRE(out.size() == kGroundShadeMost);
    CHECK(out.front().feet.z == doctest::Approx(-(110.0f - 0.3f * 299.0f)));
    CHECK(out.back().feet.z > -(110.0f - 0.3f * 170.0f));
}

TEST_CASE("ground shade hull: an octagonal prism round the shade's reach") {
    const float sphere = ground_shade_radius(kHullRadius, kHullHeight);
    CHECK(sphere == doctest::Approx(1.0f));
    CHECK(kGroundShadeReachRadii * sphere == doctest::Approx(kHullReach));

    const auto corners = hull_corners(0.0f);
    REQUIRE(corners.size() == static_cast<std::size_t>(kGroundShadeHullCorners));
    check_hull_corners(corners, kHullCorner, -kGroundShadeNoneBelow, kGroundShadeNoneAbove);

    const auto grown = hull_corners(0.1f);
    check_hull_corners(grown, kHullCornerWithMargin, -kGroundShadeNoneBelow - 0.1f, kGroundShadeNoneAbove + 0.1f);

    // Half an AO texel at the far end of the reach: 0.75 / 960 wins over 0.5 / 1080, times 30 + 2 * 4.
    const float margin = ground_shade_hull_margin(0.75f, 0.5f, 960.0f, 1080.0f, glm::vec3(0.0f, 0.0f, -30.0f), kHullReach);
    CHECK(margin == doctest::Approx(0.0296875f).epsilon(1e-5));
}

TEST_CASE("ground shade hull: each triangle faces out and the prism is closed") {
    const auto corners = hull_corners(0.0f);
    REQUIRE(corners.size() == static_cast<std::size_t>(kGroundShadeHullCorners));
    const glm::vec3 axis(0.0f, 0.0f, 1.0f);
    const glm::vec3 centre = axis * (0.5f * (kGroundShadeNoneAbove - kGroundShadeNoneBelow));

    std::vector<glm::vec3> unique;
    std::vector<int> ids(corners.size());
    for (std::size_t i = 0; i < corners.size(); ++i) {
        int id = -1;
        for (std::size_t j = 0; j < unique.size(); ++j)
            if (glm::length(corners[i] - unique[j]) < 1e-4f) {
                id = static_cast<int>(j);
                break;
            }
        if (id < 0) {
            id = static_cast<int>(unique.size());
            unique.push_back(corners[i]);
        }
        ids[i] = id;
    }
    CHECK(static_cast<int>(unique.size()) == 16); // 8 ring vertices at each of the two heights

    std::map<std::pair<int, int>, int> edges;
    for (std::size_t t = 0; t < corners.size(); t += 3) {
        const glm::vec3 normal = glm::cross(corners[t + 1] - corners[t], corners[t + 2] - corners[t]);
        const glm::vec3 centroid = (corners[t] + corners[t + 1] + corners[t + 2]) / 3.0f;
        CHECK(glm::dot(normal, centroid - centre) > 0.0f);
        const int id[3] = {ids[t], ids[t + 1], ids[t + 2]};
        CHECK(id[0] != id[1]);
        CHECK(id[1] != id[2]);
        CHECK(id[2] != id[0]);
        for (int k = 0; k < 3; ++k) ++edges[{id[k], id[(k + 1) % 3]}];
    }
    CHECK(static_cast<int>(corners.size() / 3) == 28);
    CHECK(static_cast<int>(edges.size()) == 84); // 42 edges, each from both directions
    for (const auto& [edge, count] : edges) {
        CHECK(count == 1);
        const auto back = edges.find({edge.second, edge.first});
        REQUIRE(back != edges.end());
        CHECK(back->second == 1);
    }
}

} // namespace
