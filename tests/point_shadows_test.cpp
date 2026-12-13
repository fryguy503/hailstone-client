// render/point_shadows.h: the cube faces and the choice of lights.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "assets/model.h"
#include "assets/texture.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

assets::PointLight light_at(glm::vec3 p, float radius, glm::vec3 color = glm::vec3(1.0f, 0.7f, 0.4f)) {
    assets::PointLight l;
    l.position = p;
    l.radius = radius;
    l.color = color;
    return l;
}

} // namespace

TEST_CASE("point shadow faces: the major axis picks the face, the other two over it give the point") {
    struct Case { glm::vec3 d; std::uint32_t face; glm::vec2 ndc; };
    const Case cases[] = {
        {{10, 2, -5}, 0, {0.2f, -0.5f}}, {{-10, 2, -5}, 1, {0.2f, -0.5f}}, {{3, 8, 4}, 2, {0.375f, 0.5f}},
        {{3, -8, 4}, 3, {0.375f, 0.5f}}, {{1, -2, 4}, 4, {0.25f, -0.5f}}, {{1, -2, -4}, 5, {0.25f, -0.5f}},
    };
    for (const Case& c : cases) {
        PointShadowTexel t = point_shadow_face(c.d);
        CHECK(t.face == c.face);
        CHECK(t.ndc.x == doctest::Approx(c.ndc.x * kPointShadowFaceScale));
        CHECK(t.ndc.y == doctest::Approx(c.ndc.y * kPointShadowFaceScale));
    }
    // On the face's edge the point stays inside it, by the margin the filter needs.
    PointShadowTexel edge = point_shadow_face({5, 5, -5});
    CHECK(std::abs(edge.ndc.x) < 1.0f);
    CHECK(std::abs(edge.ndc.y) < 1.0f);
}

TEST_CASE("point shadow faces: a box must reach the padded projection on each face") {
    glm::vec3 light(0, 0, 0);
    // A box east of the light, above and below it.
    CHECK(box_reaches_face(light, 0, {5, -1, -1}, {6, 1, 1}));
    CHECK_FALSE(box_reaches_face(light, 1, {5, -1, -1}, {6, 1, 1}));
    CHECK_FALSE(box_reaches_face(light, 4, {5, -1, -1}, {6, 1, 1}));
    CHECK_FALSE(box_reaches_face(light, 5, {5, -1, -1}, {6, 1, 1}));
    CHECK(point_shadow_faces(light, {40, 1, 1}, {42, 2, 2}) == 1u);
    CHECK(point_shadow_faces(light, {-1, -1, -1}, {1, 1, 1}) == 0x3fu);
    // At a seam the smaller coordinate is just inside the 0.97 margin on its own face.
    CHECK(point_shadow_faces(light, {100, 98, 0}, {101, 99, 1}) == 0x05u);
    CHECK(point_shadow_faces(light, {-11, -11, 10}, {-10, -10, 11}) == 0x1au);
    // Check against lighting.glsl point_shadow_clip for points inside translated boxes.
    const glm::vec3 origin(13, -7, 24);
    for (int i = -5; i <= 5; ++i)
        for (int j = -5; j <= 5; ++j)
            for (int k = -5; k <= 5; ++k) {
                const glm::vec3 d(i, j, k);
                const glm::vec3 p = origin + d;
                const auto mask = point_shadow_faces(origin, p - glm::vec3(0.1f), p + glm::vec3(0.1f));
                for (int axis = 0; axis < 3; ++axis) {
                    const float along = std::abs(d[axis]);
                    const float transverse = std::max(std::abs(d[(axis + 1) % 3]), std::abs(d[(axis + 2) % 3]));
                    if (along > 0 && transverse * kPointShadowFaceScale <= along)
                        CHECK((mask & (1u << (axis * 2 + (d[axis] < 0 ? 1 : 0)))) != 0);
                }
            }
    // Wholly above it.
    CHECK_FALSE(box_reaches_face(light, 5, {-1, -1, 2}, {1, 1, 3}));
}

