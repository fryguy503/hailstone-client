// A box set's launch (app/box_launcher.h): when each window starts, the windows crashing and started again, and
// the grid the windows are laid out in.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "app/box_launcher.h"

using namespace hailstone;
using namespace hailstone::app;
using std::chrono::seconds;

namespace {

BoxSet set_of(int n, BoxPacing pacing, int delay, int max_loading = 2) {
    BoxSet s;
    s.name = "Test";
    s.pacing = pacing;
    s.delay = delay;
    s.max_loading = max_loading;
    for (int i = 0; i < n; ++i)
        s.entries.push_back({"acct" + std::to_string(i), "W", "C" + std::to_string(i), {}, true, false});
    return s;
}

BoxStatus status(BoxWindowState state) {
    BoxStatus s;
    s.state = state;
    return s;
}

const auto t0 = BoxLauncher::Clock::time_point{} + seconds(1000);

} // namespace

TEST_CASE("Box launcher: a fixed delay starts one window each time it passes") {
    BoxLauncher l;
    l.start(set_of(3, BoxPacing::Delay, 5), false, t0);
    REQUIRE(l.due(t0) == std::size_t{0}); // the first at once
    l.started(0, 10, t0);
    CHECK_FALSE(l.due(t0 + seconds(4)));
    REQUIRE(l.due(t0 + seconds(5)) == std::size_t{1});
    l.started(1, 11, t0 + seconds(5));
    REQUIRE(l.due(t0 + seconds(10)) == std::size_t{2});
    l.started(2, 12, t0 + seconds(10));
    CHECK_FALSE(l.due(t0 + seconds(60)));
    CHECK_FALSE(l.queued());
}

TEST_CASE("Box launcher: Ready waits for windows to finish loading, and a slow one stops holding the queue") {
    BoxLauncher l;
    l.start(set_of(4, BoxPacing::Ready, 1, 2), true, t0); // this window plays the first
    CHECK(l.windows()[0].self);
    CHECK(l.loading(t0) == 1);
    REQUIRE(l.due(t0 + seconds(1)) == std::size_t{1});
    l.started(1, 1, t0 + seconds(1));
    CHECK(l.loading(t0 + seconds(1)) == 2);
    CHECK_FALSE(l.due(t0 + seconds(30))); // two loading: full
    l.report(0, status(BoxWindowState::InWorld));
    REQUIRE(l.due(t0 + seconds(30)) == std::size_t{2});
    l.started(2, 2, t0 + seconds(30));
    l.report(2, status(BoxWindowState::CharacterSelect)); // (stopped at character select: done loading)
    REQUIRE(l.due(t0 + seconds(31)) == std::size_t{3});
    l.started(3, 3, t0 + seconds(31));
    l.report(1, status(BoxWindowState::LoggingIn));
    // window 1 is still logging in past kSlow: it no longer counts (window 3 still does)
    CHECK(l.loading(t0 + seconds(1) + BoxLauncher::kSlow) == 1);
}

TEST_CASE("Box launcher: a crashed window starts again when the set says so, three times at most") {
    BoxSet set = set_of(2, BoxPacing::Delay, 0);
    set.relaunch = true;
    BoxLauncher l;
    l.start(set, false, t0);
    l.started(0, 1, t0);
    l.started(1, 2, t0);
    CHECK_FALSE(l.exited(2, 0)); // closed by the player: not a crash
    CHECK(l.windows()[1].state == BoxWindowState::Exited);
    int process = 1;
    for (int k = 0; k < BoxLauncher::kMaxRelaunches; ++k) {
        REQUIRE(l.exited(process, 3));
        CHECK(l.windows()[0].state == BoxWindowState::Waiting);
        REQUIRE(l.due(t0) == std::size_t{0});
        process += 10;
        l.started(0, process, t0);
    }
    CHECK_FALSE(l.exited(process, 3)); // the fourth crash stays down
    CHECK(l.windows()[0].state == BoxWindowState::Crashed);
    // asked to close, an error is not a crash
    BoxLauncher q;
    q.start(set, false, t0);
    q.started(0, 5, t0);
    q.note_quit(0);
    CHECK_FALSE(q.exited(5, 1));
    CHECK(q.windows()[0].state == BoxWindowState::Exited);
    CHECK(q.relaunch(0)); // the player's Relaunch
    CHECK(q.windows()[0].state == BoxWindowState::Waiting);
}

