// The box sets (core/box_sets.h) and how their windows talk to the one that started them (core/box_status.h).
#include <doctest/doctest.h>

#include <chrono>
#include <string>

#include "core/atomic_file.h"
#include "core/box_sets.h"
#include "core/box_status.h"
#include "core/file_writer.h"
#include "platform/process.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

BoxSet raid() {
    BoxSet s;
    s.name = "Raid";
    s.pacing = BoxPacing::Delay;
    s.delay = 7;
    s.max_loading = 6;
    s.launcher = true;
    s.background_fps = -1;
    s.relaunch = true;
    s.entries.push_back({"tank1", "Server One", "Bigtank", "tanks", true, false});
    s.entries.push_back({"cleric", "Server One", "", "healers", false, true});
    return s;
}

} // namespace

TEST_CASE("Box sets: the file keeps every set, its options and its entries") {
    BoxSets sets;
    sets.sets.push_back(raid());
    BoxSet group;
    group.name = "Group A";
    group.entries.push_back({"alpha", "", "Alf", "", true, false});
    group.entries.push_back({"beta", "", "Bee", "", true, true, true}); // minimized, and as a box
    sets.sets.push_back(group);
    sets.last = "Group A";

    const BoxSets back = parse_box_sets(box_sets_text(sets));
    REQUIRE(back.sets.size() == 2);
    CHECK(back.last == "Group A");
    const BoxSet& r = back.sets[0];
    CHECK(r.name == "Raid");
    CHECK(r.pacing == BoxPacing::Delay);
    CHECK(r.delay == 7);
    CHECK(r.max_loading == 6);
    CHECK(r.launcher);
    CHECK(r.background_fps == -1);
    CHECK(r.relaunch);
    REQUIRE(r.entries.size() == 2);
    CHECK(r.entries[0].username == "tank1");
    CHECK(r.entries[0].world == "Server One");
    CHECK(r.entries[0].character == "Bigtank");
    CHECK(r.entries[0].tag == "tanks");
    CHECK(r.entries[0].on);
    CHECK_FALSE(r.entries[0].minimized);
    CHECK_FALSE(r.entries[1].on);
    CHECK(r.entries[1].minimized);
    CHECK(r.entries[1].character.empty());
    const BoxSet& g = back.sets[1];
    CHECK(g.pacing == BoxPacing::Ready); // the defaults
    CHECK(g.delay == 3);
    CHECK(g.max_loading == 4);
    CHECK_FALSE(g.launcher);
    REQUIRE(g.entries.size() == 2);
    CHECK_FALSE(g.entries[0].headless);
    CHECK(g.entries[1].minimized);
    CHECK(g.entries[1].headless);
    CHECK(box_sets_text(back).find("beta||Bee||min,box") != std::string::npos);
}

TEST_CASE("Box sets: what cannot be read is dropped, and the values are kept in range") {
    const BoxSets sets = parse_box_sets("[Set:One]\n"
                                        "delay=99999\nmax_loading=0\nbackground_fps=-5\n"
                                        "entry1=a|W|Ann||\n"
                                        "entry2=|W|Nobody||\n"  // no account
                                        "entry3=A|W|Again||\n"  // the same account again (any case)
                                        "entry4=b|W|Bee|t|min\n"
                                        "entry6=c|W|Gap||\n"    // after a gap
                                        "[Set:]\nentry1=x|||\n" // no name
                                        "[Other]\nkey=1\n");
    REQUIRE(sets.sets.size() == 1);
    const BoxSet& s = sets.sets[0];
    CHECK(s.delay == kBoxMaxDelay);
    CHECK(s.max_loading == 1);
    CHECK(s.background_fps == -1);
    REQUIRE(s.entries.size() == 2);
    CHECK(s.entries[0].character == "Ann");
    CHECK(s.entries[1].username == "b");
    CHECK(s.entries[1].minimized);
}

TEST_CASE("Box sets: names and tags are cleaned, and a taken name gets a number") {
    CHECK(clean_box_set_name("  [Raid|1]\n ") == "Raid1");
    CHECK(clean_box_set_name(std::string(100, 'x')).size() == kBoxMaxNameBytes);
    CHECK(clean_box_tag(" heal|ers ") == "healers");
    BoxSets sets;
    sets.sets.push_back(raid());
    CHECK(unique_box_set_name(sets, "raid") == "raid 2");
    CHECK(unique_box_set_name(sets, "Group") == "Group");
    CHECK(unique_box_set_name(sets, "") == "Box set");
    CHECK(find_box_set(sets, "RAID") != nullptr);
}

