#pragma once

// The game connection's own switches from the settings (hailstone.ini, the character's settings file): the window's
// and a headless box's, which plays its character with the same ones (docs/research/headless-boxes.md, "Which windows
// are the box's": the Options window sets them on the display, which tells the box).

#include <string_view>

namespace hailstone {
class Config;
namespace net { class GameConnection; }
} // namespace hailstone

namespace hailstone::app {

// Every switch from `config` onto `conn` (ClientApp::apply_connection_settings): as a connection is made, and again
// when the settings file changes.
void apply_connection_settings(const Config& config, net::GameConnection& conn);

// Whether Options window option `name` is one of the connection's on/off switches (emu_stacking, cast_put_down ...).
bool connection_option(std::string_view name);
// A headless box told option `name`'s value by its display (which owns and saves the settings): kept in `config`
// for this run (Config::set_run_override: never written, so a connection the box makes later plays by it too) and
// set on `conn` when there is one. False when it is not one of the connection's switches.
bool take_connection_option(Config& config, net::GameConnection* conn, std::string_view name, int value);

} // namespace hailstone::app
