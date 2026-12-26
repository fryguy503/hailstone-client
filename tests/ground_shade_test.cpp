// The soft shade under characters: the formula ground_shade.frag uses, compiled as C++ with GLM, and the
// choice of which characters are drawn (render/ground_shade.h).
#include <doctest/doctest.h>

#include <vector>

#include <glm/common.hpp>
#include <glm/exponential.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "render/ground_shade.h"

namespace ground_shade_test {
using glm::clamp;
using glm::inversesqrt;
using glm::max;
using glm::min;
using glm::smoothstep;
#include "../shaders/ground_shade.glsl"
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
    // Below the eye, in the middle: a small rectangle in the lower half.
    CHECK(out[0].rect.x < 0.0f);
    CHECK(out[0].rect.z > 0.0f);
    CHECK(out[0].rect.w < 0.0f);
    CHECK(out[0].rect.z - out[0].rect.x < 0.6f);

    // Half way through the far fade, half as strong.
    const std::vector<GroundShade> far{{{135.0f, 0.0f, 0.0f}, 1.0f, 6.0f}};
    ground_shade_instances(camera(), far, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].shape.y == doctest::Approx(0.5f));

    // The eye inside the shade's box: the whole picture.
    const std::vector<GroundShade> under{{{0.0f, 0.0f, -1.0f}, 1.0f, 6.0f}};
    ground_shade_instances(camera(), under, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].rect == glm::vec4(-1.0f, -1.0f, 1.0f, 1.0f));

    std::vector<GroundShade> crowd;
    for (int i = 0; i < 300; ++i) crowd.push_back({{110.0f - 0.3f * static_cast<float>(i), 0.0f, -3.0f}, 1.0f, 6.0f});
    ground_shade_instances(camera(), crowd, out);
    REQUIRE(out.size() == kGroundShadeMost);
    CHECK(out.front().feet.z == doctest::Approx(-(110.0f - 0.3f * 299.0f)));
    CHECK(out.back().feet.z > -(110.0f - 0.3f * 170.0f));
}

} // namespace