TEST_CASE("Box sets: an export imports on another computer, renamed when the name is taken") {
    const std::string text = export_box_set(raid());
    CHECK(text.find("[Set:Raid]") != std::string::npos);
    CHECK(text.find("password") == std::string::npos);
    BoxSets mine;
    mine.sets.push_back(raid());
    const auto got = import_box_sets(text + "\n" + export_box_set(raid()), mine);
    REQUIRE(got.size() == 1); // (the same set twice in one paste is one)
    CHECK(got[0].name == "Raid 2");
    CHECK(got[0].entries.size() == 2);
    CHECK(import_box_sets("hello there", mine).empty());
}

TEST_CASE("Box sets: the old box ticks become the first set until the sets are saved") {
    test::ScratchDir dir("boxsets");
    const auto servers = dir.path();
    std::vector<SavedAccount> accounts(3);
    accounts[0].username = "one";
    accounts[0].box = true;
    accounts[0].character = "Uno";
    accounts[0].world = "W";
    accounts[1].username = "two";
    accounts[2].username = "three";
    accounts[2].box = true;
    BoxSets sets = load_box_sets("srv", accounts, servers);
    REQUIRE(sets.sets.size() == 1);
    CHECK(sets.sets[0].name == "Box set");
    CHECK(sets.last == "Box set");
    REQUIRE(sets.sets[0].entries.size() == 2);
    CHECK(sets.sets[0].entries[0].character == "Uno");
    CHECK(sets.sets[0].entries[1].username == "three");
    CHECK(load_box_sets("srv", {}, servers).sets.empty()); // nothing written yet

    sets.sets[0].name = "Kept";
    REQUIRE(save_box_sets("srv", sets, servers));
    const BoxSets back = load_box_sets("srv", accounts, servers);
    REQUIRE(back.sets.size() == 1);
    CHECK(back.sets[0].name == "Kept"); // the file wins over the ticks
    CHECK_FALSE(save_box_sets("", sets, servers));
}

