#pragma once

// The browser build's folders. The game folder: the player picks it on the page (web/hailstone.js), which keeps the browser's File
// objects; here they become a read-only folder in the program's file system. Only the parts that are read are copied
// into memory, and nothing can be written back.

#include <cstddef>

namespace hailstone::platform {

// Puts the picked files under `mount` (absolute, not there yet). Not on the browser's main thread. Returns how many
// files there are.
std::size_t mount_picked_folder(const char* mount);

// Puts the browser's private storage for this site at `mount`: the settings and logs, kept from visit to visit. False
// when the browser gives none (a private window): the folder is then in memory, and gone with the page.
bool mount_browser_storage(const char* mount);

} // namespace hailstone::platform
