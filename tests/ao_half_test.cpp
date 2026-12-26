// The half-size AO's shared maths (shaders/ao_half.glsl), compiled as C++ with GLM: the image's size, the block the
// filter reads for a pixel, and the filter itself on packed texels (shaders/ao_pack.glsl).
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/common.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include "render/ao_half_extent.h"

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

// The C++ twin of ao_half_size (render/ao_half_extent.h) gives the same image size.
void check_extent(ivec2 full, ivec2 half) {
    const hailstone::render::AoHalfExtent extent = hailstone::render::ao_half_extent(
        static_cast<std::uint32_t>(full.x), static_cast<std::uint32_t>(full.y));
    CHECK(extent.width == static_cast<std::uint32_t>(half.x));
    CHECK(extent.height == static_cast<std::uint32_t>(half.y));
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
    const ivec2 sizes[][2] = {{ivec2(1, 1), ivec2(1, 1)},
                              {ivec2(2, 2), ivec2(1, 2)},
                              {ivec2(3840, 2053), ivec2(1920, 2053)},
                              {ivec2(3841, 2054), ivec2(1921, 2054)},
                              {ivec2(7, 4), ivec2(4, 4)}};
    for (const auto& entry : sizes) {
        CHECK(ao_half_size(entry[0]) == entry[1]);
        check_extent(entry[0], entry[1]);
    }
    const ivec2 scene(7, 6);
    CHECK(ao_half_pixel(ivec2(3, 4), scene) == ivec2(6, 4));
    CHECK(ao_half_pixel(ivec2(3, 5), scene) == ivec2(6, 5)); // clamped from 7
    CHECK(ao_half_pixel(ivec2(2, 5), scene) == ivec2(5, 5));
    CHECK(ao_half_pixel(ivec2(0, 1), scene) == ivec2(1, 1));
    CHECK(ao_half_pixel(ivec2(0, 0), scene) == ivec2(0, 0));
    CHECK(ao_half_pixel(ivec2(3, 5), ivec2(8, 6)) == ivec2(7, 5));
    for (const ivec2 full : {ivec2(1, 1), ivec2(1, 2), ivec2(2, 1), ivec2(3, 3), ivec2(5, 8), ivec2(640, 361),
                             ivec2(1921, 1027)}) {
        const ivec2 half = ao_half_size(full);
        check_extent(full, half);
        int outside = 0;
        std::vector<bool> row_covered(static_cast<std::size_t>(full.y), false);
        for (int y = 0; y < half.y; ++y)
            for (int x = 0; x < half.x; ++x) {
                const ivec2 p = ao_half_pixel(ivec2(x, y), full);
                if (p.x < 0 || p.y < 0 || p.x >= full.x || p.y >= full.y) ++outside;
                if (p.y >= 0 && p.y < full.y) row_covered[static_cast<std::size_t>(p.y)] = true;
            }
        CHECK(outside == 0);
        // Every scene row has a texel.
        int uncovered_rows = 0;
        for (const bool covered : row_covered)
            if (!covered) ++uncovered_rows;
        CHECK(uncovered_rows == 0);
    }
}

TEST_CASE("AO half size: the block around a pixel holds all 16 turns of the pattern") {
    const std::array<int, kBlockSide> even{-4, -2, 0, 2};
    const std::array<int, kBlockSide> odd{-3, -1, 1, 3};
    const std::array<int, kBlockSide> odd_row_odd{-2, 0, 2, 4};
    const std::array<int, kBlockSide> rows{-2, -1, 0, 1};
    const ivec2 scene(100, 100);
    int wrong_offset = 0;
    int repeated_cell = 0;
    for (int y = 8; y < 40; ++y)
        for (int x = 8; x < 40; ++x) {
            const ivec2 p(x, y);
            const ivec2 b = ao_half_block(p);
            const bool x_odd = (x & 1) != 0;
            std::array<bool, kBlockTexels> seen{};
            for (int j = 0; j < kBlockSide; ++j)
                for (int i = 0; i < kBlockSide; ++i) {
                    const ivec2 texel = b + ivec2(i, j);
                    const ivec2 offset = ao_half_pixel(texel, scene) - p;
                    const bool row_odd = (texel.y & 1) != 0;
                    const auto& want_x = (row_odd && x_odd) ? odd_row_odd : ((row_odd || x_odd) ? odd : even);
                    if (offset.x != want_x[static_cast<std::size_t>(i)] ||
                        offset.y != rows[static_cast<std::size_t>(j)])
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
    CHECK(ao_half_block(ivec2(10, 10)) == ivec2(3, 8));
    CHECK(ao_half_block(ivec2(11, 11)) == ivec2(4, 9));
    // The pattern as ao.frag indexes it, negative coordinates wrapped.
    CHECK(ao_pattern_cell(ivec2(5, 6)) == 1 + 2 * 4);
    CHECK(ao_pattern_cell(ivec2(-1, -2)) == 3 + 2 * 4);
}

TEST_CASE("AO half filter: a crease one row high is in every pixel's block") {
    const glm::vec2 terms = depth_terms(1.0f, 6000.0f);
    const ivec2 scene(40, 40);
    const ivec2 half = ao_half_size(scene);
    const float z = 50.0f;
    const float depth = depth_value(z, terms);
    const float centre_z = ao_view_depth(depth, terms);
    const float expected = static_cast<float>(kBlockTexels - kBlockSide) / static_cast<float>(kBlockTexels);
    float first = -1.0f;
    for (int row = 20; row <= 27; ++row) {
        std::vector<uint> image(static_cast<std::size_t>(half.x) * static_cast<std::size_t>(half.y));
        for (int ty = 0; ty < half.y; ++ty)
            for (int tx = 0; tx < half.x; ++tx) {
                const ivec2 p = ao_half_pixel(ivec2(tx, ty), scene);
                image[static_cast<std::size_t>(ty) * static_cast<std::size_t>(half.x) + static_cast<std::size_t>(tx)] =
                    ao_pack(p.y == row ? 0.0f : 1.0f, depth);
            }
        for (int x = 20; x <= 23; ++x) {
            const ivec2 b = ao_half_block(ivec2(x, row));
            Texels texels{};
            for (int j = 0; j < kBlockSide; ++j)
                for (int i = 0; i < kBlockSide; ++i) {
                    const ivec2 t = b + ivec2(i, j);
                    REQUIRE(t.x >= 0);
                    REQUIRE(t.y >= 0);
                    REQUIRE(t.x < half.x);
                    REQUIRE(t.y < half.y);
                    texels[static_cast<std::size_t>(j * kBlockSide + i)] =
                        image[static_cast<std::size_t>(t.y) * static_cast<std::size_t>(half.x) +
                              static_cast<std::size_t>(t.x)];
                }
            const float result = filter(texels, centre_z, terms);
            CHECK(std::abs(result - expected) <= kTermStep);
            if (first < 0.0f) first = result;
            CHECK(std::abs(result - first) <= 1e-4f);
        }
    }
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
