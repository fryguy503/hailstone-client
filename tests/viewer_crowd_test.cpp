// The zone viewer's --crowd (app/viewer_crowd.h): where the NPCs stand, which race each is and what it does.

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/geometric.hpp>

#include "app/viewer_crowd.h"
#include "game/coords.h"
#include "game/spawn_animation.h"

using namespace hailstone;

TEST_CASE("Viewer crowd: as many places as asked, none for zero or less") {
    for (int n : {1, 2, 7, 125, app::kMaxCrowd})
        CHECK(app::crowd_places(n, glm::vec2(10.0f, -20.0f), 0.7f).size() == static_cast<std::size_t>(n));
    CHECK(app::crowd_places(0, glm::vec2(0.0f), 0.0f).empty());
    CHECK(app::crowd_places(-3, glm::vec2(0.0f), 0.0f).empty());
    CHECK(app::plan_crowd(125, glm::vec2(0.0f), 0.0f, app::crowd_races()).size() == 125);
    CHECK(app::plan_crowd(125, glm::vec2(0.0f), 0.0f, {}).empty());
}

TEST_CASE("Viewer crowd: the same count gives the same crowd") {
    const auto a = app::plan_crowd(125, glm::vec2(100.0f, 50.0f), 1.2f, app::crowd_races());
    const auto b = app::plan_crowd(125, glm::vec2(100.0f, 50.0f), 1.2f, app::crowd_races());
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].id == b[i].id);
        CHECK(a[i].place == b[i].place);
        CHECK(a[i].race.race == b[i].race.race);
        CHECK(a[i].race.gender == b[i].race.gender);
        CHECK(a[i].heading == b[i].heading);
        CHECK(a[i].pose == b[i].pose);
        CHECK(a[i].armor == b[i].armor);
        CHECK(a[i].face == b[i].face);
    }
    // A bigger crowd starts as the smaller one.
    const auto more = app::plan_crowd(200, glm::vec2(100.0f, 50.0f), 1.2f, app::crowd_races());
    for (std::size_t i = 0; i < a.size(); ++i) CHECK(more[i].place == a[i].place);
}

TEST_CASE("Viewer crowd: no two NPCs closer than the spacing, all ahead of the camera") {
    const glm::vec2 camera(-300.0f, 40.0f);
    const float yaw = 2.5f;
    const glm::vec2 forward(std::cos(yaw), std::sin(yaw));
    const auto places = app::crowd_places(app::kMaxCrowd, camera, yaw);
    constexpr float kSlack = 1e-3f; // float rounding of the places
    for (std::size_t i = 0; i < places.size(); ++i) {
        CHECK(glm::dot(places[i] - camera, forward) >= app::kCrowdFirstRow - kSlack);
        for (std::size_t j = i + 1; j < places.size(); ++j)
            if (glm::distance(places[i], places[j]) < app::kCrowdSpacing - kSlack) {
                FAIL_CHECK("places " << i << " and " << j << " overlap");
            }
    }
}

TEST_CASE("Viewer crowd: races in a fixed rotation, ids in order") {
    const auto races = app::crowd_races();
    REQUIRE(!races.empty());
    const auto crowd = app::plan_crowd(static_cast<int>(races.size()) * 2 + 3, glm::vec2(0.0f), 0.0f, races);
    for (std::size_t i = 0; i < crowd.size(); ++i) {
        CHECK(crowd[i].id == app::kCrowdFirstId + i);
        CHECK(crowd[i].race.race == races[i % races.size()].race);
        CHECK(crowd[i].race.gender == races[i % races.size()].gender);
    }
    // A shorter list (the races whose models load) is rotated the same way.
    const std::vector<app::CrowdRace> two{{1, 0, true}, {75, 0, false}};
    const auto pair = app::plan_crowd(5, glm::vec2(0.0f), 0.0f, two);
    CHECK(pair[0].race.race == 1);
    CHECK(pair[1].race.race == 75);
    CHECK(pair[4].race.race == 1);
}

TEST_CASE("Viewer crowd: about a third walk, a few sit, the rest stand; all face the camera") {
    const glm::vec2 camera(0.0f);
    const auto crowd = app::plan_crowd(120, camera, 0.0f, app::crowd_races());
    std::size_t walking = 0, sitting = 0;
    for (const auto& m : crowd) {
        if (m.pose == app::CrowdPose::Walk) ++walking;
        if (m.pose == app::CrowdPose::Sit) ++sitting;
        // Within the spread of facing straight at the camera.
        const float yaw = game::heading_to_yaw(m.heading);
        const glm::vec2 facing(std::cos(yaw), std::sin(yaw));
        CHECK(glm::dot(facing, glm::normalize(camera - m.place)) > std::cos(0.5f));
    }
    CHECK(walking == 40);
    CHECK(sitting > 0);
    CHECK(sitting < walking);
}

