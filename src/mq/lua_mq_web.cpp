// mq.web: the in-game browser for scripts and Lua plugins (docs/browser.md, docs/plugins.md), over
// plugin::WebAccess as "script:<name>". Each call needs the server's 'web' permission (a refusal is a Lua error,
// as for mq.imgui); addresses are http(s) on the hosts the server's [web] allow names; a script sees only its own
// tabs, which close when it stops.
//
//   tab = mq.web.open(url [, w, h])     nil, why when refused
//   ok, why = mq.web.navigate(tab, url)
//   mq.web.nav(tab, "back"|"forward"|"reload"|"stop")
//   mq.web.close(tab)
//   mq.web.eval(tab, script)            runs script in the page
//   mq.web.post(tab, message)           the page's window.hailstone.onmessage(message)
//   mq.web.messages(tab)                what the page posted (window.hailstone.post) since the last call
//   mq.web.text(tab, text)              typed where the page has its cursor
//   mq.web.state(tab)                   { url, title, loading, canBack, canForward, closed, why } or nil
//   mq.web.tabs()                       the script's tabs
//   mq.web.view(tab, w, h)              in an mq.imgui window: draws the page and gives it the mouse and keyboard
//   mq.web.available()
#include <lua.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mq/lua_script.h"
#include "plugin/lua_keep.h"
#include "plugin/policy.h"
#include "plugin/web_access.h"

namespace hailstone::mq {

namespace {

struct Caller {
    plugin::WebAccess& web;
    std::string owner;
    std::uint32_t caps;
};

// The script's browser: a Lua error without 'web' or a browser. Asked before the arguments are read, as before.
void check(lua_State* L, const char* what) {
    need_caps(L, plugin::kCapWeb, what);
    if (!Script::of(L).host->env.web) luaL_error(L, "%s: this client has no browser", what);
}

// Made only once every argument is read, and only inside cxx_guard: Lua is built as C, so an argument error longjmps
// past C++ objects, and an exception may not cross its frames. What must live across a push lives in a lua_keep box;
// the pushes go under HostWork, so one is not refused at the script's memory limit.
Caller caller(lua_State* L) {
    const Script& s = Script::of(L);
    return {*s.host->env.web, "script:" + s.name, s.caps};
}

std::uint32_t tab_arg(lua_State* L, int i) {
    const lua_Integer t = luaL_checkinteger(L, i);
    return t > 0 && t <= 0xffffffff ? static_cast<std::uint32_t>(t) : 0;
}

int l_available(lua_State* L) {
    Script& s = Script::of(L);
    lua_pushboolean(L, (s.caps & plugin::kCapWeb) && s.host->env.web && s.host->env.web->available());
    return 1;
}

int l_open(lua_State* L) {
    check(L, "mq.web.open");
    const char* url = luaL_checkstring(L, 1);
    const int w = static_cast<int>(luaL_optinteger(L, 2, 800)), h = static_cast<int>(luaL_optinteger(L, 3, 600));
    HostWork unlimited(Script::of(L));
    std::string& why = plugin::lua_keep<std::string>(L);
    std::uint32_t id = 0;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        id = c.web.open(c.owner, c.caps, url, w, h, &why);
    });
    if (!id) {
        lua_pushnil(L);
        lua_pushlstring(L, why.data(), why.size());
        return 2;
    }
    lua_pushinteger(L, id);
    return 1;
}

int l_navigate(lua_State* L) {
    check(L, "mq.web.navigate");
    const std::uint32_t tab = tab_arg(L, 1);
    const char* url = luaL_checkstring(L, 2);
    HostWork unlimited(Script::of(L));
    std::string& why = plugin::lua_keep<std::string>(L);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        ok = c.web.navigate(c.owner, c.caps, tab, url, &why);
    });
    lua_pushboolean(L, ok);
    if (ok) return 1;
    lua_pushlstring(L, why.data(), why.size());
    return 2;
}

int l_nav(lua_State* L) {
    check(L, "mq.web.nav");
    const std::uint32_t tab = tab_arg(L, 1);
    const char* what = luaL_checkstring(L, 2);
    const std::string_view w = what;
    if (w != "back" && w != "forward" && w != "reload" && w != "stop")
        return luaL_argerror(L, 2, "back, forward, reload or stop");
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        c.web.nav(c.owner, c.caps, tab, what);
    });
    return 0;
}

int l_close(lua_State* L) {
    check(L, "mq.web.close");
    const std::uint32_t tab = tab_arg(L, 1);
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        c.web.close(c.owner, tab);
    });
    return 0;
}

