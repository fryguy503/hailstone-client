// The calm distance's reach per place (render/far_reach.cpp): the longest edge of the zone's triangles at a place,
// written into light_or_sway.w, and what swaying, moving scenery and the draws that do not stand still leave alone.

#include <array>
#include <cstdint>
#include <vector>

#include <doctest/doctest.h>

#include "render/far_reach.h"
#include "render/zone_build.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

constexpr float kStill = -1.0f; // a vertex's w before far_reach

ZoneGpuVertex at(glm::vec3 p, float w = kStill) {
    ZoneGpuVertex v;
    v.position = p;
    v.light_or_sway.w = w;
    return v;
}

// The w of a vertex with this reach.
float reaching(float reach) { return -(4.0f + reach); }

// A zone whose draws each hold their own triangles, one draw after the other.
struct ZoneMaker {
    ZoneBuild zone;

    // A draw of these triangles, three vertices each.
    void add(const std::vector<ZoneGpuVertex>& corners, ZoneDraw draw = {}) {
        draw.first_index = static_cast<std::uint32_t>(zone.indices.size());
        draw.index_count = static_cast<std::uint32_t>(corners.size());
        for (const ZoneGpuVertex& v : corners) {
            zone.indices.push_back(static_cast<std::uint32_t>(zone.vertices.size()));
            zone.vertices.push_back(v);
        }
        zone.draws.push_back(draw);
    }
    std::vector<float> reached() {
        far_reach(zone);
        std::vector<float> w;
        for (const ZoneGpuVertex& v : zone.vertices) w.push_back(v.light_or_sway.w);
        return w;
    }
};

const std::vector<ZoneGpuVertex> kTriangle = {at({0, 0, 0}), at({3, 0, 0}), at({0, 4, 0})};
const std::vector<float> kUntouched(3, kStill);

} // namespace

TEST_CASE("far reach: the longest edge rounded up") {
    ZoneMaker five;
    five.add(kTriangle);
    CHECK(five.reached() == std::vector<float>(3, reaching(5)));

    ZoneMaker six;
    six.add({at({0, 0, 0}), at({5.2f, 0, 0}), at({2.5f, 0, 0})});
    CHECK(six.reached() == std::vector<float>(3, reaching(6)));
}

TEST_CASE("far reach: vertices at one place reach alike") {
    ZoneMaker maker;
    maker.add(kTriangle);
    ZoneGpuVertex twin = at({0, 0, 0});
    twin.uv = {0.3f, 0.7f};
    maker.add({twin, at({12, 0, 0}), at({5, 0, 0})});
    const std::vector<float> expected = {reaching(12), reaching(5),  reaching(5),
                                         reaching(12), reaching(12), reaching(12)};
    CHECK(maker.reached() == expected);
}

TEST_CASE("far reach: a swaying or scenery vertex holds its whole place") {
    for (const float moving : {0.5f, 0.0f, -2.0f, -3.0f}) {
        CAPTURE(moving);
        ZoneMaker maker;
        maker.add({at({0, 0, 0}, moving), at({3, 0, 0}), at({0, 4, 0})});
        maker.add({at({0, 0, 0}), at({12, 0, 0}), at({5, 0, 0})});
        const std::vector<float> expected = {moving,  reaching(5),  reaching(5),
                                             kStill, reaching(12), reaching(12)};
        CHECK(maker.reached() == expected);
    }
}

TEST_CASE("far reach: a draw that does not stand still holds its places") {
    ZoneDraw instanced, moving, distant, trees, banded, water;
    instanced.instanced = 1;
    moving.moving = true;
    distant.distant = true;
    trees.land_trees = true;
    banded.lod.far = 100.0f;
    water.liquid = ZoneLiquid::Water;
    for (const ZoneDraw& other : {instanced, moving, distant, trees, banded, water}) {
        ZoneMaker alone;
        alone.add(kTriangle, other);
        CHECK(alone.reached() == kUntouched);

        ZoneMaker beside;
        beside.add(kTriangle);
        beside.add({at({0, 0, 0}), at({6, 0, 0}), at({0, 8, 0})}, other);
        const std::vector<float> expected = {kStill, reaching(5), reaching(5), kStill, kStill, kStill};
        CHECK(beside.reached() == expected);
    }
}

TEST_CASE("far reach: an overlay takes the ground's reach and gives none") {
    ZoneMaker maker;
    maker.add(kTriangle);
    ZoneDraw blended;
    blended.pass = ZonePass::Blended;
    maker.add({at({0, 0, 0}), at({6, 0, 0}), at({0, 8, 0})}, blended);
    const std::vector<float> expected = {reaching(5), reaching(5), reaching(5), reaching(5), kStill, kStill};
    CHECK(maker.reached() == expected);
}

TEST_CASE("far reach: empty zone") {
    ZoneBuild zone;
    far_reach(zone);
    CHECK(zone.vertices.empty());
}