TEST_CASE("Box launcher: Skip and Stop leave windows out; a stale status does not move them") {
    BoxLauncher l;
    BoxSet set = set_of(4, BoxPacing::Delay, 0);
    set.entries[1].on = false; // off: not in this launch at all
    l.start(set, false, t0);
    REQUIRE(l.windows().size() == 3);
    l.report(0, status(BoxWindowState::InWorld)); // (left from an earlier run)
    CHECK(l.windows()[0].state == BoxWindowState::Waiting);
    l.skip(0);
    REQUIRE(l.due(t0) == std::size_t{1});
    l.stop();
    CHECK_FALSE(l.due(t0));
    CHECK_FALSE(l.queued());
    CHECK(l.relaunch(2)); // a left-out window can still be started
    CHECK(l.due(t0) == std::size_t{2});
    CHECK(l.find_account("ACCT3") == std::size_t{2});
    l.start_failed(2, "no program", t0);
    CHECK(l.windows()[2].state == BoxWindowState::Crashed);
}

TEST_CASE("Box launcher: added from a window already playing, its own row by account and the rest chosen") {
    BoxSet set = set_of(5, BoxPacing::Delay, 5);
    set.entries[3].on = false; // off in the set, but chosen: the window's ticks win
    BoxLauncher l;
    CHECK(l.add(set, {1, 2, 3}, "ACCT2") == 2); // acct2 is this window's: never started
    REQUIRE(l.windows().size() == 3);
    CHECK(l.windows()[0].self);
    CHECK(l.windows()[0].entry.username == "acct2");
    CHECK(l.windows()[0].state == BoxWindowState::InWorld);
    CHECK(l.windows()[1].entry.username == "acct1");
    CHECK(l.windows()[2].entry.username == "acct3");
    CHECK(l.loading(t0) == 0);              // (this window is in the world: it holds no one up)
    REQUIRE(l.due(t0) == std::size_t{1});   // the first at once
    l.started(1, 7, t0);
    CHECK_FALSE(l.due(t0 + seconds(4)));
    REQUIRE(l.due(t0 + seconds(5)) == std::size_t{2});
    l.started(2, 8, t0 + seconds(5));

    // more of the same set: a running window is left as it is, one that ended starts again, a new one joins
    CHECK(l.exited(8, 0) == false);
    CHECK(l.add(set, {1, 3, 4}, "acct2") == 2);
    REQUIRE(l.windows().size() == 4);
    CHECK(l.windows()[1].process == 7); // acct1 still runs
    CHECK(l.windows()[2].state == BoxWindowState::Waiting);
    CHECK(l.windows()[3].entry.username == "acct4");
    CHECK(l.add(set, {3, 4}, "acct2") == 0); // both wait already
    CHECK(l.add(set, {9}, "acct2") == 0);    // no such entry

    // a window whose account is in no set entry has no row of its own
    BoxLauncher solo;
    CHECK(solo.add(set, {0}, "elsewhere") == 1);
    REQUIRE(solo.windows().size() == 1);
    CHECK_FALSE(solo.windows()[0].self);
}

