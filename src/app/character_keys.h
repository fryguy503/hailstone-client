#pragma once

// The key commands that act on the character alone: the connection and the character's actions (hot buttons'
// abilities, socials), nothing of a window's view. A window runs them in ClientApp::key_command; a headless box runs
// the ones its display sends it (step 4c, docs/research/headless-boxes.md "Where a key acts"), so the two act alike.

namespace hailstone::net {
class GameConnection;
}

namespace hailstone::app {

class ActionsUi;

// Whether `command` (game::KeyCommand) is one of character_key_command's.
bool is_character_key(int command);
// __ExecuteCmd's case for `command` when it is a character key: targeting yourself or a group member, the extended
// target keys, a spell gem, a combat ability button, auto attack (toggled: the window's red con tip and turn to the
// target are its own), consider, hail, sit, run / walk, camp, the potion belt's slots, stopping a cast or an action,
// /who, invite and disband, the aggro lock, clearing the target. With the interface locked (/safelock) those that
// need control of the player do nothing. False (nothing done) for any other command.
bool character_key_command(net::GameConnection& conn, ActionsUi& actions, int command);

} // namespace hailstone::app
