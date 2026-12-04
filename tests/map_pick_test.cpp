// The QoL tab's map clicks (app/map_pick.h): the nearest drawn NPC mark, and a view's screen <-> map mapping.

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include "app/map_pick.h"

using namespace hailstone;
using namespace hailstone::app;

TEST_CASE("map pick: the nearest mark within the radius, ties to the lower spawn id") {
    const std::vector<MapPickMark> marks{{30, 100, 100}, {20, 110, 100}, {10, 200, 200}};
    CHECK(pick_map_mark(marks, 101, 100, 8) == 30u);
    CHECK(pick_map_mark(marks, 108, 101, 8) == 20u);
    CHECK(pick_map_mark(marks, 105, 100, 8) == 20u); // as near to both: the lower id
    CHECK_FALSE(pick_map_mark(marks, 150, 150, 8));
    CHECK(pick_map_mark(marks, 200, 208, 8) == 10u); // on the edge counts
    CHECK_FALSE(pick_map_mark(marks, 200, 208.5f, 8));
    CHECK_FALSE(pick_map_mark({}, 0, 0, 8));
    CHECK_FALSE(pick_map_mark(marks, NAN, 100, 8));
}

TEST_CASE("map pick: screen_to_map undoes map_to_screen, turned or not") {
    for (float turn : {0.0f, 0.7f, -2.1f, 3.14159f}) {
        MapScreenMapping m;
        m.screen_centre = {300, 250};
        m.map_centre = {-120, 45};
        m.k = 0.2f;
        m.sin = std::sin(turn);
        m.cos = std::cos(turn);
        for (glm::vec2 p : {glm::vec2(-120, 45), glm::vec2(0, 0), glm::vec2(400, -800)}) {
            const auto back = screen_to_map(m, map_to_screen(m, p));
            REQUIRE(back);
            CAPTURE(turn);
            CHECK(back->x == doctest::Approx(p.x).epsilon(1e-4));
            CHECK(back->y == doctest::Approx(p.y).epsilon(1e-4));
        }
    }
    MapScreenMapping north;
    north.screen_centre = {100, 100};
    north.map_centre = {0, 0};
    north.k = 2;
    CHECK(map_to_screen(north, {10, -5}) == glm::vec2(120, 90)); // north up: map axes are the screen's
    MapScreenMapping none;
    none.k = 0;
    CHECK_FALSE(screen_to_map(none, {1, 1}));
}
