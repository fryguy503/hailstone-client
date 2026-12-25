// render/zone_fog.h: the fog bank past the zone's edge, from the land's field.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include "render/horizon.h"
#include "render/scene_lighting.h"
#include "render/zone_fog.h"

using namespace hailstone;
using render::HorizonTriangle;

// The march's span (shaders/zone_fog_span.glsl), compiled here with GLM.
namespace fog_span {
using glm::length;
using glm::max;
using glm::min;
using glm::vec2;
using glm::vec3;
#include "../shaders/zone_fog_span.glsl"
} // namespace fog_span

namespace {

// Level squares `cell` across over x0..x1, y0..y1 at height z, skipping those `hole` says.
template <typename Hole>
void add_ground(std::vector<HorizonTriangle>& out, float x0, float y0, float x1, float y1, float z, Hole hole) {
    constexpr float cell = 100.0f;
    for (float x = x0; x < x1; x += cell)
        for (float y = y0; y < y1; y += cell) {
            if (hole(x, y)) continue;
            glm::vec3 a(x, y, z), b(x + cell, y, z), c(x + cell, y + cell, z), d(x, y + cell, z);
            out.push_back({a, b, c, false});
            out.push_back({a, c, d, false});
        }
}

render::ZoneFogField fog_of(const std::vector<HorizonTriangle>& tris) {
    return render::zone_fog_field(render::horizon_field(tris, render::horizon_land(tris, 0.0f)));
}

// A level zone 2000 across at height z.
render::ZoneFogField level_zone(float z) {
    std::vector<HorizonTriangle> tris;
    add_ground(tris, 0.0f, 0.0f, 2000.0f, 2000.0f, z, [](float, float) { return false; });
    return fog_of(tris);
}

} // namespace

TEST_CASE("zone fog: clear over the zone's own ground") {
    const auto fog = level_zone(20.0f);
    REQUIRE(fog.valid());
    CHECK(render::zone_fog_density(fog, {1000.0f, 1000.0f, 26.0f}) == 0.0f);
    CHECK(render::zone_fog_transmittance(fog, {200.0f, 1000.0f, 26.0f}, {1800.0f, 1000.0f, 26.0f}) == 1.0f);
}

TEST_CASE("zone fog: across a zone line at eye height nothing shows through it") {
    const auto fog = level_zone(20.0f);
    REQUIRE(fog.valid());
    // From near the east edge, looking 3000 units out over the land.
    CHECK(render::zone_fog_transmittance(fog, {1900.0f, 1000.0f, 26.0f}, {4900.0f, 1000.0f, 26.0f}) < 0.01f);
    // Just past the edge it is still light: it thickens over kZoneFogRamp.
    CHECK(render::zone_fog_transmittance(fog, {1900.0f, 1000.0f, 26.0f}, {2150.0f, 1000.0f, 26.0f}) > 0.9f);
    // Past the grid the distance goes on growing: full density far out.
    CHECK(render::zone_fog_density(fog, {9000.0f, 1000.0f, 20.0f}) == doctest::Approx(render::kZoneFogDensity));
}

TEST_CASE("zone fog: the sky above it stays clear") {
    const auto fog = level_zone(20.0f);
    REQUIRE(fog.valid());
    const glm::vec3 eye(1000.0f, 1000.0f, 26.0f);
    // 30 degrees up, out to the march's reach.
    const glm::vec3 up30 = eye + glm::vec3(std::cos(0.5236f), 0.0f, std::sin(0.5236f)) * render::kZoneFogReach;
    CHECK(render::zone_fog_transmittance(fog, eye, up30) > 0.9f);
    // Level, the horizon is fogged out.
    CHECK(render::zone_fog_transmittance(fog, eye, eye + glm::vec3(render::kZoneFogReach, 0.0f, 0.0f)) < 0.01f);
}

