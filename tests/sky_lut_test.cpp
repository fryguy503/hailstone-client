// The modern sky's scattering and the mapping of its table (shaders/sky_scatter.glsl), compiled as C++ with GLM: the
// shader's maths against render::sky_radiance, and a table made and read on the CPU against the direct march.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include "render/atmosphere.h"
#include "render/sky_lut.h"

namespace sky_lut_test {
using glm::abs;
using glm::clamp;
using glm::dot;
using glm::exp;
using glm::ivec2;
using glm::length;
using glm::max;
using glm::min;
using glm::pow;
using glm::sqrt;
using glm::vec2;
using glm::vec3;
#include "../shaders/sky_scatter.glsl"
} // namespace sky_lut_test

namespace {

using namespace sky_lut_test;

constexpr int kDirections = 200;
constexpr std::array<float, 2> kMieScales = {1.0f, 2.5f};
constexpr float kSunBearing = 0.7f; // radians: not along an axis

glm::vec3 sun_at(float degrees) {
    const float e = glm::radians(degrees);
    return {std::cos(e) * std::cos(kSunBearing), std::cos(e) * std::sin(kSunBearing), std::sin(e)};
}

// Directions spread over the sphere (a golden-angle spiral).
glm::vec3 direction(int i) {
    const float z = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kDirections;
    const float a = static_cast<float>(i) * 2.399963f;
    const float r = std::sqrt(1.0f - z * z);
    return {r * std::cos(a), r * std::sin(a), z};
}

// The view the shader takes for `dir` (atmosphere.frag): never under the horizon.
glm::vec3 up_view(const glm::vec3& dir) {
    return glm::normalize(glm::vec3(dir.x, dir.y, std::max(dir.z, kSkyMinZ)));
}

glm::vec3 marched(const glm::vec3& view, const glm::vec3& sun, float mie_scale) {
    glm::vec3 rayleigh, mie;
    sky_sums(view, sun, mie_scale, rayleigh, mie);
    return sky_phases(rayleigh, mie, glm::dot(view, sun));
}

// The table as sky_lut.comp makes it, in the half floats of its images, read as the linear sampler does.
struct Table {
    std::vector<glm::vec3> rayleigh, mie;

    static float half(float v) { return glm::unpackHalf1x16(glm::packHalf1x16(v)); }
    static glm::vec3 half(const glm::vec3& v) { return {half(v.x), half(v.y), half(v.z)}; }

    Table(const glm::vec3& sun, float mie_scale) {
        const glm::vec3 turned = sky_lut_sun(sun);
        for (int y = 0; y < kSkyLutSize.y; ++y)
            for (int x = 0; x < kSkyLutSize.x; ++x) {
                glm::vec3 r, m;
                sky_sums(sky_lut_direction(glm::ivec2(x, y)), turned, mie_scale, r, m);
                rayleigh.push_back(half(r));
                mie.push_back(half(m));
            }
    }

    static glm::vec3 bilinear(const std::vector<glm::vec3>& texels, glm::vec2 coord) {
        const glm::vec2 size(kSkyLutSize);
        const glm::vec2 at = glm::clamp(coord * size - 0.5f, glm::vec2(0.0f), size - 1.0f);
        const glm::ivec2 low = glm::min(glm::ivec2(at), kSkyLutSize - 2);
        const glm::vec2 f = at - glm::vec2(low);
        auto texel = [&](int dx, int dy) {
            return texels[static_cast<std::size_t>((low.y + dy) * kSkyLutSize.x + low.x + dx)];
        };
        return glm::mix(glm::mix(texel(0, 0), texel(1, 0), f.x), glm::mix(texel(0, 1), texel(1, 1), f.x), f.y);
    }

    glm::vec3 read(const glm::vec3& view, const glm::vec3& sun) const {
        const glm::vec2 coord = sky_lut_coord(view, sun);
        return sky_phases(bilinear(rayleigh, coord), bilinear(mie, coord), glm::dot(view, sun));
    }
};

} // namespace

