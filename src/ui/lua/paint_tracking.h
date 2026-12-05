#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

struct lua_State;

// What a Lua window's draw read, recorded while it draws, so that a cached HUD can redraw only the windows whose
// inputs changed (ui/lua/window_replay.h, docs/dev-ui.md "UI refresh rate").
//
// The functions the scripts call are wrapped once, when they are registered: a wrapped call adds its class to the
// mask of the window drawing. Anything not classified is Volatile: a window that calls it draws on every HUD refresh,
// as every window did before.
namespace hailstone::ui::lua::paint {

using Classes = std::uint16_t;
inline constexpr Classes kPure = 0;     // draws or reads nothing that changes without input (ImGui's layout calls)
inline constexpr Classes kGame = 1;     // game or UI state that changes only through core::ui_revision's sources
inline constexpr Classes kMotion = 2;   // also the player's and its target's positions (a distance, a location label)
inline constexpr Classes kVolatile = 4; // time, input state, animation, or not classified: draws on every refresh
inline constexpr Classes kEffect = 8;   // acts (a click, an option): Volatile, and bumps the Ui revision
// Keeps a frame-stamped protocol with other windows or the client (ui.GetFrameCount, hs.ReplaceWindow: "drawn within
// the last frames"). Such a window cannot be kept while others draw, but a refresh the whole HUD skips is fine: the
// ImGui and UI frame counters stand still with it.
inline constexpr Classes kFrame = 16;
// Reads the keys (ui.IsKeyPressed, ui.IsKeyDown): drawn again on a key's repaint (ui::detail::InputRefresh::Keys),
// which keeps the windows that read none.
inline constexpr Classes kKeys = 32;
// Reads the left or right mouse button's state (ui.IsMouseDown and the other button queries, by their button): drawn
// again on a repaint for that button's press or release over the world (no window under the mouse, no popup), which
// keeps the windows that read neither. A click on a window repaints every window.
inline constexpr Classes kMouseLeft = 64;
inline constexpr Classes kMouseRight = 128;
// The game areas a kGame or kMotion read depends on (core/ui_revision.h Source); one with none of them depends on
// kAreaDefault, set as it is recorded. No read shows a spawn's animation: that area has no bit.
inline constexpr Classes kAreaOther = 1u << 8;   // Source::Game
inline constexpr Classes kAreaChat = 1u << 9;    // Source::Chat
inline constexpr Classes kAreaVitals = 1u << 10; // Source::Vitals
inline constexpr Classes kAreaSpawnHp = 1u << 11; // Source::SpawnHp
inline constexpr Classes kAreaMask = kAreaOther | kAreaChat | kAreaVitals | kAreaSpawnHp;
// With kMotion: every spawn's position (core/ui_revision.h Source::SpawnMotion: the minimap, a list of spawns with
// their distances), not only the player's and its target's.
inline constexpr Classes kSpawnMotion = 1u << 12;
inline constexpr Classes kAreaDefault = kAreaOther | kAreaVitals | kAreaSpawnHp; // not the chat
// The class a read was given, without its areas (for the tests and /perf).
constexpr Classes base_classes(Classes c) { return static_cast<Classes>(c & ~kAreaMask); }

// The windows' classes so far this draw. Recording is on only around a window's draw (Recording).
Classes current();
// For a C++ function whose answer depends on the moment only some of the time (an item's recast while it runs).
// `what` names it for /debug_hudstats when it is the first to make the draw Volatile (Recording::first_volatile).
void note(Classes classes, const char* what = "(a C++ read)");
// For an answer that changes with the clock at a known time (a countdown's next second, a blink's next toggle): the
// window drawing is kept until then and draws again at that time, instead of on every refresh (ui.RedrawIn). The
// earliest asked wins; 0 draws it again on the next refresh.
void note_redraw_in(std::chrono::steady_clock::duration delay);

class Recording {
public:
    Recording();
    ~Recording();
    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;
    Classes classes() const;
    // The earliest time a read asked to draw again at (note_redraw_in); time_point::max() when none did.
    std::chrono::steady_clock::time_point redraw_at() const;
    // The name of the first call that made the draw Volatile or an Effect (empty: none), for /perf and the tests.
    const std::string& first_volatile() const;

private:
    Classes saved_;
    std::chrono::steady_clock::time_point saved_redraw_at_;
    bool was_on_;
};

// The frame's ImGui window count as the window's draw began (-1: none drawing). A ui.Begin or ui.BeginChild of an
// ImGui window first begun before it (another window's, appended to) makes the draw Volatile: a kept window's draw
// list would hold the other's content, or lose its own.
void set_begin_floor(int first_order);
void note_window_begun(int begin_order);

// Classifies one name. Paths are the table's prefix and the key ("Item", "UI.inventory.Item", "gamepad.down").
using Classifier = std::function<Classes(std::string_view path)>;

// Wraps the functions of the table at `index`, and of its sub-tables down to `depth` levels, by `classify`; a value
// classified kPure stays as it is. A function met twice (the hs.UI facade's aliases) gets the same wrapper; one
// already wrapped is left. Wrappers keep the original's upvalues: they call it.
void track_table(lua_State* L, int index, const Classifier& classify, int depth = 2);

// The Lua UI state's own tables: the ImGui bindings (the global `ui`, lua_imgui.cpp and LuaUi's additions) by name,
// and os.clock / os.time / os.date and math.random (Volatile).
Classes classify_ui_binding(std::string_view name);
void track_ui_state(lua_State* L);

// The function a wrapper calls (the value itself when it is not one), at the top of the stack.
void push_unwrapped(lua_State* L, int index);
bool is_tracked(lua_State* L, int index);

} // namespace hailstone::ui::lua::paint
