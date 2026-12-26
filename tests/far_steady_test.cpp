// The calm distance beside SMAA (shaders/far_steady.glsl, render/smaa.h): when it runs, the jitter's share of a
// vertex and the mark it leaves in the scene's alpha.
#include <doctest/doctest.h>

#include <cstdint>

#include <glm/common.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/integer.hpp>

#include "render/particle_renderer.h"
#include "render/smaa.h"

namespace far_steady_test {
using glm::abs;
using glm::clamp;
using glm::floor;
using glm::smoothstep;
#include "../shaders/far_steady.glsl"
} // namespace far_steady_test

namespace {

using namespace far_steady_test;
using hailstone::render::far_steady_wanted;
using hailstone::render::SmaaPreset;

constexpr float kTolerance = 1e-6f;
constexpr int kShareSteps = 64;

float share(int steps) { return static_cast<float>(steps) / kShareSteps; }

} // namespace

TEST_CASE("far steady: with SMAA running and the modern lighting, unless left out") {
    CHECK(far_steady_wanted(true, true, SmaaPreset::High));
    CHECK_FALSE(far_steady_wanted(false, true, SmaaPreset::High));
    CHECK_FALSE(far_steady_wanted(true, false, SmaaPreset::High));
    CHECK_FALSE(far_steady_wanted(true, true, SmaaPreset::Off));
}

TEST_CASE("far steady: the mark keeps the AO's share in whole 64ths") {
    CHECK(far_mark(1.0f) == -1.0f);
    CHECK(far_mark(0.5f) == -0.5f);
    CHECK(far_mark(0.0f) == -share(1));
    CHECK(far_mark(0.6f) == -share(38));
    CHECK(far_marked(-1.0f));
    CHECK(far_marked(-0.5f));
    CHECK(far_marked(-share(1)));
    CHECK_FALSE(far_marked(0.0f));
    CHECK_FALSE(far_marked(-0.0f));
    CHECK_FALSE(far_marked(0.5f));
    CHECK_FALSE(far_marked(1.0f));
    CHECK_FALSE(far_marked(-0.99f));
    // A blend over the pixel leaves the share right and takes the mark.
    const float covered = -share(38) * 0.9f;
    CHECK_FALSE(far_marked(covered));
    CHECK(far_ao_share(covered) == doctest::Approx(0.534375f).epsilon(kTolerance));
}

TEST_CASE("far steady: every mark survives the scene's half floats") {
    for (int k = 1; k <= kShareSteps; ++k) {
        CAPTURE(k);
        CHECK(far_marked(glm::unpackHalf1x16(glm::packHalf1x16(far_mark(share(k))))));
    }
}

TEST_CASE("far steady: the jitter begins where every triangle at the vertex is far") {
    constexpr float kEye = 1000.0f;
    for (float w : {-1.0f, -2.0f, -3.0f, 0.5f}) CHECK(far_jitter_share(w, kEye) == 0.0f);
    // w -4: a reach of 0.
    CHECK(far_jitter_share(-4.0f, 120.0f) == 0.0f);
    CHECK(far_jitter_share(-4.0f, 140.0f) == doctest::Approx(0.5f).epsilon(kTolerance));
    CHECK(far_jitter_share(-4.0f, 160.0f) == 1.0f);
    // w -54: a reach of 50.
    CHECK(far_jitter_share(-54.0f, 170.0f) == 0.0f);
    CHECK(far_jitter_share(-54.0f, 190.0f) == doctest::Approx(0.5f).epsilon(kTolerance));
    CHECK(far_jitter_share(-54.0f, 210.0f) == 1.0f);
}

TEST_CASE("far steady: a gap lies between a marked and an unmarked neighbour, opposite and both nearer") {
    // The 3 x 3's bits (y + 1) * 3 + x + 1.
    const auto bit = [](int i) { return 1u << static_cast<unsigned>(i); };
    const uint sides = bit(3) | bit(5);
    CHECK(far_gap(sides, bit(3)) == bit(3));
    CHECK(far_gap(sides, sides) == 0u);
    CHECK(far_gap(sides, 0u) == 0u);
    CHECK(far_gap(bit(3), bit(3)) == 0u); // the right one is not nearer
    CHECK(far_gap(bit(0) | bit(8), bit(0)) == bit(0));
    CHECK(far_gap(bit(1) | bit(7), bit(7)) == bit(7));
    CHECK(far_gap(bit(4), bit(4)) == 0u); // the centre
}

TEST_CASE("far steady: under a blend is below 0 and no mark") {
    CHECK(far_blended(-0.3f));
    CHECK_FALSE(far_blended(far_mark(0.6f)));
    CHECK(far_blended(far_mark(0.6f) * (1.0f - hailstone::render::kParticleMarkCover)));
    CHECK_FALSE(far_blended(0.0f));
    CHECK_FALSE(far_blended(0.5f));
}

TEST_CASE("far steady: what may show beside a far edge") {
    CHECK(far_beside(0.5f, 0.01f, 0.0101f));
    CHECK(far_beside(0.0f, 0.0f, 0.01f));
    CHECK(far_beside(-0.3f, 0.0f, 0.01f));
    CHECK_FALSE(far_beside(-0.3f, 0.01f, 0.02f));
    // Exactly 0 on a surface: the neighbour has to be clearly nearer.
    CHECK_FALSE(far_beside(0.0f, 0.01f, 0.0101f));
    CHECK(far_beside(0.0f, 0.01f, 0.0103f));
    // A spark over a marked wall.
    CHECK_FALSE(far_beside(far_mark(0.6f) * (1.0f - hailstone::render::kParticleMarkCover), 0.01f, 0.02f));
}

TEST_CASE("far steady: an additive particle's cover takes every mark") {
    for (int k = 1; k <= kShareSteps; ++k) {
        CAPTURE(k);
        const float covered = far_mark(share(k)) * (1.0f - hailstone::render::kParticleMarkCover);
        CHECK_FALSE(far_marked(glm::unpackHalf1x16(glm::packHalf1x16(covered))));
    }
    // Sparks on top of each other over a surface the AO darkens whole, each blend stored as the scene's half float.
    constexpr int kLayers = 16;
    float alpha = far_mark(1.0f);
    for (int layer = 1; layer <= kLayers; ++layer) {
        CAPTURE(layer);
        alpha = glm::unpackHalf1x16(glm::packHalf1x16(alpha * (1.0f - hailstone::render::kParticleMarkCover)));
        CHECK_FALSE(far_marked(alpha));
    }
}
