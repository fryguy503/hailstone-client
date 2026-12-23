// The half-size AO's shared maths (shaders/ao_half.glsl), compiled as C++ with GLM: the image's size, the block the
// filter reads for a pixel, and the filter itself on packed texels (shaders/ao_pack.glsl).
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include <glm/common.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace ao_half_test {
using glm::clamp;
using glm::floatBitsToUint;
using glm::ivec2;
using glm::uintBitsToFloat;
using glm::uvec4;
using glm::vec2;
using std::abs;
using std::exp;
using std::floor;
using uint = glm::uint;
#include "../shaders/ao_half.glsl"
} // namespace ao_half_test

namespace {

using namespace ao_half_test;

constexpr int kBlockSide = 4;
constexpr std::size_t kBlockTexels = 16;
static_assert(kBlockSide * kBlockSide == kAoHalfBlockTexels);
static_assert(static_cast<int>(kBlockTexels) == kAoHalfBlockTexels);

// One 8-bit step of the packed term.
constexpr float kTermStep = 1.0f / 255.0f;

using Texels = std::array<uint, kBlockTexels>;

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

// A term as the packed texel keeps it.
float stored_term(float term) { return std::floor(term * 255.0f + 0.5f) / 255.0f; }

float filter(const Texels& texels, float centre_z, glm::vec2 terms) {
    const auto gather = [&](std::size_t i) { return uvec4(texels[i], texels[i + 1], texels[i + 2], texels[i + 3]); };
    return ao_filter(gather(0), gather(4), gather(8), gather(12), centre_z, terms, kAoHalfNoOcclusionWeight);
}

} // namespace

TEST_CASE("AO: only a completely open block can skip the depth weights") {
    const uvec4 open{ao_pack(1.0f, 0.0f), ao_pack(1.0f, 0.8f), ao_pack(1.0f, 0.002f), ao_pack(1.0f, 1.0f)};
    CHECK(ao_fully_open(open, open, open, open));
    for (std::size_t group = 0; group < 4; ++group) {
        for (int lane = 0; lane < 4; ++lane) {
            std::array<uvec4, 4> taps{open, open, open, open};
            taps[group][lane] = ao_pack(254.0f / 255.0f, 0.5f);
            CHECK_FALSE(ao_fully_open(taps[0], taps[1], taps[2], taps[3]));
        }
    }
}

TEST_CASE("AO half size: the image's size, and every texel stands for a pixel inside the scene") {
    CHECK(ao_half_size(ivec2(1, 1)) == ivec2(1, 1));
    CHECK(ao_half_size(ivec2(2, 2)) == ivec2(1, 1));
    CHECK(ao_half_size(ivec2(3840, 2053)) == ivec2(1920, 1027));
    CHECK(ao_half_size(ivec2(3841, 2054)) == ivec2(1921, 1027));
    CHECK(ao_half_size(ivec2(7, 4)) == ivec2(4, 2));
    for (const ivec2 full : {ivec2(1, 1), ivec2(1, 2), ivec2(2, 1), ivec2(3, 3), ivec2(5, 8), ivec2(640, 361),
                             ivec2(1921, 1027)}) {
        const ivec2 half = ao_half_size(full);
        int outside = 0;
        for (int y = 0; y < half.y; ++y)
            for (int x = 0; x < half.x; ++x) {
                const ivec2 p = ao_half_pixel(ivec2(x, y));
                if (p.x < 0 || p.y < 0 || p.x >= full.x || p.y >= full.y) ++outside;
            }
        CHECK(outside == 0);
        // And no texel is wasted: the next row and column would stand for pixels past the scene.
        CHECK(ao_half_pixel(half).x >= full.x);
        CHECK(ao_half_pixel(half).y >= full.y);
    }
}

TEST_CASE("AO half size: the block around a pixel holds all 16 turns of the pattern") {
    const std::array<int, kBlockSide> even{-4, -2, 0, 2};
    const std::array<int, kBlockSide> odd{-3, -1, 1, 3};
    int wrong_offset = 0;
    int repeated_cell = 0;
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x) {
            const ivec2 p(x, y);
            const ivec2 b = ao_half_block(p);
            const std::array<int, kBlockSide>& want_x = (x % 2 == 0) ? even : odd;
            const std::array<int, kBlockSide>& want_y = (y % 2 == 0) ? even : odd;
            std::array<bool, kBlockTexels> seen{};
            for (int j = 0; j < kBlockSide; ++j)
                for (int i = 0; i < kBlockSide; ++i) {
                    const ivec2 texel = b + ivec2(i, j);
                    const ivec2 offset = ao_half_pixel(texel) - p;
                    if (offset.x != want_x[static_cast<std::size_t>(i)] ||
                        offset.y != want_y[static_cast<std::size_t>(j)])
                        ++wrong_offset;
                    const int cell = ao_pattern_cell(texel);
                    if (cell < 0 || cell >= kAoHalfBlockTexels) {
                        ++repeated_cell;
                        continue;
                    }
                    bool& s = seen[static_cast<std::size_t>(cell)];
                    if (s) ++repeated_cell;
                    s = true;
                }
        }
    CHECK(wrong_offset == 0);
    CHECK(repeated_cell == 0);
    // At the image's first pixels the block starts before it.
    CHECK(ao_half_block(ivec2(0, 0)) == ivec2(-2, -2));
    CHECK(ao_half_block(ivec2(1, 1)) == ivec2(-1, -1));
    // The pattern as ao.frag indexes it, negative coordinates wrapped.
    CHECK(ao_pattern_cell(ivec2(5, 6)) == 1 + 2 * 4);
    CHECK(ao_pattern_cell(ivec2(-1, -2)) == 3 + 2 * 4);
}

