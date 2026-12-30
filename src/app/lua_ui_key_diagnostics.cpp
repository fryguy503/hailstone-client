#include "app/lua_ui.h"

#include <lua.hpp>

#include "app/lua_ui_record.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {
namespace {

UiHost* editor(lua_State* L) {
    auto* host = static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1)));
    return host->trusted_ui && ui::lua::LuaUi::caller_tag().empty() ? host : nullptr;
}

void integer(lua_State* L, const char* field, lua_Integer value) {
    lua_pushinteger(L, value);
    lua_setfield(L, -2, field);
}

void flag(lua_State* L, const char* field, bool value) {
    lua_pushboolean(L, value);
    lua_setfield(L, -2, field);
}

void capture(lua_State* L, const KeyDiagnosticView& view) {
    integer(L, "captureChoice", view.capture_choice);
    integer(L, "captureBank", view.capture_bank);
    record::text(L, "captureKey", view.capture_key);
    record::text(L, "captureMessage", view.capture_message);
    record::list(L, "conflicts", view.conflicts.size());
    lua_Integer i = 0;
    for (const auto& label : view.conflicts) {
        lua_pushlstring(L, label.data(), label.size());
        lua_rawseti(L, -2, ++i);
    }
    lua_setfield(L, -2, "conflicts");
}

// hs.KeyDiagnosticCount() -> number of findings in the current review.
int count(lua_State* L) {
    auto* host = editor(L);
    lua_pushinteger(L, host ? static_cast<lua_Integer>(host->key_diagnostics.view(*host).rows.size()) : 0);
    return 1;
}

// hs.KeyDiagnosticTarget() -> bar, page, slot, gem (one-based, gem 0 if none), or no values.
int target(lua_State* L) {
    auto* host = editor(L);
    if (!host) return 0;
    const auto& view = host->key_diagnostics.view(*host);
    if (!view.selected) return 0;
    const auto& row = view.rows[static_cast<std::size_t>(view.selected - 1)];
    if (row.kind != "broken") return 0;
    lua_pushinteger(L, row.link.bar + 1);
    lua_pushinteger(L, row.link.page + 1);
    lua_pushinteger(L, row.link.slot + 1);
    lua_pushinteger(L, row.link.gem);
    return 4;
}

// hs.KeyDiagnostics([into]) -> the character's review. Reuse the untouched table while the revision matches.
int diagnostics(lua_State* L) {
    auto* host = editor(L);
    if (!host) return 0;
    const auto& view = host->key_diagnostics.view(*host);
    record::push(L, 1, 11);
    lua_getfield(L, -1, "revision");
    const bool current = lua_isinteger(L, -1) && lua_tointeger(L, -1) == view.revision;
    lua_pop(L, 1);
    if (current) return 1;
    integer(L, "pending", view.pending);
    integer(L, "remaining", view.remaining);
    capture(L, view);
    integer(L, "selected", view.selected);
    record::text(L, "character", view.character);
    record::list(L, "rows", view.rows.size());
    lua_Integer index = 0;
    for (const auto& row : view.rows) {
        lua_createtable(L, 0, 14);
        record::text(L, "id", row.id);
        record::text(L, "kind", row.kind);
        record::text(L, "title", row.title);
        record::text(L, "reason", row.reason);
        record::text(L, "key", row.key);
        integer(L, "keyCode", row.key_code);
        integer(L, "staged", row.staged);
        flag(L, "edited", row.edited);
        flag(L, "resolved", row.resolved);
        integer(L, "bar", row.kind == "broken" ? row.link.bar + 1 : 0);
        integer(L, "page", row.kind == "broken" ? row.link.page + 1 : 0);
        integer(L, "slot", row.kind == "broken" ? row.link.slot + 1 : 0);
        integer(L, "gem", row.link.gem);
        lua_createtable(L, static_cast<int>(row.choices.size()), 0);
        lua_Integer option = 0;
        for (const auto& choice : row.choices) {
            lua_createtable(L, 0, 10);
            record::text(L, "label", choice.label);
            record::text(L, "detail", choice.detail);
            record::text(L, "primary", choice.primary);
            record::text(L, "alternate", choice.alternate);
            flag(L, "owns", choice.owns);
            flag(L, "primaryChanged", choice.primary_changed);
            flag(L, "alternateChanged", choice.alternate_changed);
            record::text(L, "action", choice.action);
            record::text(L, "hint", choice.hint);
            integer(L, "gem", choice.gem);
            lua_rawseti(L, -2, ++option);
        }
        lua_setfield(L, -2, "choices");
        lua_rawseti(L, -2, ++index);
    }
    lua_setfield(L, -2, "rows");
    integer(L, "revision", view.revision);
    return 1;
}

// hs.KeyDiagnosticAction(op[, row, choice, revision]) -> nil on success, otherwise a message for the editor.
int action(lua_State* L) {
    auto* host = editor(L);
    if (!host) return 0;
    const std::string_view op = luaL_checkstring(L, 1);
    const auto row = luaL_optinteger(L, 2, 0);
    const auto choice = luaL_optinteger(L, 3, 0);
    const auto revision = luaL_optinteger(L, 4, 0);
    if (!std::in_range<int>(row) || !std::in_range<int>(choice)) return luaL_error(L, "Invalid diagnostic index");
    const auto error = host->key_diagnostics.action(*host, op, static_cast<int>(row), static_cast<int>(choice), revision);
    if (error.empty()) lua_pushnil(L);
    else lua_pushlstring(L, error.data(), error.size());
    return 1;
}

} // namespace

void register_key_diagnostics_api(lua_State* L, UiHost& host) {
    static const luaL_Reg functions[] = {
        {"KeyDiagnosticCount", count}, {"KeyDiagnosticTarget", target},
        {"KeyDiagnostics", diagnostics}, {"KeyDiagnosticAction", action},
        {nullptr, nullptr}
    };
    lua_pushlightuserdata(L, &host);
    luaL_setfuncs(L, functions, 1);
}

} // namespace hailstone::app