TEST_CASE("Box status: a window's status and the launcher's commands go through files") {
    test::ScratchDir dir("boxstatus");
    const auto folder = box_status_dir("my-server", dir.path());
    BoxStatus s;
    s.state = BoxWindowState::InWorld;
    s.character = "Bigtank";
    s.note = "two\nlines";
    s.beat = 1'000;
    REQUIRE(write_box_status(folder, "Tank1", s));
    auto back = read_box_status(folder, "tank1"); // accounts compare without case
    REQUIRE(back);
    CHECK(back->state == BoxWindowState::InWorld);
    CHECK(back->character == "Bigtank");
    CHECK(back->note == "two lines");
    CHECK(back->beat == 1'000);
    // No window holds the account's lock: the status is a gone window's.
    CHECK_FALSE(box_window_running(folder, "tank1"));
    CHECK_FALSE(read_running_box_status(folder, "tank1"));
    {
        platform::HeldLock lock;
        std::string error;
        REQUIRE(lock.take(box_lock_file(folder, "Tank1"), error));
        CHECK(box_window_running(folder, "TANK1"));
        auto running = read_running_box_status(folder, "tank1");
        REQUIRE(running);
        CHECK(running->character == "Bigtank");

        // The frame's view: read on the file thread, answered from the last read.
        BoxStatusWatch watch;
        const auto t0 = std::chrono::steady_clock::now();
        CHECK_FALSE(watch.live(folder, "tank1"));
        watch.update(folder, {"Tank1", "Healer1"}, t0, std::chrono::seconds(3));
        core::file_writer().flush();
        CHECK(watch.update(folder, {"Tank1", "Healer1"}, t0, std::chrono::seconds(3)));
        REQUIRE(watch.live(folder, "TANK1"));
        CHECK(watch.live(folder, "tank1")->state == BoxWindowState::InWorld);
        CHECK_FALSE(watch.live(folder, "healer1")); // no window
        CHECK_FALSE(watch.live(dir.path(), "tank1")); // another folder
        lock.release();
        watch.update(folder, {"Tank1"}, t0 + std::chrono::seconds(3), std::chrono::seconds(3));
        core::file_writer().flush();
        CHECK(watch.update(folder, {"Tank1"}, t0 + std::chrono::seconds(3), std::chrono::seconds(3)));
        CHECK_FALSE(watch.live(folder, "tank1")); // its window went
    }
    CHECK_FALSE(box_window_running(folder, "tank1"));

    // The frame's writes, on the file thread.
    BoxStatus later = s;
    later.state = BoxWindowState::AtLogin;
    save_box_status_later(folder, "Tank1", later);
    send_box_command_later(folder, "tank1", "quit");
    core::file_writer().flush();
    REQUIRE(read_box_status(folder, "tank1"));
    CHECK(read_box_status(folder, "tank1")->state == BoxWindowState::AtLogin);
    CHECK(take_box_command(folder, "tank1") == "quit");
    remove_box_status_later(folder, "tank1");
    core::file_writer().flush();
    CHECK_FALSE(read_box_status(folder, "tank1"));
    REQUIRE(write_box_status(folder, "Tank1", s));
    remove_box_status(folder, "TANK1");
    CHECK_FALSE(read_box_status(folder, "tank1"));
    CHECK_FALSE(parse_box_status("[Box]\nstate=dancing\n"));

    CHECK_FALSE(take_box_command(folder, "tank1"));
    REQUIRE(write_box_command(folder, "tank1", "focus"));
    CHECK(take_box_command(folder, "Tank1") == "focus");
    CHECK_FALSE(take_box_command(folder, "tank1")); // taken once

    // The launcher posts quit while the child is reading the previous command.
    const auto claimed = folder / "tank1.cmd.reading";
    REQUIRE(write_file_atomic(claimed, ""));
    REQUIRE(write_box_command(folder, "Tank1", "quit"));
    CHECK_FALSE(take_box_command(folder, "tank1"));
    CHECK(std::filesystem::exists(claimed));
    REQUIRE(write_file_atomic(claimed, "focus\n"));
    CHECK(take_box_command(folder, "tank1") == "focus");
    CHECK(take_box_command(folder, "tank1") == "quit");
    CHECK_FALSE(take_box_command(folder, "tank1"));
    REQUIRE(write_file_atomic(claimed, "quit\n"));
    REQUIRE(write_box_command(folder, "Tank1", "focus"));
    clear_box_commands(folder, "Tank1");
    CHECK_FALSE(take_box_command(folder, "tank1"));

    for (int i = 0; i <= static_cast<int>(BoxWindowState::Crashed); ++i) {
        const auto st = static_cast<BoxWindowState>(i);
        CHECK(parse_box_state(box_state_name(st)) == st);
    }
    CHECK(box_state_loading(BoxWindowState::LoggingIn));
    CHECK(box_state_loading(BoxWindowState::Entering));
    CHECK_FALSE(box_state_loading(BoxWindowState::InWorld));
    CHECK_FALSE(box_state_loading(BoxWindowState::CharacterSelect));
}

TEST_CASE("Box sets: an old set's arrange key is ignored and not written again") {
    const BoxSets old = parse_box_sets("[Set:Old]\narrange=1\nrelaunch=1\nentry1=alpha|||\n");
    REQUIRE(old.sets.size() == 1);
    CHECK(old.sets[0].relaunch);
    REQUIRE(old.sets[0].entries.size() == 1);
    CHECK(box_sets_text(old).find("arrange") == std::string::npos);
}

TEST_CASE("Box sets: show_console is saved and loaded") {
    const BoxSets def = parse_box_sets("[Set:Default]\nentry1=alpha|||\n");
    REQUIRE(def.sets.size() == 1);
    CHECK_FALSE(def.sets[0].show_console);
    CHECK(box_sets_text(def).find("show_console=0") != std::string::npos);

    BoxSets on = def;
    on.sets[0].show_console = true;
    const BoxSets reloaded = parse_box_sets(box_sets_text(on));
    REQUIRE(reloaded.sets.size() == 1);
    CHECK(reloaded.sets[0].show_console);
}
