// Actor payloads (mq/actor_value.h). The rules of what goes follow MacroQuest's SerializeProto / DeserializeProto
// (src/plugins/lua/LuaActor.cpp); the format is Hailstone's: a tag byte, then
//   1 number: 8 bytes (IEEE double, little-endian)
//   2 boolean: 1 byte
//   3 string: u32 length, bytes
//   4 table: u32 count, then that many (u32 key length, key, value) for its string keys; u32 count, then that many
//            (u32 key, value) for its whole-number keys
//   0 nothing (nil, or a value that is not data)
#include "mq/actor_value.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include <lua.hpp>

namespace hailstone::mq {

namespace {

enum Tag : unsigned char { kNil = 0, kNumber = 1, kBoolean = 2, kString = 3, kTable = 4 };

void put_u32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

void put_u32_at(std::string& out, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + static_cast<std::size_t>(i)] = static_cast<char>((v >> (8 * i)) & 0xff);
}

void put_f64(std::string& out, double d) {
    const auto bits = std::bit_cast<std::uint64_t>(d);
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((bits >> (8 * i)) & 0xff));
}

// The table's whole-number key that MQ's arr map takes (a uint32), or none.
bool array_key(lua_State* L, int idx, std::uint32_t& key) {
    if (!lua_isinteger(L, idx)) return false;
    const lua_Integer k = lua_tointeger(L, idx);
    if (k < 0 || static_cast<std::uint64_t>(k) > std::numeric_limits<std::uint32_t>::max()) return false;
    key = static_cast<std::uint32_t>(k);
    return true;
}

bool data_value(int type) {
    return type == LUA_TNUMBER || type == LUA_TBOOLEAN || type == LUA_TSTRING || type == LUA_TTABLE;
}

struct Encoder {
    lua_State* L;
    std::string& out;
    std::string& why;
    std::size_t values = 0;
    std::vector<const void*> path; // the tables the value being written is inside

    bool fail(const char* text) {
        why = text;
        return false;
    }
    bool room(std::size_t more) {
        if (++values > kMaxActorValues) return fail("the value has too many parts");
        if (out.size() + more > kMaxActorBytes) return fail("the value is too large");
        return true;
    }

    bool value(int idx, int depth) {
        idx = lua_absindex(L, idx);
        switch (lua_type(L, idx)) {
        case LUA_TNUMBER:
            if (!room(9)) return false;
            out.push_back(static_cast<char>(kNumber));
            put_f64(out, static_cast<double>(lua_tonumber(L, idx)));
            return true;
        case LUA_TBOOLEAN:
            if (!room(2)) return false;
            out.push_back(static_cast<char>(kBoolean));
            out.push_back(static_cast<char>(lua_toboolean(L, idx) ? 1 : 0));
            return true;
        case LUA_TSTRING: {
            std::size_t n = 0;
            const char* s = lua_tolstring(L, idx, &n);
            if (!room(5 + n)) return false;
            out.push_back(static_cast<char>(kString));
            put_u32(out, static_cast<std::uint32_t>(n));
            out.append(s, n);
            return true;
        }
        case LUA_TTABLE:
            return table(idx, depth);
        default:
            if (!room(1)) return false;
            out.push_back(static_cast<char>(kNil));
            return true;
        }
    }

    bool table(int idx, int depth) {
        if (depth >= kMaxActorDepth) return fail("the value's tables are nested too deep");
        // The key, its value and the value's own table walk: lua_checkstack, which raises nothing.
        if (!lua_checkstack(L, 4)) return fail("the value's tables are nested too deep");
        const void* self = lua_topointer(L, idx);
        if (std::find(path.begin(), path.end(), self) != path.end()) return fail("a table holds itself");
        if (!room(9)) return false;
        path.push_back(self);
        out.push_back(static_cast<char>(kTable));
        // Two passes over the keys, one for each kind (the counts are written in once known). A key that is a
        // number is never turned into text here: lua_next needs it as it was.
        for (int pass = 0; pass < 2; ++pass) {
            const std::size_t count_at = out.size();
            put_u32(out, 0);
            std::uint32_t count = 0;
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                const bool keep = data_value(lua_type(L, -1));
                std::uint32_t key = 0;
                if (keep && pass == 0 && lua_type(L, -2) == LUA_TSTRING) {
                    std::size_t n = 0;
                    const char* k = lua_tolstring(L, -2, &n);
                    if (!room(4 + n)) return false;
                    put_u32(out, static_cast<std::uint32_t>(n));
                    out.append(k, n);
                    if (!value(-1, depth + 1)) return false;
                    ++count;
                } else if (keep && pass == 1 && array_key(L, -2, key)) {
                    if (!room(4)) return false;
                    put_u32(out, key);
                    if (!value(-1, depth + 1)) return false;
                    ++count;
                }
                lua_pop(L, 1);
            }
            put_u32_at(out, count_at, count);
        }
        path.pop_back();
        return true;
    }
};

