#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

#include "render/light_grid.h"
#include "render/metal/light_masks.h"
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

TEST_CASE("Metal screen tiles preserve light indices, viewport orientation and near-plane overlap") {
    render::SceneLighting scene{};
    scene.params.z = 128;
    for (auto& light : scene.lights) light.position_radius = {50, 50, 10, 1};
    for (auto i : {0, 31, 32, 63, 64, 95, 96, 127})
        scene.lights[static_cast<unsigned>(i)].position_radius = {-5, -5, 10, 1};
    scene.lights[65].position_radius = {0, 0, 0, 10};
    scene.lights[33].position_radius = {0, 0, -10, 1};
    glm::mat4 vp(1.0f);
    vp[2][3] = 1;
    vp[3][3] = 0;
    render::metal::LightMasks masks;
    REQUIRE(masks.screen(scene, vp, {2560, 1440}));
    CHECK(masks.count == 256);
    CHECK(masks.bytes() == sizeof(masks));
    for (unsigned word = 0; word < 4; ++word) {
        const auto tile = [&](unsigned x, unsigned y) {
            return masks.words[(x / 16) * 4 + word] & masks.words[(512 + y / 16) * 4 + word];
        };
        const unsigned near = word == 2 ? 2u : 0u;
        CHECK(tile(640, 1080) == (0x80000001u | near));
        CHECK(tile(640, 360) == near);
        CHECK(tile(0, 0) == near);
    }
    CHECK_FALSE(masks.screen(scene, vp, {8193, 1440}));
    for (auto& light : scene.lights) light.position_radius.w = 500;
    CHECK_FALSE(masks.screen(scene, vp, {2560, 1440}));
}

TEST_CASE("Metal dynamic light masks cover small, wrapped and wide lights in all four words") {
    render::SceneLighting scene{};
    render::metal::LightMasks masks;
    for (unsigned i = 0; i < 128; ++i)
        scene.lights[i].position_radius = {16.0f * static_cast<float>(i) - 1024.0f, -16.0f, 3.0f, 18.0f};
    scene.lights[127].position_radius.w = 1200;
    const auto contains = [&](unsigned i, glm::vec3 p) {
        for (int axis = 0; axis < 3; ++axis) {
            const auto slab = static_cast<unsigned>(static_cast<int>(std::floor(p[axis] / 16.0f))) % 64;
            const auto offset = (static_cast<unsigned>(axis) * 64 + slab) * 4;
            if (!(masks.words[offset + i / 32] & (1u << (i % 32)))) return false;
        }
        return true;
    };
    for (unsigned n : {0u, 7u, 8u, 32u, 33u, 96u, 128u}) {
        scene.params.z = static_cast<float>(n);
        masks.build(scene);
        CHECK(masks.count == (n < 8 ? 0u : n));
        if (!masks.count) continue;
        for (unsigned i = 0; i < n; ++i) {
            const auto l = scene.lights[i].position_radius;
            for (int axis = 0; axis < 3; ++axis)
                for (float edge : {-1.0f, -0.25f, 0.0f, 0.75f, 1.0f}) {
                    glm::vec3 p(l);
                    p[axis] += l.w * edge;
                    CHECK(contains(i, p));
                }
            if (i != 127) CHECK_FALSE(contains(i, glm::vec3(l) + glm::vec3(100)));
        }
    }
    for (auto& light : scene.lights) light.position_radius.w = 600;
    masks.build(scene);
    CHECK(masks.count == 0);
}

TEST_CASE("light grid: early splits preserve ordered hits at cell edges and the original overflow choice") {
    std::vector<assets::PointLight> lights;
    for (int i = 0; i < 16; ++i)
        lights.push_back({{16, 16, static_cast<float>((i % 4) * 48)}, {1, 1, 1}, 16.0f});
    lights.push_back({{16, 16, 0}, {0, 0, 0}, 0.001f});
    for (int i = 0; i < 30; ++i) lights.push_back({{144, 16, 0}, {1, 1, 1}, 16.0f});
    const auto old = render::build_light_grid(lights);
    const auto early = render::build_light_grid(lights, 64, render::kMaxLightsPerCell, true, 4);
    REQUIRE(early.cells[0].y == render::kLightSubgrid);
    CHECK(early.at({16, 16, 0}).size() < old.at({16, 16, 0}).size());
    auto hits = [&](const render::LightGrid& g, glm::vec3 p) {
        std::vector<std::uint32_t> ids;
        for (auto i : g.at(p)) {
            const auto d = lights[i].position - p;
            if (glm::dot(d, d) < lights[i].radius * lights[i].radius) ids.push_back(i);
        }
        return ids;
    };
    for (float x : {0.001f, 15.9999f, 16.0f, 16.0001f, 31.99f, 144.0f})
        for (int z = -16; z <= 160; ++z) {
            const glm::vec3 p(x, 16, z);
            CHECK(hits(early, p) == hits(old, p));
        }
}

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

TEST_CASE("light grid: a box's lists hold every light at() gives a point in it, crowded cells' slices too") {
    // A crowded cell (more than the list's length, so it is sliced) beside plain ones.
    std::vector<assets::PointLight> lights;
    constexpr int kCrowd = 30;
    for (int i = 0; i < kCrowd; ++i)
        lights.push_back({{float(i % 6) * 3.0f, float(i / 6) * 3.0f, float(i % 3) * 20.0f}, {1, 1, 1}, 12.0f});
    lights.push_back({{150.0f, 10.0f, 0.0f}, {1, 1, 1}, 30.0f});
    const auto g = render::build_light_grid(lights);
    REQUIRE(std::any_of(g.cells.begin(), g.cells.begin() + std::ptrdiff_t(g.width) * g.height,
                        [](glm::uvec2 c) { return c.y == render::kLightSubgrid; }));
    const auto in_box = [&](glm::vec3 lo, glm::vec3 hi) {
        std::vector<std::uint32_t> found;
        g.lists_in(lo, hi, [&](std::span<const std::uint32_t> list) {
            found.insert(found.end(), list.begin(), list.end());
        });
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        return found;
    };
    const auto at_points = [&](glm::vec3 lo, glm::vec3 hi) {
        std::vector<std::uint32_t> found;
        constexpr int kSteps = 24;
        for (int z = 0; z <= kSteps; ++z)
            for (int y = 0; y <= kSteps; ++y)
                for (int x = 0; x <= kSteps; ++x) {
                    const glm::vec3 p = lo + (hi - lo) * glm::vec3(x, y, z) / float(kSteps);
                    for (auto i : g.at(p)) found.push_back(i);
                }
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        return found;
    };
    for (const auto& [lo, hi] : {std::pair(glm::vec3(-5, -5, -5), glm::vec3(5, 5, 5)),
                                 std::pair(glm::vec3(10, 10, 15), glm::vec3(30, 20, 45)),
                                 std::pair(glm::vec3(100, -10, -10), glm::vec3(160, 30, 10)),
                                 std::pair(glm::vec3(-200, -200, -50), glm::vec3(400, 400, 100))}) {
        const auto box = in_box(lo, hi);
        const auto points = at_points(lo, hi);
        // Every light a point takes is in the box's lists (they may hold a few more: a slice touched at its edge).
        CHECK(std::includes(box.begin(), box.end(), points.begin(), points.end()));
        CHECK(!box.empty());
    }
    // Outside the grid, or not finite: nothing.
    CHECK(in_box(glm::vec3(5000), glm::vec3(6000)).empty());
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(in_box(glm::vec3(0, 0, nan), glm::vec3(5)).empty());
    CHECK(in_box(glm::vec3(nan, 0, 0), glm::vec3(5)).empty());
}
