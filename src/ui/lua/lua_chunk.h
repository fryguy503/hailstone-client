#pragma once

struct lua_State;

namespace hailstone::ui::lua {

// Push an executable instance of the compiled text chunk at the top of the stack.
// The original stays on the stack and must never be executed or have its upvalues changed.
void push_chunk_instance(lua_State* L);

} // namespace hailstone::ui::lua
