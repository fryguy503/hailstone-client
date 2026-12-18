// The main loop's frame cap and drawn frames (app/frame_pace.h): display.max_fps, and display.background_fps while
// another window has the focus, plus the 240 cap on login/loading screens when max_fps is unlimited. The loop itself
// (app/client_app.cpp) is not driven here.

#include <doctest/doctest.h>

#include <chrono>
#include <limits>

#include "app/frame_pace.h"
#include "manual_clock.h"
#include "platform/precise_sleep.h"

using namespace hailstone;
using std::chrono::milliseconds;

TEST_CASE("Frame pace: focused, or a background rate of 0, keeps the frame limit and draws every frame") {
    for (int bg : {0, app::kBackgroundNoDraw, 1, 5, 30}) {
        auto p = app::frame_pace(144, bg, true);
        CHECK(p.cap == 144);
        CHECK(p.draw_fps == 0);
    }
    auto p = app::frame_pace(0, 0, false);
    CHECK(p.cap == 0);
    CHECK(p.draw_fps == 0);
}

TEST_CASE("Frame pace: a background rate of 30 or more caps the loop and draws every frame") {
    CHECK(app::kBackgroundTickHz == 30);
    CHECK(app::frame_pace(0, 30, false).cap == 30);
    CHECK(app::frame_pace(144, 60, false).cap == 60);
    CHECK(app::frame_pace(30, 60, false).cap == 30); // the lower of the two
    CHECK(app::frame_pace(0, 30, false).draw_fps == 0);
}

TEST_CASE("Frame pace: below 30 in the background the loop runs at 30 and draws that many frames a second") {
    for (int bg : {1, 5, 10, 15, app::kBackgroundNoDraw})
        CHECK(app::frame_pace(0, bg, false).cap == 30);
    // A loop capped lower than the floor keeps its own cap.
    CHECK(app::frame_pace(20, 5, false).cap == 20);
    CHECK(app::frame_pace(20, 24, false).draw_fps == 0); // no skips when the update cap is already lower
}

TEST_CASE("Frame pace: the loop checks the background deadline after its sleep and carries fractional ticks") {
    using namespace std::chrono;
    for (int rate : {app::kBackgroundNoDraw, 1, 5, 10, 15, 24, 29, 30}) {
        for (const auto work : {milliseconds(2), milliseconds(18)}) {
            CAPTURE(rate);
            CAPTURE(work.count());
            app::DrawCadence cadence;
            steady_clock::time_point now{}, deadline{};
            const auto pace = app::frame_pace(0, rate, false);
            int draws = 0;
            for (int tick = 0; tick < 1800; ++tick) {
                now += work;
                deadline = app::next_frame_deadline(deadline, now, microseconds(1000000 / pace.cap));
                now = deadline;
                if (!cadence.due(pace, now)) continue;
                cadence.acquired(now);
                ++draws;
            }
            CHECK(draws == 60 * std::max(rate, 0));
        }
    }
}

TEST_CASE("Frame pace: after an unavailable image retry on the next tick, dropping stale temporal history") {
    test::ManualClock clock;
    clock.hold();
    const auto now = clock.source();
    const auto pace = app::frame_pace(0, 5, false);
    app::DrawCadence cadence;
    REQUIRE(cadence.due(pace, now()));
    CHECK_FALSE(cadence.acquired(now()));
    clock.advance(milliseconds(166));
    CHECK_FALSE(cadence.due(pace, now()));
    clock.advance(milliseconds(34));
    CHECK(cadence.due(pace, now())); // no image, no acquired()
    clock.advance(milliseconds(33));
    REQUIRE(cadence.due(pace, now()));
    CHECK_FALSE(cadence.acquired(now()));
    clock.advance(milliseconds(167));
    CHECK(cadence.due(pace, now()));
    clock.advance(milliseconds(3600));
    CHECK(cadence.acquired(now()));
    clock.advance(milliseconds(33));
    CHECK_FALSE(cadence.due(pace, now())); // no catch-up burst
    CHECK_FALSE(cadence.due(app::frame_pace(0, 0, true, false, true), now()));
    clock.advance(milliseconds(1000));
    CHECK(cadence.due(app::frame_pace(0, 0, true), now()));
    CHECK(cadence.acquired(now()));
}

TEST_CASE("Frame pace: the background default is 30 drawn frames a second") {
    CHECK(app::background_fps_setting(app::kBackgroundFpsDefault) == 30);
    // Unfocused with the defaults (max_fps 0, background_fps 30): capped at 30, every frame drawn.
    const app::FramePace pace = app::frame_pace(0, app::kBackgroundFpsDefault, false, false, false);
    CHECK(pace.cap == 30);
    CHECK(pace.draw_fps == 0);
    // Focused: the foreground stays unlimited.
    CHECK(app::frame_pace(0, app::kBackgroundFpsDefault, true, false, false).cap == 0);
}

