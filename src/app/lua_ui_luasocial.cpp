// Lua socials for the UI packs (game/lua_social.h, mq::ScriptHost): what the Lua social editor and the hot buttons'
// faces read and change. Socials are numbered 0..119 as hs.OpenSocialEditor numbers them.

#include <algorithm>
#include <array>
#include <cctype>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <lua.hpp>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/sha256.h"
#include "ui/lua/paint_tracking.h"
#include "game/hotbuttons.h"
#include "game/lua_social.h"
#include "mq/lua_mq.h"
#include "mq/tlo.h"
#include "plugin/lua_keep.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {

namespace {

constexpr int kSocials = game::kSocialPages * game::kSocialButtons;
constexpr int kEditorState = 1000; // the Lua state an editor's dry run uses (mq::ButtonPress::state)

UiHost& host_of(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

// hs.LuaSocial's hash of each social's code (an editor reads it every frame), made again when the code differs from
// what it was made from: whatever changed it (SetLuaSocial, an import, the file) is seen. hs.LuaSocial's second
// upvalue, owned by the state.
struct HashCache {
    struct Entry {
        bool made = false;
        std::string press, face, hex;
    };
    std::array<Entry, kSocials> entries;
};

int gc_hash_cache(lua_State* L) {
    static_cast<HashCache*>(lua_touserdata(L, 1))->~HashCache();
    return 0;
}

// The hex hash of social n's code, from the cache while its code is the same.
const std::string& social_hash(HashCache& cache, int n, const game::LuaSocial& lua) {
    HashCache::Entry& e = cache.entries[static_cast<std::size_t>(n)];
    if (!e.made || e.press != lua.press || e.face != lua.face) {
        e.made = false; // until all three are set again (an exception may come between)
        e.hex = to_hex(game::lua_social_hash(lua));
        e.press = lua.press;
        e.face = lua.face;
        e.made = true;
    }
    return e.hex;
}

// The social number argument, or -1 when it is out of range or there are no socials.
int social_arg(lua_State* L, int i) {
    UiHost& h = host_of(L);
    lua_Integer n = luaL_checkinteger(L, i);
    return h.hot_buttons && n >= 0 && n < kSocials ? static_cast<int>(n) : -1;
}

const char* mode_name(plugin::ButtonMode m) {
    switch (m) {
    case plugin::ButtonMode::Press: return "press";
    case plugin::ButtonMode::Full: return "full";
    default: return "off";
    }
}

void set_str(lua_State* L, const char* key, std::string_view v) {
    lua_pushlstring(L, v.data(), v.size());
    lua_setfield(L, -2, key);
}
void set_int(lua_State* L, const char* key, lua_Integer v) {
    lua_pushinteger(L, v);
    lua_setfield(L, -2, key);
}
void set_bool(lua_State* L, const char* key, bool v) {
    lua_pushboolean(L, v);
    lua_setfield(L, -2, key);
}

void push_rules(lua_State* L, const plugin::ButtonRules& r) {
    lua_createtable(L, 0, 4);
    set_str(L, "mode", mode_name(r.mode));
    set_str(L, "caps", plugin::caps_text(r.caps));
    set_int(L, "press_commands", r.press_commands);
    set_bool(L, "faces", r.faces);
}

// The string at stack index i ("" for any other value). For fields read onto the stack first: lua_getfield runs a
// table's __index, whose error would longjmp past any std::string alive then (Lua is built as C).
std::string string_at(lua_State* L, int i) {
    std::size_t n = 0;
    const char* p = lua_type(L, i) == LUA_TSTRING ? lua_tolstring(L, i, &n) : "";
    return std::string(p, n);
}

void push_file(lua_State* L, const game::LuaSocialFile& f) {
    lua_createtable(L, 0, 4);
    set_str(L, "name", f.name);
    set_int(L, "color", f.color);
    set_str(L, "press", f.lua.press);
    set_str(L, "face", f.lua.face);
    set_bool(L, "lua", !f.lua.empty());
    lua_createtable(L, game::kSocialLines, 0);
    for (int i = 0; i < game::kSocialLines; ++i) {
        const auto k = static_cast<std::size_t>(i);
        const std::string empty;
        const std::string& line = k < f.lines.size() ? f.lines[k] : empty;
        lua_pushlstring(L, line.data(), line.size());
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "lines");
}

// hs.LuaSocialRules() -> {mode, caps, press_commands, faces}. Mode is "off", "press" or "full".
int LuaSocialRules(lua_State* L) {
    UiHost& h = host_of(L);
    push_rules(L, h.scripts ? h.scripts->button_rules({}) : plugin::ButtonRules{});
    return 1;
}

// hs.LuaSocial(n) -> {name, color, lines, lua, press, face, running, hash, rules}, or nil for an empty
// or unavailable social. Socials are numbered 0..119. The five command lines are numbered 1..5.
int LuaSocial(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0 || h.hot_buttons->social(n).empty()) {
        lua_pushnil(L);
        return 1;
    }
    const game::Social& s = h.hot_buttons->social(n);
    auto& cache = *static_cast<HashCache*>(lua_touserdata(L, lua_upvalueindex(2)));
    const std::string* hash = nullptr;
    plugin::cxx_guard(L, [&] { hash = &social_hash(cache, n, s.lua); });
    lua_createtable(L, 0, 10);
    set_str(L, "name", s.name);
    set_int(L, "color", s.color);
    lua_createtable(L, game::kSocialLines, 0);
    for (int i = 0; i < game::kSocialLines; ++i) {
        const std::string& line = s.lines[static_cast<std::size_t>(i)];
        lua_pushlstring(L, line.data(), line.size());
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "lines");
    set_bool(L, "lua", s.is_lua());
    set_str(L, "press", s.lua.press);
    set_str(L, "face", s.lua.face);
    set_bool(L, "running", h.scripts && h.scripts->button_running(n));
    set_str(L, "hash", *hash);
    push_rules(L, h.scripts ? h.scripts->button_rules(s.lua) : plugin::ButtonRules{});
    lua_setfield(L, -2, "rules");
    return 1;
}

// hs.SetLuaSocial(n, {name, color, press, face [, lines]}) -> true, or no results for an unavailable slot.
// An empty name clears the slot. Empty press and face code select a plain social with up to five lines.
int SetLuaSocial(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    if (n < 0) return 0;
    // Every field onto the stack before any std::string exists.
    const int base = lua_gettop(L);
    for (const char* k : {"name", "color", "press", "face", "lines"}) lua_getfield(L, 2, k);
    std::string name = string_at(L, base + 1);
    int color = static_cast<int>(lua_tointeger(L, base + 2));
    game::LuaSocial lua{string_at(L, base + 3), string_at(L, base + 4)};
    std::optional<std::array<std::string, game::kSocialLines>> lines;
    if (lua_istable(L, base + 5)) {
        lines.emplace();
        for (int i = 0; i < game::kSocialLines; ++i) {
            lua_rawgeti(L, base + 5, i + 1); // (raw: no metamethod can raise past the strings)
            (*lines)[static_cast<std::size_t>(i)] = string_at(L, -1).substr(0, 255); // the editor's limit
            lua_pop(L, 1);
        }
    }
    lua_settop(L, base);
    game::Social& s = h.hot_buttons->social(n);
    if (name.empty()) {
        s = game::Social{};
    } else {
        s.name = name.substr(0, 15);
        s.color = color;
        s.lua = std::move(lua);
        if (s.is_lua()) s.lines = {};
        else if (lines) s.lines = std::move(*lines);
    }
    if (h.actions) h.actions->social_changed(n);
    else if (h.scripts) h.scripts->forget_button(n);
    lua_pushboolean(L, 1);
    return 1;
}

// hs.LuaSocialFace(n) -> {label, color, cooldown, overlay, enabled, tooltip, error}, or no results without
// a face or error. Color (an RGB triple) and error are optional.
int LuaSocialFace(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0 || !h.scripts) return 0;
    const game::Social& s = h.hot_buttons->social(n);
    if (!s.is_lua()) return 0;
    const mq::ButtonFace& f = h.scripts->button_face(n, s.name, s.lua);
    if (!f.has && f.error.empty()) return 0;
    lua_createtable(L, 0, 7);
    set_str(L, "label", f.label);
    if (f.color) {
        lua_createtable(L, 3, 0);
        for (int i = 0; i < 3; ++i) {
            lua_pushnumber(L, ((*f.color >> (16 - 8 * i)) & 0xff) / 255.0);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "color");
    }
    lua_pushnumber(L, f.cooldown);
    lua_setfield(L, -2, "cooldown");
    set_str(L, "overlay", f.overlay);
    set_bool(L, "enabled", f.enabled);
    set_str(L, "tooltip", f.tooltip);
    if (!f.error.empty()) set_str(L, "error", f.error);
    return 1;
}

