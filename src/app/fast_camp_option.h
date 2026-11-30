#pragma once

// The Options window's Fast Camp (Hailstone's, not the original's; net::GameConnection::set_fast_camp):
//   fast_camp          the player's choice, hailstone.ini game.fast_camp (off by default)
//   fast_camp_blocked  read only: 1 while the server's rules ([camping] client_fast_camp = off) or an add-on's
//                      HAILSTONE_FLAG_BLOCK_CLIENT_FAST_CAMP turn the shortcut off (GameConnection::client_fast_camp_blocked)
// While blocked, fast_camp reads 0 and setting it leaves the saved choice alone, so it returns on another server.

#include <optional>
#include <string_view>

namespace hailstone {
class Config;
}

namespace hailstone::net {
class GameConnection;
}

namespace hailstone::app {

// One of the options above; nullopt for another name. `conn` may be null (no session).
std::optional<int> fast_camp_option(const Config& config, const net::GameConnection* conn, std::string_view name);
// Sets fast_camp in `config` and on `conn` (the caller saves it) unless it is blocked; fast_camp_blocked cannot be
// set. False for another name.
bool set_fast_camp_option(Config& config, net::GameConnection* conn, std::string_view name, int value);

} // namespace hailstone::app