TEST_CASE("Frame pace: display.background_fps as it is kept") {
    CHECK(app::background_fps_setting(0) == 0);
    CHECK(app::background_fps_setting(-1) == app::kBackgroundNoDraw);
    CHECK(app::background_fps_setting(-50) == app::kBackgroundNoDraw);
    CHECK(app::background_fps_setting(1) == 1);
    CHECK(app::background_fps_setting(5) == 5);
    CHECK(app::background_fps_setting(5000) == 1000);
}

TEST_CASE("Frame pace: the auto cap sits just under the display's refresh rate") {
    CHECK(app::auto_frame_cap(60.0f) == 59);
    CHECK(app::auto_frame_cap(59.94f) == 58);
    CHECK(app::auto_frame_cap(120.0f) == 116);
    CHECK(app::auto_frame_cap(144.0f) == 138);
    CHECK(app::auto_frame_cap(165.0f) == 157);
    CHECK(app::auto_frame_cap(240.0f) == 224);
    CHECK(app::auto_frame_cap(360.0f) == 324);
    // A refresh the system does not give (0) or nonsense: no cap.
    CHECK(app::auto_frame_cap(0.0f) == 0);
    CHECK(app::auto_frame_cap(-60.0f) == 0);
    CHECK(app::auto_frame_cap(5000.0f) == 0);
    CHECK(app::auto_frame_cap(std::numeric_limits<float>::quiet_NaN()) == 0);

    // display.max_fps as kept, and the cap a frame takes from it.
    CHECK(app::max_fps_setting(app::kMaxFpsAuto) == app::kMaxFpsAuto);
    CHECK(app::max_fps_setting(0) == 0);
    CHECK(app::max_fps_setting(-7) == 0);
    CHECK(app::max_fps_setting(5) == 10);
    CHECK(app::max_fps_setting(144) == 144);
    CHECK(app::max_fps_setting(5000) == 1000);
    CHECK(app::effective_max_fps(app::kMaxFpsAuto, 144.0f) == 138);
    CHECK(app::effective_max_fps(app::kMaxFpsAuto, 0.0f) == 0);
    CHECK(app::effective_max_fps(144, 60.0f) == 144); // a number is taken as it is, whatever the display
    CHECK(app::effective_max_fps(0, 144.0f) == 0);
}

TEST_CASE("Frame pace: only a valid --max-fps argument can override the saved cap") {
    CHECK(app::parse_max_fps("auto") == app::kMaxFpsAuto);
    CHECK(app::parse_max_fps("-1") == app::kMaxFpsAuto);
    CHECK(app::parse_max_fps("144") == 144);
    CHECK(app::max_fps_in_use(app::parse_max_fps("0"), 60) == 0);
    for (const char* invalid : {"", "typo", "-2", "-0", "0fps", "60.5", "60 ", "99999999999999999999"}) {
        CAPTURE(invalid);
        CHECK_FALSE(app::parse_max_fps(invalid).has_value());
    }
}

TEST_CASE("Frame pace: --max-fps given wins over display.max_fps, 0 too") {
    CHECK(app::max_fps_in_use(std::nullopt, 144) == 144);      // no flag: the saved cap
    CHECK(app::max_fps_in_use(0, 144) == 0);                   // --max-fps 0: no cap for the run
    CHECK(app::max_fps_in_use(60, 144) == 60);
    CHECK(app::max_fps_in_use(app::kMaxFpsAuto, 144) == app::kMaxFpsAuto);
    CHECK(app::max_fps_in_use(std::nullopt, app::kMaxFpsAuto) == app::kMaxFpsAuto);
    CHECK(app::max_fps_in_use(-7, 144) == 0);
    CHECK(app::max_fps_in_use(std::nullopt, -7) == 0);
}

TEST_CASE("Frame pace: the cap's schedule runs from the last deadline, and from now after a long frame") {
    using std::chrono::microseconds;
    using T = std::chrono::steady_clock::time_point;
    const T start{};
    const microseconds period(6944); // 144 a second
    // On time: one period after the last deadline, not after the moment the frame began its work.
    CHECK(app::next_frame_deadline(start, start + microseconds(100), period) == start + period);
    // A frame that ran past its deadline starts at once, and the schedule goes on from then: no catch-up burst.
    const T late = start + period + microseconds(10);
    CHECK(app::next_frame_deadline(start, late, period) == late);
    const T hitch = start + 5 * period;
    CHECK(app::next_frame_deadline(start, hitch, period) == hitch);
    CHECK(app::next_frame_deadline(hitch, hitch + microseconds(500), period) == hitch + period);
    // A wait that ends a little late is not carried into the next frame: the deadlines stay on the period's grid
    // as long as each frame's work fits in its period.
    T deadline = start;
    for (int i = 1; i <= 1000; ++i) {
        deadline = app::next_frame_deadline(deadline, deadline + microseconds(300), period);
        REQUIRE(deadline == start + i * period);
    }
}

