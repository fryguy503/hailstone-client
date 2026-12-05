#pragma once

// The payload of an actor message (net/actor_bus.h): a Lua value as bytes, what MacroQuest's Lua actors carry
// (src/plugins/lua/Actor.proto's Variant, written here in Hailstone's own format).
//
// As MQ's: numbers go as doubles, booleans and strings as they are, and a
// table as its string keys and its whole-number keys 0..4294967295; other keys (negative or fractional numbers,
// booleans, tables) and values that are not data (functions, userdata, threads) are left out. Hailstone changes
// (docs/plugins.md "Actors"): a table with nothing left in it arrives as {}, where MQ's arrives as nil; a whole number
// (within 2^53) arrives as a Lua integer, as it is in MQ's LuaJIT, where 3.0 and 3 are one value (Lua 5.5 prints 3.0).

#include <cstddef>
#include <string>
#include <string_view>

struct lua_State;

namespace hailstone::mq {

// How deep tables go, how many values a payload has (each table and plain value one), and its bytes. Hailstone's
// limits: MQ has none.
inline constexpr int kMaxActorDepth = 32;
inline constexpr std::size_t kMaxActorValues = 100000;
inline constexpr std::size_t kMaxActorBytes = std::size_t{16} << 20;

// The value at idx as bytes, in `out`. False (and `why`) for a table that holds itself, or a value past the limits.
// Raises no Lua error and calls no metamethod (raw reads only).
bool encode_actor_value(lua_State* L, int idx, std::string& out, std::string& why);

// Whether bytes are a payload encode_actor_value could have made (within the limits).
bool valid_actor_value(std::string_view bytes);

// Pushes the value of valid bytes (valid_actor_value): nil for bytes that are not. May raise a Lua error for memory
// only, and keeps no C++ object across it.
void push_actor_value(lua_State* L, std::string_view bytes);

} // namespace hailstone::mq