TEST_CASE("zone fog: its floor is the zone's edge, so a plateau's fog lies on the plateau") {
    const auto low = level_zone(20.0f), high = level_zone(800.0f);
    REQUIRE(low.valid());
    REQUIRE(high.valid());
    const glm::vec2 out(3500.0f, 1000.0f);
    CHECK(high.floor_at(out) == doctest::Approx(800.0f).epsilon(0.02));
    CHECK(render::zone_fog_density(high, {out.x, out.y, 820.0f}) ==
          doctest::Approx(render::zone_fog_density(low, {out.x, out.y, 40.0f})).epsilon(0.05));
    // Over its top there is none: a hill taller than the bank stands clear of it.
    CHECK(render::zone_fog_density(high, {out.x, out.y, 800.0f + render::kZoneFogTop + render::kZoneFogSoft}) == 0.0f);
    CHECK(render::zone_fog_density(high, {out.x, out.y, 800.0f + render::kZoneFogTop - render::kZoneFogSoft}) ==
          doctest::Approx(render::kZoneFogDensity));
}

TEST_CASE("zone fog: none in a pocket the zone's terrain closes round") {
    std::vector<HorizonTriangle> tris;
    // A ring of ground round a 600-wide hole in the middle.
    add_ground(tris, 0.0f, 0.0f, 3000.0f, 3000.0f, 20.0f,
               [](float x, float y) { return x >= 1200.0f && x < 1800.0f && y >= 1200.0f && y < 1800.0f; });
    const auto fog = fog_of(tris);
    REQUIRE(fog.valid());
    CHECK(fog.distance_at({1500.0f, 1500.0f}) == 0.0f);
    CHECK(render::zone_fog_density(fog, {1500.0f, 1500.0f, 0.0f}) == 0.0f);
}

TEST_CASE("zone fog: no field without the land's") {
    std::vector<HorizonTriangle> tris;
    add_ground(tris, 0.0f, 0.0f, 200.0f, 200.0f, 0.0f, [](float, float) { return false; }); // too little ground
    const auto fog = fog_of(tris);
    CHECK_FALSE(fog.valid());
    CHECK(render::zone_fog_transmittance(fog, {0.0f, 0.0f, 0.0f}, {10000.0f, 0.0f, 0.0f}) == 1.0f);
}

TEST_CASE("zone fog: a wall along the zone's edge does not lift the bank off the open ground") {
    std::vector<HorizonTriangle> tris;
    add_ground(tris, 0.0f, 0.0f, 2000.0f, 2000.0f, 20.0f, [](float, float) { return false; });
    // A wall 600 high standing on the east edge.
    for (float y = 0.0f; y < 2000.0f; y += 100.0f) {
        const glm::vec3 a(1990.0f, y, 20.0f), b(1990.0f, y + 100.0f, 20.0f), c(1990.0f, y + 100.0f, 620.0f),
            d(1990.0f, y, 620.0f);
        tris.push_back({a, b, c, false});
        tris.push_back({a, c, d, false});
    }
    const auto fog = fog_of(tris);
    REQUIRE(fog.valid());
    CHECK(fog.floor_at({3500.0f, 1000.0f}) < 60.0f);
    // So at eye height out past the wall it is thick, and over the wall's top it is clear.
    CHECK(render::zone_fog_density(fog, {3500.0f, 1000.0f, 26.0f}) == doctest::Approx(render::kZoneFogDensity));
    CHECK(render::zone_fog_density(fog, {3500.0f, 1000.0f, 640.0f}) == 0.0f);
}

