#pragma once

// Which windows a headless box draws on the display (docs/research/headless-boxes.md "Which windows are the box's"):
// every window is the box's, run in the box's Lua UI against its own state and drawn on the display from the box's
// draw data, unless it is one of the display's: its views of the world and the HUD, which read the copy and change
// every frame (the map, the gauges, buffs, the cast bar, the hot bars, chat), and its own settings and screens.
// Both ends read these lists: the box draws only its windows (ui::lua::LuaUi::set_window_filter), the display hides
// its own of the same names while it shows a box.
//
// The pack's windows go by their ui.window names, the modern pack's (ui/modern); a name listed also stands for the
// numbered copies of it ("Chat 2", "Hotbuttons 3", "Item Display 2"). Every add-on folder's window (a plugin's, an MQ
// script's: a tag that is not the pack's "") is the box's: it reads the box's own state.
//
// The lists are the modern pack's: with another pack (the Gamepad pack's windows go by other names) a shown box's
// windows are not drawn remotely, and the display draws all of its own (kBoxWindowsPack).

#include <array>
#include <string_view>

namespace hailstone::app {

inline constexpr std::string_view kBoxWindowsPack = "modern";

namespace detail {
// `name` is `base`, or `base`, a space and a number: its numbered copies ("Chat 2"), not another window whose name
// starts with it ("Group Invite").
inline bool window_named(std::string_view name, std::string_view base) {
    if (name == base) return true;
    if (name.size() < base.size() + 2 || !name.starts_with(base) || name[base.size()] != ' ') return false;
    for (const char c : name.substr(base.size() + 1))
        if (c < '0' || c > '9') return false;
    return true;
}
} // namespace detail

// The display's own windows, never the box's (decided 2026-12-20: the box owns everything but these). The views of
// the world: the map and its parts, the compass, the zone guide's path, the cursor; chat, its
// lines streamed from the box. Its screen's modes and its interfaces (C++ windows over the display's own); the
// windows that need the display's renderer or screen; and the screens before the world. The box's windows open these
// by asking the display (net::box::DisplayRequest: the box's EQ menu's Map, Box Set). The Options window, the
// sounds and the Nameplate Manager are the box's: they read and set the display's options through it
// (app/box_options.h).
inline constexpr std::array<std::string_view, 26> kDisplayPackWindows = {
    // the world, chat; the cursor (the item or money held, its copy's; a hot button or book spell the box's frame
    // names, net::box::UiFrame::cursor, drawn here at the mouse with no round trip)
    "Map", "Minimap", "Map Toolbar", "Edit Map Label", "Compass", "Zone Path", "Zone Guide", "Cursor Item", "Chat",
    // the display's screen modes and interfaces
    "Video Modes", "Load Skin",
    // the display's renderer and screen; Set Appearance and Body Tint try a change on the character's model, which only
    // the display loads, and send their Accept to the box (app/box_ui_call.h face_change_call, dye_armor_call)
    "Item Preview", "Web Browser", "Bug Report", "Send Feedback", "Crash Report", "Set Appearance", "Body Tint",
    // before the world
    "Box Set", "Login", "Server Select", "Character Select", "Character Creation", "Server add-ons", "Server Plugins",
    "Server Management",
};

// The stock screens of the display's windows a box's window may open: a key toggling one stays the display's
// (box_window_key: every other window key goes to a shown box), and the box asks the display to show one
// (net::box::DisplayRequest), counting it as drawn so its menus offer it (UiHost::display_presents).
inline constexpr std::array<std::string_view, 13> kDisplayScreens = {
    "MapViewWnd", "CompassWindow", "ZoneGuideWnd",    "ZonePathWnd",       "VideoModesWindow",
    "LoadskinWnd", "BoxLaunchWnd", "BrowserWnd", "BugReportWindow", "CrashReportWindow",
    "PlayerCustomizationWnd", "BodyTintWnd", "ObjectPreviewWnd",
};
inline bool display_screen(std::string_view screen) {
    for (std::string_view s : kDisplayScreens)
        if (s == screen) return true;
    return false;
}

// Windows both draw: the box's windows open them in the box (a right click's item display, a stack's quantity, a
// confirmation, a context menu: Game Menus draws every menu the UI host opens), and the display's own windows open
// them on the display (its own questions and menus), so the display does not hide its own of these names. The chat
// windows are the display's, but their settings the box's: the Chat Window Manager is the box's, and a chat tab's
// menu and a link that asks the server open in the box (UiHost::box_chat_menu, box_chat_link).
inline constexpr std::array<std::string_view, 9> kBoxAlsoWindows = {
    "Item Display", "Spell Display", "Quantity", "Confirmation Dialog Box", "Large Dialog", "Enter Text",
    "Color Picker", "Icon Selection", "Game Menus",
};

inline bool display_window(std::string_view name) {
    for (std::string_view w : kDisplayPackWindows)
        if (detail::window_named(name, w)) return true;
    return false;
}
inline bool box_also_window(std::string_view name) {
    for (std::string_view w : kBoxAlsoWindows)
        if (detail::window_named(name, w)) return true;
    return false;
}

// The box's windows the display draws over its own (net::box::UiWindow::top), by ImGui window name, besides ImGui's
// popups, menus and tooltips: the modern pack's context menus, which its Game Menus window opens as plain windows
// ("##gamemenu1", ...; ui/modern/menus.lua). A box's chat tab menu opens there, over the display's chat window.
inline bool box_top_window(std::string_view imgui_name) { return imgui_name.starts_with("##gamemenu"); }

// Whether the Lua window `name` of folder `tag` ("" the pack's own) is the box's alone: drawn by the box, and the
// display's own of that name hidden while it shows the box.
inline bool box_window(std::string_view name, std::string_view tag) {
    if (!tag.empty()) return true;
    return !display_window(name) && !box_also_window(name);
}

} // namespace hailstone::app