TEST_CASE("point caster lists include seams, guard bands and lights inside a caster") {
    const glm::vec3 light(2.0f, 7.0f, -10.0f);
    CHECK(point_shadow_faces(light, light, 1) == 63);
    CHECK(point_shadow_faces(light, light + glm::vec3(10, 0, 0), 1) == 1);
    CHECK(point_shadow_faces(light, light + glm::vec3(-10, 0, 0), 1) == 2);
    CHECK(point_shadow_faces(light, light + glm::vec3(10, 9.8f, 0), 0) == 5);
    CHECK(point_shadow_faces(light, light + glm::vec3(10, 8, 0), 1) == 5);
    CHECK(point_shadow_faces(light, light + glm::vec3(-10, 10, -10), 1) == 38);
    PointCasterLists lists;
    lists.add(42, 5);
    lists.add(43, 1);
    REQUIRE(lists[0].size() == 2);
    CHECK(lists[0][1] == 43);
    REQUIRE(lists[2].size() == 1);
    CHECK(lists[2][0] == 42);
    CHECK(lists[1].empty());
    lists.clear();
    CHECK(lists[0].empty());
    CHECK(lists[2].empty());
}

TEST_CASE("moving a fire keeps earlier authored shadow cubes") {
    std::vector<assets::PointLight> lights{light_at({0, 0, 10}, 60), light_at({100, 0, 10}, 60)};
    PointShadows shadows(2);
    const auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    shadows.mark_built(builds.front());
    REQUIRE(shadows.slots()[builds.front()].light == 0);
    lights.resize(1);
    shadows.refresh_lamps(lights, 1);
    CHECK(shadows.slots()[builds.front()].built);
    CHECK(shadows.update(lights, {}, 0.016f).empty());
}

TEST_CASE("point shadows: the brightest lights near the camera get the slots, nearest built first") {
    std::vector<assets::PointLight> lights = {
        light_at({0, 0, 10}, 60),         // at the camera
        light_at({100, 0, 10}, 60),       // near
        light_at({300, 0, 10}, 60),       // further
        light_at({2000, 0, 10}, 60),      // out of range
        light_at({20, 0, 10}, 3),         // too small to shadow
        light_at({50, 0, 10}, 60, glm::vec3(0.05f)), // dim
    };
    PointShadows shadows(2);
    auto builds = shadows.update(lights, glm::vec3(0.0f), 0.016f);
    std::vector<int> chosen;
    for (const auto& s : shadows.slots()) chosen.push_back(s.light);
    CHECK(std::find(chosen.begin(), chosen.end(), 0) != chosen.end());
    CHECK(std::find(chosen.begin(), chosen.end(), 1) != chosen.end());
    // One cube a frame (kPointShadowBuildsPerFrame), the nearest light's first, the other's the next frame.
    REQUIRE(builds.size() == 1);
    CHECK(shadows.slots()[builds[0]].light == 0);
    shadows.mark_built(builds[0]);
    builds = shadows.update(lights, glm::vec3(0.0f), 0.016f);
    REQUIRE(builds.size() == 1);
    CHECK(shadows.slots()[builds[0]].light == 1);
    shadows.mark_built(builds[0]);
    // Built, they fade in; nothing more to build while the camera stays.
    CHECK(shadows.update(lights, glm::vec3(0.0f), 0.1f).empty());
    CHECK(shadows.slots()[0].strength == doctest::Approx(0.4f + 0.064f).epsilon(1e-3));
}

TEST_CASE("point shadows: cutouts can animate color without changing the cached shadow") {
    assets::Image a{2, 1, assets::PixelFormat::RGBA8, {std::vector<std::byte>(8)}};
    a.mips[0][3] = std::byte{255};
    auto b = a;
    b.mips[0][0] = std::byte{128};
    CHECK(same_shadow_alpha(a, b));
    b.mips[0][7] = std::byte{1};
    CHECK_FALSE(same_shadow_alpha(a, b)); // even one alpha step can move the filtered edge
    b = a;
    b.format = assets::PixelFormat::BC1;
    CHECK_FALSE(same_shadow_alpha(a, b));
    b = a;
    b.mips.emplace_back(4);
    CHECK_FALSE(same_shadow_alpha(a, b));
}

TEST_CASE("point shadows: BC1 cutouts distinguish transparent index three from four-color mode") {
    assets::Image a{4, 4, assets::PixelFormat::BC1, {std::vector<std::byte>(8)}};
    a.mips[0][4] = std::byte{3}; // equal endpoints, texel zero transparent
    auto b = a;
    b.mips[0][2] = std::byte{1}; // second endpoint higher, still transparent
    CHECK(same_shadow_alpha(a, b));
    b.mips[0][4] = std::byte{2};
    CHECK_FALSE(same_shadow_alpha(a, b));
    b.mips[0][4] = std::byte{3};
    b.mips[0][0] = std::byte{2}; // first endpoint higher, index three now an opaque color
    CHECK_FALSE(same_shadow_alpha(a, b));

    a.mips[0].pop_back();
    CHECK_FALSE(same_shadow_alpha(a, a));
    a.width = a.height = 1024;
    a.mips[0].resize(assets::mip_size(a.format, a.width, a.height));
    CHECK_FALSE(same_shadow_alpha(a, a)); // a large replacement keeps the conservative refresh
}