TEST_CASE("zone fog: never round the camera, even where the field has it outside the zone") {
    const auto fog = level_zone(20.0f);
    REQUIRE(fog.valid());
    // A camera the field puts 400 units past the zone's terrain (ground the field does not count), on ground under
    // the fog's floor there.
    const glm::vec3 eye(2400.0f, 1000.0f, 0.0f);
    const float past = fog.distance_at(glm::vec2(eye));
    REQUIRE(past > 300.0f);
    CHECK(render::zone_fog_density(fog, eye + glm::vec3(100.0f, 0.0f, 0.0f), eye, past) == 0.0f);
    // The sky over it is clear, and across the ground ahead it still thickens.
    const glm::vec3 up30 = eye + glm::vec3(std::cos(0.5236f), 0.0f, std::sin(0.5236f)) * render::kZoneFogReach;
    CHECK(render::zone_fog_transmittance(fog, eye, up30) > 0.9f);
    CHECK(render::zone_fog_transmittance(fog, eye, eye + glm::vec3(4000.0f, 0.0f, 0.0f)) < 0.05f);
}

TEST_CASE("zone fog: the half-size target covers every scene pixel's block") {
    CHECK(render::zone_fog_half_size({2560, 1366}) == glm::uvec2(1280, 683));
    CHECK(render::zone_fog_half_size({1281, 721}) == glm::uvec2(641, 361)); // the odd last column and row too
    CHECK(render::zone_fog_half_size({1, 1}) == glm::uvec2(1, 1));
}

TEST_CASE("zone fog: the upsample keeps a near edge off far fogged land") {
    using W = std::array<float, 4>;
    // A pixel the march ran along (even x and y) takes its own texel only.
    W w = render::zone_fog_up_weights({10, 20}, 500.0f, {500.0f, 3000.0f, 3000.0f, 3000.0f});
    CHECK(w[0] == doctest::Approx(1.0f));
    // On level ground between two texels: half of each.
    w = render::zone_fog_up_weights({11, 20}, 500.0f, {500.0f, 500.0f, 0.0f, 0.0f});
    CHECK(w[0] == doctest::Approx(0.5f));
    CHECK(w[1] == doctest::Approx(0.5f));
    // Between a near trunk's texel and the far land's: the trunk's.
    w = render::zone_fog_up_weights({11, 21}, 40.0f, {40.0f, 6000.0f, 6000.0f, 6000.0f});
    CHECK(w[0] > 0.99f);
    // Sky between texels on a hill and texels on the sky: the sky's.
    w = render::zone_fog_up_weights({11, 21}, 16000.0f, {900.0f, 16000.0f, 900.0f, 16000.0f});
    CHECK(w[1] + w[3] > 0.99f);
    // A thin near shape none of the four was marched along: the nearest's fog, the weights still summing to 1.
    w = render::zone_fog_up_weights({11, 21}, 40.0f, {6000.0f, 7000.0f, 8000.0f, 9000.0f});
    CHECK(w[0] + w[1] + w[2] + w[3] == doctest::Approx(1.0f));
    CHECK(w[0] > w[3]);
}

TEST_CASE("zone fog: the upsample shader's tolerance is render::kZoneFogUpTolerance") {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/shaders/zone_fog_over.glsl"), std::ios::binary);
    REQUIRE(in);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto at = text.find("const float kFogTolerance = ");
    REQUIRE(at != std::string::npos);
    CHECK(std::stof(text.substr(at + 28)) == doctest::Approx(render::kZoneFogUpTolerance));
}

namespace {

// A level zone with a bay cut into its east side.
render::ZoneFogField bay_zone() {
    std::vector<HorizonTriangle> tris;
    add_ground(tris, 0.0f, 0.0f, 2000.0f, 2000.0f, 20.0f,
               [](float x, float y) { return x >= 900.0f && y >= 700.0f && y < 1300.0f; });
    return fog_of(tris);
}

} // namespace

