#include <doctest/doctest.h>

#include <filesystem>
#include <memory>
#include <string>

#include <lua.hpp>

// The modern add-on card's logic (ui/modern/lib/addons_screen.lua) runs its checks in tests/addons_screen_test.lua,
// over a stand-in ui and pregame lib. Those checks are the card's groups and tabs, search and filter, Update all,
// Install after an offer, switch keys and the confirmation for a required add-on.
TEST_CASE("Add-ons card (modern): groups, filters, Update all, Install and switches run as the Lua checks say") {
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto script = root / "tests" / "addons_screen_test.lua";
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    REQUIRE(state);
    luaL_openlibs(state.get());
    const auto source = root.generic_string();
    lua_pushlstring(state.get(), source.data(), source.size());
    lua_setglobal(state.get(), "CLIENT_ROOT");
    const auto path = script.string();
    const int result = luaL_dofile(state.get(), path.c_str());
    REQUIRE_MESSAGE(result == LUA_OK, lua_tostring(state.get(), -1));
    REQUIRE(lua_isinteger(state.get(), -1));
    CHECK(lua_tointeger(state.get(), -1) > 0);
}
