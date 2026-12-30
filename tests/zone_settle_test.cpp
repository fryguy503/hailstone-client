// app/zone_settle.h: the loading screen stays up after the zone-in until the world has been drawn whole.
#include <doctest/doctest.h>

#include "app/zone_settle.h"

using namespace hailstone::app;

namespace {
ZoneSettleFrame drawn(std::size_t waiting = 0, std::size_t shadows = 0, std::size_t grass = 0) {
    ZoneSettleFrame f;
    f.actors_waiting = waiting;
    f.shadow_builds = shadows;
    f.grass_waiting = grass;
    f.scene = f.ui = true;
    return f;
}
} // namespace

TEST_CASE("zone settle: plugin questions accept the mouse without bypassing the interface lock") {
    struct Case {
        bool in_game, interface_locked, settling, consent_pending, mouse_locked;
    };
    const Case cases[] = {
        {false, false, false, false, false}, // Loading and the other pregame screens retain their mouse.
        {false, false, false, true, false},
        {false, false, true, false, false},
        {false, false, true, true, false},
        {false, true, false, false, false},
        {false, true, false, true, false},
        {false, true, true, false, false},
        {false, true, true, true, false},
        {true, false, false, false, false}, // Ordinary play remains unlocked.
        {true, false, false, true, false},
        {true, false, true, false, true},   // Settling keeps other windows from taking presses.
        {true, false, true, true, false},   // The native question is reachable during settling.
        {true, true, false, false, true},   // /safelock always wins in game, including during a question.
        {true, true, false, true, true},
        {true, true, true, false, true},
        {true, true, true, true, true},
    };
    for (const auto& c : cases) {
        CAPTURE(c.in_game);
        CAPTURE(c.interface_locked);
        CAPTURE(c.settling);
        CAPTURE(c.consent_pending);
        CHECK(ui_mouse_locked(c.in_game, c.interface_locked, c.settling, c.consent_pending) == c.mouse_locked);
    }
}

TEST_CASE("zone settle: at least kMinFrames drawn frames, even with nothing left to build") {
    ZoneSettle s;
    CHECK_FALSE(s.active());
    CHECK_FALSE(s.update(drawn(), 0.0)); // not begun: nothing ends
    s.begin(10.0);
    CHECK(s.active());
    ZoneSettleFrame blank; // no scene or UI drawn (a skipped frame): does not count
    CHECK_FALSE(s.update(blank, 10.0));
    for (int i = 1; i < ZoneSettle::kMinFrames; ++i) CHECK_FALSE(s.update(drawn(), 10.0 + i * 0.016));
    CHECK(s.update(drawn(), 10.1));
    CHECK_FALSE(s.active());
    CHECK_FALSE(s.timed_out());
    CHECK(s.progress() == 1.0f);
}

TEST_CASE("zone settle: waits for every spawn in view to be dressed and every shadow cube drawn") {
    ZoneSettle s;
    s.begin(0.0);
    CHECK_FALSE(s.update(drawn(40), 0.1));
    float p0 = s.progress();
    CHECK(s.detail().find("40 left") != std::string::npos);
    CHECK_FALSE(s.update(drawn(20), 0.2));
    CHECK(s.progress() > p0);
    float p1 = s.progress();
    CHECK_FALSE(s.update(drawn(30), 0.3)); // more spawns arrived: the bar does not go back
    CHECK(s.progress() >= p1);
    CHECK_FALSE(s.update(drawn(0, 2), 0.4)); // dressed; shadows still building
    CHECK(s.detail() == "Casting shadows");
    CHECK(s.update(drawn(0, 0), 0.5));
    CHECK(s.progress() == 1.0f);
}

TEST_CASE("zone settle: pending visible objects keep the cover until ready or timed out") {
    ZoneSettle s;
    auto frame = drawn();
    frame.objects_waiting = 2;
    s.begin(0.0);
    for (int i = 0; i < ZoneSettle::kMinFrames; ++i) CHECK_FALSE(s.update(frame, 0.1 * i));
    CHECK(s.detail() == "Loading objects (2 left)");
    CHECK(s.update(drawn(), 1.0));
    CHECK_FALSE(s.timed_out());
    s.begin(0.0);
    CHECK(s.update(frame, ZoneSettle::kTimeout));
    CHECK(s.timed_out());
}

TEST_CASE("zone settle: a model that never dresses cannot keep the loading screen up") {
    ZoneSettle s;
    s.begin(5.0);
    CHECK_FALSE(s.update(drawn(1), 5.0 + ZoneSettle::kTimeout - 0.01));
    CHECK(s.update(drawn(1), 5.0 + ZoneSettle::kTimeout));
    CHECK(s.timed_out());
    CHECK_FALSE(s.active());
    // A new zone-in starts afresh.
    s.begin(100.0);
    CHECK(s.active());
    CHECK_FALSE(s.timed_out());
    CHECK(s.frames() == 0);
}

