#pragma once

// The connection state the client's frame acts on (app/client_app_login.cpp update_connection). The add-on gate
// (addon_world_allowed) can hold the frame while the connection goes on through OP_NewZone to InZone: the server does
// not wait for the client's load. When the gate opens, the zone the server put us in has still to be loaded, and
// entering first would place the player against the old zone's geometry (character select's, at the first zone-in)
// and start the settle that the load then cancels. So an InZone (or Camping) with a zone still to load counts as the
// last step of the zone-in: the zone loads this frame and the world is entered on the next. Hailstone's own.

#include "net/game_connection.h"

namespace hailstone::app {

inline net::ConnectionState frame_connection_state(net::ConnectionState state, bool zone_to_load_pending) {
    using S = net::ConnectionState;
    if ((state == S::InZone || state == S::Camping) && zone_to_load_pending) return S::ZoneEntering;
    return state;
}

} // namespace hailstone::app
