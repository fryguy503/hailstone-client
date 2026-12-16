// The AO image's packed texel (shaders/ao_pack.glsl), compiled as C++ with GLM's float operations, and the 4 x 4
// filter over it (shaders/ao_blur.glsl) against the filter it replaced, which read the term and the depth from two
// images.
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <glm/common.hpp>
#include <glm/vec2.hpp>

namespace ao_pack_test {
using glm::clamp;
using glm::floatBitsToUint;
using glm::uintBitsToFloat;
using glm::vec2;
using std::abs;
using std::exp;
using std::floor;
using uint = glm::uint;
#include "../shaders/ao_pack.glsl"
} // namespace ao_pack_test

namespace {

using namespace ao_pack_test;

constexpr int kBlockSide = 4;
constexpr std::size_t kBlockTexels = 16;
// The pixel itself in the block p + (-2..1, -2..1), row by row.
constexpr std::size_t kCentre = static_cast<std::size_t>(2 * kBlockSide + 2);

// A deterministic sequence (a 32-bit LCG), so every run checks the same blocks.
struct Lcg {
    std::uint32_t state;
    float unit() { // 0 .. 1
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / 16777216.0f;
    }
};

// The reverse-Z terms of FlyCamera::projection: view depth = y / (d + x).
glm::vec2 depth_terms(float near_plane, float far_plane) {
    return {near_plane / (far_plane - near_plane), far_plane * near_plane / (far_plane - near_plane)};
}

// The depth value a surface `view_depth` units away leaves in the depth buffer.
float depth_value(float view_depth, glm::vec2 terms) { return terms.y / view_depth - terms.x; }

// Half a step of the 24 bits kept of a float `d`: 64 of its 2^-23-relative units within its power of two.
float half_step(float d) {
    int exponent = 0;
    std::frexp(d, &exponent); // d = m 2^exponent, m in [0.5, 1)
    return std::ldexp(1.0f, exponent - 1 - 17);
}

struct Block {
    std::array<float, kBlockTexels> depth{}; // the depth value (0 no surface)
    std::array<float, kBlockTexels> term{};
};

// The filter as it was: the R8 image's term and the depth image's value per texel, the centre's depth from the depth
// image, and its weight written out as it stood.
float old_blur(const Block& b, glm::vec2 terms) {
    const float z = ao_view_depth(b.depth[kCentre], terms);
    float sum = 0.0f, weight = 0.0f;
    for (std::size_t i = 0; i < kBlockTexels; ++i) {
        const float d = b.depth[i];
        if (d <= 0.0f) continue;
        const float w = std::exp(-std::abs(ao_view_depth(d, terms) - z) / (0.02f * z));
        // R8_UNORM's value: the nearest of the 256 steps.
        sum += std::floor(b.term[i] * 255.0f + 0.5f) / 255.0f * w;
        weight += w;
    }
    return weight > 0.0f ? sum / weight : 1.0f;
}

// shaders/ao_blur.glsl blurred_ao on the gathered texels.
float new_blur(const Block& b, glm::vec2 terms) {
    std::array<std::uint32_t, kBlockTexels> packed{};
    for (std::size_t i = 0; i < kBlockTexels; ++i) packed[i] = ao_pack(b.term[i], b.depth[i]);
    const std::uint32_t centre = packed[kCentre];
    if (!ao_has_surface(centre)) return 1.0f;
    const float z = ao_view_depth(ao_unpack_depth(centre), terms);
    float sum = 0.0f, weight = 0.0f;
    for (const std::uint32_t v : packed) {
        const float w = ao_texel_weight(v, z, terms);
        sum += ao_unpack_term(v) * w;
        weight += w;
    }
    return weight > 0.0f ? sum / weight : 1.0f;
}

} // namespace

TEST_CASE("AO packing: the term keeps its 8-bit value") {
    for (std::uint32_t step = 0; step <= 255u; ++step) {
        const float term = static_cast<float>(step) / 255.0f;
        for (const float depth : {0.0f, 1e-6f, 0.25f, 1.0f}) {
            const std::uint32_t v = ao_pack(term, depth);
            CHECK((v & kAoTermMask) == step);
            CHECK(ao_unpack_term(v) == term);
        }
    }
    // Any term: round(255 x term), as the R8_UNORM target stored it; clamped as it was.
    Lcg rng{7u};
    for (int i = 0; i < 1000; ++i) {
        const float term = rng.unit();
        CHECK((ao_pack(term, 0.5f) & kAoTermMask) == static_cast<std::uint32_t>(std::lround(term * 255.0f)));
    }
    CHECK((ao_pack(-0.5f, 0.5f) & kAoTermMask) == 0u);
    CHECK((ao_pack(1.5f, 0.5f) & kAoTermMask) == 255u);
}

