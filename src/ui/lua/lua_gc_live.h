#pragma once

#include <cstddef>

struct lua_State;

namespace hailstone::ui::lua {

// The live heap the collector's last finished cycle found, in bytes: LUA_GCCOUNT less the garbage made while that
// cycle ran (which only the next cycle can free). Lua's API has no call for it.
std::size_t gc_live_bytes(lua_State* L);

// Whether the collector has left generational minor mode: once the objects that minor collections made old pass a
// share of the live heap (LUA_GCPMINORMAJOR, lgc.c checkminormajor), Lua shifts to major mode and runs its majors
// itself, incrementally (KGC_GENMAJOR), where the host does not time them. Lua's API has no call for it.
bool gc_left_generational(lua_State* L);

// A full collection that leaves the collector in generational minor mode: LUA_GCCOLLECT (fullgen) while it is in
// minor mode, else LUA_GCGEN, whose switch (entergen) finishes the cycle under way and then is itself the full
// collection, so no second one is added after it.
void gc_full_generational(lua_State* L);

// Where the collector is in its incremental cycle (lgc.c gcstate), as the spread-out major collection needs it:
// between cycles, marking (the atomic step still to come), or sweeping.
enum class GcPlace { kPause, kMark, kSweep };
GcPlace gc_place(lua_State* L);

// Anchors one small new live table at the head of allgc, in the registry under one fixed key, replacing the last
// anchor. The host's incremental cycle leaves the collector stopped between its steps, so the frames' draws put new
// (dead by the atomic step) objects at the head of allgc; lgc.c entersweep calls sweeptolive, which frees from the
// head until the first live object, and without a live anchor that is the whole dead prefix in one pause. Protected:
// if its allocation fails (or there is no stack room) this frame goes without an anchor.
void gc_anchor(lua_State* L);

// Removes the anchor from the registry (the cycle ended or was finished at once).
void gc_remove_anchor(lua_State* L);

} // namespace hailstone::ui::lua
