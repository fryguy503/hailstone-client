#pragma once

// The player's clipboard in the browser build. SDL has none there: its own stays inside the program.

#include <string>

namespace hailstone::platform {

// Before the first paste: tells the page where a pasted text goes (Module.pasted, web/hailstone.js).
void start_web_clipboard();
// Copies to the player's clipboard. The browser may refuse outside a key press or a click; the program's copy stands.
void set_web_clipboard(const char* text);
// The last text copied here or pasted with Ctrl+V. A page may not read the clipboard at any other time without asking.
std::string web_clipboard();

} // namespace hailstone::platform
