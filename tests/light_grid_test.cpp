#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

#include "render/light_grid.h"
#include "render/zone_renderer.h"

using namespace hailstone;

namespace {

std::vector<std::uint32_t> lights_in(const render::LightGrid& g, glm::vec2 p) {
    auto x = static_cast<std::uint32_t>((p.x - g.origin.x) / g.cell);
    auto y = static_cast<std::uint32_t>((p.y - g.origin.y) / g.cell);
    glm::uvec2 c = g.cells.at(std::size_t(y) * g.width + x);
    return {g.indices.begin() + c.x, g.indices.begin() + c.x + c.y};
}

} // namespace

TEST_CASE("light grid: stacked rooms keep their own lamps with a bounded pixel loop") {
    std::vector<assets::PointLight> lights;
    for (int i = 0; i < 25; ++i) lights.push_back({{0, 0, 0}, {1, 1, 1}, 10.0f});
    lights.push_back({{0, 0, 80}, {1, 1, 1}, 10.0f});
    lights.push_back({{0, 0, 0}, {4, 4, 4}, 10.0f});
    const auto g = render::build_light_grid(lights);
    REQUIRE(g.cells.at(0).y == render::kLightSubgrid);
    const auto start = g.cells[0].x;
    const auto header = g.cells.at(start);
    auto at = [&](float z) {
        const float level = (z - std::bit_cast<float>(header.x)) * std::bit_cast<float>(header.y);
        return g.cells.at(start + 1 + 16 * static_cast<std::size_t>(level));
    };
    const auto lower = at(0);
    REQUIRE(lower.y == 24);
    CHECK(g.indices.at(lower.x) == 26);
    const auto upper = at(80);
    REQUIRE(upper.y == 1);
    CHECK(g.indices.at(upper.x) == 25);
    CHECK(at(40).y == 0);
    CHECK(g.at({0, 0, 0}).size() == 24);
    REQUIRE(g.at({0, 0, 80}).size() == 1);
    CHECK(g.at({0, 0, 80}).front() == 25);
    CHECK(g.at({0, 0, 40}).empty());
    CHECK(g.at({-1000, 0, 0}).empty());
    for (auto i = start + 1; i < g.cells.size(); ++i) CHECK(g.cells[i].y <= 24);
    lights.resize(1);
    CHECK(render::build_light_grid(lights).cells.size() == 1);
}

TEST_CASE("light grid: each cell lists the lights that reach it") {
    std::vector<assets::PointLight> lights = {
        {{0.0f, 0.0f, 0.0f}, {1, 1, 1}, 50.0f},
        {{300.0f, 0.0f, 10.0f}, {1, 0, 0}, 20.0f},
        {{150.0f, 150.0f, 0.0f}, {1, 1, 1}, 0.0f}, // no radius: left out
    };
    render::LightGrid g = render::build_light_grid(lights, 64.0f);
    CHECK(g.origin == glm::vec2(-50.0f, -50.0f));
    CHECK(g.width == 6); // -50 .. 320 in 64-unit cells
    CHECK(g.height == 2);
    CHECK(lights_in(g, {0.0f, 0.0f}) == std::vector<std::uint32_t>{0});
    CHECK(lights_in(g, {300.0f, 0.0f}) == std::vector<std::uint32_t>{1});
    CHECK(lights_in(g, {150.0f, 0.0f}).empty());
    CHECK(std::find(g.indices.begin(), g.indices.end(), 2u) == g.indices.end());
}

TEST_CASE("light grid: crowded cells keep the nearest lights, and a wide spread grows the cells") {
    std::vector<assets::PointLight> lights;
    for (int i = 0; i < 30; ++i) lights.push_back({{float(i), 0.0f, 0.0f}, {1, 1, 1}, 10.0f});
    render::LightGrid g = render::build_light_grid(lights, 64.0f, 4);
    for (const auto& c : g.cells) CHECK(c.y <= 4);

    std::vector<assets::PointLight> far = {{{0, 0, 0}, {1, 1, 1}, 10.0f}, {{100000, 100000, 0}, {1, 1, 1}, 10.0f}};
    render::LightGrid wide = render::build_light_grid(far, 64.0f);
    CHECK(std::size_t(wide.width) * wide.height <= render::kMaxGridCells);
    CHECK(lights_in(wide, {100000.0f, 100000.0f}) == std::vector<std::uint32_t>{1});
}