TEST_CASE("zone settle: the grass nearby holds the loading screen up at most kGrassWait") {
    ZoneSettle s;
    s.begin(9.0);
    CHECK_FALSE(s.update(drawn(0, 0, 5), 9.9));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 9.95));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 10.0)); // the rest is done now
    CHECK(s.detail() == "Growing the grass (5 left)");
    CHECK(s.grass_left() == 5);
    CHECK(s.grass_wait(10.0) == 0.0);
    CHECK_FALSE(s.timed_out());
    CHECK_FALSE(s.update(drawn(0, 0, 5), 10.999));
    CHECK(s.update(drawn(0, 0, 5), 11.0));
    CHECK(s.grass_wait(11.0) == 1.0);
    CHECK_FALSE(s.timed_out());
    CHECK_FALSE(s.active());

    // With the grass ready, the rest done is enough.
    ZoneSettle ready;
    ready.begin(9.0);
    CHECK_FALSE(ready.update(drawn(0, 0, 5), 9.9));
    CHECK_FALSE(ready.update(drawn(0, 0, 5), 9.95));
    CHECK_FALSE(ready.update(drawn(0, 0, 5), 10.0));
    CHECK(ready.update(drawn(0, 0, 0), 10.5));

    // Grass ready on the third frame: done on that frame, as before.
    ZoneSettle immediate;
    immediate.begin(9.0);
    CHECK_FALSE(immediate.update(drawn(0, 0, 5), 9.9));
    CHECK_FALSE(immediate.update(drawn(0, 0, 5), 9.95));
    CHECK(immediate.update(drawn(0, 0, 0), 10.0));
}

TEST_CASE("zone settle: the grass second starts only once the rest is done") {
    ZoneSettle s;
    s.begin(0.0);
    CHECK_FALSE(s.update(drawn(1, 0, 0), 10.0));
    CHECK_FALSE(s.update(drawn(1, 0, 0), 10.1));
    CHECK_FALSE(s.update(drawn(1, 0, 0), 10.2));
    CHECK(s.detail() == "Dressing characters (1 left)");
    CHECK_FALSE(s.update(drawn(1, 0, 0), 13.999));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 14.0)); // rest done at 14.0
    CHECK(s.detail() == "Growing the grass (5 left)");
    CHECK_FALSE(s.update(drawn(0, 0, 5), 14.999));
    CHECK(s.update(drawn(0, 0, 5), 15.0));
    CHECK_FALSE(s.timed_out());
}

TEST_CASE("zone settle: after the rest, new spawns do not hold it up past the grass wait") {
    {
        ZoneSettle s;
        s.begin(9.0);
        CHECK_FALSE(s.update(drawn(0, 0, 5), 9.9));
        CHECK_FALSE(s.update(drawn(0, 0, 5), 9.95));
        CHECK_FALSE(s.update(drawn(0, 0, 5), 10.0));
        CHECK(s.update(drawn(3, 0, 0), 10.2)); // grass ready: done at once
    }
    {
        ZoneSettle s;
        s.begin(9.0);
        CHECK_FALSE(s.update(drawn(0, 0, 5), 9.9));
        CHECK_FALSE(s.update(drawn(0, 0, 5), 9.95));
        CHECK_FALSE(s.update(drawn(0, 0, 5), 10.0));
        CHECK_FALSE(s.update(drawn(3, 0, 5), 10.2));
        CHECK_FALSE(s.update(drawn(3, 0, 5), 10.9));
        CHECK(s.update(drawn(3, 0, 5), 11.0)); // still done at +1.0
    }
}

TEST_CASE("zone settle: cancel and begin clear the grass wait and the rest time") {
    ZoneSettle s;
    s.begin(9.0);
    CHECK_FALSE(s.update(drawn(0, 0, 5), 9.9));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 9.95));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 10.0));
    s.cancel();
    CHECK_FALSE(s.active());
    CHECK_FALSE(s.update(drawn(), 10.5));
    s.begin(20.0);
    CHECK(s.active());
    CHECK(s.grass_wait(20.5) == 0.0);
    CHECK_FALSE(s.update(drawn(0, 0, 5), 20.4));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 20.45));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 20.5)); // rest done at 20.5
    CHECK_FALSE(s.update(drawn(0, 0, 5), 21.499));
    CHECK(s.update(drawn(0, 0, 5), 21.5));
}

TEST_CASE("zone settle: the overall timeout ends a grass wait with tiles left, without timed_out") {
    ZoneSettle s;
    s.begin(0.0);
    CHECK_FALSE(s.update(drawn(1, 0, 0), 0.1));
    CHECK_FALSE(s.update(drawn(1, 0, 0), 0.2));
    CHECK_FALSE(s.update(drawn(1, 0, 0), 0.3));
    CHECK_FALSE(s.update(drawn(0, 0, 5), 14.5)); // rest done at 14.5
    CHECK_FALSE(s.update(drawn(0, 0, 5), 14.999));
    CHECK(s.update(drawn(0, 0, 5), 15.0));
    CHECK_FALSE(s.timed_out());
}

TEST_CASE("zone settle: character files have more room only while a loading screen is up") {
    using hailstone::assets::wld::WldFile;
    CHECK(WldFile::kLoadingRetainBudget > WldFile::kDefaultRetainBudget);
    CHECK(character_file_room(true, false) == WldFile::kLoadingRetainBudget);
    CHECK(character_file_room(false, true) == WldFile::kLoadingRetainBudget);
    // Play, the login screen after a lost link, character select: whatever ended the load.
    CHECK(character_file_room(false, false) == WldFile::kDefaultRetainBudget);
    ZoneSettle settle;
    settle.begin(0.0);
    CHECK(character_file_room(false, settle.active()) == WldFile::kLoadingRetainBudget);
    settle.cancel();
    CHECK(character_file_room(false, settle.active()) == WldFile::kDefaultRetainBudget);
}