// A bounds-checked reader over a payload.
struct Cursor {
    const unsigned char* p;
    std::size_t n, at = 0;

    bool u8(unsigned char& v) {
        if (at >= n) return false;
        v = p[at++];
        return true;
    }
    bool u32(std::uint32_t& v) {
        if (n - at < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[at + static_cast<std::size_t>(i)]) << (8 * i);
        at += 4;
        return true;
    }
    bool f64(double& d) {
        if (n - at < 8) return false;
        std::uint64_t bits = 0;
        for (int i = 0; i < 8; ++i) bits |= static_cast<std::uint64_t>(p[at + static_cast<std::size_t>(i)]) << (8 * i);
        at += 8;
        d = std::bit_cast<double>(bits);
        return true;
    }
    bool skip(std::size_t len) {
        if (n - at < len) return false;
        at += len;
        return true;
    }
};

bool check(Cursor& c, int depth, std::size_t& values) {
    if (++values > kMaxActorValues) return false;
    unsigned char tag = 0;
    if (!c.u8(tag)) return false;
    switch (tag) {
    case kNil:
        return true;
    case kNumber: {
        double d = 0;
        return c.f64(d);
    }
    case kBoolean: {
        unsigned char b = 0;
        return c.u8(b) && b <= 1;
    }
    case kString: {
        std::uint32_t len = 0;
        return c.u32(len) && c.skip(len);
    }
    case kTable: {
        if (depth >= kMaxActorDepth) return false;
        std::uint32_t count = 0;
        if (!c.u32(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t len = 0;
            if (!c.u32(len) || !c.skip(len) || !check(c, depth + 1, values)) return false;
        }
        if (!c.u32(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t key = 0;
            if (!c.u32(key) || !check(c, depth + 1, values)) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

// Pushes one value of checked bytes (only trivially destructible locals: a raise may pass through).
void push(lua_State* L, Cursor& c) {
    luaL_checkstack(L, 3, "actor message nested too deep");
    unsigned char tag = 0;
    c.u8(tag);
    switch (tag) {
    case kNumber: {
        double d = 0;
        c.f64(d);
        // A whole number (within 2^53, where a double holds every one) as a Lua integer: MQ's LuaJIT has no integer
        // subtype, so 3.0 and 3 are one value there and print as 3; in Lua 5.5 a float 3.0 prints as "3.0", which
        // breaks what MQ's scripts make of it (lazbis's InvSlot(slot) took "13.0" for no slot, the charm).
        if (std::trunc(d) == d && std::fabs(d) <= 9007199254740992.0) lua_pushinteger(L, static_cast<lua_Integer>(d));
        else lua_pushnumber(L, static_cast<lua_Number>(d));
        return;
    }
    case kBoolean: {
        unsigned char b = 0;
        c.u8(b);
        lua_pushboolean(L, b != 0);
        return;
    }
    case kString: {
        std::uint32_t len = 0;
        c.u32(len);
        lua_pushlstring(L, reinterpret_cast<const char*>(c.p + c.at), len);
        c.skip(len);
        return;
    }
    case kTable: {
        std::uint32_t strings = 0;
        c.u32(strings);
        lua_createtable(L, 0, static_cast<int>(std::min<std::uint32_t>(strings, 1024)));
        for (std::uint32_t i = 0; i < strings; ++i) {
            std::uint32_t len = 0;
            c.u32(len);
            lua_pushlstring(L, reinterpret_cast<const char*>(c.p + c.at), len);
            c.skip(len);
            push(L, c);
            lua_rawset(L, -3); // (a value that is nil sets nothing)
        }
        std::uint32_t whole = 0;
        c.u32(whole);
        for (std::uint32_t i = 0; i < whole; ++i) {
            std::uint32_t key = 0;
            c.u32(key);
            push(L, c);
            lua_rawseti(L, -2, static_cast<lua_Integer>(key));
        }
        return;
    }
    default:
        lua_pushnil(L);
        return;
    }
}

} // namespace

bool encode_actor_value(lua_State* L, int idx, std::string& out, std::string& why) {
    out.clear();
    Encoder e{L, out, why};
    const int top = lua_gettop(L);
    const bool ok = e.value(idx, 0);
    lua_settop(L, top); // (a failure inside a table's walk leaves its keys)
    if (!ok) out.clear();
    return ok;
}

bool valid_actor_value(std::string_view bytes) {
    if (bytes.size() > kMaxActorBytes) return false;
    Cursor c{reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()};
    std::size_t values = 0;
    return check(c, 0, values) && c.at == c.n;
}

void push_actor_value(lua_State* L, std::string_view bytes) {
    if (!valid_actor_value(bytes)) {
        lua_pushnil(L);
        return;
    }
    Cursor c{reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()};
    push(L, c);
}

} // namespace hailstone::mq