TEST_CASE("point shadows: cutout frames refresh only affected cubes within the build budget") {
    const std::vector<assets::PointLight> lights = {light_at({5, 0, 10}, 60), light_at({30, 0, 10}, 60)};
    const ShadowCutout gears[] = {{200, 4}};
    PointShadows shadows(2);
    auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto first = builds.front();
    shadows.mark_built(first, 0, gears);
    CHECK_FALSE(shadows.cutout_refresh(199, 0));
    builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto second = builds.front();
    CHECK_FALSE(shadows.cutout_refresh(200, builds.size())); // the new light comes first
    shadows.mark_built(second);
    REQUIRE(shadows.update(lights, {}, 0.25f).empty());
    shadows.set_live(first, true);
    CHECK(shadows.cutout_refresh(200, 0) == first);
    shadows.mark_built(first, 200, gears);
    CHECK(shadows.slots()[first].live);
    CHECK(shadows.slots()[first].strength == doctest::Approx(1.0f));
    CHECK_FALSE(shadows.cutout_refresh(399, 0));
    CHECK_FALSE(shadows.cutout_refresh(1000, 0)); // a full cycle later
    // Two changed shadows, one spare build. Even a rapidly looping texture cannot monopolize it.
    shadows.mark_built(second, 200, gears);
    CHECK(shadows.cutout_refresh(400, 0) == second);
    shadows.mark_built(second, 400, gears);
    CHECK(shadows.cutout_refresh(600, 0) == first);
    shadows.reset();
    CHECK_FALSE(shadows.cutout_refresh(600, 0));
    shadows.resize(0);
    CHECK_FALSE(shadows.cutout_refresh(600, 0));
}

TEST_CASE("point shadows: a light keeps its slot against a slightly better one; a new zone empties them") {
    std::vector<assets::PointLight> lights = {light_at({0, 0, 0}, 60), light_at({120, 0, 0}, 60)};
    PointShadows shadows(1);
    shadows.update(lights, glm::vec3(55, 0, 0), 0.016f);
    REQUIRE(shadows.slots()[0].light == 0);
    shadows.mark_built(0);
    // The camera moves a little towards the other light: not enough to trade.
    shadows.update(lights, glm::vec3(62, 0, 0), 0.016f);
    CHECK(shadows.slots()[0].light == 0);
    CHECK(shadows.slots()[0].built);
    // Well past it, the other light takes the slot, to be built again.
    auto builds = shadows.update(lights, glm::vec3(160, 0, 0), 0.016f);
    CHECK(shadows.slots()[0].light == 1);
    CHECK_FALSE(shadows.slots()[0].built);
    CHECK(builds.size() == 1);
    shadows.reset();
    CHECK(shadows.slots()[0].light == -1);
}

TEST_CASE("point shadows: the scene lighting gets the built slots, their cubes, and fades with the distance") {
    std::vector<assets::PointLight> lights = {light_at({0, 0, 0}, 60), light_at({40, 0, 0}, 60)};
    PointShadows shadows(2);
    auto builds = shadows.update(lights, glm::vec3(0.0f), 0.016f);
    shadows.mark_built(builds[0]); // one built, one waiting
    shadows.update(lights, glm::vec3(0.0f), 1.0f);
    shadows.set_live(builds[0], true);
    SceneLighting lighting;
    shadows.apply(lighting, lights, glm::vec3(0.0f), 512);
    CHECK(lighting.point_shadow_params.x == 1.0f);
    CHECK(lighting.point_shadow_params.y == doctest::Approx(1.0f / 512.0f));
    std::uint32_t slot = builds[0];
    CHECK(glm::vec3(lighting.point_shadow_light[0]) ==
          lights[static_cast<std::size_t>(shadows.slots()[slot].light)].position);
    // Live: the slot's second cube, after the caches.
    CHECK(lighting.point_shadow_slot[0].x == static_cast<float>((2 + slot) * kPointShadowFaces));
    CHECK(lighting.point_shadow_slot[0].y == doctest::Approx(1.0f));
    // Far off, the shadow is faded out.
    shadows.apply(lighting, lights, glm::vec3(kPointShadowRange + 100.0f, 0, 0), 512);
    CHECK(lighting.point_shadow_params.x == 0.0f);
}

