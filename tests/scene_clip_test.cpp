#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <string>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>

// shaders/scene_clip.glsl compiled as C++ with GLM's float operations.
namespace scene_clip_test {
using glm::dot;
using glm::mat4;
using glm::vec4;
#define HAILSTONE_CONVENTIONAL_DEPTH
#include "../shaders/scene_clip.glsl"
#undef HAILSTONE_CONVENTIONAL_DEPTH
} // namespace scene_clip_test

namespace {

std::string shader(const char* name) {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/") + name, std::ios::binary);
    REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), {}};
}

float depth(const glm::vec4& clip) { return clip.z / clip.w; }

} // namespace

TEST_CASE("scene clip: close surfaces keep their order far from a zone's origin") {
    // A character's skin 0.02 units under its armour, 45 units from a camera in West Karana's far south.
    const glm::vec3 eye(-5123.4f, -14321.7f, 61.3f);
    const glm::vec3 ahead = glm::normalize(glm::vec3(0.83f, 0.53f, -0.2f));
    const glm::vec3 side = glm::normalize(glm::cross(ahead, glm::vec3(0, 0, 1)));
    const glm::mat4 vp = glm::perspectiveRH_ZO(1.0f, 16.0f / 9.0f, 1.0f, 4000.0f) *
                         glm::lookAtRH(eye, eye + ahead, glm::vec3(0, 0, 1));
    int plain = 0, wrong = 0;
    for (int i = 0; i < 400; ++i) {
        const float step = static_cast<float>(i) * 0.0173f;
        const glm::vec3 front = eye + ahead * (45.0f + step * 0.1f) + side * (step - 3.0f);
        const glm::vec4 armour(front, 1.0f), skin(front + ahead * 0.02f, 1.0f);
        if (depth(vp * armour) >= depth(vp * skin)) ++plain;
        if (depth(scene_clip_test::scene_clip(vp, armour)) >= depth(scene_clip_test::scene_clip(vp, skin))) ++wrong;
    }
    CHECK(plain > 0); // what the shader is for
    CHECK(wrong == 0);
}

TEST_CASE("scene clip: the place is the matrix's own") {
    const glm::mat4 projections[] = {glm::perspectiveRH_ZO(1.0f, 1.5f, 0.5f, 1000.0f),
                                     glm::orthoRH_ZO(-50.0f, 50.0f, -50.0f, 50.0f, 1.0f, 500.0f)};
    for (const glm::mat4& projection : projections) {
        const glm::mat4 vp = projection * glm::lookAtRH(glm::vec3(3, -4, 5), glm::vec3(20, 30, 2), glm::vec3(0, 0, 1));
        for (const glm::vec3 at : {glm::vec3(10, 12, 3), glm::vec3(60, 90, -8), glm::vec3(16, 25, 9)}) {
            const glm::vec4 want = vp * glm::vec4(at, 1.0f), got = scene_clip_test::scene_clip(vp, glm::vec4(at, 1.0f));
            CHECK(got.x == want.x);
            CHECK(got.y == want.y);
            CHECK(got.w == want.w);
            CHECK(depth(got) == doctest::Approx(depth(want)).epsilon(1e-5));
        }
    }
}

TEST_CASE("scene clip: the scene's vertex shaders use it") {
    for (const char* name : {"actor.vert", "flora.vert", "lawn.vert", "object.vert", "particle.vert", "rhi.vert",
                             "target_ring.vert", "zone.vert"}) {
        CAPTURE(name);
        CHECK(shader(name).find("gl_Position = scene_clip(") != std::string::npos);
    }
}
