// SPDX-License-Identifier: GPL-2.0-only
// The scripts' `actors` module (require('actors')): MacroQuest's Lua actors (src/plugins/lua/LuaActor.cpp,
// GPL-2.0, THIRD_PARTY.md) over the client's post office (net/actor_bus.h). docs/plugins.md "Actors".
//
//   actors.register([name,] handler)  -> a dropbox, mailbox "lua:<script>[:<name>]" (nil when it is taken)
//   dropbox:send([header,] value [, on_reply]) / actors.send(...)  (actors.send has no mailbox to reply to)
//   handler(message), on_reply(status, message); message() / message.content, message.sender,
//   message:reply([status,] value), message:send(value)
//   actors.ResponseStatus, actors.iter()
//
// A header's fields: mailbox, absolute_mailbox, script, uuid, pid, name, account, server, character; those left out
// match everyone. Handlers run at the start of the script's pulse, and cannot wait (mq.delay is an error there).
#include "mq/lua_script.h"

#include <cstring>
#include <iterator>
#include <limits>
#include <new>

#include "core/process_serial.h"
#include "mq/actor_value.h"
#include "net/actor_bus.h"
#include "platform/process.h"
#include "plugin/lua_keep.h"

namespace hailstone::mq {

namespace actors = net::actors;

// A script's dropboxes and what waits to be handed to its Lua.
struct ScriptActors {
    actors::Bus* bus = nullptr;
    std::uint64_t owner = 0; // its calls' tag (Bus::forget_calls)
    struct Box {
        std::string name; // "lua:<script>[:<name>]"
        int fn = LUA_NOREF, ud = LUA_NOREF;
    };
    std::vector<Box> boxes;
    struct Item {
        bool reply = false;
        int fn = LUA_NOREF;  // a reply's callback (its own ref, dropped once called)
        int status = 0;
        std::string mailbox; // the dropbox it came to, or the one a call was sent from ("" none)
        actors::Envelope env;
    };
    std::deque<Item> inbox;
    std::vector<int> dropped; // replies' callbacks dropped from a full inbox, to unref at the next delivery

