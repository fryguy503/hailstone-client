// The main loop's frame cap and drawn frames (app/frame_pace.h): display.max_fps, and display.background_fps while
// another window has the focus, plus the 240 cap on login/loading screens when max_fps is unlimited. The loop itself
// (app/client_app.cpp) is not driven here; the work-first order and the frame tick are, with a simulated capped loop.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "app/frame_pace.h"
#include "core/step_clock.h"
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

TEST_CASE("Frame pace: a Metal set's first player and child share its background budget") {
    using app::background_rate;
    CHECK(background_rate({}, false, true, false, {}) == 30); // solo
    CHECK(background_rate({}, false, false, true, {}) == 30); // another renderer
    CHECK(background_rate({}, false, true, true, {}) == 10);
    CHECK(background_rate({}, false, true, false, 0) == 10); // launcher, no set override
    CHECK(background_rate(30, false, true, true, {}) == 30);
    CHECK(background_rate(0, false, true, false, 0) == 0);
    CHECK(background_rate(30, false, false, false, 5) == 5);
    CHECK(background_rate(30, false, true, false, 5) == 5);
    CHECK(background_rate(30, true, true, false, 5) == 30); // flag or in-game change
    CHECK(background_rate(0, true, true, false, 5) == 0);
    CHECK(background_rate(-1, true, true, true, {}) == -1);
    CHECK(background_rate({}, false, true, false, -1) == -1);
    const int loading = background_rate({}, false, true, false, -1, true);
    CHECK(loading == 30);
    CHECK(app::frame_pace(0, loading, false, true, true).draw_fps == app::kBackgroundNoDraw);
    const int play = background_rate({}, false, true, false, 0);
    CHECK(app::frame_pace(0, play, false).draw_fps == 10);
    CHECK(app::frame_pace(0, play, false).cap == 30);
    CHECK(app::frame_pace(0, play, true).cap == 0);
    CHECK(app::frame_pace(0, play, true).draw_fps == 0);
}

