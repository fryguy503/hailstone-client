#pragma once

// Where a key command acts while a window shows a headless box (step 3d, then 4c: docs/research/headless-boxes.md
// "Where a key acts"). The character is the box's; the view, the windows and the camera are the display's. A key
// that only touches what the display draws acts there; a key that acts on the character goes to the box, as what
// the box can run itself or as what the display decided from its own view.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

#include "app/box_windows.h"
#include "app/character_keys.h"
#include "app/lua_ui_menu.h"
#include "game/mechanics/controls.h"
#include "game/chat_input.h"
#include "game/keymap.h"
#include "game/slash_commands.h"

namespace hailstone::app {

// The display's own keys: its windows shown or hidden, the chat input, the cameras, the hot bars' pages, a
// screenshot. They change nothing of the character's.
inline bool box_view_command(int command) {
    using C = game::KeyCommand;
    const auto is = [&](C c) { return command == static_cast<int>(c); };
    if (command >= game::kChatKeyFirst && command <= game::kChatKeyLast) return true; // (what is sent is refused)
    if (command == kAbilityBookCommand || command == kInventoryManagerCommand || command == kAugmentManagerCommand)
        return true;
    if (command >= static_cast<int>(C::HOTPAGE1_1) && command <= static_cast<int>(C::HOTPAGE10_10)) return true;
    // The spell book is left out: opening it sits the player down (a stand state the box's would not put back).
    if (is(C::SPELLBOOK)) return false;
    if (toggle_command_window(command)) return true;
    for (const C c : {C::FULLSCREEN, C::CLOSE_TOP_WINDOW, C::MOUSELOOK, C::MOUSELOOK_ENGAGE, C::TOGGLECAM,
                      C::FIRST_PERSON_CAMERA, C::OVERHEAD_CAMERA, C::CHASE_CAMERA, C::USER1_CAMERA, C::USER2_CAMERA,
                      C::TETHER_CAMERA, C::TOGGLE_GUILDMGMTWIN, C::TOGGLE_RAIDWIN, C::TOGGLE_FRIENDSWIN, C::INVENTORY,
                      C::OPEN_INV_BAGS, C::CLOSE_INV_BAGS, C::TOGGLE_INV_BAGS, C::MAIN, C::ABILITIES, C::COMBAT,
                      C::SOCIALS, C::TOGGLE_MAINMENUWIN, C::TOGGLE_SKILLS_WND, C::CMD_TOGGLE_COMBAT_ABILITY_WIN,
                      C::TOGGLE_HOTBOX1WIN, C::TOGGLE_OPTIONSWIN, C::SCREENCAP, C::TELL, C::REPLY, C::CMDMODE_SAY,
                      C::CMDMODE_EMOTE, C::HISTORY_UP, C::HISTORY_DOWN, C::PAGEUP, C::PAGEDOWN, C::CYCLEREPLY,
                      C::CYCLEREPLY_BACK, C::CLIP_IN, C::CLIP_OUT, C::TOGGLE_CONTEXTMENUS, C::CMD_TOGGLE_BANK_BAGS})
        if (is(c)) return true;
    return false;
}

enum class BoxKeyHome : std::uint8_t {
    Display,   // box_view_command: acts on the display
    Character, // the box runs it as a window would (app/character_keys.h): sent as the key command
    Target,    // a target cycle key: picked on the display (its view: on screen, line of sight, the cycle's order),
               // the spawn sent to the box
    HotButton, // a hot button: sent as bar, the display's page of it, button (the box presses that button)
    Movement,  // moving, turning and duck: the body's (step 4d: the display takes it, or the box ducks)
    Refused,   // not sent yet: the ones that need the window's physics or world objects (duck, use) and the rest
};

// The display's keys that open and close the box's windows, and turn its hot bars' pages (app/box_windows.h: every
// window is the box's but the display's few): while the display draws the box's windows (piece 3 of the remote
// windows, docs/research/headless-boxes.md) they go to the box as a Key command, which runs them on its own windows;
// before that they stay the display's (its own windows). A key toggling one of the display's windows
// (kDisplayScreens: the map, the compass, the options) stays here. The spell book's is not among them: it is refused
// (above).
inline bool box_window_key(int command) {
    using C = game::KeyCommand;
    // (Escape too: it closes the top window, which is the box's)
    for (const C c : {C::INVENTORY, C::OPEN_INV_BAGS, C::CLOSE_INV_BAGS, C::TOGGLE_INV_BAGS, C::CMD_TOGGLE_BANK_BAGS,
                      C::MAIN, C::ABILITIES, C::COMBAT, C::SOCIALS, C::CLOSE_TOP_WINDOW})
        if (command == static_cast<int>(c)) return true;
    if (command >= static_cast<int>(C::HOTPAGE1_1) && command <= static_cast<int>(C::HOTPAGE10_10)) return true;
    const char* screen = toggle_command_window(command);
    return screen && std::ranges::find(kDisplayScreens, std::string_view(screen)) == kDisplayScreens.end();
}

inline BoxKeyHome box_key_home(int command) {
    using C = game::KeyCommand;
    const auto in = [&](C first, C last) {
        return command >= static_cast<int>(first) && command <= static_cast<int>(last);
    };
    if (box_view_command(command)) return BoxKeyHome::Display;
    if (in(C::HOT1_1, C::HOT10_12)) return BoxKeyHome::HotButton;
    for (const C c : {C::TARGETPC, C::CYCLEPCTARGETS, C::TARGETNPC, C::CYCLENPCTARGETS, C::TARGETCORPSE,
                      C::CYCLECORPSETARGETS, C::TOGGLETARGET, C::TOGGLETWOTARGETS})
        if (command == static_cast<int>(c)) return BoxKeyHome::Target;
    if (is_character_key(command)) return BoxKeyHome::Character;
    // Duck goes with the body (step 4d): its jump check and room to stand are the body's.
    if (game::mechanics::is_movement_command(command) || command == static_cast<int>(C::DUCK)) return BoxKeyHome::Movement;
    return BoxKeyHome::Refused;
}

// Step 4a (docs/research/headless-boxes.md, "Commands"): where a line runs while a box is shown. Every line goes to
// the box (typed on the display, a script's, a hot button's), which runs it, but for the display's own commands (the
// map, the display, sound and mouse settings, the camera, the chat windows' look, the UI skin, the /debug_ ones): the
// box asks the display to run those (net::box::DisplayRequest RunLine, ClientCommand), which runs only these. The
// windows' commands (/finditem, /chatmanager, /note, /copylayout ...) are the box's, as its windows are
// (app/window_commands.h).
// Whether the display moves the shown box's body (docs/research/headless-boxes.md "Who moves the body"). It does
// by default, so the body steps with no round trip and nothing is handed back mid-climb or mid-fall: the box moves it
// only while one of its movers runs (/nav, /stick, /moveto, /follow, a script's), after the server placed it (it
// takes the body; the display takes it again from there), and when the display goes quiet. Not while the copy has no
// body to step (zoning, before the player is in) or the character is dead (the server places the corpse).
struct BoxBodyState {
    bool ready = false;     // the copy's player is in and its zone loaded
    bool settling = false;  // behind the loading screen
    bool dead = false;
    bool box_moves = false; // the box's own state: one of its movers runs
};
inline bool display_moves_body(const BoxBodyState& s) { return s.ready && !s.settling && !s.dead && !s.box_moves; }

enum class BoxLineHome : std::uint8_t { Display, Box };

// The handlers of the original's table that ClientApp::client_command answers on the display (client_app_commands.cpp),
// less Cmd_xtarget and Cmd_hotbutton, and the windows' (app/window_commands.h: /copylayout, /filter, /note).
inline constexpr std::array<std::string_view, 20> kDisplayCommandHandlers = {
    "Cmd_chatfontsize", "Cmd_clearallchat", "Cmd_clearchat",    "Cmd_combatmusic",   "Cmd_dynamiclights",
    "Cmd_fontface",     "Cmd_fullscreen",   "Cmd_indicator",    "Cmd_loadskin",      "Cmd_map",
    "Cmd_mixahead",     "Cmd_mousespeed",   "Cmd_particledensity", "Cmd_reversesound", "Cmd_shadows",
    "Cmd_showgrass",    "Cmd_shownames",    "Cmd_showspelleffects", "Cmd_usercolor",  "Cmd_viewport"};
// The window's own words outside the table: its client hooks (the debug ones, the performance window, a
// screenshot, lighting, the browser, /foreground), the camera, and the import of another client's characters
// (GameConnection::send_command's "Hailstone_camera", "Hailstone_import").
inline constexpr std::array<std::string_view, 11> kDisplayWords = {
    "/perf", "/screenshot", "/lighting", "/web", "/beep", "/foreground", "/camera", "/import", "/hsbox",
    "/settingsprofiles", "/hssetting"};

// Whether client handler `h` (GameConnection's client_commands) is the display's: ClientApp::client_command runs it
// there for a box (net::box::DisplayRequest ClientCommand).
inline bool display_client_handler(std::string_view h) {
    return h == "Hailstone_camera" || h == "Hailstone_import" || h == "Hailstone_settingsprofiles" ||
           std::ranges::find(kDisplayCommandHandlers, h) != kDisplayCommandHandlers.end();
}

inline BoxLineHome box_line_home(std::string_view line, bool gm, const game::EqStrings* strings) {
    std::string_view rest = line;
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    if (rest.starts_with('/')) {
        std::string word(rest.substr(0, rest.find(' ')));
        for (char& c : word) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (word.starts_with("/debug_") || std::ranges::find(kDisplayWords, word) != kDisplayWords.end())
            return BoxLineHome::Display;
    }
    const game::CommandLine cl = game::parse_command_line(line, gm, strings);
    if (cl.kind == game::CommandLine::Kind::Command &&
        std::ranges::find(kDisplayCommandHandlers, std::string_view(game::slash_commands()[cl.index].handler)) !=
            kDisplayCommandHandlers.end())
        return BoxLineHome::Display;
    return BoxLineHome::Box;
}

} // namespace hailstone::app
