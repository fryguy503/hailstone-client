#pragma once

// The client's commands that work its windows (/layoutprofiles, /chatmanager, /clickcast, /keydiagnostics, /abilitybook,
// /finditem and /advi, /filter, /note, /copylayout, /chattabs, /xtarget, /hotbutton):
// run where the windows are, the window's ClientApp or a headless box's
// BoxLogin (docs/research/headless-boxes.md "Commands": every line runs in the box while one is shown).

#include <string>
#include <string_view>

namespace hailstone::mq { class ChatTextFilters; }
namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

class ActionsUi;
class UiApi;
struct UiHost;

struct WindowCommandContext {
    net::GameConnection& conn;
    UiApi* ui = nullptr;
    UiHost& host;
    mq::ChatTextFilters* text_filters = nullptr; // the scripts' chat text filters (/filter name), none: not there
    std::string server_name;                     // the server's, as the layout files name it (/copylayout)
    ActionsUi* actions = nullptr;                // the hot buttons' socials (/hotbutton), none: not made
};

// The command of handler `h` (GameConnection's client handlers: "Hailstone_finditem", "Cmd_note" ...) run on the
// windows; false: not one of these.
bool run_window_command(WindowCommandContext& ctx, std::string_view h, const std::string& args);

} // namespace hailstone::app
