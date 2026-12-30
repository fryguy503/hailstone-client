#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <limits>

#include "app/stream_session.h"
#include "manual_clock.h"

using namespace hailstone;

TEST_CASE("Stream session: only a settled, current world may appear on the output") {
    app::StreamSession session;
    app::StreamScene scene{.in_world = true, .world = 1, .vitals = true};
    CHECK_FALSE(session.update(scene));
    const auto epoch = session.epoch();
    REQUIRE(epoch != 0);
    CHECK(session.show_vitals());
    CHECK_FALSE(session.update(scene));
    CHECK(session.epoch() == epoch);
    auto hidden = scene;
    SUBCASE("signed out") { hidden.in_world = false; }
    SUBCASE("character preview") { hidden.pre_game = true; }
    SUBCASE("scene behind loading screen") { hidden.settling = true; }
    SUBCASE("minimized without acquiring frames") { hidden.minimized = true; }
    SUBCASE("connection or zone mismatch") { hidden.world = 0; }
    SUBCASE("closed or device lost") { hidden = {}; }
    CHECK(session.update(hidden));
    CHECK_FALSE(session.update(hidden));
    CHECK(session.epoch() == 0);
    CHECK_FALSE(session.show_vitals());
    CHECK_FALSE(session.update(scene));
    CHECK(session.epoch() != 0);
    CHECK(session.epoch() != epoch);
}

TEST_CASE("Stream session: another character or hiding bars clears the display and rejects outstanding copies") {
    app::StreamSession session;
    app::StreamScene scene{.in_world = true, .world = 1, .vitals = true};
    session.update(scene);
    const auto old = session.epoch();
    ++scene.world;
    CHECK(session.update(scene));
    const auto next = session.epoch();
    CHECK(next != old);
    scene.vitals = false;
    CHECK(session.update(scene));
    CHECK_FALSE(session.show_vitals());
    CHECK(session.epoch() != next);
    CHECK(session.epoch() != 0);
}

TEST_CASE("Stream session: capped readback keeps fractional frames and never catches up in bursts") {
    test::ManualClock clock;
    clock.hold();
    const auto now = clock.source();
    for (const int fps : {15, 30, 60}) {
        app::StreamSession session;
        CHECK_FALSE(session.capture_due(now(), fps));
        session.update({.in_world = true, .world = 1});
        int captured = 0;
        for (int i = 0; i < 100; ++i) {
            if (session.capture_due(now(), fps)) ++captured;
            clock.advance(std::chrono::milliseconds(10));
        }
        CHECK(captured == fps);
        clock.advance(std::chrono::seconds(1));
        CHECK(session.capture_due(now(), fps));
        CHECK_FALSE(session.capture_due(now(), fps));
    }
}

TEST_CASE("Stream session: bars reveal only a clamped percentage with a known maximum") {
    CHECK(app::stream_percent(50, 0) == -1);
    CHECK(app::stream_percent(100, -10) == -1);
    CHECK(app::stream_percent(-20, 50) == 0);
    CHECK(app::stream_percent(100, 101) == 99);
    CHECK(app::stream_percent(200, 100) == 100);
    CHECK(app::stream_percent(std::numeric_limits<std::int64_t>::max() / 2,
                              std::numeric_limits<std::int64_t>::max()) == 50);
}

TEST_CASE("Stream session: a busy output drops the capture and changing resolution discards old copies") {
    test::ManualClock clock;
    clock.hold();
    const auto now = clock.source();
    app::StreamSession session;
    app::StreamScene scene{.in_world = true, .world = 1};
    session.update(scene);
    CHECK_FALSE(session.capture_due(now(), 30, false));
    clock.advance(std::chrono::milliseconds(10));
    CHECK_FALSE(session.capture_due(now(), 30, true));
    clock.advance(std::chrono::milliseconds(24));
    CHECK(session.capture_due(now(), 30, true));
    for (int resolution : {1080, 0, 720}) {
        const auto old = session.epoch();
        scene.resolution = resolution;
        CHECK(session.update(scene));
        CHECK(session.epoch() != old);
        CHECK(session.capture_due(now(), 30, true));
        CHECK_FALSE(session.update(scene));
    }
}