TEST_CASE("light grid: no lights, no grid") {
    render::LightGrid g = render::build_light_grid({}, 64.0f);
    CHECK(g.width == 0);
    CHECK(g.cells.empty());
}

TEST_CASE("light grid: a light with a NaN or infinite place or reach is left out, the grid stays in bounds") {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<assets::PointLight> lights = {
        {{nan, 0.0f, 0.0f}, {1, 1, 1}, 50.0f},
        {{0.0f, 0.0f, 0.0f}, {1, 1, 1}, inf},
        {{0.0f, inf, 0.0f}, {1, 1, 1}, 10.0f},
        {{10.0f, 10.0f, 0.0f}, {1, 1, 1}, nan},
        {{3.0e38f, 0.0f, 0.0f}, {1, 1, 1}, 1.0e38f}, // its reach past the float range
        {{0.0f, 0.0f, 0.0f}, {1, 1, 1}, 20.0f},     // the one usable
    };
    render::LightGrid g = render::build_light_grid(lights, 64.0f);
    REQUIRE(g.width > 0);
    CHECK(std::size_t(g.width) * g.height <= render::kMaxGridCells);
    CHECK(g.cells.size() == std::size_t(g.width) * g.height);
    CHECK(lights_in(g, {0.0f, 0.0f}) == std::vector<std::uint32_t>{5});
    for (std::uint32_t i : g.indices) CHECK(i == 5);
    // Only unusable lights: no grid; a bad cell size: none either.
    CHECK(render::build_light_grid(std::span(lights).first(5), 64.0f).cells.empty());
    CHECK(render::build_light_grid(lights, nan).cells.empty());
    CHECK(render::build_light_grid(lights, 0.0f).cells.empty());
}

TEST_CASE("light grid: lights spread across nearly the float range get coarse cells, within the cell count") {
    std::vector<assets::PointLight> lights = {{{-1.0e38f, -1.0e38f, 0.0f}, {1, 1, 1}, 10.0f},
                                              {{1.0e38f, 1.0e38f, 0.0f}, {1, 1, 1}, 10.0f}};
    render::LightGrid g = render::build_light_grid(lights, 64.0f);
    REQUIRE(g.width > 0);
    CHECK(std::isfinite(g.cell));
    CHECK(std::size_t(g.width) * g.height <= render::kMaxGridCells);
    CHECK(g.cells.size() == std::size_t(g.width) * g.height);
}

TEST_CASE("light grid: a failed refresh releases only the partial replacement, then a retry retires the old set once") {
    using render::ZoneLightBuffers;
    ZoneLightBuffers live;
    std::int32_t original = 1, replacement = 2;
    live.grid[0].size = 10;
    live.constants[0].size = 20;
    live.mapped[0] = {&original, 1};
    int released = 0, retired = 0;
    auto release = [&](ZoneLightBuffers& partial) {
        ++released;
        CHECK(partial.shadows[0].size == 30);
        CHECK(partial.constants[0].size == 0);
        CHECK(partial.mapped[0].data() == &replacement);
    };
    auto retire = [&](ZoneLightBuffers old) {
        ++retired;
        CHECK(old.grid[0].size == 10);
        CHECK(old.constants[0].size == 20);
        CHECK(old.mapped[0].data() == &original);
    };
    auto allocate = [&](ZoneLightBuffers& next) {
        next.shadows[0].size = 30;
        next.mapped[0] = {&replacement, 1};
    };
    auto fail = [&](ZoneLightBuffers& next) {
        allocate(next);
        throw std::runtime_error("lamp constants allocation failed");
    };
    CHECK_THROWS_AS(live.replace(fail, release, retire), std::runtime_error);
    CHECK(released == 1);
    CHECK(retired == 0);
    CHECK(live.mapped[0].data() == &original);
    live.replace([&](ZoneLightBuffers& next) {
        allocate(next);
        next.constants[0].size = 40;
        next.grid[0].size = 50;
    }, release, retire);
    CHECK(released == 1);
    CHECK(retired == 1);
    CHECK(live.constants[0].size == 40);
    CHECK(live.grid[0].size == 50);
    CHECK(live.mapped[0].data() == &replacement);
}
