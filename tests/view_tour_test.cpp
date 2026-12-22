// The zone viewer's --tour (app/view_tour.h): the file's stops, the pictures' frames and the hold between stops.

#include <doctest/doctest.h>

#include <format>
#include <string>

#include "app/view_tour.h"

using namespace hailstone;

TEST_CASE("Viewer tour: a full line and the defaults") {
    const auto tour = app::parse_view_tour(
        "# a comment\r\n"
        "\n"
        "turn.1  -1800 1800 1100.5  315 -2  14.1 120 shot stand pan=30 fly=28,-28,0 shots=20,40,120 # end\r\n"
        "live 1031 1877 -9.217 -68.555 0 0.5 600 time");
    CHECK(tour.error.empty());
    REQUIRE(tour.stops.size() == 2);
    const app::TourStop& a = tour.stops[0];
    CHECK(a.tag == "turn.1");
    CHECK(a.position == glm::vec3(-1800.0f, 1800.0f, 1100.5f));
    CHECK(a.yaw_deg == 315.0f);
    CHECK(a.pitch_deg == -2.0f);
    CHECK(a.hour == doctest::Approx(14.1f));
    CHECK(a.frames == 120);
    CHECK(a.shot);
    CHECK(a.stand);
    CHECK(a.pan == 30.0f);
    CHECK(a.fly == glm::vec3(28.0f, -28.0f, 0.0f));
    CHECK(a.shots == std::vector<int>{20, 40, 120});
    const app::TourStop& b = tour.stops[1];
    CHECK(b.tag == "live");
    CHECK_FALSE(b.shot);
    CHECK_FALSE(b.stand);
    CHECK(b.pan == 0.0f);
    CHECK(b.fly == glm::vec3(0.0f));
    CHECK(b.shots.empty());
}

TEST_CASE("Viewer tour: each bad line is refused with its number") {
    const char* bad[] = {
        "a 1 2 3 4 5 6 10",                  // too few fields
        ".a 1 2 3 4 5 6 10 time",            // a hidden file
        "a/b 1 2 3 4 5 6 10 time",           // a folder
        "a 1 x 3 4 5 6 10 time",             // not a number
        "a 1 nan 3 4 5 6 10 time",           // not finite
        "a 1 2 3 4 5 25 10 time",            // no such hour
        "a 1 2 3 4 5 6 0 time",              // no frames
        "a 1 2 3 4 5 6 1.5 time",            // not whole
        "a 1 2 3 4 5 6 100001 time",         // too many frames
        "a 1 2 3 4 5 6 10 bench",            // no such mode
        "a 1 2 3 4 5 6 10 time sit",         // unknown word
        "a 1 2 3 4 5 6 10 time pan=",        // no value
        "a 1 2 3 4 5 6 10 time fly=1,2",     // two of three
        "a 1 2 3 4 5 6 10 time fly=1,2,3,4", // four
        "a 1 2 3 4 5 6 10 time shots=5",     // a time stop
        "a 1 2 3 4 5 6 10 shot shots=11",    // beyond the frames
        "a 1 2 3 4 5 6 10 shot shots=0",     // before them
        "a 1 2 3 4 5 6 10 shot shots=5,4",   // out of order
        "a 1 2 3 4 5 6 10 shot shots=5,5",   // twice
        "a 1 2 3 4 5 6 10 shot shots=5,",    // an empty one
    };
    for (const char* line : bad) {
        CAPTURE(line);
        const auto tour = app::parse_view_tour(std::string("# first\nok 1 2 3 4 5 6 10 shot\n") + line + "\n");
        CHECK(tour.stops.empty());
        CHECK(tour.error.starts_with("line 3: "));
    }
}

TEST_CASE("Viewer tour: a tag twice, an empty file and too many of anything") {
    CHECK(app::parse_view_tour("a 1 2 3 4 5 6 10 shot\na 1 2 3 4 5 6 10 shot").error.starts_with("line 2: "));
    CHECK_FALSE(app::parse_view_tour("# nothing\n\n").error.empty());

    std::string many;
    for (std::size_t i = 0; i <= app::kMaxTourStops; ++i) many += std::format("s{} 1 2 3 4 5 6 10 shot\n", i);
    const auto tour = app::parse_view_tour(many);
    CHECK(tour.stops.empty());
    CHECK(tour.error.starts_with(std::format("line {}: ", app::kMaxTourStops + 1)));

    std::string shots = "a 1 2 3 4 5 6 1000 shot shots=1";
    for (std::size_t i = 1; i < app::kMaxTourShots; ++i) shots += std::format(",{}", i + 1);
    CHECK(app::parse_view_tour(shots).error.empty());
    CHECK_FALSE(app::parse_view_tour(shots + ",999").error.empty());
}

TEST_CASE("Viewer tour: the frames that save a picture") {
    app::TourStop stop;
    stop.tag = "a";
    stop.frames = 40;
    CHECK_FALSE(app::tour_shot_name(stop, 39)); // a time stop saves none
    stop.shot = true;
    CHECK_FALSE(app::tour_shot_name(stop, 38));
    CHECK(app::tour_shot_name(stop, 39) == "a.png");
    stop.shots = {20, 40};
    CHECK(app::tour_shot_name(stop, 19) == "a-20.png"); // the picture of --frames 20
    CHECK_FALSE(app::tour_shot_name(stop, 20));
    CHECK(app::tour_shot_name(stop, 39) == "a-40.png");
}

TEST_CASE("Viewer tour: the hold between stops ends on a whole cycle") {
    CHECK_FALSE(app::tour_can_begin(app::kTourMinHeld - 1, 0, 8));
    CHECK(app::tour_can_begin(app::kTourMinHeld, 0, 8));
    CHECK_FALSE(app::tour_can_begin(100, 4, 8));
    CHECK(app::tour_can_begin(100, 16, 8));
    CHECK_FALSE(app::tour_can_begin(100, 18, 18)); // the dither's 8 too
    CHECK(app::tour_can_begin(100, 72, 18));
    CHECK(app::tour_can_begin(100, 8, 0));
}