int l_eval(lua_State* L) {
    check(L, "mq.web.eval");
    const std::uint32_t tab = tab_arg(L, 1);
    const char* script = luaL_checkstring(L, 2);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        ok = c.web.eval(c.owner, c.caps, tab, script);
    });
    lua_pushboolean(L, ok);
    return 1;
}

int l_post(lua_State* L) {
    check(L, "mq.web.post");
    const std::uint32_t tab = tab_arg(L, 1);
    const char* message = luaL_checkstring(L, 2);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        ok = c.web.post(c.owner, c.caps, tab, message);
    });
    lua_pushboolean(L, ok);
    return 1;
}

int l_text(lua_State* L) {
    check(L, "mq.web.text");
    const std::uint32_t tab = tab_arg(L, 1);
    const char* text = luaL_checkstring(L, 2);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        ok = c.web.text(c.owner, c.caps, tab, text);
    });
    lua_pushboolean(L, ok);
    return 1;
}

int l_messages(lua_State* L) {
    check(L, "mq.web.messages");
    const std::uint32_t tab = tab_arg(L, 1);
    Script& s = Script::of(L);
    HostWork unlimited(s); // (a message is at most 1 MB, and at most 8 MB wait: web_access.h)
    lua_newtable(L);
    // Each message is moved into the Script's scratch inside cxx_guard and pushed from there, so no C++ object of
    // this frame is alive across a push (one the system's own memory refuses still longjmps).
    for (lua_Integer n = 1;; ++n) {
        bool got = false;
        plugin::cxx_guard(L, [&] {
            Caller c = caller(L);
            if (auto m = c.web.take_message(c.owner, tab)) {
                s.scratch = std::move(*m);
                got = true;
            }
        });
        if (!got) break;
        lua_pushlstring(L, s.scratch.data(), s.scratch.size());
        lua_rawseti(L, -2, n);
    }
    std::string().swap(s.scratch); // up to 1 MB
    return 1;
}

int l_state(lua_State* L) {
    check(L, "mq.web.state");
    const std::uint32_t tab = tab_arg(L, 1);
    HostWork unlimited(Script::of(L));
    // (A box the state keeps: scripts ask this every frame.)
    plugin::LuaScratch<std::optional<plugin::WebState>> box(L);
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        *box = c.web.state(c.owner, tab);
    });
    const std::optional<plugin::WebState>& st = *box;
    if (!st) {
        box.release();
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 7);
    lua_pushstring(L, st->url.c_str());
    lua_setfield(L, -2, "url");
    lua_pushstring(L, st->title.c_str());
    lua_setfield(L, -2, "title");
    lua_pushboolean(L, st->loading);
    lua_setfield(L, -2, "loading");
    lua_pushboolean(L, st->can_back);
    lua_setfield(L, -2, "canBack");
    lua_pushboolean(L, st->can_forward);
    lua_setfield(L, -2, "canForward");
    lua_pushboolean(L, st->closed);
    lua_setfield(L, -2, "closed");
    lua_pushstring(L, st->why.c_str());
    lua_setfield(L, -2, "why");
    box.release();
    return 1;
}

int l_tabs(lua_State* L) {
    check(L, "mq.web.tabs");
    HostWork unlimited(Script::of(L));
    plugin::LuaScratch<std::vector<std::uint32_t>> tabs(L); // (scripts ask this every frame)
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        *tabs = c.web.tabs(c.owner);
    });
    lua_newtable(L);
    lua_Integer n = 0;
    for (std::uint32_t id : *tabs) {
        lua_pushinteger(L, id);
        lua_rawseti(L, -2, ++n);
    }
    tabs.release();
    return 1;
}

int l_view(lua_State* L) {
    check(L, "mq.web.view");
    const std::uint32_t tab = tab_arg(L, 1);
    const auto w = static_cast<float>(luaL_checknumber(L, 2)), h = static_cast<float>(luaL_checknumber(L, 3));
    bool hovered = false;
    plugin::cxx_guard(L, [&] {
        Caller c = caller(L);
        hovered = c.web.view(c.owner, c.caps, tab, w, h);
    });
    lua_pushboolean(L, hovered);
    return 1;
}

} // namespace

void push_web_module(lua_State* L) {
    lua_newtable(L);
    for (auto [n, fn] : std::initializer_list<std::pair<const char*, lua_CFunction>>{
             {"available", l_available}, {"open", l_open}, {"navigate", l_navigate}, {"nav", l_nav},
             {"close", l_close}, {"eval", l_eval}, {"post", l_post}, {"text", l_text}, {"messages", l_messages},
             {"state", l_state}, {"tabs", l_tabs}, {"view", l_view}}) {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, n);
    }
}

} // namespace hailstone::mq