TEST_CASE("Frame pace: the launcher follows focus and returns to its own rate when it leaves the set") {
    const int loading = app::background_rate({}, false, true, false, 0, true);
    const int playing = app::background_rate({}, false, true, false, 0);
    CHECK(loading == 30);
    CHECK(playing == 10);
    CHECK(app::background_rate(5, true, true, true, {}, true) == 5);
    CHECK(app::background_rate(17, false, true, false, {}) == 17);
    CHECK(app::background_rate({}, false, true, false, {}) == 30);
    const auto background = app::frame_pace(120, playing, false);
    const auto foreground = app::frame_pace(120, playing, true);
    CHECK(background.cap == 30);
    CHECK(background.draw_fps == 10);
    CHECK(foreground.cap == 120);
    CHECK(app::frame_pace(15, playing, false).cap == 15);
    CHECK(app::frame_pace(15, playing, false).draw_fps == 10);
    app::DrawCadence cadence;
    const std::chrono::steady_clock::time_point now{};
    REQUIRE(cadence.due(background, now));
    cadence.acquired(now);
    CHECK_FALSE(cadence.due(background, now + milliseconds(33)));
    CHECK(cadence.due(foreground, now + milliseconds(34)));
    cadence.acquired(now + milliseconds(34));
    CHECK(cadence.due(background, now + milliseconds(67)));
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

TEST_CASE("Frame pace: the work runs before the wait only under a cap, in play, focused and not minimised") {
    CHECK(app::work_before_wait(144, false, true, false, false));
    CHECK(app::work_before_wait(1, false, true, false, false));
    // display.wait_first 1: the old order on every screen.
    CHECK_FALSE(app::work_before_wait(144, true, true, false, false));
    // Uncapped (no deadline to wait for), a background window, a login or loading screen, a minimised window.
    CHECK_FALSE(app::work_before_wait(0, false, true, false, false));
    CHECK_FALSE(app::work_before_wait(144, false, false, false, false));
    CHECK_FALSE(app::work_before_wait(144, false, true, true, false));
    CHECK_FALSE(app::work_before_wait(144, false, true, false, true));
}

TEST_CASE("Frame pace: the game tick is the deadline on a work-first frame and never goes back") {
    using namespace std::chrono;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point deadline{milliseconds(10)};
    const Clock::time_point now = deadline - microseconds(2500);
    const Clock::time_point last = deadline - milliseconds(7);
    CHECK(app::frame_tick(true, deadline, now, last) == deadline);
    CHECK(app::frame_tick(false, deadline, now, last) == now);
    // A frame whose work ran past its deadline keeps the deadline as its time.
    CHECK(app::frame_tick(true, deadline, deadline + milliseconds(9), last) == deadline);
    // Cap turned off or focus lost right after a work-first frame: the next frame's now can be before the last tick.
    const auto after_early = app::frame_tick(false, deadline, deadline - microseconds(1500), deadline);
    CHECK(after_early > deadline);
    CHECK(app::frame_tick(true, deadline, now, deadline) > deadline);
    CHECK(app::frame_tick(false, deadline, deadline + microseconds(200), deadline) == deadline + microseconds(200));
}

TEST_CASE("Frame pace: a work-first frame's HUD decisions run at the later of its game tick and the real now") {
    using std::chrono::microseconds;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point deadline{milliseconds(10)};
    const Clock::time_point top = deadline - milliseconds(7); // the frame's top: a period before its present
    const Clock::time_point work_done = top + milliseconds(3);
    const Clock::time_point timer = deadline - milliseconds(1); // a real-clock stamp due between top and present
    // Work that fits: the decision is at the deadline, so a timer due by then is painted in this frame.
    const Clock::time_point fits = std::max(app::frame_tick(true, deadline, top, top - milliseconds(1)), work_done);
    CHECK(fits == deadline);
    CHECK(timer <= fits);
    CHECK_FALSE(timer <= top); // not at the frame's top, a period early
    // Work that ran past the deadline: the tick stays on the deadline, the decision is at the work's end.
    const Clock::time_point late_done = deadline + milliseconds(4);
    CHECK(app::frame_tick(true, deadline, late_done, top) == deadline);
    CHECK(std::max(app::frame_tick(true, deadline, late_done, top), late_done) == late_done);
    // A frame that waits first: the tick is its now, and the decision is the real now at the work's end.
    const Clock::time_point waited = deadline + microseconds(50);
    CHECK(app::frame_tick(false, deadline, waited, top) == waited);
    CHECK(std::max(app::frame_tick(false, deadline, waited, top), late_done) == late_done);
}

TEST_CASE("Frame pace: a missile's step stamps on the eq clock are evenly spaced across the order changes") {
    using std::chrono::microseconds;
    using Clock = std::chrono::steady_clock;
    constexpr std::int64_t kPeriodUs = 1000000 / 144;
    const std::array<std::int64_t, 4> works{1300, 3300, 5200, 6500}; // us, mixed; some frames overrun the period
    const Clock::time_point start{milliseconds(1000000)}; // the start's epoch, on eq_time's clock
    core::StepClock steps;
    steps.set_fixed(true);
    std::vector<std::uint32_t> stamps; // every step's time on eq_time's clock, in order
    Clock::time_point prev_present = start;
    Clock::time_point last_tick = start;
    for (int k = 1; k <= 900; ++k) {
        // Work first on frames 1-300 and 601-900, wait first between: the order changes both ways.
        const bool work_first = k <= 300 || k > 600;
        const Clock::time_point deadline = start + microseconds(k * kPeriodUs);
        const Clock::time_point top = work_first ? prev_present : std::max(prev_present, deadline);
        const Clock::time_point tick = app::frame_tick(work_first, deadline, top, last_tick);
        last_tick = tick;
        const auto due = steps.advance(static_cast<std::uint64_t>(
            std::chrono::duration_cast<microseconds>(tick - start).count()));
        for (const auto& st : due) stamps.push_back(app::step_eq_time(start, st.ms));
        const Clock::time_point work_end = top + microseconds(works[static_cast<std::size_t>(k) % works.size()]);
        prev_present = work_first ? std::max(deadline, work_end) : work_end;
    }
    REQUIRE(stamps.size() > 300); // 900 frames at 144 Hz is 6.25 s: about 375 steps
    // The steps fall 16 or 17 ms apart on the eq clock, whichever order the frame ran in.
    int uneven_steps = 0;
    for (std::size_t i = 1; i < stamps.size(); ++i) {
        const std::uint32_t gap = stamps[i] - stamps[i - 1];
        if (gap != 16 && gap != 17) ++uneven_steps;
    }
    CHECK(uneven_steps == 0);
    // The missile's gate (game/missiles.cpp: now - last_step > 0x20): its moves fall 33 or 34 ms apart.
    std::uint32_t last_move = stamps.front();
    int moves = 0;
    int uneven_moves = 0;
    for (std::size_t i = 1; i < stamps.size(); ++i) {
        const std::uint32_t gap = stamps[i] - last_move;
        if (gap <= 0x20) continue;
        if (gap != 33 && gap != 34) ++uneven_moves;
        last_move = stamps[i];
        ++moves;
    }
    CHECK(moves > 100);
    CHECK(uneven_moves == 0);
}

namespace {

using SimClock = std::chrono::steady_clock;
using std::chrono::microseconds;

// One frame of the loop in the order it takes (app/client_app.cpp). A work-first frame runs its work, then waits for
// its deadline, and display_.frame presents after that; a wait-first frame waits, then works and presents. The loop
// goes on at once after a present, so the real time is the previous present.
struct SimFrame {
    SimClock::time_point start{}, deadline{}, present{}, tick{};
    bool work_first = false;
    bool snapped = false; // the deadline is the frame's start: the previous frame ran past the next deadline
};

class PaceSim {
public:
    SimFrame step(bool work_first, microseconds period, microseconds work) {
        SimFrame f;
        f.start = real_;
        f.work_first = work_first;
        f.deadline = app::next_frame_deadline(deadline_, real_, period);
        f.snapped = f.deadline == real_;
        deadline_ = f.deadline;
        if (work_first) {
            f.present = std::max(real_ + work, f.deadline);
            f.tick = app::frame_tick(true, f.deadline, real_, last_);
        } else {
            const auto wake = std::max(real_, f.deadline);
            f.present = wake + work;
            f.tick = app::frame_tick(false, f.deadline, wake, last_);
        }
        last_ = f.tick;
        real_ = f.present;
        return f;
    }

private:
    SimClock::time_point real_{}, deadline_{}, last_{};
};

} // namespace

TEST_CASE("Frame pace: a work-first frame presents on its deadline if the work fits; a late one is not made up") {
    const microseconds period(1000000 / 144); // 6944 us
    const std::array<microseconds, 5> works{microseconds(1300), microseconds(3300), microseconds(5200),
                                            microseconds(6500), microseconds(9000)};
    PaceSim sim;
    SimClock::time_point previous_present{}, previous_deadline{};
    bool previous_on_time = false;
    int on_grid = 0, late = 0;
    for (int frame = 0; frame < 1440; ++frame) { // 10 seconds
        const auto work = works[static_cast<std::size_t>(frame * 3) % works.size()]; // a mixed order
        const auto f = sim.step(true, period, work);
        CAPTURE(frame);
        CHECK(f.present >= f.deadline);
        CHECK(f.tick == f.deadline);
        // The next deadline never falls before the previous present: a frame that ran long is not made up for.
        if (frame > 0) CHECK(f.deadline >= previous_present);
        // After a frame that presented on its deadline, the grid goes on one period at a time.
        if (frame > 0 && previous_on_time) CHECK(f.deadline - previous_deadline == period);
        const bool on_time = f.start + work <= f.deadline;
        if (on_time) {
            CHECK(f.present == f.deadline);
            ++on_grid;
        } else {
            ++late;
        }
        previous_on_time = on_time;
        previous_deadline = f.deadline;
        previous_present = f.present;
    }
    CHECK(on_grid > 0);
    CHECK(late > 0);
}

TEST_CASE("Frame pace: a change of order in play keeps the presents and the game clock on the grid") {
    const microseconds period(1000000 / 144);
    const std::array<microseconds, 3> works{microseconds(1300), microseconds(2500), microseconds(3300)};
    PaceSim sim;
    SimClock::time_point previous_tick{};
    for (int frame = 0; frame < 600; ++frame) {
        // The order alternates for 200 frames, then changes in blocks, then is work-first again.
        const bool work_first = frame < 200 ? frame % 2 == 0 : frame < 400 ? frame % 7 < 4 : frame >= 500;
        const auto work = works[static_cast<std::size_t>(frame) % works.size()];
        const auto f = sim.step(work_first, period, work);
        CAPTURE(frame);
        CHECK(f.present >= f.deadline);
        if (frame > 0) CHECK(f.tick - previous_tick == period);
        // A work-first frame presents on its deadline; a wait-first frame presents its work after the deadline.
        CHECK(f.present - f.deadline == (work_first ? microseconds(0) : work));
        previous_tick = f.tick;
    }
}

TEST_CASE("Frame pace: a change of cap or focus in play keeps the deadlines on their grid") {
    const std::array<microseconds, 5> works{microseconds(1300), microseconds(3300), microseconds(5200),
                                            microseconds(6500), microseconds(9000)};
    PaceSim sim;
    SimClock::time_point previous_present{}, previous_tick{};
    for (int frame = 0; frame < 1500; ++frame) {
        // 144 Hz, 60 Hz, then 144 Hz again; the window loses the focus for 200 frames in the middle of the 60 Hz run.
        const int cap = frame < 500 ? 144 : frame < 1000 ? 60 : 144;
        const bool focused = !(frame >= 600 && frame < 800);
        const bool work_first = app::work_before_wait(cap, false, focused, false, false);
        const microseconds period(1000000 / cap);
        const auto work = works[static_cast<std::size_t>(frame * 3) % works.size()];
        const auto f = sim.step(work_first, period, work);
        CAPTURE(frame);
        CAPTURE(cap);
        CAPTURE(focused);
        CHECK(f.present >= f.deadline);
        if (frame > 0) {
            CHECK(f.deadline >= previous_present);
            CHECK(f.tick > previous_tick);
            // Only a frame that did not snap to its start keeps the period exactly.
            if (!f.snapped) CHECK(f.tick - previous_tick == period);
        }
        previous_present = f.present;
        previous_tick = f.tick;
    }
}
