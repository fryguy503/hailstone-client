// The connection state the client's frame acts on (app/zone_entry.h): with the add-on gate held through a zone-in,
// the zone the server put us in loads before the world is entered. The frame itself (app/client_app_login.cpp
// update_connection) is not driven here.

#include <doctest/doctest.h>

#include "app/zone_entry.h"

using namespace hailstone;
using S = net::ConnectionState;

TEST_CASE("Zone entry: in the zone with nothing left to load, the world is entered") {
    CHECK(app::frame_connection_state(S::InZone, false) == S::InZone);
    CHECK(app::frame_connection_state(S::Camping, false) == S::Camping);
}

TEST_CASE("Zone entry: in the zone with a zone still to load, it loads first") {
    CHECK(app::frame_connection_state(S::InZone, true) == S::ZoneEntering);
    CHECK(app::frame_connection_state(S::Camping, true) == S::ZoneEntering);
}

TEST_CASE("Zone entry: the other states are left as they are") {
    for (S s : {S::Idle, S::WorldConnecting, S::WorldAuth, S::CharacterSelect, S::Creating, S::EnteringWorld, S::ZoneConnecting,
                S::ZoneEntering, S::Zoning, S::Disconnected})
        for (bool pending : {false, true}) CHECK(app::frame_connection_state(s, pending) == s);
}