namespace {
game::LightSource source_at(glm::vec3 p, float radius, glm::vec3 color = glm::vec3(1.0f)) {
    game::LightSource l;
    l.position = p;
    l.radius = radius;
    l.color = color;
    return l;
}
} // namespace

TEST_CASE("point shadows: the moving lights' share of the slots") {
    CHECK(dynamic_shadow_slots(0).carried == 0);
    CHECK(dynamic_shadow_slots(2).carried == 0);
    CHECK(dynamic_shadow_slots(2).spells == 0);
    CHECK(dynamic_shadow_slots(3).carried == 1);
    CHECK(dynamic_shadow_slots(4).spells == 0);
    CHECK(dynamic_shadow_slots(5).spells == 1);
    CHECK(dynamic_shadow_slots(8).carried == 1);
    CHECK(dynamic_shadow_slots(8).spells == 2);
    PointShadows shadows(8);
    CHECK(shadows.total() == 8);
    CHECK(shadows.slot_count() == 5);
    CHECK(shadows.dynamic_slots().size() == 3);
    // The moving lights draw into the live cubes after the zone lights'.
    CHECK(shadows.dynamic_cube(0) == 10);
    CHECK(shadows.dynamic_cube(2) == 12);
}

TEST_CASE("point shadows: every allocated cube has one owner at every light count") {
    for (std::uint32_t slots = 0; slots <= kMaxPointShadows; ++slots) {
        PointShadows shadows(slots);
        std::vector<int> seen(point_shadow_cubes(slots));
        for (std::uint32_t i = 0; i < shadows.slot_count(); ++i) {
            ++seen.at(shadows.cube_of(i));
            shadows.set_live(i, true);
            ++seen.at(shadows.cube_of(i));
        }
        for (std::uint32_t k = 0; k < shadows.dynamic_slots().size(); ++k)
            ++seen.at(shadows.dynamic_cube(k));
        for (int count : seen) CHECK(count == 1);
    }
}

TEST_CASE("point shadows: the carried light and the brightest spells get the moving slots") {
    PointShadows shadows(8);
    DynamicShadowLights moving;
    moving.carried = source_at({1.5f, 2.25f, 4.0f}, 65.0f);
    moving.carrier = 77;
    moving.spells = {
        source_at({30, 0, 0}, 60, glm::vec3(0.2f)), // dim
        source_at({20, 0, 0}, 80),                   // bright
        source_at({2000, 0, 0}, 100),                // out of range
        source_at({10, 0, 0}, 4),                    // too small to shadow
        source_at({-40, 0, 0}, 70),                  // bright too
    };
    shadows.set_dynamic(moving, glm::vec3(0.0f));
    auto d = shadows.dynamic_slots();
    REQUIRE(d[0].used);
    CHECK(d[0].position == moving.carried->position);
    CHECK(d[0].skip_spawn == 77);
    CHECK_FALSE(d[0].skip_around);
    REQUIRE(d[1].used);
    REQUIRE(d[2].used);
    CHECK(d[1].position == glm::vec3(20, 0, 0));
    CHECK(d[2].position == glm::vec3(-40, 0, 0));
    CHECK(d[1].skip_around);
    CHECK(d[1].skip_spawn == 0);

    // The scene lighting holds them at the exact positions the light list has, in their live cubes, with no zone
    // light built.
    SceneLighting lighting;
    std::vector<assets::PointLight> none;
    shadows.apply(lighting, none, glm::vec3(0.0f), 512);
    REQUIRE(lighting.point_shadow_params.x == 3.0f);
    CHECK(glm::vec3(lighting.point_shadow_light[0]) == moving.carried->position);
    CHECK(lighting.point_shadow_light[0].w == 65.0f);
    CHECK(lighting.point_shadow_slot[0].x == static_cast<float>(shadows.dynamic_cube(0) * kPointShadowFaces));
    CHECK(lighting.point_shadow_slot[0].y == doctest::Approx(1.0f));

    // Next frame without a torch and with one spell: the slots follow.
    moving.carried.reset();
    moving.spells.resize(1);
    shadows.set_dynamic(moving, glm::vec3(0.0f));
    CHECK_FALSE(shadows.dynamic_slots()[0].used);
    CHECK(shadows.dynamic_slots()[1].used);
    CHECK_FALSE(shadows.dynamic_slots()[2].used);
    shadows.apply(lighting, none, glm::vec3(0.0f), 512);
    CHECK(lighting.point_shadow_params.x == 1.0f);
    shadows.reset();
    CHECK_FALSE(shadows.dynamic_slots()[1].used);
}