    const Box* box(std::string_view name) const {
        for (const Box& b : boxes)
            if (actors::ci_equals(b.name, name)) return &b;
        return nullptr;
    }
    void push(Item item) {
        inbox.push_back(std::move(item));
        if (inbox.size() <= actors::kMaxQueued) return;
        if (inbox.front().reply) dropped.push_back(inbox.front().fn);
        inbox.pop_front();
    }
};

namespace {

constexpr const char* kDropboxMeta = "hailstone.actors.dropbox";
constexpr const char* kMessageMeta = "hailstone.actors.message";
constexpr const char* kModuleKey = "hailstone.actors";
constexpr std::size_t kMaxPerPulse = 1000; // MQ's ClientPostOffice::Process(1000)

// The Lua plugin's name, which MQ puts before every Lua mailbox (pluginapi's AddActor, MQActorAPI::SendToActor).
constexpr std::string_view kPrefix = "lua";

struct Dropbox {
    std::weak_ptr<ScriptActors> owner;
    std::string name; // "lua:<self>"
    std::string self; // "<script>[:<name>]": where a send with no mailbox or script goes
};

struct Message {
    std::weak_ptr<ScriptActors> owner;
    std::string mailbox; // the dropbox it came to ("" for a reply to actors.send)
    actors::Envelope env;
    Message() = default;
    Message(Message&&) noexcept = default;
};

template <class T> int destroy(lua_State* L) {
    static_cast<T*>(lua_touserdata(L, 1))->~T();
    return 0;
}

actors::Bus* bus_of(lua_State* L) { return Script::of(L).host->bus; }

ScriptActors& ensure_actors(Script& s) {
    if (!s.actors) {
        s.actors = std::make_shared<ScriptActors>();
        s.actors->bus = s.host->bus;
        s.actors->owner = core::next_process_identity();
    }
    return *s.actors;
}

// What a send's header table says, read onto the stack first (lua_getfield may run a metamethod, which may raise)
// at kFields consecutive slots from `base`.
constexpr const char* kFields[] = {"mailbox", "absolute_mailbox", "script", "uuid", "pid",
                                   "name",    "account",          "server", "character"};
constexpr int kFieldCount = static_cast<int>(std::size(kFields));

int push_header(lua_State* L, int header) {
    luaL_checkstack(L, kFieldCount, "actors: header");
    const int base = lua_gettop(L) + 1;
    for (const char* f : kFields) {
        if (header) lua_getfield(L, header, f);
        else lua_pushnil(L);
    }
    return base;
}

std::optional<std::string> field_string(lua_State* L, int at) {
    if (lua_type(L, at) != LUA_TSTRING) return std::nullopt;
    std::size_t n = 0;
    const char* s = lua_tolstring(L, at, &n);
    return std::string(s, n);
}

// LuaDropbox::ParseHeader, then MQActorAPI::SendToActor's mailbox for the Lua plugin.
actors::Address header_address(lua_State* L, int base, const std::string& script, const std::string& self) {
    actors::Address a;
    std::optional<std::string> mailbox = field_string(L, base + 0);
    const bool absolute = lua_type(L, base + 1) == LUA_TBOOLEAN && lua_toboolean(L, base + 1);
    const std::optional<std::string> by_script = field_string(L, base + 2);
    if (!absolute) {
        if (mailbox) mailbox = (by_script ? *by_script : script) + ":" + *mailbox;
        else if (by_script) mailbox = by_script;
        else mailbox = self; // "self": the same dropbox in every client
    }
    if (mailbox && !absolute) a.mailbox = std::string(kPrefix) + ":" + *mailbox;
    else if (mailbox) a.mailbox = mailbox;
    else a.mailbox = std::string(kPrefix); // (absolute with no mailbox: MQ addresses its plugin, where none is)
    a.uuid = field_string(L, base + 3);
    if (lua_type(L, base + 4) == LUA_TNUMBER) {
        int isnum = 0;
        const lua_Integer pid = lua_tointegerx(L, base + 4, &isnum);
        if (isnum && pid >= 0 && pid <= std::numeric_limits<std::uint32_t>::max())
            a.pid = static_cast<std::uint32_t>(pid);
    }
    a.name = field_string(L, base + 5);
    a.account = field_string(L, base + 6);
    a.server = field_string(L, base + 7);
    a.character = field_string(L, base + 8);
    return a;
}

// The sender as an address (LuaMessage::Sender, given back to Send): that one client, its mailbox exactly.
actors::Address sender_address(const actors::Envelope& e) {
    actors::Address a = e.from;
    if (!a.mailbox) a.mailbox = std::string(kPrefix);
    return a;
}

// dropbox:send / actors.send: ([header,] value [, on_reply]) from stack index `first`.
int do_send(lua_State* L, Dropbox* d, int first) {
    const int n = lua_gettop(L) - first + 1;
    int header = 0, value = 0, fn = 0;
    if (n == 1) {
        value = first;
    } else if (n == 2 && lua_isfunction(L, first + 1)) {
        value = first;
        fn = first + 1;
    } else if (n == 2) {
        luaL_checktype(L, first, LUA_TTABLE);
        header = first;
        value = first + 1;
    } else if (n >= 3) {
        luaL_checktype(L, first, LUA_TTABLE);
        luaL_checktype(L, first + 2, LUA_TFUNCTION);
        header = first;
        value = first + 1;
        fn = first + 2;
    } else {
        return luaL_error(L, "actors: send needs a value");
    }
    actors::Bus* bus = bus_of(L);
    if (!bus) return luaL_error(L, "actors: not available");
    const int base = push_header(L, header);
    int ref = LUA_NOREF;
    if (fn) {
        lua_pushvalue(L, fn);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    Script& s = Script::of(L);
    bool sent = false;
    plugin::cxx_guard(L, [&] {
        ScriptActors& a = ensure_actors(s);
        const std::string self = d ? d->self : s.name;
        const actors::Address to = header_address(L, base, s.name, self);
        std::string bytes, why;
        if (!encode_actor_value(L, value, bytes, why)) {
            s.scratch = "actors: cannot send the value: " + why;
            return;
        }
        const std::string from = d ? d->name : std::string();
        actors::Bus::ReplyFn on_reply;
        if (ref != LUA_NOREF) {
            on_reply = [w = std::weak_ptr<ScriptActors>(s.actors), ref, from](int status, const actors::Envelope& e) {
                if (auto sa = w.lock()) sa->push({true, ref, status, from, e});
            };
        }
        bus->post(from, to, std::move(bytes), std::move(on_reply), a.owner);
        sent = true;
    });
    if (!sent) {
        if (ref != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, ref);
        lua_pushstring(L, s.scratch.c_str());
        return lua_error(L);
    }
    return 0;
}

int l_dropbox_send(lua_State* L) {
    auto* d = static_cast<Dropbox*>(luaL_checkudata(L, 1, kDropboxMeta));
    return do_send(L, d, 2);
}

int l_actors_send(lua_State* L) { return do_send(L, nullptr, 1); }

// The mailbox goes at once (MQ's unregister only forgets the dropbox; its mailbox lives on until the collector
// takes it: a Hailstone change, docs/plugins.md "Actors").
int l_dropbox_unregister(lua_State* L) {
    auto* d = static_cast<Dropbox*>(luaL_checkudata(L, 1, kDropboxMeta));
    auto a = d->owner.lock();
    if (!a) return 0;
    const ScriptActors::Box* b = a->box(d->name);
    if (!b) return 0;
    const int fn = b->fn, ud = b->ud;
    plugin::cxx_guard(L, [&] {
        if (a->bus) a->bus->remove_mailbox(d->name);
        std::erase_if(a->boxes, [&](const ScriptActors::Box& x) { return actors::ci_equals(x.name, d->name); });
    });
    luaL_unref(L, LUA_REGISTRYINDEX, fn);
    luaL_unref(L, LUA_REGISTRYINDEX, ud);
    return 0;
}

// actors.register([name,] handler): the dropbox stays until unregister or the script's end, kept or not (MQ's goes
// when the collector takes it: a Hailstone change).
int l_register(lua_State* L) {
    std::size_t name_len = 0;
    const char* name = nullptr;
    int fn = 1;
    if (lua_type(L, 1) == LUA_TSTRING) {
        name = lua_tolstring(L, 1, &name_len);
        fn = 2;
    }
    luaL_checktype(L, fn, LUA_TFUNCTION);
    actors::Bus* bus = bus_of(L);
    if (!bus) return luaL_error(L, "actors: not available");
    auto* d = new (lua_newuserdatauv(L, sizeof(Dropbox), 0)) Dropbox();
    luaL_setmetatable(L, kDropboxMeta);
    lua_pushvalue(L, -1);
    const int ud = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, fn);
    const int fn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    Script& s = Script::of(L);
    bool added = false;
    plugin::cxx_guard(L, [&] {
        ScriptActors& a = ensure_actors(s);
        d->self = name ? s.name + ":" + std::string(name, name_len) : s.name;
        d->name = std::string(kPrefix) + ":" + d->self;
        d->owner = s.actors;
        const std::string full = d->name;
        added = bus->add_mailbox(full, [w = std::weak_ptr<ScriptActors>(s.actors), full](const actors::Envelope& e) {
            if (auto sa = w.lock()) sa->push({false, LUA_NOREF, 0, full, e});
        });
        if (added) a.boxes.push_back({full, fn_ref, ud});
    });
    if (!added) {
        luaL_unref(L, LUA_REGISTRYINDEX, ud);
        luaL_unref(L, LUA_REGISTRYINDEX, fn_ref);
        lua_pushnil(L);
    }
    return 1;
}

// actors.iter(): the script's own dropboxes (MQ's walks every script's, which a script here cannot hold).
int iter_next(lua_State* L) {
    Script& s = Script::of(L);
    const lua_Integer i = lua_tointeger(L, lua_upvalueindex(1));
    if (!s.actors || i < 0 || static_cast<std::size_t>(i) >= s.actors->boxes.size()) return 0;
    lua_pushinteger(L, i + 1);
    lua_replace(L, lua_upvalueindex(1));
    lua_rawgeti(L, LUA_REGISTRYINDEX, s.actors->boxes[static_cast<std::size_t>(i)].ud);
    return 1;
}

int l_iter(lua_State* L) {
    lua_pushinteger(L, 0);
    lua_pushcclosure(L, iter_next, 1);
    return 1;
}

Message* check_message(lua_State* L) { return static_cast<Message*>(luaL_checkudata(L, 1, kMessageMeta)); }

void push_content(lua_State* L, const Message& m) {
    if (!m.env.payload) lua_pushnil(L);
    else push_actor_value(L, *m.env.payload);
}

void set_string(lua_State* L, const char* key, const std::optional<std::string>& v) {
    if (!v) return;
    lua_pushlstring(L, v->data(), v->size());
    lua_setfield(L, -2, key);
}

// LuaMessage::Sender: the return address as a table, absolute_mailbox always true.
void push_sender(lua_State* L, const Message& m) {
    const actors::Address& f = m.env.from;
    lua_createtable(L, 0, 8);
    set_string(L, "uuid", f.uuid);
    if (f.pid) {
        lua_pushinteger(L, static_cast<lua_Integer>(*f.pid));
        lua_setfield(L, -2, "pid");
    }
    set_string(L, "name", f.name);
    set_string(L, "mailbox", f.mailbox);
    set_string(L, "account", f.account);
    set_string(L, "server", f.server);
    set_string(L, "character", f.character);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "absolute_mailbox");
}

// message:reply([status,] value): to a call only (LuaDropbox::Reply; the status as MQ's uint8_t).
int l_message_reply(lua_State* L) {
    Message* m = check_message(L);
    int value = 2;
    lua_Integer status = 0;
    if (lua_gettop(L) >= 3) {
        status = luaL_checkinteger(L, 2);
        value = 3;
    }
    luaL_checkany(L, value);
    auto a = m->owner.lock();
    if (!a || !a->bus || m->mailbox.empty()) return 0;
    Script& s = Script::of(L);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        std::string bytes, why;
        if (!encode_actor_value(L, value, bytes, why)) {
            s.scratch = "actors: cannot reply with the value: " + why;
            return;
        }
        a->bus->reply(m->mailbox, m->env, std::move(bytes), static_cast<std::uint8_t>(status));
        ok = true;
    });
    if (!ok) {
        lua_pushstring(L, s.scratch.c_str());
        return lua_error(L);
    }
    return 0;
}