TEST_CASE("Frame pace: an unlimited cap on a light screen counts as 240") {
    auto p = app::frame_pace(0, 0, true, true);
    CHECK(p.cap == 240);
    CHECK(p.draw_fps == 0);
}

TEST_CASE("Frame pace: a set max_fps on a light screen is followed exactly") {
    CHECK(app::frame_pace(60, 0, true, true).cap == 60);
    CHECK(app::frame_pace(144, 0, true, true).cap == 144);
    CHECK(app::frame_pace(500, 0, true, true).cap == 500); // not capped at 240
}

TEST_CASE("Frame pace: outside a light screen max_fps 0 stays unlimited and set caps are followed") {
    CHECK(app::frame_pace(0, 0, true, true).cap == 240); // for contrast
    CHECK(app::frame_pace(0, 0, true, false).cap == 0);
    CHECK(app::frame_pace(144, 0, true, false).cap == 144);
    CHECK(app::frame_pace(1000, 0, true, false).cap == 1000);
}

TEST_CASE("Frame pace: the background limit still works on a light screen") {
    CHECK(app::frame_pace(0, 30, false, true).cap == 30);
    CHECK(app::frame_pace(0, 5, false, true).cap == app::kBackgroundTickHz);
    CHECK(app::frame_pace(0, 5, false, true).draw_fps == 5);
    CHECK(app::frame_pace(0, app::kBackgroundNoDraw, false, true).draw_fps == app::kBackgroundNoDraw);
    CHECK(app::frame_pace(60, 144, false, true).cap == 60); // min of all three
}

TEST_CASE("Frame pace: an unlimited cap on a light screen stays capped in the background") {
    // background_fps 0 follows max_fps (the 240 light-screen cap); a high background rate cannot raise it.
    CHECK(app::frame_pace(0, 0, false, true).cap == 240);
    CHECK(app::frame_pace(0, 1000, false, true).cap == 240);
    CHECK(app::frame_pace(500, 1000, false, true).cap == 500); // a set max_fps is still followed
}

TEST_CASE("Frame pace: the light-screen condition keeps the zone-in settle light") {
    CHECK_FALSE(app::is_light_screen(true, false)); // InGame without settle: normal play
    CHECK(app::is_light_screen(true, true));        // InGame while settling: the loading overlay is still drawn
    CHECK(app::is_light_screen(false, false));      // a pre-game screen
    CHECK(app::is_light_screen(false, true));
}

TEST_CASE("Frame pace: the light-screen cap holds through the deadline schedule and the precise wait") {
    // As the loop takes it: display.max_fps through effective_max_fps, then frame_pace on a light screen.
    CHECK(app::frame_pace(app::effective_max_fps(0, 144.0f), 0, true, true).cap == 240);
    // Auto with no refresh rate from the system is unlimited, so a light screen holds it at 240 too.
    CHECK(app::frame_pace(app::effective_max_fps(app::kMaxFpsAuto, 0.0f), 0, true, true).cap == 240);
    // Auto with a refresh rate is a set cap, followed as it is.
    CHECK(app::frame_pace(app::effective_max_fps(app::kMaxFpsAuto, 144.0f), 0, true, true).cap ==
          138);
    // A few frames of the loop's wait at that cap take at least their periods: the light screen does not spin.
    const auto pace = app::frame_pace(app::effective_max_fps(0, 0.0f), 0, true, true);
    REQUIRE(pace.cap == app::kLightScreenCap);
    const std::chrono::microseconds period(1000000 / pace.cap);
    const auto start = std::chrono::steady_clock::now();
    auto deadline = start;
    constexpr int kFrames = 12;
    for (int i = 0; i < kFrames; ++i) {
        deadline = app::next_frame_deadline(deadline, std::chrono::steady_clock::now(), period);
        platform::precise_sleep_until(deadline);
    }
    // Only the lower bound: how late a busy machine wakes is not this test's business.
    CHECK(std::chrono::steady_clock::now() - start >= kFrames * period);
}

TEST_CASE("Frame pace: a minimised window runs at the background tick whatever the settings") {
    // max_fps 0 and background_fps 0 would be unlimited; minimised they are held at 30.
    CHECK(app::frame_pace(0, 0, false, false, true).cap == app::kBackgroundTickHz);
    CHECK(app::frame_pace(0, 0, true, false, true).cap == app::kBackgroundTickHz);
    CHECK(app::frame_pace(0, 1000, false, false, true).cap == app::kBackgroundTickHz);
    CHECK(app::frame_pace(240, 144, false, true, true).cap == app::kBackgroundTickHz);
    CHECK(app::frame_pace(0, app::kBackgroundNoDraw, false, false, true).cap ==
          app::kBackgroundTickHz);
    // Not minimised: unchanged.
    CHECK(app::frame_pace(0, 0, false, false, false).cap == 0);
}
