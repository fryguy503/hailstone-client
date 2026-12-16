// The zone viewer's --crowd (app/viewer_crowd.h): where the NPCs stand, which race each is and what it does.

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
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