// message:send(value): a new message to the sender (LuaMessage::Send), from the dropbox it came to.
int l_message_send(lua_State* L) {
    Message* m = check_message(L);
    luaL_checkany(L, 2);
    actors::Bus* bus = bus_of(L);
    if (!bus) return luaL_error(L, "actors: not available");
    Script& s = Script::of(L);
    bool ok = false;
    plugin::cxx_guard(L, [&] {
        std::string bytes, why;
        if (!encode_actor_value(L, 2, bytes, why)) {
            s.scratch = "actors: cannot send the value: " + why;
            return;
        }
        const auto a = m->owner.lock();
        const bool from_box = a && !m->mailbox.empty() && a->box(m->mailbox);
        bus->post(from_box ? m->mailbox : std::string(), sender_address(m->env), std::move(bytes));
        ok = true;
    });
    if (!ok) {
        lua_pushstring(L, s.scratch.c_str());
        return lua_error(L);
    }
    return 0;
}

int l_message_index(lua_State* L) {
    Message* m = check_message(L);
    const char* key = luaL_checkstring(L, 2);
    if (std::strcmp(key, "content") == 0) push_content(L, *m);
    else if (std::strcmp(key, "sender") == 0) push_sender(L, *m);
    else if (std::strcmp(key, "reply") == 0) lua_pushcfunction(L, l_message_reply);
    else if (std::strcmp(key, "send") == 0) lua_pushcfunction(L, l_message_send);
    else lua_pushnil(L);
    return 1;
}

