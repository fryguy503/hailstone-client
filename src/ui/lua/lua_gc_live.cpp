// The one place the client reads the collector's internals (third_party/lua, pinned): kept in a file of its own so
// Lua's internal macros (G, cast, ...) reach nothing else.

#include "ui/lua/lua_gc_live.h"

extern "C" {
#include "lgc.h"
#include "lstate.h"
}

namespace hailstone::ui::lua {

std::size_t gc_live_bytes(lua_State* L) {
    // The bytes the last finished cycle marked: set after each atomic step of an incremental or major cycle
    // (lgc.c checkmajorminor) and when the collector turns generational (atomic2gen); a minor collection keeps it
    // (youngcollection counts the objects it makes old in GCmarked instead). What was made after the atomic step is
    // not in it.
    const l_mem marked = G(L)->GCmajorminor;
    return marked > 0 ? static_cast<std::size_t>(marked) : 0;
}

bool gc_left_generational(lua_State* L) { return G(L)->gckind != KGC_GENMINOR; }

void gc_full_generational(lua_State* L) {
    if (G(L)->gckind == KGC_GENMINOR) lua_gc(L, LUA_GCCOLLECT); // (fullgen: ends in minor mode, lgc.c luaC_fullgc)
    else lua_gc(L, LUA_GCGEN);                                  // (entergen, from incremental or major mode)
}

namespace {

// One registry key (its address is the light userdata key): the anchor table, replaced each frame while the
// collector is before the atomic step.
char kAnchorKey = 0;

int make_anchor(lua_State* L) {
    lua_createtable(L, 0, 0); // (the collector is stopped by LUA_GCSTOP: this allocates no collector work)
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kAnchorKey);
    return 0;
}

} // namespace

GcPlace gc_place(lua_State* L) {
    const lu_byte state = G(L)->gcstate;
    if (state == GCSpause) return GcPlace::kPause;
    if (state <= GCSenteratomic) return GcPlace::kMark; // (GCSpropagate, GCSenteratomic)
    return GcPlace::kSweep;
}

void gc_anchor(lua_State* L) {
    if (lua_checkstack(L, 2) == 0) return;
    lua_pushcfunction(L, &make_anchor);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) lua_pop(L, 1); // allocation failed: this frame goes without an anchor
}

void gc_remove_anchor(lua_State* L) {
    if (lua_checkstack(L, 1) == 0) return;
    lua_pushnil(L);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kAnchorKey);
}

} // namespace hailstone::ui::lua