TEST_CASE("zone fog: the clear distance holds no fog, and reaches far in the middle of a zone") {
    CHECK(level_zone(20.0f).valid());
    const auto level = render::zone_fog_clear(level_zone(20.0f));
    CHECK(level.at({1000.0f, 1000.0f}) >= 700.0f);
    for (const auto& fog : {level_zone(20.0f), bay_zone()}) {
        REQUIRE(fog.valid());
        const auto clear = render::zone_fog_clear(fog);
        int reaching = 0;
        bool none_inside = true;
        for (int i = 0; i < 500; ++i) { // 25 x 20 points over the zone
            const glm::vec2 p(static_cast<float>(i % 25) * 81.3f + 3.0f, static_cast<float>(i / 25) * 101.7f + 7.0f);
            const float free = clear.at(p);
            if (free <= 0.0f) continue; // 0 promises nothing: by the edge the point itself may have fog
            ++reaching;
            for (int k = 0; k < 16; ++k) {
                const float angle = static_cast<float>(k) * 0.3926991f;
                for (float share : {0.25f, 0.5f, 0.75f, 0.999f}) {
                    const glm::vec2 q = p + glm::vec2(std::cos(angle), std::sin(angle)) * (free * share);
                    if (render::zone_fog_density(fog, {q.x, q.y, fog.floor_at(q)}) != 0.0f) none_inside = false;
                }
            }
        }
        CHECK(none_inside);
        CHECK(reaching > 200);
    }
}

TEST_CASE("zone fog: no clear distance past the zone's terrain, outside the field or without one") {
    const auto fog = level_zone(20.0f);
    REQUIRE(fog.valid());
    const auto clear = render::zone_fog_clear(fog);
    CHECK(clear.at({2400.0f, 1000.0f}) == 0.0f);
    CHECK(clear.at({fog.lo.x - 100.0f, 1000.0f}) == 0.0f);
    CHECK(render::zone_fog_clear(render::ZoneFogField{}).at({1000.0f, 1000.0f}) == 0.0f);
}

TEST_CASE("zone fog: the march over its span alone lets as much through as the whole march") {
    const auto fog = bay_zone();
    REQUIRE(fog.valid());
    const auto clear = render::zone_fog_clear(fog);
    CHECK(fog_span::kClear == render::kZoneFogClear);
    // (The CPU's density has no swell: this bank's top is lower than the shader's, which needs kZoneFogSwell.)
    const float z_top = fog.floor_lo + fog.floor_range + render::kZoneFogTop + render::kZoneFogSwell +
                        render::kZoneFogSoft;
    // In the zone, at its edge, past it, and over the bank.
    const glm::vec3 eyes[] = {{500.0f, 1000.0f, 26.0f}, {1990.0f, 300.0f, 26.0f}, {2400.0f, 1000.0f, 26.0f},
                              {1000.0f, 1000.0f, z_top + 500.0f}};
    const glm::vec3 dirs[] = {{1.0f, 0.0f, 0.0f},   {1.0f, 0.3f, 0.2f},  {-1.0f, 1.0f, -0.1f}, {1.0f, 0.0f, -0.6f},
                              {0.0f, -1.0f, 0.02f}, {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f}};
    for (const glm::vec3& eye : eyes)
        for (const glm::vec3& toward : dirs) {
            const glm::vec3 dir = glm::normalize(toward);
            const float past = fog.distance_at(glm::vec2(eye));
            const float free = past > 0.0f ? 0.0f : clear.at(glm::vec2(eye));
            const float reach = render::kZoneFogReach;
            const glm::vec2 span = fog_span::zone_fog_span(dir, eye.z, z_top, free, reach);
            REQUIRE_FALSE(std::isnan(span.x));
            REQUIRE_FALSE(std::isnan(span.y));
            const float n = static_cast<float>(render::kZoneFogSteps);
            const int first = static_cast<int>(std::sqrt(span.x / reach) * n);
            const int past_last = static_cast<int>(std::ceil(std::sqrt(span.y / reach) * n));
            const int last = std::min(render::kZoneFogSteps, past_last);
            float tau = 0.0f;
            if (span.x < span.y)
                for (int i = first; i < last; ++i) {
                    const float s0 = static_cast<float>(i) / n, s1 = static_cast<float>(i + 1) / n;
                    const float sm = (s0 + s1) * 0.5f;
                    tau += render::zone_fog_density(fog, eye + dir * (reach * sm * sm), eye, past) * reach *
                           (s1 * s1 - s0 * s0);
                }
            CHECK(std::exp(-tau) ==
                  doctest::Approx(render::zone_fog_transmittance(fog, eye, eye + dir * reach)).epsilon(1e-5));
            // Nothing is left out: no density before the span or after it.
            bool outside_clear = true;
            for (int i = 0; i <= 400; ++i) {
                const float t = reach * static_cast<float>(i) / 400.0f;
                if (span.x < span.y && t >= span.x && t <= span.y) continue;
                if (render::zone_fog_density(fog, eye + dir * t, eye, past) != 0.0f) outside_clear = false;
            }
            CHECK(outside_clear);
        }
}