int l_message_call(lua_State* L) {
    push_content(L, *check_message(L));
    return 1;
}

int l_message_tostring(lua_State* L) {
    check_message(L);
    lua_pushliteral(L, "actor message");
    return 1;
}

int l_dropbox_tostring(lua_State* L) {
    auto* d = static_cast<Dropbox*>(luaL_checkudata(L, 1, kDropboxMeta));
    lua_pushfstring(L, "dropbox %s", d->name.c_str());
    return 1;
}

void make_metatables(lua_State* L) {
    if (luaL_newmetatable(L, kDropboxMeta)) {
        lua_pushcfunction(L, destroy<Dropbox>);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, l_dropbox_tostring);
        lua_setfield(L, -2, "__tostring");
        lua_createtable(L, 0, 2);
        lua_pushcfunction(L, l_dropbox_send);
        lua_setfield(L, -2, "send");
        lua_pushcfunction(L, l_dropbox_unregister);
        lua_setfield(L, -2, "unregister");
        lua_setfield(L, -2, "__index");
        lua_pushliteral(L, "locked");
        lua_setfield(L, -2, "__metatable");
    }
    lua_pop(L, 1);
    if (luaL_newmetatable(L, kMessageMeta)) {
        lua_pushcfunction(L, destroy<Message>);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, l_message_index);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, l_message_call);
        lua_setfield(L, -2, "__call");
        lua_pushcfunction(L, l_message_tostring);
        lua_setfield(L, -2, "__tostring");
        lua_pushliteral(L, "locked");
        lua_setfield(L, -2, "__metatable");
    }
    lua_pop(L, 1);
}

} // namespace