TEST_CASE("Box launcher: characters of a second set join while the first still runs, each by its own set's options") {
    BoxSet raid = set_of(3, BoxPacing::Delay, 0);
    raid.name = "Raid";
    raid.relaunch = true;
    raid.background_fps = 10;
    BoxSet duo = set_of(2, BoxPacing::Delay, 5);
    duo.name = "Duo";
    duo.entries[0].username = "other0";
    duo.entries[1].username = "ACCT1"; // (in both sets)
    duo.entries[1].character = "Another";
    BoxLauncher l;
    CHECK(l.add(raid, {1, 2}, "acct0") == 2);
    l.started(1, 11, t0);
    l.started(2, 12, t0);
    CHECK(l.add(duo, {0, 1}, "acct0") == 1); // acct1 plays already, for Raid
    REQUIRE(l.windows().size() == 4);
    CHECK(l.windows()[0].self);
    CHECK(l.windows()[1].entry.character == "C1");
    CHECK(l.windows()[3].entry.username == "other0");
    CHECK(l.set_of(0).background_fps == 10);
    CHECK(l.set_of(3).background_fps == 0);
    CHECK(l.set_of(9).entries.empty());
    // Duo's delay for Duo's window
    CHECK_FALSE(l.due(t0 + seconds(4)));
    REQUIRE(l.due(t0 + seconds(5)) == std::size_t{3});
    l.started(3, 13, t0 + seconds(5));
    // a crash: Raid's start again, Duo's do not
    CHECK(l.exited(12, 1));
    CHECK_FALSE(l.exited(13, 1));
    // the view's: both names, each account once
    CHECK(l.has_set("duo"));
    const BoxSet all = l.all_sets();
    CHECK(all.name == "Raid, Duo");
    CHECK(all.entries.size() == 4);
    // acct1 ended, then started from Duo: it plays Duo's character, by Duo's options
    CHECK_FALSE(l.exited(11, 0));
    CHECK(l.add(duo, {1}, "acct0") == 1);
    CHECK(l.windows()[1].entry.character == "Another");
    CHECK(l.set_of(1).name == "Duo");
    CHECK(l.windows()[1].launches == 0); // (its starts for Raid do not use up Duo's)
    l.clear();
    CHECK_FALSE(l.has_set("Raid"));
    CHECK(l.all_sets().name.empty());
}

TEST_CASE("Box launcher: an entry starts as a window, or with headless as a box with the same arguments") {
    BoxSet set;
    set.background_fps = 5;
    BoxEntry e{"alpha", "Server One", "Alf", "", true, true};
    BoxStartArgs a;
    a.install_dir = "inst";
    a.exe_suffix = ".exe";
    a.server_id = "srv";
    a.game_dir = "eq";
    const auto window = box_start_args(e, set, a);
    REQUIRE_FALSE(window.empty());
    CHECK(std::filesystem::path(window[0]).filename() == "hailstone.exe");
    const std::vector<std::string> rest{"--server", "srv", "--account", "alpha", "--box-child", "--character", "Alf",
                                        "--world", "Server One", "--minimized", "--background-fps", "5",
                                        "--game-dir", "eq"};
    CHECK(std::vector<std::string>(window.begin() + 1, window.end()) == rest);
    e.headless = true;
    const auto box = box_start_args(e, set, a);
    CHECK(std::filesystem::path(box[0]).filename() == "hailstone_box.exe");
    CHECK(std::vector<std::string>(box.begin() + 1, box.end()) == rest);
    // No character: it stops at character select.
    e.character.clear();
    a.exe_suffix.clear();
    const auto select = box_start_args(e, set, a);
    CHECK(std::filesystem::path(select[0]).filename() == "hailstone_box");
    CHECK(std::find(select.begin(), select.end(), "--no-enter") != select.end());
}

TEST_CASE("Box launcher: this window plays the first entry that is not a box; a set of boxes alone leaves it the launcher") {
    // acct0 a box, acct1 a window, acct2 a box: this window plays acct1, first in the launch; the boxes start on their
    // own, in the set's order.
    BoxSet set = set_of(3, BoxPacing::Delay, 5);
    set.entries[0].headless = true;
    set.entries[2].headless = true;
    BoxLauncher l;
    CHECK(l.start(set, true, t0));
    REQUIRE(l.windows().size() == 3);
    CHECK(l.windows()[0].self);
    CHECK(l.windows()[0].entry.username == "acct1");
    CHECK(l.windows()[1].entry.username == "acct0");
    CHECK(l.windows()[2].entry.username == "acct2");
    CHECK_FALSE(l.windows()[1].self);
    CHECK_FALSE(l.windows()[2].self);

    // Boxes alone: nobody is this window's (it shows them), whatever the set says.
    set.entries[1].headless = true;
    BoxLauncher boxes;
    CHECK_FALSE(boxes.start(set, true, t0));
    REQUIRE(boxes.windows().size() == 3);
    CHECK(std::ranges::none_of(boxes.windows(), [](const BoxLauncher::Window& w) { return w.self; }));
    CHECK(boxes.windows()[0].entry.username == "acct0");

    // A set kept as the launcher: nobody plays here, a window entry included.
    set.entries[1].headless = false;
    BoxLauncher kept;
    CHECK_FALSE(kept.start(set, false, t0));
    CHECK(std::ranges::none_of(kept.windows(), [](const BoxLauncher::Window& w) { return w.self; }));
}
