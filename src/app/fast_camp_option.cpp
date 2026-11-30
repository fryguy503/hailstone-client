#include "app/fast_camp_option.h"

#include "core/config.h"
#include "net/game_connection.h"

namespace hailstone::app {
namespace {

bool blocked(const net::GameConnection* conn) { return conn && conn->client_fast_camp_blocked(); }

} // namespace

std::optional<int> fast_camp_option(const Config& config, const net::GameConnection* conn, std::string_view name) {
    if (name == "fast_camp_blocked") return blocked(conn) ? 1 : 0;
    if (name == "fast_camp") return !blocked(conn) && config.get_bool("game.fast_camp", false) ? 1 : 0;
    return std::nullopt;
}

bool set_fast_camp_option(Config& config, net::GameConnection* conn, std::string_view name, int value) {
    if (name == "fast_camp_blocked") return true;
    if (name != "fast_camp") return false;
    if (blocked(conn)) return true;
    config.set_bool("game.fast_camp", value != 0);
    if (conn) conn->set_fast_camp(value != 0);
    return true;
}

} // namespace hailstone::app