TEST_CASE("point shadows: overlapping bursts keep separate light but share one cube") {
    PointShadows shadows(8);
    DynamicShadowLights moving;
    moving.spells = {source_at({10, 0, 0}, 50), source_at({10.05f, 0, 0}, 50),
                     source_at({100, 0, 0}, 50)};
    shadows.set_dynamic(moving, {});
    SceneLighting lighting;
    lighting.params.y = 3;
    for (std::size_t i = 0; i < moving.spells.size(); ++i) {
        lighting.lights[i].position_radius = glm::vec4(moving.spells[i].position, 50);
        lighting.lights[i].color = glm::vec4(moving.spells[i].color, 0);
    }
    shadows.apply(lighting, {}, {}, 512);
    CHECK(lighting.point_shadow_params.x == 2.0f);
    CHECK(lighting.lights[0].color.w == 1.0f);
    CHECK(lighting.lights[1].color.w == 1.0f);
    CHECK(lighting.lights[2].color.w == 2.0f);
    CHECK(glm::vec3(lighting.lights[1].color) == moving.spells[1].color);
    moving.spells.resize(2);
    shadows.set_dynamic(moving, {});
    CHECK_FALSE(shadows.dynamic_slots()[2].used);
    moving.spells[1].radius = 55;
    shadows.set_dynamic(moving, {});
    CHECK(shadows.dynamic_slots()[2].used);
}

TEST_CASE("point shadows: disabled indoor lamps retire only static slots") {
    PointShadows shadows(8);
    const std::vector lamps{light_at({10, 0, 0}, 60)};
    const auto builds = shadows.update(lamps, {}, 0.25f, render::daylight(12, false, 0, 0, 1, 1));
    REQUIRE(builds.size() == 1);
    shadows.mark_built(builds.front());
    DynamicShadowLights moving;
    moving.spells.push_back(source_at({50, 0, 0}, 70));
    shadows.set_dynamic(moving, {});
    const auto dark = render::daylight(12, false, 0, 0, 1, 0);
    CHECK(shadows.update(lamps, {}, 0.25f, dark).empty());
    CHECK(shadows.caster_reach(lamps).count == 1);
    SceneLighting lighting;
    shadows.apply(lighting, lamps, {}, 512);
    CHECK(lighting.point_shadow_params.x == 1.0f);
    CHECK(lighting.point_shadow_light[0].x == 50.0f);
    // In daylight the baked term can remain visible even at 0% lamp strength.
    CHECK(shadows.update(lamps, {}, 0.25f, render::daylight(12, true, 0, 0, 1, 0)).size() == 1);
}

TEST_CASE("point shadows: few slots all go to the zone's lights") {
    PointShadows shadows(2);
    DynamicShadowLights moving;
    moving.carried = source_at({0, 0, 0}, 65.0f);
    shadows.set_dynamic(moving, glm::vec3(0.0f));
    CHECK(shadows.dynamic_slots().empty());
    SceneLighting lighting;
    std::vector<assets::PointLight> none;
    shadows.apply(lighting, none, glm::vec3(0.0f), 512);
    CHECK(lighting.point_shadow_params.x == 0.0f);
}

TEST_CASE("point shadows: shadow keys name the first light in the same place, as a brute-force search does") {
    std::vector<assets::PointLight> lights = {
        light_at({0, 0, 0}, 60),       // 1
        light_at({100, 0, 0}, 40),     // 2
        light_at({0.05f, 0, 0}, 60),   // the first, within a tenth: 1
        light_at({0, 0, 0}, 61),       // the first's place, another reach: 4
        light_at({100, 0.2f, 0}, 40),  // past a tenth of the second: 5
        light_at({100, 0, 0.09f}, 40), // the second: 2
    };
    // A crowd of lights on a few spots, some stacked, in no order.
    for (int i = 0; i < 300; ++i)
        lights.push_back(light_at({static_cast<float>((i * 37) % 11) * 0.06f, static_cast<float>(i % 3), 0.0f},
                                  50.0f + static_cast<float>(i % 2) * 0.005f));
    const std::vector<float> keys = point_shadow_keys(lights);
    REQUIRE(keys.size() == lights.size());
    CHECK(keys[0] == 1.0f);
    CHECK(keys[1] == 2.0f);
    CHECK(keys[2] == 1.0f);
    CHECK(keys[3] == 4.0f);
    CHECK(keys[4] == 5.0f);
    CHECK(keys[5] == 2.0f);
    for (std::size_t i = 0; i < lights.size(); ++i) {
        INFO("light " << i);
        // The brute force: the first light the shaders' test calls the same.
        std::size_t first = i;
        for (std::size_t j = 0; j < i; ++j)
            if (same_shadow_light(glm::vec4(lights[j].position, lights[j].radius),
                                  glm::vec4(lights[i].position, lights[i].radius))) {
                first = j;
                break;
            }
        CHECK(keys[i] == static_cast<float>(first + 1));
        CHECK(point_shadow_key(lights, i) == keys[i]);
    }
}