TEST_CASE("AO packing: the depth is kept to half a 24-bit step") {
    Lcg rng{11u};
    // Depth values from the far plane's (small) to the near plane's (1), spread over their powers of two.
    int off = 0;
    for (int i = 0; i < 20000; ++i) {
        const float d = std::ldexp(0.5f + 0.5f * rng.unit(), -static_cast<int>(rng.unit() * 40.0f));
        const float back = ao_unpack_depth(ao_pack(0.5f, d));
        if (std::abs(back - d) > half_step(d)) ++off;
    }
    CHECK(off == 0);
    for (const float d : {1.0f, 0.5f, std::numeric_limits<float>::min(), 1.0f - std::numeric_limits<float>::epsilon()})
        CHECK(std::abs(ao_unpack_depth(ao_pack(0.5f, d)) - d) <= half_step(d));
    // Every code a surface in the depth range 0 .. 1 can have unpacks to a depth that packs to it again.
    const std::uint32_t last = glm::floatBitsToUint(1.0f) >> kAoDepthDroppedBits;
    int changed = 0;
    for (std::uint32_t code = kAoDepthMinSurface; code <= last; code += 97u) {
        const std::uint32_t v = code << kAoTermBits;
        if (ao_pack(0.0f, ao_unpack_depth(v)) != v) ++changed;
    }
    CHECK(changed == 0);
    CHECK(ao_pack(0.0f, ao_unpack_depth(last << kAoTermBits)) == (last << kAoTermBits));
}

TEST_CASE("AO packing: a surface never unpacks to none, and no surface always does") {
    for (const float d : {std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::min() * 0.5f,
                          std::numeric_limits<float>::min(), 1e-30f, 1e-7f, 0.001f, 0.5f, 1.0f}) {
        const std::uint32_t v = ao_pack(1.0f, d);
        CHECK(ao_has_surface(v));
        // A normal float, so a GPU that flushes denormals still reads a surface.
        CHECK(std::isnormal(ao_unpack_depth(v)));
        CHECK(ao_unpack_depth(v) > 0.0f);
    }
    for (const float d : {0.0f, -0.0f, -1e-6f, -1.0f}) {
        const std::uint32_t v = ao_pack(0.3f, d);
        CHECK_FALSE(ao_has_surface(v));
        CHECK(ao_unpack_depth(v) == 0.0f);
        CHECK(ao_texel_weight(v, 10.0f, depth_terms(1.0f, 6000.0f)) == 0.0f);
    }
}

TEST_CASE("AO filter: the packed texels give the two-image filter's value") {
    constexpr float kTolerance = 1.0f / 1024.0f;
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    enum class Shape { Flat, Tilted, Edge, Holes, EdgeAndHoles };
    Lcg rng{23u};
    int checked = 0;
    for (const float base : {5.0f, 50.0f, 500.0f, 3000.0f})
        for (const Shape shape : {Shape::Flat, Shape::Tilted, Shape::Edge, Shape::Holes, Shape::EdgeAndHoles})
            for (int trial = 0; trial < 64; ++trial) {
                Block b;
                for (int y = 0; y < kBlockSide; ++y)
                    for (int x = 0; x < kBlockSide; ++x) {
                        const auto i = static_cast<std::size_t>(y * kBlockSide + x);
                        float z = base;
                        // A slope across the block: about 1 % of the depth per texel, the weight's own scale.
                        if (shape == Shape::Tilted) z *= 1.0f + 0.01f * static_cast<float>(x - 2 + 2 * (y - 2));
                        // A near surface in front of one 1.5 times as far, the edge between columns 1 and 2, the
                        // centre on either side from trial to trial.
                        if ((shape == Shape::Edge || shape == Shape::EdgeAndHoles) && (x < 2) == (trial % 2 == 0))
                            z *= 1.5f;
                        b.depth[i] = depth_value(z, terms);
                        if ((shape == Shape::Holes || shape == Shape::EdgeAndHoles) && i != kCentre &&
                            rng.unit() < 0.3f)
                            b.depth[i] = 0.0f;
                        b.term[i] = rng.unit();
                    }
                REQUIRE(b.depth[kCentre] > 0.0f);
                const float before = old_blur(b, terms);
                const float after = new_blur(b, terms);
                CHECK(std::abs(after - before) <= kTolerance);
                ++checked;
            }
    CHECK(checked == 4 * 5 * 64);
}

TEST_CASE("AO filter: the weight is the one the filter always had") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    CHECK(ao_depth_weight(100.0f, 100.0f) == 1.0f);
    CHECK(ao_depth_weight(102.0f, 100.0f) == doctest::Approx(std::exp(-1.0f)));
    CHECK(ao_depth_weight(98.0f, 100.0f) == doctest::Approx(std::exp(-1.0f)));
    // A texel at the same depth as the centre counts fully, after its own trip through the packing.
    const float d = depth_value(250.0f, terms);
    const std::uint32_t v = ao_pack(0.5f, d);
    const float z = ao_view_depth(d, terms);
    CHECK(ao_texel_weight(v, z, terms) == doctest::Approx(1.0f).epsilon(1e-4));
}
