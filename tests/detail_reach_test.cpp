// render/detail_reach.h: the detail layers the renderer leaves out as too far to show.
#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>

#include <glm/common.hpp>

#include "assets/zone.h"
#include "render/detail_reach.h"
#include "render/zone_renderer.h"

using namespace hailstone;
using render::DetailBox;

namespace {

// Two triangles over x0..x0+64, y 0..64 with one detail layer: a region of its own, so a batch of its own.
assets::Mesh detail_patch(float x0) {
    assets::Mesh m;
    for (glm::vec2 p : {glm::vec2(0, 0), glm::vec2(64, 0), glm::vec2(64, 64), glm::vec2(0, 0), glm::vec2(64, 64),
                        glm::vec2(0, 64)}) {
        assets::Vertex v;
        v.position = {x0 + p.x, p.y, 0};
        v.normal = {0, 0, 1};
        v.uv = p / 64.0f;
        v.color = 0xff808080u;
        m.indices.push_back(static_cast<std::uint32_t>(m.vertices.size()));
        m.vertices.push_back(v);
    }
    m.materials.resize(1);
    m.materials[0].name = "GRASS_MDF";
    m.materials[0].frames = {"grass.bmp"};
    m.materials[0].detail_layers = {{"grassdet.dds", 16.0f}};
    m.parts.push_back({0, 6, 0, true});
    return m;
}

} // namespace

TEST_CASE("detail reach: the distance is x plus y outside the box") {
    const DetailBox box{{0, 0}, {10, 20}};
    CHECK(render::detail_distance(box, {5, 5}) == 0.0f);
    CHECK(render::detail_distance(box, {13, 5}) == 3.0f);
    CHECK(render::detail_distance(box, {-3, 5}) == 3.0f);
    CHECK(render::detail_distance(box, {13, 24}) == 7.0f); // not the straight line's 5
}

TEST_CASE("detail reach: a layer shows up to its reach and the margin") {
    const DetailBox box{{0, 0}, {10, 10}};
    const auto at = [&](float distance, float fog_end) {
        return render::detail_shows(box, {10 + distance, 5}, fog_end);
    };
    CHECK(at(599.0f, 10000.0f));
    CHECK(at(600.5f, 10000.0f));
    CHECK_FALSE(at(601.5f, 10000.0f));
    CHECK(at(283.0f, 200.0f)); // reach 282.8
    CHECK_FALSE(at(284.5f, 200.0f));
    CHECK(render::detail_shows(DetailBox{}, {1.0e7f, -1.0e7f}, 10000.0f));
    CHECK(render::detail_shows(box, {std::numeric_limits<float>::quiet_NaN(), 0}, 10000.0f));
}

TEST_CASE("detail reach: a joined box out of reach has both its boxes out of reach") {
    std::mt19937 rng(47);
    std::uniform_real_distribution<float> at(-2000.0f, 2000.0f), side(0.0f, 300.0f);
    const auto box = [&] {
        const glm::vec2 min(at(rng), at(rng));
        return DetailBox{min, min + glm::vec2(side(rng), side(rng))};
    };
    int far = 0;
    for (int i = 0; i < 500; ++i) {
        const DetailBox a = box(), b = box();
        const glm::vec2 eye(at(rng), at(rng));
        if (render::detail_shows(render::join_detail(a, b), eye, 10000.0f)) continue;
        ++far;
        CHECK_FALSE(render::detail_shows(a, eye, 10000.0f));
        CHECK_FALSE(render::detail_shows(b, eye, 10000.0f));
    }
    CHECK(far > 0);
}

TEST_CASE("detail reach: a prepared zone's far patch is left out") {
    assets::Zone zone;
    zone.terrain.push_back(detail_patch(0.0f));
    zone.terrain.push_back(detail_patch(2000.0f));
    const auto prepared = render::ZoneRenderer::prepare(zone, {}, 16);
    REQUIRE(prepared);
    const glm::vec2 near(32, 32), between(1032, 32), far(2032, 32);
    CHECK(render::ZoneRenderer::prepared_detail_triangles(*prepared, near, 10000.0f) == 2);
    CHECK(render::ZoneRenderer::prepared_detail_triangles(*prepared, far, 10000.0f) == 2);
    CHECK(render::ZoneRenderer::prepared_detail_triangles(*prepared, between, 10000.0f) == 0);
}

TEST_CASE("detail reach: the shader's reach is the one the CPU uses") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/detail_fade.glsl", std::ios::binary);
    REQUIRE(in);
    const std::string code{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(code.find("d < min(600.0, fog_end * 1.414)") != std::string::npos);
    CHECK(render::kDetailReach == 600.0f);
    CHECK(render::kDetailFogReach == 1.414f);
}
