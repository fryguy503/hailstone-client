#include "ui/lua/paint_tracking.h"

#include <string>
#include <vector>

#include <lua.hpp>

#include "core/ui_revision.h"

namespace hailstone::ui::lua::paint {
namespace {

// One LuaUi per process, drawn on the main thread (LuaUi::frame).
bool g_on = false;
Classes g_mask = kPure;
int g_begin_floor = -1;
std::string g_first_volatile; // the first call that made this draw Volatile (Recording::first_volatile)
std::chrono::steady_clock::time_point g_redraw_at = std::chrono::steady_clock::time_point::max();

void mark(Classes classes, lua_State* L, int name_index, const char* what = "(a C++ read)") {
    if (!g_on) return;
    // (Frame too: what keeps the window from being kept while others draw.)
    if ((classes & (kVolatile | kEffect | kFrame)) && g_first_volatile.empty()) {
        std::size_t n = 0;
        const char* name = L ? lua_tolstring(L, name_index, &n) : nullptr;
        if (name) g_first_volatile.assign(name, n);
        else g_first_volatile = what;
    }
    // A game read that names no area reads the default ones (kAreaDefault): a window's mask keeps them however its
    // reads mix.
    if ((classes & (kGame | kMotion)) && !(classes & kAreaMask)) classes = static_cast<Classes>(classes | kAreaDefault);
    g_mask = static_cast<Classes>(g_mask | classes);
}

// Upvalue 1 the original function, 2 its classes, 3 its name.
int tracked_call(lua_State* L) {
    const auto classes = static_cast<Classes>(lua_tointeger(L, lua_upvalueindex(2)));
    mark(classes, L, lua_upvalueindex(3));
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    // After the call: what it changed is what the other windows' next draws must see.
    if (classes & kEffect) core::ui_revision::bump(core::ui_revision::Source::Ui);
    return lua_gettop(L);
}

// `seen` (absolute index): original function -> its wrapper (or itself), table -> true.
void track(lua_State* L, int t, int seen, const std::string& prefix, const Classifier& classify, int depth) {
    t = lua_absindex(L, t);
    lua_pushvalue(L, t);
    lua_pushboolean(L, 1);
    lua_rawset(L, seen);
    std::vector<std::string> keys;
    lua_pushnil(L);
    while (lua_next(L, t)) {
        if (lua_type(L, -2) == LUA_TSTRING && (lua_isfunction(L, -1) || lua_istable(L, -1)))
            keys.emplace_back(lua_tostring(L, -2));
        lua_pop(L, 1);
    }
    for (const std::string& key : keys) {
        lua_pushlstring(L, key.data(), key.size());
        lua_rawget(L, t);
        const std::string path = prefix + key;
        if (lua_istable(L, -1)) {
            lua_pushvalue(L, -1);
            const bool visited = lua_rawget(L, seen) != LUA_TNIL;
            lua_pop(L, 1);
            if (!visited && depth > 0) track(L, -1, seen, path + ".", classify, depth - 1);
            lua_pop(L, 1);
            continue;
        }
        if (is_tracked(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        const Classes classes = classify(path);
        lua_pushvalue(L, -1);
        if (lua_rawget(L, seen) != LUA_TNIL) {
            // An alias of one already met (the hs.UI facade's) keeps the same value, if it is classified alike: a
            // plain C function can stand under two names that are not.
            Classes met = kPure;
            if (is_tracked(L, -1)) {
                lua_getupvalue(L, -1, 2);
                met = static_cast<Classes>(lua_tointeger(L, -1));
                lua_pop(L, 1);
            }
            if (met == classes) {
                lua_remove(L, -2);
                lua_pushlstring(L, key.data(), key.size());
                lua_insert(L, -2);
                lua_rawset(L, t);
                continue;
            }
        }
        lua_pop(L, 1);
        if (classes != kPure) {
            lua_pushvalue(L, -1);
            lua_pushinteger(L, classes);
            lua_pushlstring(L, path.data(), path.size());
            lua_pushcclosure(L, &tracked_call, 3); // [original, wrapper]
            lua_pushvalue(L, -1);
            lua_insert(L, -3); // [wrapper, original, wrapper]
            lua_pushvalue(L, -2);
            if (lua_rawget(L, seen) == LUA_TNIL) {
                lua_pop(L, 1);
                lua_rawset(L, seen); // seen[original] = wrapper: the first name met decides its aliases
            } else {
                lua_pop(L, 3); // [wrapper]
            }
            lua_pushlstring(L, key.data(), key.size());
            lua_insert(L, -2);
            lua_rawset(L, t);
        } else {
            lua_pushvalue(L, -1);
            if (lua_rawget(L, seen) == LUA_TNIL) {
                lua_pop(L, 1);
                lua_pushvalue(L, -1);
                lua_rawset(L, seen); // seen[original] = original
            } else {
                lua_pop(L, 2);
            }
        }
    }
}

// ImGui calls that only lay out and draw into the current window, or read state that changes with input alone (a
// hover, a click, a focus: an input repaints the whole HUD, ClientApp::run). Everything else in `ui` is Volatile.
constexpr std::string_view kPureUi[] = {
    "Begin", "End", "BeginChild", "EndChild", "SetNextWindowSize", "SetNextWindowPos", "SetNextWindowSizeConstraints",
    "SetNextWindowBgAlpha", "SetNextWindowCollapsed", "IsWindowCollapsed", "SetWindowFontScale", "Text",
    "TextColored", "TextDisabled", "TextWrapped", "SeparatorText", "LabelText", "BulletText", "CalcTextSize", "TextRows",
    "Button", "SmallButton", "InvisibleButton", "EdgeButton", "Selectable", "Checkbox", "SliderFloat", "SliderInt",
    "ColorButton", "ColorPicker3", "ColorEdit3", "InputText", "InputTextWithHint", "InputTextMultiline",
    "BeginCombo", "EndCombo", "SetItemDefaultFocus", "IsItemDeactivatedAfterEdit", "ProgressBar",
    "CollapsingHeader", "TreeNode", "TreePop", "Image", "ImageButton", "SameLine", "PushTextWrapPos",
    "PopTextWrapPos", "NewLine", "Separator", "Spacing", "Dummy", "Indent", "Unindent", "BeginGroup", "EndGroup",
    "PushID", "PopID", "SetNextItemWidth", "GetContentRegionAvail", "GetCursorPos", "SetCursorPos",
    "SetCursorScreenPos", "GetScrollY", "SetScrollY", "GetScrollMaxY", "GetWindowPos", "GetWindowSize",
    "PushClipRect", "PopClipRect", "SetScrollHereY", "IsWindowFocused", "IsWindowAppearing", "IsItemFocused",
    "BeginTable", "EndTable", "TableNextRow", "TableNextColumn", "TableSetColumnIndex", "TableGetHoveredColumn", "BeginDisabled",
    "EndDisabled", "TableSetupColumn", "TableHeadersRow", "TableHeadersRowClicked", "TableSetupScrollFreeze",
    "TableGetSortSpecs", "BeginTabBar", "EndTabBar", "BeginTabItem", "EndTabItem", "BeginTooltip", "EndTooltip",
    "SetTooltip", "OpenPopup", "BeginPopup", "BeginPopupContextItem", "BeginPopupContextWindow", "EndPopup",
    "BeginMenu", "EndMenu", "CloseCurrentPopup", "MenuItem", "SetNextItemAllowOverlap", "IsItemHovered",
    "IsItemClicked", "IsItemActive", "IsItemDisabled", "IsWindowHovered", "GetItemID", "BeginDragDropSource",
    "SetDragDropPayload", "EndDragDropSource", "BeginDragDropTarget", "AcceptDragDropPayload", "EndDragDropTarget",
    "PushStyleColor", "PopStyleColor", "PushStyleVar", "PushStyleColors", "PushStyleVars", "PopStyleVar",
    "GetItemRect", "GetStyleAlpha", "DrawRect", "DrawRectGradient", "DrawLine", "DrawCircleFilled", "DrawCircle",
    "DrawTriangleFilled", "DrawRectFilled", "DrawText", "DrawImage", "GetCursorScreenPos", "PushFont", "PopFont",
    "PushChatFont", "ChatFontSize",
    // A clock read that keeps the window (it asks for its own redraw: ui.RedrawIn, note_redraw_in).
    "Clock", "RedrawIn",
    // Whole seconds: it asks for a redraw at the next one itself (lua_imgui.cpp Seconds).
    "Seconds",
    // Display size, scale, modifiers, wheel: input or a resize repaints everything; its fps notes itself Volatile.
    "GetIO",
    // The buttons' state: a click on a window repaints the whole HUD with every window drawn; a left or right
    // button's press or release over the world, the windows that read it (they note kMouseLeft / kMouseRight,
    // lua_imgui.cpp). The mouse's position, which moves over the scene without a repaint, stays Volatile; the keys:
    // kKeys.
    "IsMouseDown", "IsMouseClicked", "IsMouseReleased", "IsMouseDoubleClicked", "IsMouseDragging",
    // A window's liveness from ImGui (held while kept), and the Ui revision itself (every window reads it).
    "GetWindowId", "WindowUp", "StateRevision", "Invalidate",
    // The frame number for a cache within one frame. The reads that fill it are recorded for the window that filled
    // it alone: a value other windows are given goes through FrameShared instead.
    "MemoFrame",
    // A value shared within one frame: it notes the reads its build made for each window it is given to itself.
    "FrameShared",
    // A rect in the window: a move over a window, or out of one, repaints the HUD as input (IsItemHovered). Not
    // GetMousePos: a move over the world repaints nothing (ImGuiLayer::needs_refresh).
    "IsMouseHoveringRect",
    // LuaUi's: the window beneath draws inside this one's recording.
    "base_window"};

int track_library_function(lua_State* L, const char* table, const char* key) {
    if (lua_getglobal(L, table) != LUA_TTABLE) {
        lua_pop(L, 1);
        return 0;
    }
    track_table(L, -1, [key](std::string_view name) { return name == key ? kVolatile : kPure; }, 0);
    lua_pop(L, 1);
    return 1;
}

} // namespace

Classes classify_ui_binding(std::string_view name) {
    for (std::string_view pure : kPureUi)
        if (name == pure) return kPure;
    // A setting changed, or the managed frames' registrations, bump the Ui revision themselves (lua_host.cpp): an
    // unchanged SetSetting, which a window may make every frame, is no action.
    // A managed frame's rect stays fresh while the window that published it is kept, and one that moved bumps the Ui
    // revision (lua_host.cpp).
    // A settings change bumps the UI revision. Reading a setting alone never depends on HP or mana.
    if (name == "GetSetting" || name == "SetSetting") return static_cast<Classes>(kGame | kAreaOther);
    if (name == "managed_frame_revision" ||
        name == "managed_frame_settings" || name == "managed_frame_publish_rect" || name == "managed_frame_rect")
        return kGame;
    if (name == "GetFrameCount") return kFrame;
    if (name == "DisableWindow") return kEffect;
    // A key's repaint draws the windows that read the keys, and keeps the rest (ui.IsKeyPressed has no repeat).
    if (name == "IsKeyPressed" || name == "IsKeyDown") return kKeys;
    // Takes the request (an Effect when there is one, lua_managed_frame_take_open).
    if (name == "managed_frame_take_open") return kGame;
    // Draws over every window, outside the window's own draw list: not kept, though a refresh the whole HUD skips
    // keeps it as it is (as kFrame does).
    if (name == "Foreground") return kFrame;
    return kVolatile; // time, input state, the foreground list, focus, the clipboard, the editor, registrations
}

void track_ui_state(lua_State* L) {
    if (lua_getglobal(L, "ui") == LUA_TTABLE) track_table(L, -1, &classify_ui_binding, 0);
    lua_pop(L, 1);
    for (const char* key : {"clock", "time", "date"}) track_library_function(L, "os", key);
    for (const char* key : {"random", "randomseed"}) track_library_function(L, "math", key);
}

Classes current() { return g_mask; }

void note(Classes classes, const char* what) {
    mark(classes, nullptr, 0, what);
    if (classes & kEffect) core::ui_revision::bump(core::ui_revision::Source::Ui);
}

void note_redraw_in(std::chrono::steady_clock::duration delay) {
    if (!g_on) return;
    const auto at = std::chrono::steady_clock::now() + std::max(delay, std::chrono::steady_clock::duration::zero());
    if (at < g_redraw_at) g_redraw_at = at;
}

void set_begin_floor(int first_order) { g_begin_floor = first_order; }

void note_window_begun(int begin_order) {
    if (g_on && g_begin_floor >= 0 && begin_order < g_begin_floor) {
        if (!(g_mask & (kVolatile | kEffect)) && g_first_volatile.empty()) g_first_volatile = "(appended to another's window)";
        g_mask = static_cast<Classes>(g_mask | kVolatile);
    }
}

Recording::Recording() : saved_(g_mask), saved_redraw_at_(g_redraw_at), was_on_(g_on) {
    g_mask = kPure;
    g_redraw_at = std::chrono::steady_clock::time_point::max();
    g_on = true;
    if (!was_on_) g_first_volatile.clear();
}

Recording::~Recording() {
    const Classes mine = g_mask;
    g_mask = was_on_ ? static_cast<Classes>(saved_ | mine) : saved_;
    g_redraw_at = was_on_ ? std::min(saved_redraw_at_, g_redraw_at) : saved_redraw_at_;
    g_on = was_on_;
}

Classes Recording::classes() const { return g_mask; }
std::chrono::steady_clock::time_point Recording::redraw_at() const { return g_redraw_at; }
const std::string& Recording::first_volatile() const { return g_first_volatile; }

void track_table(lua_State* L, int index, const Classifier& classify, int depth) {
    index = lua_absindex(L, index);
    luaL_checkstack(L, 12, "paint tracking");
    lua_newtable(L);
    const int seen = lua_gettop(L);
    track(L, index, seen, std::string(), classify, depth);
    lua_pop(L, 1);
}

void push_unwrapped(lua_State* L, int index) {
    if (is_tracked(L, index)) lua_getupvalue(L, index, 1);
    else lua_pushvalue(L, index);
}

bool is_tracked(lua_State* L, int index) { return lua_tocfunction(L, index) == &tracked_call; }

} // namespace hailstone::ui::lua::paint
