// render/point_shadows.h: the cube faces, the choice of lights and the caches as occluders.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <span>
#include <vector>

#include "assets/model.h"
#include "assets/texture.h"
#include "render/camera.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"
#include "render/temporal.h"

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

TEST_CASE("point shadows: a character beside a light casts from nearer than one standing in it") {
    const glm::vec3 light(10.0f, -20.0f, 5.0f);
    const float inside = 3.5f; // a human's
    const auto near_at = [&](float apart, float up) {
        return actor_shadow_near(light, light + glm::vec3(0.6f * apart, 0.8f * apart, up), inside);
    };
    // In the light, at any height: the lamps' own distance.
    CHECK(near_at(0.0f, 0.0f) == kPointShadowNear);
    CHECK(near_at(kActorShadowInside * inside * 0.99f, -4.0f) == kPointShadowNear);
    // Two units from a campfire and further: the small one.
    CHECK(near_at(2.0f, -1.0f) == doctest::Approx(kActorShadowNear));
    CHECK(near_at(40.0f, 0.0f) == doctest::Approx(kActorShadowNear));
    // Walking up to it nothing jumps.
    float last = near_at(3.0f, 0.0f);
    for (float apart = 3.0f; apart >= 0.0f; apart -= 0.01f) {
        const float now = near_at(apart, 0.0f);
        CHECK(now >= last - 1e-5f);
        CHECK(now - last < 0.06f);
        last = now;
    }
    // A model with no size, or none that can be measured, keeps the lamps' distance.
    CHECK(actor_shadow_near(light, light + glm::vec3(9.0f, 0.0f, 0.0f), 0.0f) == kPointShadowNear);
    CHECK(actor_shadow_near(light, light + glm::vec3(9.0f, 0.0f, 0.0f), std::numeric_limits<float>::quiet_NaN()) ==
          kPointShadowNear);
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
    // One cube under way at a time (kPointShadowFacesPerFrame faces a frame), the nearest light's first, the
    // other's once it is built.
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

TEST_CASE("lamp shadow entries: each light's first entry holding its key, none for the rest") {
    // Lights 0 and 2 share key 1 (one spot), light 1 has key 2, light 3 none, light 4 key 5.
    const std::vector<float> keys{1.0f, 2.0f, 1.0f, 0.0f, 5.0f};
    const LampShadowEntries entries(keys);
    SceneLighting lighting;
    // Entry 0 a moving light (key 0), 1 key 2, 2 key 1, 3 key 1 again (only the first counts), 4 past the count.
    lighting.point_shadow_slot[1].z = 2.0f;
    lighting.point_shadow_slot[2].z = 1.0f;
    lighting.point_shadow_slot[3].z = 1.0f;
    lighting.point_shadow_slot[4].z = 5.0f;
    lighting.point_shadow_params.x = 4.0f;
    std::vector<std::int32_t> out(keys.size(), kNoLampShadow);
    std::vector<std::uint32_t> written;
    entries.fill(lighting, out, written);
    CHECK(out == std::vector<std::int32_t>{2, 1, 2, kNoLampShadow, kNoLampShadow});
    CHECK(written.size() == 3);

    // The next fill clears what the last one wrote.
    lighting.point_shadow_slot[0].z = 5.0f;
    lighting.point_shadow_params.x = 1.0f;
    entries.fill(lighting, out, written);
    CHECK(out == std::vector<std::int32_t>{kNoLampShadow, kNoLampShadow, kNoLampShadow, kNoLampShadow, 0});
    REQUIRE(written.size() == 1);
    CHECK(written[0] == 4);

    lighting.point_shadow_params.x = 0.0f;
    entries.fill(lighting, out, written);
    CHECK(std::all_of(out.begin(), out.end(), [](std::int32_t e) { return e == kNoLampShadow; }));
    CHECK(written.empty());
}

namespace {

// An occluder of one depth everywhere (point_shadow_occluder's layout), and the index of a face's cell.
std::vector<float> flat_occluder(float depth) {
    return std::vector<float>(kPointShadowOccluderSize, depth);
}
std::size_t occluder_cell(std::uint32_t face, std::uint32_t x, std::uint32_t y) {
    return (std::size_t{face} * kPointShadowOccluderCells + y) * kPointShadowOccluderCells + x;
}
// The cell a direction from the light falls in, as the shaders sample it (uv = ndc * 0.5 + 0.5).
std::size_t cell_of(const glm::vec3& d) {
    const PointShadowTexel t = point_shadow_face(d);
    const glm::vec2 uv = t.ndc * 0.5f + 0.5f;
    const auto cells = static_cast<float>(kPointShadowOccluderCells);
    return occluder_cell(t.face, static_cast<std::uint32_t>(uv.x * cells), static_cast<std::uint32_t>(uv.y * cells));
}

} // namespace

TEST_CASE("point shadow occluder: each cell keeps the farthest depth of its texels, faces and rows in order") {
    constexpr std::uint32_t kSize = kPointShadowOccluderCells * 2; // two texels a cell each way
    constexpr std::size_t kFace = std::size_t{kSize} * kSize;
    std::vector<float> depths(kFace * kPointShadowFaces, 0.25f);
    depths[3 * kFace + 5 * kSize + 7] = 0.75f; // face 3, row 5, column 7: cell (3, 2)
    depths[kFace - 1] = std::nanf("");         // face 0's last texel
    std::vector<std::byte> bytes(depths.size() * sizeof(float));
    std::memcpy(bytes.data(), depths.data(), bytes.size());
    const auto occluder = point_shadow_occluder(bytes, kSize, false);
    REQUIRE(occluder.size() == kPointShadowOccluderSize);
    CHECK(occluder[occluder_cell(3, 3, 2)] == 0.75f);
    CHECK(occluder[occluder_cell(3, 2, 3)] == 0.25f);
    CHECK(occluder[occluder_cell(0, 0, 0)] == 0.25f);
    CHECK(std::isinf(occluder[occluder_cell(0, kPointShadowOccluderCells - 1, kPointShadowOccluderCells - 1)]));

    std::vector<std::uint16_t> unorm(kFace * kPointShadowFaces, 0);
    unorm[kFace + 1] = 65535; // face 1, row 0, column 1: cell (0, 0)
    std::vector<std::byte> packed(unorm.size() * sizeof(std::uint16_t));
    std::memcpy(packed.data(), unorm.data(), packed.size());
    const auto d16 = point_shadow_occluder(packed, kSize, true);
    REQUIRE(d16.size() == kPointShadowOccluderSize);
    CHECK(d16[occluder_cell(1, 0, 0)] == 1.0f);
    CHECK(d16[occluder_cell(1, 1, 0)] == 0.0f);

    // A size the cells do not divide, or too few texels: no occluder.
    CHECK(point_shadow_occluder(bytes, kSize + 1, false).empty());
    CHECK(point_shadow_occluder(std::span(bytes).first(bytes.size() - 1), kSize, false).empty());
}

TEST_CASE("point shadow occluder: 16-bit cells as the farthest texel's depth, exactly, at 512 texels a side") {
    constexpr std::uint32_t kSize = 512;
    constexpr std::size_t kFace = std::size_t{kSize} * kSize;
    std::vector<std::uint16_t> unorm(kFace * kPointShadowFaces);
    std::uint32_t seed = 12345; // a fixed spread of depths, near and far, in every cell
    for (auto& d : unorm) {
        seed = seed * 1664525u + 1013904223u;
        d = static_cast<std::uint16_t>(seed >> 16);
    }
    std::vector<std::byte> packed(unorm.size() * sizeof(std::uint16_t));
    std::memcpy(packed.data(), unorm.data(), packed.size());
    // Each texel turned to a depth first and the farthest kept: the rule the cells must match to the bit.
    constexpr std::uint32_t per_cell = kSize / kPointShadowOccluderCells;
    std::vector<float> expected(kPointShadowOccluderSize, 0.0f);
    for (std::uint32_t face = 0; face < kPointShadowFaces; ++face)
        for (std::uint32_t y = 0; y < kSize; ++y)
            for (std::uint32_t x = 0; x < kSize; ++x) {
                float& cell = expected[occluder_cell(face, x / per_cell, y / per_cell)];
                cell = std::max(cell, static_cast<float>(unorm[face * kFace + std::size_t{y} * kSize + x]) / 65535.0f);
            }
    const auto occluder = point_shadow_occluder(packed, kSize, true);
    REQUIRE(occluder.size() == expected.size());
    CHECK(occluder == expected);
}

TEST_CASE("point shadow occluder: a caster is hidden only behind every cell it can touch") {
    const glm::vec3 light(10, 20, 30);
    constexpr float kRadius = 100.0f;
    auto wall = flat_occluder(0.5f); // a wall all round, 50 units out
    // Behind the wall, before it, and with the light inside it.
    CHECK(point_shadow_hidden(wall, light, kRadius, light + glm::vec3(80, 0, 0), 4.0f));
    CHECK_FALSE(point_shadow_hidden(wall, light, kRadius, light + glm::vec3(30, 0, 0), 4.0f));
    CHECK_FALSE(point_shadow_hidden(wall, light, kRadius, light + glm::vec3(3, 0, 0), 4.0f));
    // Just past the wall: the pad and the margin keep it.
    CHECK_FALSE(point_shadow_hidden(wall, light, kRadius, light + glm::vec3(54.2f, 0, 0), 4.0f));
    CHECK_FALSE(point_shadow_hidden({}, light, kRadius, light + glm::vec3(80, 0, 0), 4.0f));

    // A gap in the wall where the caster projects, in its cell or the next, opens it; one across the face does not.
    // The test's cells follow the shaders' face mapping (point_shadow_face), rows from z on the x faces.
    const glm::vec3 d(80, 0, 40);
    auto gap = wall;
    gap[cell_of(d)] = 1.0f;
    CHECK_FALSE(point_shadow_hidden(gap, light, kRadius, light + d, 4.0f));
    gap = wall;
    gap[cell_of(d) + kPointShadowOccluderCells] = 1.0f; // the row below
    CHECK_FALSE(point_shadow_hidden(gap, light, kRadius, light + d, 4.0f));
    gap = wall;
    gap[cell_of(glm::vec3(80, 0, -40))] = 1.0f; // mirrored in z: far from it
    CHECK(point_shadow_hidden(gap, light, kRadius, light + d, 4.0f));
    gap = wall;
    gap[cell_of(glm::vec3(-80, 0, 40))] = 1.0f; // the opposite face
    CHECK(point_shadow_hidden(gap, light, kRadius, light + d, 4.0f));

    // Across a seam both faces count.
    const glm::vec3 seam(70, 70, 0);
    gap = wall;
    gap[cell_of(seam + glm::vec3(-1, 1, 0))] = 1.0f; // on the +y face
    CHECK(point_shadow_faces(light, light + seam, 4.0f) == ((1u << 0) | (1u << 2)));
    CHECK_FALSE(point_shadow_hidden(gap, light, kRadius, light + seam, 4.0f));
    CHECK(point_shadow_hidden(wall, light, kRadius, light + seam, 4.0f));
}

TEST_CASE("point shadows: a cache's occluder belongs to the drawing it was read from") {
    const std::vector<assets::PointLight> lights = {light_at({5, 0, 10}, 60)};
    const ShadowCutout gears[] = {{200, 4}};
    PointShadows shadows(1);
    CHECK_FALSE(shadows.unread_slot());
    auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto slot = builds.front();
    shadows.mark_built(slot, 0, gears);
    CHECK(shadows.unread_slot() == slot);
    const auto first = shadows.slots()[slot].build;
    CHECK(first != 0);
    CHECK(shadows.occluder(slot, 0).empty());
    shadows.set_occluder(first, flat_occluder(0.5f));
    CHECK_FALSE(shadows.unread_slot());
    CHECK(shadows.occluder(slot, 199).size() == kPointShadowOccluderSize);
    CHECK(shadows.occluder(slot, 200).empty()); // a cutout changed: the cache may be redrawn this frame
    // Redrawn: the old read is stale, its late arrival dropped.
    shadows.mark_built(slot, 200, gears);
    CHECK(shadows.slots()[slot].build != first);
    CHECK(shadows.unread_slot() == slot);
    shadows.set_occluder(first, flat_occluder(0.5f));
    CHECK(shadows.occluder(slot, 200).empty());
    shadows.set_occluder(shadows.slots()[slot].build, flat_occluder(0.5f));
    CHECK(shadows.occluder(slot, 200).size() == kPointShadowOccluderSize);
    shadows.reset();
    CHECK(shadows.occluder(slot, 200).empty());
    CHECK_FALSE(shadows.unread_slot());
}

TEST_CASE("point shadows: a new cube takes three frames and nothing reads it before the sixth face") {
    const std::vector<assets::PointLight> lights = {light_at({0, 0, 10}, 60)};
    const ShadowCutout gears[] = {{200, 4}};
    PointShadows shadows(1);
    auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto slot = builds.front();
    CHECK(shadows.slots()[slot].light == 0);
    CHECK_FALSE(shadows.slots()[slot].built);
    CHECK(shadows.update(lights, {}, 0.016f) == builds); // stays the cube under way until built
    SceneLighting lighting;
    shadows.apply(lighting, lights, {}, 512);
    CHECK(lighting.point_shadow_params.x == 0.0f);
    CHECK_FALSE(shadows.caster_reach(lights).reaches({0, 0, 10}, 1));
    CHECK_FALSE(shadows.unread_slot());
    for (std::uint32_t frame = 0; frame < 3; ++frame) {
        const auto faces = shadows.next_cube_faces(frame == 0 ? 310 : 510);
        REQUIRE(faces);
        CHECK(faces->slot == slot);
        CHECK(faces->first_face == frame * kPointShadowFacesPerFrame);
        CHECK(faces->count == kPointShadowFacesPerFrame);
        CHECK_FALSE(faces->refresh);
        shadows.finish_cube_faces(faces->count, gears);
        if (frame < 2) {
            CHECK_FALSE(shadows.slots()[slot].built);
            shadows.apply(lighting, lights, {}, 512);
            CHECK(lighting.point_shadow_params.x == 0.0f);
            CHECK_FALSE(shadows.unread_slot());
            CHECK(shadows.occluder(slot, 310).empty());
        }
    }
    CHECK(shadows.slots()[slot].built);
    CHECK(shadows.slots()[slot].texture_ms == 310); // the start clock, not the last frame's
    CHECK(shadows.unread_slot() == slot);
    CHECK(shadows.update(lights, {}, 0.016f).empty());
    CHECK(shadows.cutout_refresh(510, 0) == slot); // the cutout changed since the start
}

TEST_CASE("point shadows: several lamps build one cube at a time, nearest first") {
    const std::vector<assets::PointLight> lights = {
        light_at({200, 0, 0}, 60), // far
        light_at({0, 0, 0}, 60),   // nearest
        light_at({100, 0, 0}, 60), // middle
    };
    PointShadows shadows(3);
    auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto first = builds.front();
    CHECK(shadows.slots()[first].light == 1);
    for (std::uint32_t frame = 0; frame < 3; ++frame) {
        CHECK(shadows.update(lights, {}, 0.016f) == builds);
        const auto faces = shadows.next_cube_faces(0);
        REQUIRE(faces);
        CHECK(faces->slot == first);
        CHECK(faces->first_face == frame * kPointShadowFacesPerFrame);
        shadows.finish_cube_faces(faces->count);
    }
    CHECK(shadows.slots()[first].built);
    builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto second = builds.front();
    CHECK(second != first);
    CHECK(shadows.slots()[second].light == 2);
    const auto faces = shadows.next_cube_faces(0);
    REQUIRE(faces);
    CHECK(faces->slot == second);
    CHECK(faces->first_face == 0);
    CHECK(faces->count == kPointShadowFacesPerFrame);
}

TEST_CASE("point shadows: behind the loading screen a cube draws all six faces a frame") {
    const std::vector<assets::PointLight> lights = {light_at({0, 0, 10}, 60)};
    PointShadows shadows(1);
    shadows.set_all_faces_per_frame(true);
    REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
    const auto faces = shadows.next_cube_faces(100);
    REQUIRE(faces);
    CHECK(faces->first_face == 0);
    CHECK(faces->count == kPointShadowFaces);
    shadows.finish_cube_faces(faces->count);
    CHECK(shadows.slots()[faces->slot].built);
    CHECK(shadows.slots()[faces->slot].texture_ms == 100);
    CHECK(shadows.update(lights, {}, 0.016f).empty());
}

TEST_CASE("point shadows: a refresh keeps the slot in use, copies whole and drops its occluder until read anew") {
    const std::vector<assets::PointLight> lights = {light_at({5, 0, 10}, 60)};
    const ShadowCutout gears[] = {{200, 4}};
    PointShadows shadows(1);
    auto builds = shadows.update(lights, {}, 0.016f);
    REQUIRE(builds.size() == 1);
    const auto slot = builds.front();
    for (int frame = 0; frame < 3; ++frame) {
        const auto faces = shadows.next_cube_faces(100);
        REQUIRE(faces);
        shadows.finish_cube_faces(faces->count, gears);
    }
    REQUIRE(shadows.slots()[slot].built);
    const auto old_build = shadows.slots()[slot].build;
    shadows.set_occluder(old_build, flat_occluder(0.5f));
    CHECK(shadows.occluder(slot, 199).size() == kPointShadowOccluderSize);
    shadows.set_live(slot, true);
    const auto cube = shadows.cube_of(slot);
    // The cutout changed at 300: its cube is refreshed while the slot stays in use.
    CHECK(shadows.cutout_refresh(300, 0) == slot);
    CHECK(shadows.slots()[slot].built);
    CHECK(shadows.slots()[slot].touched.whole);
    CHECK(shadows.occluder(slot, 300).empty());
    CHECK(shadows.cube_of(slot) == cube);
    const auto under_way = shadows.update(lights, {}, 0.016f); // the refresh still holds the settle
    REQUIRE(under_way.size() == 1);
    CHECK(under_way.front() == slot);
    const auto first = shadows.next_cube_faces(300);
    REQUIRE(first);
    CHECK(first->refresh);
    CHECK(first->slot == slot);
    CHECK(first->first_face == 0);
    CHECK(shadows.slots()[slot].touched.whole);
    CHECK(shadows.occluder(slot, 300).empty());
    shadows.finish_cube_faces(first->count, gears);
    // Every frame that redraws a cache face copies the live cube whole and keeps the slot in use.
    shadows.set_touched(slot, PointShadowTouched::none(256));
    const auto second = shadows.next_cube_faces(300);
    REQUIRE(second);
    CHECK(second->first_face == kPointShadowFacesPerFrame);
    CHECK(shadows.slots()[slot].touched.whole);
    CHECK(shadows.slots()[slot].built);
    CHECK(shadows.occluder(slot, 300).empty());
    shadows.finish_cube_faces(second->count, gears);
    // A frame that never ran starts the refresh again at face 0, still built and whole.
    shadows.sync_frames(1);
    const auto again = shadows.next_cube_faces(310);
    REQUIRE(again);
    CHECK(again->refresh);
    CHECK(again->first_face == 0);
    CHECK(shadows.slots()[slot].built);
    CHECK(shadows.slots()[slot].touched.whole);
    CHECK(shadows.occluder(slot, 310).empty());
    for (std::uint32_t frame = 0; frame < 3; ++frame) {
        const auto faces = frame == 0 ? again : shadows.next_cube_faces(510);
        REQUIRE(faces);
        CHECK(faces->first_face == frame * kPointShadowFacesPerFrame);
        CHECK(faces->count == kPointShadowFacesPerFrame);
        shadows.finish_cube_faces(faces->count, gears);
    }
    // Finished once, with the clock of the start (310), and its occluder not used until read back anew.
    CHECK(shadows.slots()[slot].texture_ms == 310);
    CHECK(shadows.slots()[slot].build != old_build);
    CHECK(shadows.occluder(slot, 310).empty());
    CHECK(shadows.unread_slot() == slot);
    shadows.set_occluder(old_build, flat_occluder(0.5f));
    CHECK(shadows.occluder(slot, 310).empty());
    shadows.set_occluder(shadows.slots()[slot].build, flat_occluder(0.5f));
    CHECK(shadows.occluder(slot, 310).size() == kPointShadowOccluderSize);
    CHECK(shadows.occluder(slot, 510).empty()); // a cutout changed since the start counts as changed
    CHECK(shadows.cutout_refresh(510, 0) == slot);
}

TEST_CASE("point shadows: work cut short starts again at face 0") {
    const std::vector<assets::PointLight> lights = {light_at({0, 0, 0}, 60)};
    auto started = [](PointShadows& shadows, const std::vector<assets::PointLight>& ls, glm::vec3 camera = {}) {
        auto builds = shadows.update(ls, camera, 0.016f);
        REQUIRE(builds.size() == 1);
        const auto faces = shadows.next_cube_faces(10);
        REQUIRE(faces);
        REQUIRE(faces->first_face == 0);
        REQUIRE(faces->count == kPointShadowFacesPerFrame);
        shadows.finish_cube_faces(faces->count);
        return builds.front();
    };
    auto expect_face_zero = [](PointShadows& shadows, std::optional<std::uint32_t> slot = std::nullopt) {
        const auto faces = shadows.next_cube_faces(20);
        REQUIRE(faces);
        CHECK(faces->first_face == 0);
        CHECK(faces->count == kPointShadowFacesPerFrame);
        CHECK_FALSE(faces->refresh);
        CHECK_FALSE(shadows.slots()[faces->slot].built);
        if (slot) CHECK(faces->slot == *slot);
    };
    SUBCASE("slot given to another light") {
        const std::vector<assets::PointLight> two = {light_at({0, 0, 0}, 60), light_at({120, 0, 0}, 60)};
        PointShadows shadows(1);
        const auto slot = started(shadows, two);
        CHECK(shadows.slots()[slot].light == 0);
        CHECK(shadows.update(two, {160, 0, 0}, 0.016f).size() == 1);
        CHECK(shadows.slots()[slot].light == 1);
        expect_face_zero(shadows, slot);
    }
    SUBCASE("reset") {
        PointShadows shadows(1);
        started(shadows, lights);
        shadows.reset();
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("resize") {
        PointShadows shadows(1);
        started(shadows, lights);
        shadows.resize(1);
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("refresh_lamps") {
        PointShadows shadows(1);
        started(shadows, lights);
        shadows.refresh_lamps(lights, 0);
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("refresh_lamps past the lamp keeps a new cube under way and restarts it") {
        PointShadows shadows(1);
        started(shadows, lights);
        CHECK(shadows.slots()[0].light == 0);
        shadows.refresh_lamps(lights, 1);
        CHECK(shadows.slots()[0].light == 0);
        expect_face_zero(shadows, 0);
    }
    SUBCASE("refresh_lamps past the lamp restarts a refresh under way at face 0") {
        const ShadowCutout gears[] = {{200, 4}};
        PointShadows shadows(1);
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        for (int frame = 0; frame < 3; ++frame) {
            const auto faces = shadows.next_cube_faces(100);
            REQUIRE(faces);
            shadows.finish_cube_faces(faces->count, gears);
        }
        REQUIRE(shadows.slots()[0].built);
        CHECK(shadows.cutout_refresh(300, 0) == 0);
        const auto first = shadows.next_cube_faces(300);
        REQUIRE(first);
        REQUIRE(first->refresh);
        shadows.finish_cube_faces(first->count, gears);
        shadows.refresh_lamps(lights, 1);
        CHECK(shadows.slots()[0].built);
        CHECK(shadows.slots()[0].light == 0);
        CHECK(shadows.occluder(0, 300).empty());
        const auto again = shadows.next_cube_faces(310);
        REQUIRE(again);
        CHECK(again->refresh);
        CHECK(again->slot == 0);
        CHECK(again->first_face == 0);
        CHECK(again->count == kPointShadowFacesPerFrame);
        CHECK(shadows.slots()[0].built);
        CHECK(shadows.slots()[0].touched.whole);
        CHECK(shadows.occluder(0, 310).empty());
    }
    SUBCASE("new map") {
        PointShadows shadows(1);
        started(shadows, lights);
        shadows.new_map(1);
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("zone lamps off") {
        PointShadows shadows(1);
        started(shadows, lights);
        const auto dark = render::daylight(12, false, 0, 0, 1, 0);
        CHECK(shadows.update(lights, {}, 0.016f, dark).empty());
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f, render::daylight(12, false, 0, 0, 1, 1)).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("lamp out of range") {
        PointShadows shadows(1);
        started(shadows, lights);
        CHECK(shadows.update(lights, {kPointShadowRange + 100.0f, 0, 0}, 0.016f).empty());
        CHECK_FALSE(shadows.next_cube_faces(20));
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        expect_face_zero(shadows);
    }
    SUBCASE("abandoned frame") {
        PointShadows shadows(1);
        started(shadows, lights);
        shadows.sync_frames(1);
        expect_face_zero(shadows);
    }
}

TEST_CASE("point shadows: a frame that never ran after the sixth face starts the cube again") {
    const std::vector<assets::PointLight> lights = {light_at({0, 0, 0}, 60)};
    const ShadowCutout gears[] = {{200, 4}};
    SUBCASE("a new cube") {
        PointShadows shadows(1);
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        for (int frame = 0; frame < 3; ++frame) {
            const auto faces = shadows.next_cube_faces(100);
            REQUIRE(faces);
            shadows.finish_cube_faces(faces->count, gears);
        }
        REQUIRE(shadows.slots()[0].built);
        shadows.sync_frames(1);
        CHECK_FALSE(shadows.slots()[0].built);
        const auto faces = shadows.next_cube_faces(200);
        REQUIRE(faces);
        CHECK_FALSE(faces->refresh);
        CHECK(faces->slot == 0);
        CHECK(faces->first_face == 0);
        CHECK(faces->count == kPointShadowFacesPerFrame);
    }
    SUBCASE("a refresh") {
        PointShadows shadows(1);
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        for (int frame = 0; frame < 3; ++frame) {
            const auto faces = shadows.next_cube_faces(100);
            REQUIRE(faces);
            shadows.finish_cube_faces(faces->count, gears);
        }
        REQUIRE(shadows.slots()[0].built);
        CHECK(shadows.cutout_refresh(300, 0) == 0);
        for (int frame = 0; frame < 3; ++frame) {
            const auto faces = shadows.next_cube_faces(300);
            REQUIRE(faces);
            REQUIRE(faces->refresh);
            shadows.finish_cube_faces(faces->count, gears);
        }
        shadows.set_occluder(shadows.slots()[0].build, flat_occluder(0.5f));
        REQUIRE(shadows.slots()[0].built);
        shadows.sync_frames(1);
        CHECK(shadows.slots()[0].built);
        CHECK(shadows.occluder(0, 310).empty());
        const auto faces = shadows.next_cube_faces(310);
        REQUIRE(faces);
        CHECK(faces->refresh);
        CHECK(faces->slot == 0);
        CHECK(faces->first_face == 0);
        CHECK(faces->count == kPointShadowFacesPerFrame);
        CHECK(shadows.slots()[0].built);
        CHECK(shadows.slots()[0].touched.whole);
        CHECK(shadows.occluder(0, 310).empty());
    }
    SUBCASE("a submitted frame") {
        PointShadows shadows(1);
        REQUIRE(shadows.update(lights, {}, 0.016f).size() == 1);
        for (int frame = 0; frame < 3; ++frame) {
            const auto faces = shadows.next_cube_faces(100);
            REQUIRE(faces);
            shadows.finish_cube_faces(faces->count, gears);
        }
        REQUIRE(shadows.slots()[0].built);
        shadows.sync_frames(0); // the frame that finished it was submitted
        shadows.sync_frames(1); // a later frame was abandoned
        CHECK(shadows.slots()[0].built);
        CHECK_FALSE(shadows.next_cube_faces(200));
    }
}

namespace {

// Where a point (from the light) lands in face `face`, `size` texels a side, as point_shadow_clip and the viewport put
// it; false when it lies behind the face's near plane.
bool face_texel(std::uint32_t face, const glm::vec3& d, std::uint32_t size, glm::vec2& texel) {
    const std::uint32_t axis = face / 2;
    const float along = face % 2 == 0 ? d[axis] : -d[axis];
    if (!(along > 0.25f)) return false;
    const glm::vec2 xy = axis == 0 ? glm::vec2(d.y, d.z) : axis == 1 ? glm::vec2(d.x, d.z) : glm::vec2(d.x, d.y);
    texel = (xy * kPointShadowFaceScale / along * 0.5f + 0.5f) * static_cast<float>(size);
    return true;
}

} // namespace

TEST_CASE("Point shadows: a caster's box holds what it can draw into a face") {
    constexpr std::uint32_t kSize = 512;
    const glm::vec3 lo(6.0f, -3.0f, -9.0f), hi(14.0f, 2.0f, -4.0f);
    for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
        CAPTURE(face);
        const PointShadowRect r = point_shadow_face_rect(face, lo, hi, kSize);
        CHECK(r.x1 <= kSize);
        CHECK(r.y1 <= kSize);
        // Every corner and a grid through the box lands inside, half a texel or more in from the rectangle's edges
        // (the pad) where the edge is not the face's.
        constexpr int kSteps = 8;
        for (int i = 0; i <= kSteps; ++i)
            for (int j = 0; j <= kSteps; ++j)
                for (int k = 0; k <= kSteps; ++k) {
                    const glm::vec3 t = glm::vec3(i, j, k) / static_cast<float>(kSteps);
                    glm::vec2 texel;
                    if (!face_texel(face, lo + (hi - lo) * t, kSize, texel)) continue;
                    const float side = static_cast<float>(kSize);
                    if (texel.x < 0.0f || texel.y < 0.0f || texel.x >= side || texel.y >= side) continue;
                    constexpr float kSlack = 0.5f;
                    CHECK((r.x0 == 0 || texel.x >= static_cast<float>(r.x0) + kSlack));
                    CHECK((r.x1 == kSize || texel.x <= static_cast<float>(r.x1) - kSlack));
                    CHECK((r.y0 == 0 || texel.y >= static_cast<float>(r.y0) + kSlack));
                    CHECK((r.y1 == kSize || texel.y <= static_cast<float>(r.y1) - kSlack));
                }
    }
    // In front of +x, a small box takes a small part of the face.
    const PointShadowRect front = point_shadow_face_rect(0, glm::vec3(10, -1, -1), glm::vec3(12, 1, 1), kSize);
    CHECK(front.x1 - front.x0 < kSize / 8);
    CHECK(front.y1 - front.y0 < kSize / 8);
    // A box reaching the face's near plane, or with no number in it, takes the whole face.
    const PointShadowRect across = point_shadow_face_rect(0, glm::vec3(-1, -1, -1), glm::vec3(5, 1, 1), kSize);
    CHECK(across.x0 == 0);
    CHECK(across.y0 == 0);
    CHECK(across.x1 == kSize);
    CHECK(across.y1 == kSize);
    const float nan = std::nanf("");
    const PointShadowRect unknown = point_shadow_face_rect(0, glm::vec3(nan), glm::vec3(1.0f), kSize);
    CHECK(unknown.x1 == kSize);
    CHECK(unknown.y1 == kSize);
}

TEST_CASE("Point shadows: what a live cube's drawing touched") {
    PointShadowRect r;
    CHECK(r.empty());
    r.merge({4, 5, 10, 12});
    CHECK(r.x0 == 4);
    CHECK(r.y1 == 12);
    r.merge({1, 8, 6, 20});
    CHECK(r.x0 == 1);
    CHECK(r.y0 == 5);
    CHECK(r.x1 == 10);
    CHECK(r.y1 == 20);
    r.merge({});
    CHECK(r.x1 == 10);

    CHECK(PointShadowTouched{}.whole);
    PointShadowTouched touched = PointShadowTouched::none(256);
    CHECK_FALSE(touched.whole);
    for (const auto& face : touched.faces) CHECK(face.empty());
    touched.add(0, glm::vec3(10, -1, -1), glm::vec3(12, 1, 1));
    CHECK_FALSE(touched.faces[0].empty());
    CHECK(touched.faces[1].empty());
    touched.add(kPointShadowFaces, glm::vec3(10, -1, -1), glm::vec3(12, 1, 1));
    CHECK(touched.whole);

    // A slot's live cube is copied whole after its cache is drawn, or when a frame was dropped.
    PointShadows shadows(8);
    REQUIRE(shadows.slot_count() > 0);
    CHECK(shadows.slots()[0].touched.whole);
    shadows.set_touched(0, PointShadowTouched::none(256));
    CHECK_FALSE(shadows.slots()[0].touched.whole);
    shadows.mark_built(0);
    CHECK(shadows.slots()[0].touched.whole);
    shadows.set_touched(0, PointShadowTouched::none(256));
    shadows.forget_touched();
    CHECK(shadows.slots()[0].touched.whole);
}

namespace {
// The client's own camera (reverse Z) at `position`, looking along `yaw` degrees, 16:9.
glm::mat4 view_at(glm::vec3 position, float yaw, glm::vec2 jitter = glm::vec2(0.0f)) {
    FlyCamera camera;
    camera.position = position;
    camera.yaw = glm::radians(yaw);
    camera.pitch = 0.0f;
    return jittered(camera.projection(1920, 1080, 1000.0f), jitter) * camera.view();
}
} // namespace

TEST_CASE("point shadows in view: a lamp behind or beside the view is not read, one reaching into it is") {
    const glm::mat4 view = view_at({100, 200, 30}, 0.0f); // looks along +X
    CHECK(point_shadow_in_view(view, {200, 200, 30}, 40.0f));
    CHECK_FALSE(point_shadow_in_view(view, {0, 200, 30}, 40.0f));    // behind
    CHECK_FALSE(point_shadow_in_view(view, {120, 600, 30}, 40.0f));  // left
    CHECK_FALSE(point_shadow_in_view(view, {120, -200, 30}, 40.0f)); // right
    CHECK_FALSE(point_shadow_in_view(view, {120, 200, 430}, 40.0f)); // above
    CHECK(point_shadow_in_view(view, {80, 200, 30}, 40.0f));         // the camera inside the lamp's sphere
    CHECK(point_shadow_in_view(view, {120, 600, 30}, 500.0f));       // far to the side, reaching in
    CHECK(point_shadow_in_view(view, {5000, 200, 30}, 40.0f));       // past the far plane, left out of the test
    // Turning the camera brings the lamp behind it into view at once.
    CHECK(point_shadow_in_view(view_at({100, 200, 30}, 180.0f), {0, 200, 30}, 40.0f));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(point_shadow_in_view(view, {nan, 200, 30}, 40.0f));
    CHECK(point_shadow_in_view(glm::mat4(nan), {0, 200, 30}, 40.0f));
}

TEST_CASE("point shadows in view: a stationary lamp keeps its last live copy until it can light the view again") {
    const glm::vec3 eye(100, 200, 30);
    const auto away = view_at(eye, 0.0f);
    const auto toward = view_at(eye, 180.0f);
    const std::vector<assets::PointLight> lights = {light_at({0, 200, 30}, 40)};
    const ShadowCutout cutouts[] = {{200, 4}};
    PointShadows shadows(1);
    REQUIRE(shadows.update(lights, eye, 0.016f).size() == 1);
    shadows.mark_built(0, 0, cutouts);
    const auto& slot = shadows.slots()[0];
    CHECK_FALSE(slot.live_in_view(lights, toward));
    shadows.set_live(0, true);
    CHECK(slot.live_in_view(lights, toward));
    CHECK(slot.live_in_view(lights, std::nullopt));
    auto touched = PointShadowTouched::none(256);
    touched.add(0, glm::vec3(10, -1, -1), glm::vec3(12, 1, 1));
    shadows.set_touched(0, touched);

    CHECK(shadows.update(lights, eye, 0.016f).empty());
    CHECK_FALSE(slot.live_in_view(lights, away));
    CHECK(slot.live_in_view(lights, toward));
    CHECK_FALSE(slot.touched.whole);
    CHECK_FALSE(slot.touched.faces[0].empty());

    // An animated cutout can replace the cache even while the live overlay is skipped.
    CHECK_FALSE(slot.live_in_view(lights, away));
    REQUIRE(shadows.cutout_refresh(200, 0) == 0);
    shadows.mark_built(0, 200, cutouts);
    CHECK_FALSE(slot.live_in_view(lights, away));
    CHECK(slot.live_in_view(lights, toward));
    CHECK(slot.touched.whole);
}

TEST_CASE("point shadows in view: no lamp that lights a point of the image is called out of view") {
    std::mt19937 random(1);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for (int i = 0; i < 10000; ++i) {
        const glm::vec2 jitter(unit(random) / 1920.0f, unit(random) / 1080.0f);
        const glm::mat4 view = view_at({1000, -2000, 50}, unit(random) * 180.0f, jitter);
        // A point of the image: any NDC place, any depth up to the near plane (reverse Z: 1).
        const glm::vec4 clip(unit(random), unit(random), std::abs(unit(random)) * 0.999f + 0.001f, 1.0f);
        const glm::vec4 world = glm::inverse(view) * clip;
        const glm::vec3 point = glm::vec3(world) / world.w;
        // A lamp that reaches it.
        const float radius = 10.0f + std::abs(unit(random)) * 90.0f;
        glm::vec3 away(unit(random), unit(random), unit(random));
        away /= std::max(glm::length(away), 1.0f);
        CHECK(point_shadow_in_view(view, point + away * radius, radius));
    }
}
