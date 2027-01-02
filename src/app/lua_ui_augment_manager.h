#pragma once

#include <string_view>

struct lua_State;
namespace hailstone::net { struct Item; }

namespace hailstone::app {

struct UiHost;
void register_augment_api(lua_State* L, UiHost& host);
void reset_augment_view(UiHost& host);
bool open_augments(UiHost& host, std::string_view search);
bool can_find_augments(const UiHost& host, const net::Item& item, int socket);
void find_augments(UiHost& host, const net::Item& item, int socket);

} // namespace hailstone::app
