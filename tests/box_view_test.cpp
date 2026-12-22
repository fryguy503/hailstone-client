// A box set's windows as every window sees them (app/box_view.h): this window's launch's, then the set's others that
// run, whichever window started them, found by their status files.
#include <doctest/doctest.h>

#include <map>
#include <string>
#include <vector>

#include "app/box_view.h"
#include "core/ascii_case.h"

using namespace hailstone;
using namespace hailstone::app;

namespace {

BoxSet set_of(int n) {
    BoxSet s;
    s.name = "Raid";
    for (int i = 0; i < n; ++i) s.entries.push_back({"acct" + std::to_string(i), "W", "C" + std::to_string(i), {}, true, false});
    return s;
}

BoxStatus status(BoxWindowState state, std::string character, bool box) {
    BoxStatus s;
    s.state = state;
    s.character = std::move(character);
    if (box) s.epoch = "0123456789abcdef0123456789abcdef";
    return s;
}

} // namespace

TEST_CASE("Box view: with no launch, the set's accounts that run are listed, boxes and windows, by their status") {
    const BoxSet set = set_of(4);
    BoxLauncher none;
    std::map<std::string, BoxStatus> running{{"acct1", status(BoxWindowState::InWorld, "Clerah", true)},
                                              {"acct3", status(BoxWindowState::CharacterSelect, "", false)}};
    const auto status_of = [&](std::string_view a) -> std::optional<BoxStatus> {
        for (const auto& [k, v] : running)
            if (iequals(k, a)) return v;
        return std::nullopt;
    };
    const auto rows = box_view_rows(none, &set, "", status_of);
    REQUIRE(rows.size() == 2); // (acct0 and acct2 do not run: not listed)
    CHECK(rows[0].entry.username == "acct1");
    CHECK_FALSE(rows[0].launch); // (not this window's to start)
    CHECK(rows[0].running);
    CHECK(rows[0].box);
    CHECK(rows[0].entry.headless);
    CHECK(rows[0].character == "Clerah"); // as it plays
    CHECK(rows[0].state == BoxWindowState::InWorld);
    CHECK(rows[1].entry.username == "acct3");
    CHECK_FALSE(rows[1].box); // a window: no stream link
    CHECK(rows[1].character == "C3"); // (none in its status yet: the set's)

    // This window's own account is never listed again; its accounts to read are the set's others.
    CHECK(box_view_rows(none, &set, "ACCT1", status_of).size() == 1);
    CHECK(box_view_accounts(none, &set, "acct1") == std::vector<std::string>{"acct0", "acct2", "acct3"});
    // No set: nothing.
    CHECK(box_view_rows(none, nullptr, "", status_of).empty());
}

TEST_CASE("Box view: the launch's windows first, as it has them; the set's others that run after, once") {
    BoxSet set = set_of(4);
    set.entries[0].headless = set.entries[2].headless = true;
    BoxLauncher l;
    const auto t0 = BoxLauncher::Clock::time_point{} + std::chrono::seconds(100);
    l.start(set, true, t0); // this window plays acct1 (the first that is not a box); acct0, acct2, acct3 wait
    l.started(1, 7, t0);    // acct0 started as a box
    // acct0 (its own launch) and acct3 (another window's, say) run; acct2 waits in the queue.
    std::map<std::string, BoxStatus> running{{"acct0", status(BoxWindowState::InWorld, "Boxa", true)},
                                              {"acct3", status(BoxWindowState::InWorld, "Other", false)}};
    const auto status_of = [&](std::string_view a) -> std::optional<BoxStatus> {
        const auto it = running.find(std::string(a));
        return it == running.end() ? std::nullopt : std::optional<BoxStatus>(it->second);
    };
    const auto rows = box_view_rows(l, &set, "acct1", status_of);
    REQUIRE(rows.size() == 4); // the launch's four, and acct3 only once (it is in the launch, waiting)
    CHECK(rows[0].self);
    CHECK(rows[0].launch == std::size_t{0});
    CHECK(rows[1].entry.username == "acct0");
    CHECK(rows[1].box); // started by this window, a box
    CHECK(rows[1].launches == 1);
    CHECK(rows[2].entry.username == "acct2");
    CHECK_FALSE(rows[2].running); // waiting in the queue
    CHECK(rows[3].entry.username == "acct3");
    CHECK(rows[3].launch); // the launch's row, not a second one from its status
    // The launch's accounts are read too, this window's own aside.
    CHECK(box_view_accounts(l, &set, "acct1") == std::vector<std::string>{"acct0", "acct2", "acct3"});

    // A launch cleared: the set's windows that run stay listed, as found ones.
    l.clear();
    const auto after = box_view_rows(l, &set, "acct1", status_of);
    REQUIRE(after.size() == 2);
    CHECK(after[0].entry.username == "acct0");
    CHECK_FALSE(after[0].launch);
    CHECK(after[0].box);
    CHECK(after[1].entry.username == "acct3");
}