// hs.LuaSocialDryRun(n [, code [, mods]]) -> {ok, lines, error, mode}, or no results without a slot or scripts.
// Pass {press, face} for unsaved code and {shift, ctrl, alt} for modifiers. The commands are collected locally.
int LuaSocialDryRun(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0 || !h.scripts) return 0;
    const game::Social& s = h.hot_buttons->social(n);
    // The caller's fields are read (their __index may raise) before the ButtonPress and its strings exist.
    const bool edited = lua_istable(L, 2);
    const int base = lua_gettop(L);
    if (edited) {
        lua_getfield(L, 2, "press");
        lua_getfield(L, 2, "face");
    }
    bool mods[3] = {};
    if (lua_istable(L, 3)) {
        int i = 0;
        for (const char* key : {"shift", "ctrl", "alt"}) {
            lua_getfield(L, 3, key);
            mods[i++] = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
    }
    // The press and the answer in a box the state owns, made inside cxx_guard: the pushes below could raise with them
    // alive in this frame (plugin/lua_keep.h).
    struct Run {
        mq::ButtonPress p;
        mq::ButtonDryRun d;
    };
    Run& run = plugin::lua_keep<Run>(L);
    // (the fields' text, as string_at reads it: still on the stack under the box)
    std::size_t press_n = 0, face_n = 0;
    const char* press = edited && lua_type(L, base + 1) == LUA_TSTRING ? lua_tolstring(L, base + 1, &press_n) : nullptr;
    const char* face = edited && lua_type(L, base + 2) == LUA_TSTRING ? lua_tolstring(L, base + 2, &face_n) : nullptr;
    plugin::cxx_guard(L, [&] {
        mq::ButtonPress& p = run.p;
        p.social = n;
        p.name = s.name.empty() ? "new" : s.name;
        p.lua = s.lua;
        if (edited) {
            p.lua = {press ? std::string(press, press_n) : std::string(), face ? std::string(face, face_n) : std::string()};
            p.state = kEditorState + n; // unsaved code: not the social's own state
        }
        p.shift = mods[0];
        p.ctrl = mods[1];
        p.alt = mods[2];
    });
    if (edited) lua_replace(L, base + 1); // (the box in the first field's place; the fields' text is copied)
    lua_settop(L, base + 1);
    plugin::cxx_guard(L, [&] { run.d = h.scripts->dry_run_button(run.p); });
    const mq::ButtonDryRun& d = run.d;
    lua_createtable(L, 0, 4);
    set_bool(L, "ok", d.ok);
    set_str(L, "error", d.error);
    set_str(L, "mode", mode_name(d.rules.mode));
    lua_createtable(L, static_cast<int>(d.lines.size()), 0);
    for (std::size_t i = 0; i < d.lines.size(); ++i) {
        lua_pushlstring(L, d.lines[i].data(), d.lines[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "lines");
    return 1;
}

// hs.PressLuaSocial(n) -> true on a handled press (including stopping a running social), false on refusal,
// or no results without a Lua social or script host.
int PressLuaSocial(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0 || !h.scripts || !h.hot_buttons->social(n).is_lua()) return 0;
    const game::Social& s = h.hot_buttons->social(n);
    mq::ButtonPress p;
    p.social = n;
    p.name = s.name;
    p.lua = s.lua;
    lua_pushboolean(L, h.scripts->press_button(p));
    return 1;
}

// hs.StopLuaSocial(n) -> true if a running Lua social was told to stop, false otherwise.
int StopLuaSocial(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    lua_pushboolean(L, n >= 0 && h.scripts && h.scripts->stop_button(n));
    return 1;
}

// hs.LuaSocialExport(n [, draft]) -> share text, or no results without a slot. A draft of
// {name, color, press, face, lines} exports the editor's unsaved values.
int LuaSocialExport(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0) return 0;
    const game::Social& s = h.hot_buttons->social(n);
    if (lua_istable(L, 2)) {
        // The editor's unsaved social: every field onto the stack before any std::string exists.
        // The lines too (raw reads), then the text made into a box the state owns across its push
        // (plugin/lua_keep.h).
        const int base = lua_gettop(L);
        for (const char* k : {"name", "color", "press", "face", "lines"}) lua_getfield(L, 2, k);
        const bool has_lines = lua_istable(L, base + 5);
        luaL_checkstack(L, game::kSocialLines + 1, nullptr);
        for (int i = 0; i < game::kSocialLines; ++i)
            if (has_lines) lua_rawgeti(L, base + 5, i + 1);
            else lua_pushnil(L);
        std::string& text = plugin::lua_keep<std::string>(L);
        plugin::cxx_guard(L, [&] {
            game::LuaSocialFile f{string_at(L, base + 1), static_cast<int>(lua_tointeger(L, base + 2)),
                                  {string_at(L, base + 3), string_at(L, base + 4)}, {}};
            if (has_lines)
                for (int i = 0; i < game::kSocialLines; ++i) f.lines.push_back(string_at(L, base + 6 + i));
            text = game::export_lua_social(f);
        });
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    std::string& text = plugin::lua_keep<std::string>(L);
    plugin::cxx_guard(L, [&] {
        text = game::export_lua_social(
            {s.name, s.color, s.lua, std::vector<std::string>(s.lines.begin(), s.lines.end())});
    });
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// hs.LuaSocialImport(text) -> {name, color, press, face, lua, lines}, or nil and a reason. Leaves slots unchanged.
int LuaSocialImport(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    auto& f = plugin::lua_keep<std::optional<game::LuaSocialFile>>(L); // across push_file (plugin/lua_keep.h)
    plugin::cxx_guard(L, [&] { f = game::import_lua_social(text); });
    if (!f) {
        lua_pushnil(L);
        lua_pushstring(L, "not a Hailstone social (it starts with hailstone-social:1:)");
        return 2;
    }
    push_file(L, *f);
    return 1;
}

// ---------------------------------------------------------------- completion

constexpr const char* kButtonNames[] = {"social", "bar", "button", "shift", "ctrl", "alt", "presses"};

bool is_ident(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool starts_nocase(std::string_view name, std::string_view prefix) {
    if (name.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(name[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
            return false;
    return true;
}

// MQ's path for the TLO chain at the end of Lua text ("x = mq.TLO.Me.Buff(1).Du" -> "Me.Buff[1].Du"); nullopt when
// the text does not end in one, or ends inside a call's arguments.
std::optional<std::string> lua_tlo_path(std::string_view before) {
    auto at = before.rfind("TLO.");
    if (at == std::string_view::npos || (at > 0 && is_ident(before[at - 1]))) return std::nullopt;
    std::string out;
    int depth = 0;
    for (char c : before.substr(at + 4)) {
        if (depth > 0) {
            if (c == ')' && --depth == 0) out += ']';
            else if (c == '(') ++depth, out += c;
            else if (c != '\'' && c != '"') out += c;
        } else if (c == '(') {
            depth = 1;
            out += '[';
        } else if (is_ident(c) || c == '.') {
            out += c;
        } else {
            return std::nullopt;
        }
    }
    if (depth > 0) return std::nullopt;
    return out;
}

// hs.LuaComplete(before) -> first byte of the word (1-based), array of up to 50 suggested names.
// Completes mq, mq.TLO paths and button at the end of the text without evaluating the expression.
int LuaComplete(lua_State* L) {
    UiHost& h = host_of(L);
    std::size_t len = 0;
    const char* text = luaL_checklstring(L, 1, &len);
    std::string_view before(text, len);
    std::size_t word = before.size();
    while (word > 0 && is_ident(before[word - 1])) --word;
    std::string_view prefix = before.substr(word);
    auto& items = plugin::lua_keep<std::vector<std::string>>(L); // across the pushes (plugin/lua_keep.h)
    auto take = [&](std::span<const char* const> names) {
        for (const char* n : names)
            if (starts_nocase(n, prefix)) items.emplace_back(n);
    };
    auto ends_with_object = [&](std::string_view object) {
        if (word < object.size() + 1 || before[word - 1] != '.') return false;
        std::size_t start = word - 1 - object.size();
        return before.substr(start, object.size()) == object && (start == 0 || !is_ident(before[start - 1]));
    };
    plugin::cxx_guard(L, [&] {
        if (auto path = lua_tlo_path(before); path && h.registry && h.tlo_context) {
            items = h.registry->complete(h.tlo_context(), *path);
        } else if (ends_with_object("mq")) {
            take(mq::kMqNames);
        } else if (ends_with_object("mq.imgui")) {
            take(mq::kMqImguiNames);
        } else if (ends_with_object("mq.web")) {
            take(mq::kMqWebNames);
        } else if (ends_with_object("mq.LinkTypes")) {
            take(mq::kMqLinkNames);
        } else if (ends_with_object("button")) {
            take(kButtonNames);
        }
        if (items.size() > 50) items.resize(50);
    });
    lua_pushinteger(L, static_cast<lua_Integer>(word + 1));
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (std::size_t i = 0; i < items.size(); ++i) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 2;
}

// ---------------------------------------------------------------- opening, new socials

// hs.LuaSocialEditRequest() -> requested social number (0..119), taken once by the pack's editor.
// Returns no results when empty or called from a plugin. A plugin leaves the request pending.
int LuaSocialEditRequest(lua_State* L) {
    UiHost& h = host_of(L);
    if (h.lua_social_edit < 0 || !ui::lua::LuaUi::caller_tag().empty()) return 0;
    lua_pushinteger(L, h.lua_social_edit);
    h.lua_social_edit = -1;
    ui::lua::paint::note(ui::lua::paint::kEffect, "LuaSocialEditRequest taken"); // (taken: the editor opens)
    return 1;
}

// hs.OpenLuaSocialEditor(n) -> no results. Requests the editor for a valid slot (0..119).
int OpenLuaSocialEditor(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n >= 0) h.lua_social_edit = n;
    return 0;
}

// hs.FreeSocial() -> first empty social number (0..119), or no results when none is available.
int FreeSocial(lua_State* L) {
    UiHost& h = host_of(L);
    if (!h.hot_buttons) return 0;
    for (int i = 0; i < kSocials; ++i)
        if (h.hot_buttons->social(i).empty()) {
            lua_pushinteger(L, i);
            return 1;
        }
    return 0;
}

// hs.SocialToCursor(n) -> true on putting the social on the cursor as a hot button, or no results for an empty
// or unavailable slot.
int SocialToCursor(lua_State* L) {
    UiHost& h = host_of(L);
    int n = social_arg(L, 1);
    if (n < 0 || h.hot_buttons->social(n).empty()) return 0;
    game::HotButton b;
    b.type = game::HotButtonType::Social;
    b.slot = n;
    h.cursor_button = b;
    ++h.cursor_serial;
    lua_pushboolean(L, 1);
    return 1;
}

// hs.SocialColors() -> array of 20 RGB triples. Index 1 holds social color 0.
int SocialColors(lua_State* L) {
    lua_createtable(L, 20, 0);
    for (int i = 0; i < 20; ++i) {
        Rgb c = social_text_color(i);
        lua_createtable(L, 3, 0);
        for (int k = 0; k < 3; ++k) {
            lua_pushnumber(L, c[static_cast<std::size_t>(k)]);
            lua_rawseti(L, -2, k + 1);
        }
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

} // namespace

void register_luasocial_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"LuaSocialRules", LuaSocialRules},
                                   {"LuaSocial", LuaSocial},
                                   {"SetLuaSocial", SetLuaSocial},
                                   {"LuaSocialFace", LuaSocialFace},
                                   {"LuaSocialDryRun", LuaSocialDryRun},
                                   {"PressLuaSocial", PressLuaSocial},
                                   {"StopLuaSocial", StopLuaSocial},
                                   {"LuaSocialExport", LuaSocialExport},
                                   {"LuaSocialImport", LuaSocialImport},
                                   {"LuaComplete", LuaComplete},
                                   {"LuaSocialEditRequest", LuaSocialEditRequest},
                                   {"OpenLuaSocialEditor", OpenLuaSocialEditor},
                                   {"FreeSocial", FreeSocial},
                                   {"SocialToCursor", SocialToCursor},
                                   {"SocialColors", SocialColors},
                                   {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
    // hs.LuaSocial again, with its hash cache.
    lua_pushlightuserdata(L, &h);
    new (lua_newuserdatauv(L, sizeof(HashCache), 0)) HashCache();
    lua_createtable(L, 0, 1);
    lua_pushcfunction(L, gc_hash_cache);
    lua_setfield(L, -2, "__gc");
    lua_setmetatable(L, -2);
    lua_pushcclosure(L, LuaSocial, 2);
    lua_setfield(L, -2, "LuaSocial");
}

} // namespace hailstone::app