void push_actors_module(lua_State* L) {
    if (lua_getfield(L, LUA_REGISTRYINDEX, kModuleKey) == LUA_TTABLE) return;
    lua_pop(L, 1);
    make_metatables(L);
    lua_createtable(L, 0, 4);
    lua_pushcfunction(L, l_register);
    lua_setfield(L, -2, "register");
    lua_pushcfunction(L, l_actors_send);
    lua_setfield(L, -2, "send");
    lua_pushcfunction(L, l_iter);
    lua_setfield(L, -2, "iter");
    lua_createtable(L, 0, 4);
    const std::pair<const char*, int> statuses[] = {{"ConnectionClosed", actors::kConnectionClosed},
                                                    {"NoConnection", actors::kNoConnection},
                                                    {"RoutingFailed", actors::kRoutingFailed},
                                                    {"AmbiguousRecipient", actors::kAmbiguousRecipient}};
    for (const auto& [name, value] : statuses) {
        lua_pushinteger(L, value);
        lua_setfield(L, -2, name);
    }
    lua_setfield(L, -2, "ResponseStatus");
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kModuleKey);
}

std::unique_ptr<actors::Bus> make_local_bus() {
    return std::make_unique<actors::Bus>(actors::new_uuid(), static_cast<std::uint32_t>(platform::process_id()));
}

void deliver_actor_messages(Script& s) {
    if (!s.actors || !s.L || s.stop_requested) return;
    ScriptActors& a = *s.actors;
    for (int ref : a.dropped) luaL_unref(s.L, LUA_REGISTRYINDEX, ref);
    a.dropped.clear();
    // (s.actors goes only in Script::close, which waits until the script is not busy: never during this loop)
    for (std::size_t done = 0; done < kMaxPerPulse && !a.inbox.empty() && !s.stop_requested; ++done) {
        ScriptActors::Item item = std::move(a.inbox.front());
        a.inbox.pop_front();
        int fn = item.fn;
        if (!item.reply) {
            const ScriptActors::Box* b = a.box(item.mailbox);
            if (!b) continue; // unregistered since it came
            fn = b->fn;
        }
        if (!lua_checkstack(s.L, 4)) break;
        // The message is made outside the script's limit (no ScriptRun yet), moved in whole: nothing here throws.
        lua_rawgeti(s.L, LUA_REGISTRYINDEX, fn);
        int nargs = 1;
        if (item.reply) {
            lua_pushinteger(s.L, item.status);
            nargs = 2;
        }
        auto* m = new (lua_newuserdatauv(s.L, sizeof(Message), 0)) Message();
        luaL_setmetatable(s.L, kMessageMeta);
        m->owner = s.actors;
        m->mailbox = std::move(item.mailbox);
        m->env = std::move(item.env);
        s.new_slice();
        ++s.actor_handler;
        int st = 0;
        {
            ScriptRun run(s);
            st = lua_pcall(s.L, nargs, 0, 0);
        }
        --s.actor_handler;
        if (st != LUA_OK) {
            // MQ logs a handler's error and keeps the script (LuaDropbox::Receive); mq.exit still ends it.
            if (is_exit_error(s.L, -1)) {
                if (s.social < 0) s.stop_requested = true;
            } else {
                const char* err = lua_tostring(s.L, -1);
                s.host->say(std::format("[Lua] {}: actor message: {}", s.name, err ? err : "error"));
                log::warn("lua {}: actor message: {}", s.name, err ? err : "error");
            }
            lua_pop(s.L, 1);
        }
        if (item.reply) luaL_unref(s.L, LUA_REGISTRYINDEX, item.fn);
    }
}

void release_actors(Script& s) {
    if (!s.actors) return;
    ScriptActors& a = *s.actors;
    if (a.bus) {
        for (const auto& b : a.boxes) a.bus->remove_mailbox(b.name);
        a.bus->forget_calls(a.owner);
    }
    s.actors.reset(); // (the refs go with the state)
}

} // namespace hailstone::mq