TEST_CASE("Viewer crowd: a spawn walks in place, sits, or stands where it is drawn") {
    const auto crowd = app::plan_crowd(12, glm::vec2(0.0f), 0.0f, app::crowd_races());
    for (const auto& m : crowd) {
        const game::Spawn s = app::crowd_spawn(m, 5.0f);
        CHECK(s.id == m.id);
        CHECK(s.is_npc);
        CHECK(s.position == glm::vec3(m.place, 5.0f));
        CHECK(s.display_valid);
        CHECK(s.display_position == s.position);
        switch (m.pose) {
        case app::CrowdPose::Walk:
            CHECK(glm::length(s.velocity) > 0.0f);
            CHECK(s.speed_run > 0.0f);
            CHECK(s.speed_run <= s.walk_speed); // the walk, not the run
            CHECK(s.stand_state == game::kStandStateStanding);
            break;
        case app::CrowdPose::Sit:
            CHECK(s.velocity == glm::vec3(0.0f));
            CHECK(s.stand_state == game::kStandStateSitting);
            break;
        case app::CrowdPose::Stand:
            CHECK(s.velocity == glm::vec3(0.0f));
            CHECK(s.stand_state == game::kStandStateStanding);
            break;
        }
        if (m.race.player) {
            CHECK(s.appearance.material[1] == m.armor);
        } else {
            CHECK(s.appearance.texture == 0);
        }
    }
}

TEST_CASE("Viewer crowd: dressed once instances are drawn and nothing waits") {
    CHECK(app::crowd_dressed(125, 0, 0));
    CHECK_FALSE(app::crowd_dressed(0, 0, 0)); // nothing prepared yet
    CHECK_FALSE(app::crowd_dressed(125, 3, 0));
    CHECK_FALSE(app::crowd_dressed(125, 0, 1));
}

TEST_CASE("Viewer crowd: the first N carry a light, each type in turn") {
    const int lit = static_cast<int>(app::kCrowdLastLightType) + 5;
    const auto crowd = app::plan_crowd(60, glm::vec2(0.0f), 0.0f, app::crowd_races(), lit);
    REQUIRE(crowd.size() == 60);
    for (std::size_t i = 0; i < crowd.size(); ++i) {
        const std::uint8_t want =
            static_cast<int>(i) < lit ? static_cast<std::uint8_t>(1 + i % app::kCrowdLastLightType) : 0;
        CHECK(crowd[i].light == want);
        CHECK(app::crowd_spawn(crowd[i], 0.0f).light_type == want);
        if (want != 0) CHECK(game::carried_light(want, glm::vec3(0.0f)).has_value());
    }
    // Without the flag nobody carries one.
    for (const auto& m : app::plan_crowd(20, glm::vec2(0.0f), 0.0f, app::crowd_races())) CHECK(m.light == 0);
}

TEST_CASE("Viewer crowd: the carried lights in spawn id order, at the carrier's chest") {
    game::WorldState world;
    const auto crowd = app::plan_crowd(6, glm::vec2(0.0f), 0.0f, app::crowd_races(), 4);
    for (auto it = crowd.rbegin(); it != crowd.rend(); ++it) world.spawns.emplace(it->id, app::crowd_spawn(*it, 2.0f));
    const auto lights = app::crowd_carried_lights(world);
    REQUIRE(lights.size() == 4);
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const auto want = game::spawn_carried_light(app::crowd_spawn(crowd[i], 2.0f));
        REQUIRE(want.has_value());
        CHECK(lights[i].position == want->position);
        CHECK(lights[i].color == want->color);
        CHECK(lights[i].radius == want->radius);
    }
}

TEST_CASE("Viewer crowd: carried lights lead the scene lights, as the client orders them") {
    const glm::vec3 center(0.0f);
    constexpr float kRange = 600.0f;
    auto light_at = [](float x, float radius) {
        return game::LightSource{glm::vec3(x, 0.0f, 0.0f), glm::vec3(1.0f), radius};
    };
    // Two effects, then three lamps (select_lights' order); carriers near, far and out of reach.
    const std::vector<game::LightSource> rest{light_at(5.0f, 50.0f), light_at(6.0f, 50.0f), light_at(10.0f, 50.0f),
                                              light_at(20.0f, 50.0f), light_at(30.0f, 50.0f)};
    const std::vector<game::LightSource> carried{light_at(300.0f, 60.0f), light_at(100.0f, 60.0f),
                                                 light_at(5000.0f, 60.0f)};
    auto lights = rest;
    const std::size_t n = app::put_carried_first(lights, carried, 2, center, kRange, 128);
    REQUIRE(n == 2);
    REQUIRE(lights.size() == 7);
    CHECK(lights[0].position.x == 100.0f); // nearest first
    CHECK(lights[1].position.x == 300.0f);
    for (std::size_t i = 0; i < rest.size(); ++i) CHECK(lights[n + i].position == rest[i].position);
    // A small budget keeps the effects' and lamps' share and cuts the list.
    auto few = rest;
    const std::size_t m = app::put_carried_first(few, carried, 2, center, kRange, 6);
    CHECK(m == 1);
    CHECK(few.size() == 6);
    // No carriers: the list as it was.
    auto none = rest;
    CHECK(app::put_carried_first(none, {}, 2, center, kRange, 128) == 0);
    CHECK(none.size() == rest.size());
}