TEST_CASE("sky table: the images are the shader's size") {
    CHECK(kSkyLutSize.x == static_cast<int>(hailstone::render::SkyLut::kWidth));
    CHECK(kSkyLutSize.y == static_cast<int>(hailstone::render::SkyLut::kHeight));
}

TEST_CASE("sky table: every texel's direction reads back at its centre") {
    const glm::vec3 sun = sky_lut_sun(sun_at(30.0f));
    const glm::vec2 size(kSkyLutSize);
    for (int y = 0; y < kSkyLutSize.y; ++y)
        for (int x = 0; x < kSkyLutSize.x; ++x) {
            const glm::vec3 view = sky_lut_direction(glm::ivec2(x, y));
            const glm::vec2 texel = sky_lut_coord(view, sun) * size - 0.5f;
            // The top row is the zenith, which has no bearing.
            if (y < kSkyLutSize.y - 1) CHECK(std::abs(texel.x - static_cast<float>(x)) < 0.05f);
            CHECK(std::abs(texel.y - static_cast<float>(y)) < 0.05f);
        }
}

TEST_CASE("sky table: the shader's scattering is render::sky_radiance's") {
    for (float elevation : {60.0f, 20.0f, 3.0f, -1.0f, -4.0f, -15.0f})
        for (float mie_scale : kMieScales) {
            const glm::vec3 sun = glm::normalize(sun_at(elevation));
            for (int i = 0; i < kDirections; ++i) {
                const glm::vec3 got = marched(up_view(direction(i)), sun, mie_scale);
                const glm::vec3 want = hailstone::render::sky_radiance(direction(i), sun, mie_scale);
                for (int c = 0; c < 3; ++c) CHECK(std::abs(got[c] - want[c]) <= want[c] * 0.001f + 1e-7f);
            }
        }
}

TEST_CASE("sky table: read back it matches the march at each pixel") {
    struct Case {
        float elevation, relative, absolute;
    };
    // By day the table is about 0.5 % off at worst. The march in 32-bit floats, here as on the GPU, is itself about
    // 0.15 % off the same march in doubles (the planet's radius squared), so the limit leaves room for that.
    for (const Case& k : {Case{60.0f, 0.006f, 0.0f}, Case{20.0f, 0.006f, 0.0f}, Case{3.0f, 0.006f, 0.0f},
                          Case{-1.0f, 0.0f, 0.004f}, Case{-4.0f, 0.0f, 0.004f}})
        for (float mie_scale : kMieScales) {
            const glm::vec3 sun = glm::normalize(sun_at(k.elevation));
            const Table table(sun, mie_scale);
            float worst = 0.0f; // the worst difference over its limit
            for (int i = 0; i < kDirections; ++i) {
                const glm::vec3 view = up_view(direction(i));
                const glm::vec3 want = marched(view, sun, mie_scale);
                const glm::vec3 got = table.read(view, sun);
                for (int c = 0; c < 3; ++c)
                    worst = std::max(worst, std::abs(got[c] - want[c]) /
                                                std::max(want[c] * k.relative + k.absolute, 1e-7f));
            }
            INFO("sun at " << k.elevation << " degrees, Mie scale " << mie_scale);
            CHECK(worst <= 1.0f);
        }
}

TEST_CASE("sky table: the sun overhead and the view straight up give numbers") {
    const glm::vec3 up(0.0f, 0.0f, 1.0f);
    for (const glm::vec3& sun : {up, sun_at(20.0f)}) {
        const Table table(sun, 1.0f);
        for (const glm::vec3& view : {up, up_view(direction(7))}) {
            const glm::vec3 got = table.read(view, sun);
            const glm::vec3 want = marched(view, sun, 1.0f);
            for (int c = 0; c < 3; ++c) {
                CHECK(std::isfinite(got[c]));
                CHECK(std::isfinite(want[c]));
            }
        }
    }
    for (int y : {0, kSkyLutSize.y - 1})
        for (int x : {0, kSkyLutSize.x - 1}) {
            const glm::vec3 view = sky_lut_direction(glm::ivec2(x, y));
            for (int c = 0; c < 3; ++c) CHECK(std::isfinite(view[c]));
        }
}