TEST_CASE("point shadows: repeated keys share one slot at the strongest score and retain the cache") {
    const glm::vec3 eye(0.0f);
    std::vector<assets::PointLight> lights(5, light_at(eye, 60));
    lights[0].color = glm::vec3(0.01f);
    lights[4].position.z = 0.05f;
    lights.push_back(light_at({80, 0, 0}, 60));
    lights.push_back(light_at({100, 0, 0}, 60));
    PointShadows shadows(2);
    const auto builds = shadows.update(lights, eye, 0.1f);
    REQUIRE(builds.size() == 1);
    const auto slot = builds.front();
    CHECK(shadows.slots()[slot].light == 0);
    CHECK(shadows.slots()[1 - slot].light == 5);
    CHECK_FALSE(shadows.caster_reach(lights).reaches(eye, 1));
    shadows.mark_built(slot);
    lights[4].color *= 2.0f;
    shadows.update(lights, eye, 0.1f);
    CHECK(shadows.slots()[slot].built);
    CHECK(shadows.slots()[slot].strength == doctest::Approx(0.4f));
    CHECK(shadows.caster_reach(lights).reaches({61, 0, 0}, 2));
    CHECK_FALSE(shadows.caster_reach(lights).reaches({63, 0, 0}, 2));
    shadows.reset();
    lights[4].position = {0, 15, 0};
    shadows.update(lights, eye, 0.1f);
    CHECK(shadows.slots()[0].light == 4);
    CHECK(shadows.slots()[1].light == 0);
}

TEST_CASE("point shadows: a zone light's entry holds its key; the scene's lights carry their entries") {
    std::vector<assets::PointLight> lights = {light_at({0, 0, 0}, 60), light_at({0, 0, 0}, 60)};
    PointShadows shadows(8); // 5 for the zone, the carried light's and the spells' after
    DynamicShadowLights moving;
    moving.carried = source_at({1.5f, 2.25f, 4.0f}, 65.0f);
    shadows.set_dynamic(moving, glm::vec3(0.0f));
    for (std::uint32_t b : shadows.update(lights, glm::vec3(0.0f), 0.016f)) shadows.mark_built(b);
    CHECK(shadows.update(lights, glm::vec3(0.0f), 1.0f).empty());
    SceneLighting lighting;
    // The scene's lights: the carried one first, a light the zone has, one with no shadow.
    lighting.params.y = 3.0f;
    lighting.lights[0].position_radius = glm::vec4(moving.carried->position, 65.0f);
    lighting.lights[1].position_radius = glm::vec4(0.0f, 0.0f, 0.05f, 60.0f);
    lighting.lights[2].position_radius = glm::vec4(500.0f, 0.0f, 0.0f, 60.0f);
    lighting.lights[2].color.w = 7.0f; // an old tag goes
    shadows.apply(lighting, lights, glm::vec3(0.0f), 512);
    // Both zone lights share a cube, followed by the carried light.
    REQUIRE(lighting.point_shadow_params.x == 2.0f);
    CHECK(lighting.point_shadow_slot[0].z == 1.0f);
    CHECK(lighting.point_shadow_slot[1].z == 0.0f); // a moving light has no key
    CHECK(glm::vec3(lighting.point_shadow_light[1]) == moving.carried->position);
    CHECK(lighting.lights[0].color.w == 2.0f);
    CHECK(lighting.lights[1].color.w == 1.0f); // the first entry in its place
    CHECK(lighting.lights[2].color.w == 0.0f);
    // Lights past the count are left alone.
    lighting.lights[3].color.w = 5.0f;
    tag_shadowed_lights(lighting);
    CHECK(lighting.lights[3].color.w == 5.0f);
}
