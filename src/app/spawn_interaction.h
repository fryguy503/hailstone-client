#pragma once

#include <cstdint>

namespace hailstone::net {
class GameConnection;
}

namespace hailstone::app {

// Run a spawn's right-click action. The mouse can also consider ordinary NPCs and corpses when looting cannot start.
bool right_click_spawn(net::GameConnection& conn, std::uint32_t id, bool consider_npc, bool consider_corpse = false);

} // namespace hailstone::app