TEST_CASE("AO half filter: one term on a flat surface comes back") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    Lcg rng{31u};
    for (const float z : {2.0f, 25.0f, 400.0f, 5000.0f})
        for (int trial = 0; trial < 32; ++trial) {
            const float term = rng.unit();
            Texels texels{};
            for (uint& t : texels) t = ao_pack(term, depth_value(z, terms));
            const float centre_z = ao_view_depth(depth_value(z, terms), terms);
            CHECK(std::abs(filter(texels, centre_z, terms) - term) <= 0.5f * kTermStep + 1e-4f);
        }
}

TEST_CASE("AO half filter: a flat surface gives the plain average of its 16 turns") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    Lcg rng{37u};
    for (const float z : {3.0f, 60.0f, 900.0f})
        for (int trial = 0; trial < 32; ++trial) {
            Texels texels{};
            float total = 0.0f;
            for (uint& t : texels) {
                const float term = rng.unit();
                t = ao_pack(term, depth_value(z, terms));
                total += stored_term(term);
            }
            const float average = total / static_cast<float>(kBlockTexels);
            CHECK(std::abs(filter(texels, z, terms) - average) <= 1e-4f);
        }
}

TEST_CASE("AO half filter: a pixel on a near surface takes the near texels only") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    Lcg rng{41u};
    for (const float z : {4.0f, 80.0f, 1200.0f})
        for (int trial = 0; trial < 32; ++trial) {
            Texels texels{};
            float total = 0.0f;
            for (std::size_t i = 0; i < kBlockTexels; ++i) {
                const float term = rng.unit();
                // Half the texels near, half 1.5 times as far, the edge between columns 1 and 2.
                const bool near_side = (i % static_cast<std::size_t>(kBlockSide)) < 2;
                texels[i] = ao_pack(term, depth_value(near_side ? z : 1.5f * z, terms));
                if (near_side) total += stored_term(term);
            }
            const float average = total / static_cast<float>(kBlockTexels / 2);
            CHECK(std::abs(filter(texels, z, terms) - average) <= 1e-4f);
        }
}

TEST_CASE("AO half filter: a pixel far from every texel, or with no surface texel, takes no occlusion") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    Lcg rng{43u};
    for (const float z : {1.5f, 20.0f, 500.0f}) {
        Texels texels{};
        for (uint& t : texels) t = ao_pack(rng.unit() * 0.5f, depth_value(10.0f * z, terms));
        CHECK(std::abs(filter(texels, z, terms) - 1.0f) <= 1e-3f);
    }
    Texels none{};
    for (uint& t : none) t = ao_pack(rng.unit(), 0.0f);
    CHECK(filter(none, 30.0f, terms) == 1.0f);
}

TEST_CASE("AO half filter: random blocks with holes and edges stay within 0 .. 1") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    Lcg rng{47u};
    int outside = 0;
    for (int trial = 0; trial < 400; ++trial) {
        // A pixel and a block anywhere from the near plane to the far one, the block on up to two surfaces with
        // holes (sky) among them.
        const float centre_z = 1.0f + rng.unit() * rng.unit() * 5000.0f;
        const float near_z = 1.0f + rng.unit() * rng.unit() * 5000.0f;
        const float far_z = near_z * (1.0f + rng.unit());
        const float hole_share = rng.unit() * 0.5f;
        Texels texels{};
        for (uint& t : texels) {
            const float depth = rng.unit() < hole_share ? 0.0f
                                : rng.unit() < 0.5f     ? depth_value(near_z, terms)
                                                        : depth_value(far_z, terms);
            t = ao_pack(rng.unit(), depth);
        }
        const float result = filter(texels, centre_z, terms);
        if (!std::isfinite(result) || result < 0.0f || result > 1.0f) ++outside;
    }
    CHECK(outside == 0);
}
