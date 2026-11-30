#include "ui/lua/lua_chunk.h"

#include <lua.hpp>

// Keep the private interfaces of the vendored Lua version in this translation unit.
extern "C" {
#include "lapi.h"
#include "lfunc.h"
#include "lstate.h"
}

namespace hailstone::ui::lua {

void push_chunk_instance(lua_State* L) {
    luaL_checkstack(L, 2, nullptr);
    const LClosure* compiled = clLvalue(s2v(L->top.p - 1));
    LClosure* instance = luaF_newLclosure(L, compiled->nupvalues);
    instance->p = compiled->p;
    setclLvalue(L, s2v(L->top.p), instance);
    api_incr_top(L);
    luaF_initupvals(L, instance);
    // The text parser only gives a root chunk the _ENV upvalue. Give it a fresh cell as lua_load does.
    lua_pushglobaltable(L);
    lua_setupvalue(L, -2, 1);
}

} // namespace hailstone::ui::lua