TEST_CASE("Zone fog: the push blocks carry the view, the field and the clear distance") {
    const auto fog = bay_zone();
    REQUIRE(fog.valid());
    const auto shape = render::zone_fog_shape(fog);
    CHECK(shape.grid.x == fog.lo.x);
    CHECK(1.0f / shape.grid.z == doctest::Approx(static_cast<float>(fog.nx) * fog.cell));
    CHECK(shape.floor == glm::vec2(fog.floor_lo, fog.floor_range));

    render::SceneLighting lighting{};
    lighting.haze_color = {0.1f, 0.2f, 0.3f, 1.0f};
    lighting.light = {4.0f, 2.0f, 1.0f, 0.0f};
    lighting.haze.w = 0.5f;
    lighting.to_light = {0.0f, 0.0f, 1.0f, 0.0f};
    // A view's rows are its right, up and back.
    glm::mat4 view(1.0f);
    view[0] = {0.0f, 0.0f, -1.0f, 0.0f}; // looking along +x
    view[1] = {-1.0f, 0.0f, 0.0f, 0.0f};
    view[2] = {0.0f, 1.0f, 0.0f, 0.0f};
    const glm::vec3 inside{500.0f, 1000.0f, 26.0f};
    auto seen = render::zone_fog_view(fog, view, inside, lighting, 4100.0);
    CHECK(seen.forward == glm::vec3(1.0f, 0.0f, 0.0f));
    CHECK(seen.right == glm::vec3(0.0f, -1.0f, 0.0f));
    CHECK(seen.up == glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(seen.glow == glm::vec3(0.5f, 0.25f, 0.125f));
    CHECK(seen.camera_past == 0.0f);
    const auto push = render::zone_fog_pushes(shape, seen, {0.8f, 0.5f}, {0.01f, 3.0f}, 5000.0f);
    CHECK(push.march.right == glm::vec4(0.0f, -0.8f, 0.0f, 0.01f));
    CHECK(push.march.up == glm::vec4(0.0f, 0.0f, 0.5f, 3.0f));
    CHECK(push.march.forward.w == 5000.0f); // no further than the far plane
    CHECK(push.march.to_sun.w == doctest::Approx(4.0f)); // wrapped
    const float clear = shape.clear.at(glm::vec2(inside));
    REQUIRE(clear > render::kZoneFogClear);
    CHECK(push.march.glow.w == -clear);
    CHECK(push.over.z == doctest::Approx(clear / std::sqrt(1.0f + 0.64f + 0.25f)));
    // Past the zone's terrain: that distance instead, and only the clear ring round the camera.
    seen.camera_past = 120.0f;
    const auto past = render::zone_fog_pushes(shape, seen, {0.8f, 0.5f}, {0.01f, 3.0f}, 5000.0f);
    CHECK(past.march.glow.w == 120.0f);
    CHECK(past.over.z == doctest::Approx(render::kZoneFogClear / std::sqrt(1.0f + 0.64f + 0.25f)));
}
