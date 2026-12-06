#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "app/debug_hide.h"
#include "game/doors.h"

using namespace hailstone;
using Kind = app::HiddenObjectTypes::Kind;

namespace {
bool says(const std::vector<std::string>& lines, const std::string& text) {
    for (const auto& l : lines)
        if (l.find(text) != std::string::npos) return true;
    return false;
}
} // namespace

TEST_CASE("/debug_hide: a type is hidden, shown again by the same command, and set on or off") {
    app::HiddenObjectTypes hidden;
    app::ObjectTypeCounts present;
    present.doors[58] = 3;
    present.ground[58] = 1;
    game::Door door;
    door.type = 58;
    game::GroundObject object;
    object.type = 58;
    CHECK_FALSE(hidden.hidden(door));

    auto out = app::run_debug_hide(hidden, "door 58", present);
    CHECK(says(out, "door type 58 hidden (3 in this zone)"));
    CHECK(hidden.hidden(door));
    CHECK_FALSE(hidden.hidden(object)); // each kind its own

    out = app::run_debug_hide(hidden, "Door 58", present); // the same again: shown
    CHECK(says(out, "door type 58 shown again"));
    CHECK_FALSE(hidden.hidden(door));

    app::run_debug_hide(hidden, "ground 58 on", present);
    app::run_debug_hide(hidden, "ground 58 on", present); // on stays on
    CHECK(hidden.hidden(object));
    app::run_debug_hide(hidden, "ground 58 off", present);
    CHECK_FALSE(hidden.hidden(object));
    CHECK(hidden.empty());
}

TEST_CASE("/debug_hide: the zone's types are listed, clear shows everything, bad input changes nothing") {
    app::HiddenObjectTypes hidden;
    app::ObjectTypeCounts present;
    present.doors[0] = 10;
    present.doors[58] = 2;
    app::run_debug_hide(hidden, "door 58", present);
    app::run_debug_hide(hidden, "door 99", present); // none in the zone: still listed, to be shown again

    auto out = app::run_debug_hide(hidden, "door", present);
    CHECK(says(out, "door type 0: 10"));
    CHECK(says(out, "door type 58: 2 (hidden)"));
    CHECK(says(out, "door type 99: 0 (hidden)"));
    CHECK(says(app::run_debug_hide(hidden, "ground", present), "no ground objects in this zone"));
    CHECK(says(app::run_debug_hide(hidden, "", present), "hidden: doors 58, 99; ground objects none"));

    for (const char* bad : {"door x", "door 58 maybe", "door 58 on extra", "window 58"}) {
        CAPTURE(bad);
        app::run_debug_hide(hidden, bad, present);
        CHECK(hidden.types(Kind::Door).size() == 2);
    }

    CHECK(says(app::run_debug_hide(hidden, "clear", present), "shown again"));
    CHECK(hidden.empty());
}
