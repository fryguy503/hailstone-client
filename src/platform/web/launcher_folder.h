#pragma once

// The Hailstone folder on the player's disk, when the page came from Hailstone's launcher (web/launcher, docs/web.md
// "The launcher"): the program's file calls become requests to it.

namespace hailstone::platform {

// Puts the folder at `mount` (absolute, not there yet). Not on the browser's main thread. False without a launcher.
bool mount_launcher_folder(const char* mount);

} // namespace hailstone::platform
