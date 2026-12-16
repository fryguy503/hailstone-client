#include "app/lua_ui_windows.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>

#include <lua.hpp>

#include "app/lua_ui_record.h"
#include "net/game_connection.h"

namespace hailstone::app {
namespace {
UiHost& host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }
void text(lua_State* L, const char* key, std::string_view value) {
    lua_pushlstring(L, value.data(), value.size()); lua_setfield(L, -2, key);
}
// A number's decimal text, made without the heap: a std::string made for a push would be alive across it, and a push
// that raises skips its destructor (Lua is built as C: core/lua_keep.h).
struct Decimal {
    char buf[24];
    std::size_t n = 0;
    explicit Decimal(std::uint64_t v) { n = static_cast<std::size_t>(std::to_chars(buf, buf + sizeof buf, v).ptr - buf); }
    std::string_view view() const { return {buf, n}; }
};
void integer(lua_State* L, const char* key, std::uint64_t value) {
    lua_pushinteger(L, static_cast<lua_Integer>(value)); lua_setfield(L, -2, key);
}
void boolean(lua_State* L, const char* key, bool value) {
    lua_pushboolean(L, value); lua_setfield(L, -2, key);
}
bool token(lua_State* L, int at, std::uint64_t& value) {
    if (lua_type(L, at) != LUA_TSTRING) return false;
    std::size_t length = 0;
    const auto* begin = lua_tolstring(L, at, &length);
    if (!length || length > 20 || (length > 1 && *begin == '0')) return false;
    const auto parsed = std::from_chars(begin, begin + length, value);
    return parsed.ec == std::errc{} && parsed.ptr == begin + length;
}
bool index(lua_State* L, int at, std::uint32_t& value) {
    if (!lua_isinteger(L, at)) return false;
    const auto input = lua_tointeger(L, at);
    if (input < 0 || static_cast<std::uint64_t>(input) > std::numeric_limits<std::uint32_t>::max()) return false;
    value = static_cast<std::uint32_t>(input); return true;
}
int result(lua_State* L, bool accepted, std::string_view why = {}) {
    lua_pushboolean(L, accepted);
    if (why.empty()) lua_pushnil(L); else lua_pushlstring(L, why.data(), why.size());
    return 2;
}
net::GameConnection* connection(lua_State* L) {
    auto& h = host(L); return h.in_game ? h.conn : nullptr;
}
const char* status(net::AchievementStatus value) {
    switch (value) {
    case net::AchievementStatus::Completed: return "Completed";
    case net::AchievementStatus::Open: return "Open";
    case net::AchievementStatus::Locked: return "Locked";
    case net::AchievementStatus::Hidden: return "Hidden";
    }
    return "Unknown";
}
void state_header(lua_State* L, const net::AchievementState* state) {
    boolean(L, "known", state != nullptr);
    text(L, "status", state ? status(state->status) : "Unknown");
    if (state && state->completed_at) integer(L, "completion_time", *state->completed_at);
}
void push_components(lua_State* L, const net::AchievementDefinition& definition, const net::AchievementState* state) {
    lua_newtable(L);
    lua_Integer row = 0;
    for (std::size_t type = 0; type < definition.components.size(); ++type) {
        for (std::size_t i = 0; i < definition.components[type].size(); ++i) {
            const auto& component = definition.components[type][i];
            lua_createtable(L, 0, 11);
            integer(L, "id", component.id); integer(L, "type", type);
            text(L, "name", component.name); text(L, "description", component.description);
            integer(L, "required_count", component.required_count);
            integer(L, "display_order", component.display_order);
            const bool satisfied_known = state && type < 3 && i < state->satisfied[type].size();
            boolean(L, "satisfied_known", satisfied_known);
            boolean(L, "satisfied", satisfied_known && state->satisfied[type][i] != 0);
            const bool count_known = state && type < 3 && i < state->counts[type].size() && state->counts[type][i].has_value();
            boolean(L, "count_known", count_known);
            if (count_known) {
                integer(L, "count", *state->counts[type][i]);
                text(L, "count_text", Decimal(*state->counts[type][i]).view());
            }
            lua_rawseti(L, -2, ++row);
        }
    }
    lua_setfield(L, -2, "components");
}
void push_catalog(lua_State* L, const net::AchievementCatalog& catalog) {
    lua_createtable(L, 0, 2);
    lua_createtable(L, static_cast<int>(catalog.categories.size()), 0);
    lua_Integer n = 0;
    for (const auto& category : catalog.categories) {
        lua_createtable(L, 0, 9);
        integer(L, "id", category.id); integer(L, "parent_id", category.parent_id);
        text(L, "name", category.name); text(L, "description", category.description); text(L, "icon", category.icon);
        integer(L, "display_order", category.display_order);
        lua_createtable(L, static_cast<int>(category.child_ids.size()), 0);
        lua_Integer child = 0;
        for (auto id : category.child_ids) { lua_pushinteger(L, id); lua_rawseti(L, -2, ++child); }
        lua_setfield(L, -2, "child_ids");
        lua_createtable(L, static_cast<int>(category.associations.size()), 0);
        lua_Integer association = 0;
        for (const auto& item : category.associations) {
            lua_createtable(L, 0, 3);
            integer(L, "achievement_id", item.achievement_id); text(L, "text", item.text);
            integer(L, "display_order", item.display_order); lua_rawseti(L, -2, ++association);
        }
        lua_setfield(L, -2, "associations"); lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "categories");
    lua_createtable(L, static_cast<int>(catalog.definitions.size()), 0);
    for (std::size_t i = 0; i < catalog.definitions.size(); ++i) {
        const auto& definition = catalog.definitions[i];
        lua_createtable(L, 0, 9);
        integer(L, "index", i); integer(L, "id", definition.id);
        text(L, "name", definition.name); text(L, "description", definition.description);
        integer(L, "icon_id", definition.icon_id); integer(L, "points", definition.points);
        boolean(L, "has_reward", definition.has_reward); boolean(L, "persistent", definition.persistent);
        integer(L, "version", definition.version); lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "definitions");
}
// state = hs.Achievements([catalogToken, stateRevision [, into]])   -- the achievements: shown, detail_shown, ready,
// progress_ready, refresh_pending, message, catalog_token and state_revision (opaque), catalog_unchanged and
// states_unchanged (the tokens given are current), selected_index (with a selection), detail_source, comparison
// { pending, ready, name, message }, catalog (only when the token given is not current) and states (only when the
// revision given is not current), points, total_points, completed, total. `into`, a table the caller keeps from frame
// to frame, is filled in place instead of a new table (app/lua_ui_record.h: every field written, catalog and states
// nil while unchanged; comparison refilled in place).
int Achievements(lua_State* L) {
    auto* c = connection(L);
    if (!c) { lua_pushnil(L); return 1; }
    const auto& model = c->achievements();
    lua_settop(L, 3);
    std::uint64_t cached_catalog = 0, cached_state = 0;
    const bool catalog_unchanged = token(L, 1, cached_catalog) && cached_catalog == model.catalog_token();
    const bool states_unchanged = token(L, 2, cached_state) && cached_state == model.revision();
    record::push(L, 3, 20);
    boolean(L, "shown", model.shown()); boolean(L, "detail_shown", model.detail_shown());
    boolean(L, "ready", model.primary_ready()); boolean(L, "progress_ready", model.progress_ready());
    boolean(L, "refresh_pending", c->achievement_refresh_pending());
    record::text(L, "message", c->achievement_message());
    record::text(L, "catalog_token", Decimal(model.catalog_token()).view());
    record::text(L, "state_revision", Decimal(model.revision()).view());
    boolean(L, "catalog_unchanged", catalog_unchanged); boolean(L, "states_unchanged", states_unchanged);
    const auto& selection = model.selection();
    if (selection) integer(L, "selected_index", selection->definition_index);
    else record::clear(L, "selected_index");
    text(L, "detail_source", selection && selection->source == game::AchievementDetailSource::Link ? "link" : "own");
    record::subrecord(L, "comparison", 4);
    boolean(L, "pending", model.compare_pending()); boolean(L, "ready", !model.comparison_name().empty());
    record::text(L, "name", model.comparison_name()); record::text(L, "message", c->achievement_message());
    lua_pop(L, 1); // (the comparison, in its field)
    if (!catalog_unchanged && model.catalog()) { push_catalog(L, *model.catalog()); lua_setfield(L, -2, "catalog"); }
    else record::clear(L, "catalog");
    std::uint64_t points = 0, total_points = 0, completed = 0, total = 0;
    if (!states_unchanged) record::list(L, "states", model.states().size());
    for (std::size_t i = 0; i < model.states().size(); ++i) {
        const auto& state = model.states()[i];
        if (!states_unchanged) {
            lua_createtable(L, 0, 3); state_header(L, state ? &*state : nullptr);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        if (!state || state->status == net::AchievementStatus::Hidden || !model.catalog()) continue;
        ++total; total_points += model.catalog()->definitions[i].points;
        if (state->status == net::AchievementStatus::Completed) { ++completed; points += model.catalog()->definitions[i].points; }
    }
    if (!states_unchanged) lua_setfield(L, -2, "states");
    else record::clear(L, "states");
    integer(L, "points", points); integer(L, "total_points", total_points);
    integer(L, "completed", completed); integer(L, "total", total);
    return 1;
}
// detail = hs.Achievement() returns the current selection and its catalog token, or nil for a stale or missing selection.
int Achievement(lua_State* L) {
    auto* c = connection(L);
    if (!c) { lua_pushnil(L); return 1; }
    const auto& model = c->achievements();
    const auto& selected = model.selection();
    if (!model.catalog() || !selected || selected->catalog_token != model.catalog_token() ||
        selected->definition_index >= model.catalog()->definitions.size()) { lua_pushnil(L); return 1; }
    const auto& definition = model.catalog()->definitions[selected->definition_index];
    lua_createtable(L, 0, 16);
    boolean(L, "shown", model.detail_shown()); text(L, "revision", Decimal(model.detail_revision()).view());
    text(L, "catalog_token", Decimal(model.catalog_token()).view()); integer(L, "definition_index", selected->definition_index);
    const bool linked = selected->source == game::AchievementDetailSource::Link;
    text(L, "source", linked ? "link" : "own");
    text(L, "player_name", linked && model.detail_link() ? model.detail_link()->player_name : c->character_name());
    integer(L, "id", definition.id); text(L, "name", definition.name); text(L, "description", definition.description);
    integer(L, "icon_id", definition.icon_id); integer(L, "points", definition.points); boolean(L, "has_reward", definition.has_reward);
    lua_createtable(L, 0, 4); state_header(L, model.detail_state()); push_components(L, definition, model.detail_state());
    lua_setfield(L, -2, "own");
    if (!linked && selected->definition_index < model.comparison().size()) {
        const auto& state = model.comparison()[selected->definition_index];
        lua_createtable(L, 0, 5); text(L, "name", model.comparison_name()); state_header(L, &state);
        push_components(L, definition, &state); lua_setfield(L, -2, "comparison");
    }
    return 1;
}

void push_tracked_progress(lua_State* L, const net::AchievementDefinition& definition,
                           const net::AchievementState& state, bool expanded) {
    constexpr std::size_t preview = 3;
    // The decoder bounds each definition. Keep only indices on the stack across Lua pushes.
    static_assert(net::kMaxAchievementComponentsPerDefinition <= std::numeric_limits<std::uint16_t>::max());
    std::array<std::uint16_t, net::kMaxAchievementComponentsPerDefinition> indices;
    std::size_t done = 0, known = 0, total = 0;
    for (std::size_t type = 0; type < 3; ++type) total += definition.components[type].size();
    lua_createtable(L, static_cast<int>(expanded ? total : preview), 0);
    std::size_t row = 0;
    for (std::size_t type = 0; type < 3; ++type) {
        const auto& bucket = definition.components[type];
        const auto& satisfied = state.satisfied[type];
        const auto n = std::min({bucket.size(), satisfied.size(), indices.size()});
        known += n;
        std::size_t count = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (satisfied[i]) ++done;
            if (expanded || (!satisfied[i] && row < preview)) indices[count++] = static_cast<std::uint16_t>(i);
        }
        if (!count) continue;
        // Match the browser's bucket, display order and original position, including ties.
        const auto take = expanded ? count : std::min(count, preview - row);
        std::partial_sort(indices.begin(), indices.begin() + take, indices.begin() + count, [&](auto a, auto b) {
            const auto left = bucket[a].display_order, right = bucket[b].display_order;
            return left == right ? a < b : left < right;
        });
        const auto& counts = state.counts[type];
        for (std::size_t j = 0; j < take; ++j) {
            const auto i = indices[j];
            const auto& item = bucket[i];
            lua_createtable(L, 0, expanded ? 4 : 3);
            text(L, "text", item.name.empty() ? std::string_view(item.description) : std::string_view(item.name));
            if (expanded) boolean(L, "done", satisfied[i] != 0);
            if (item.required_count > 0 && i < counts.size() && counts[i]) {
                text(L, "count", Decimal(*counts[i]).view());
                text(L, "goal", Decimal(item.required_count).view());
            }
            lua_rawseti(L, -2, static_cast<lua_Integer>(++row));
        }
    }
    lua_setfield(L, -2, "objectives");
    integer(L, "done", done);
    integer(L, "total", known);
    integer(L, "objective_total", total);
}

// revision, rows = hs.AchievementTracked(ids [, revision [, expanded]])  -- expanded[id] requests every objective.
// Nil outside a character session. Reuse rows for the same IDs and expansion choices while the revision matches.
// Hidden or unavailable IDs are omitted; completed rows carry identity and status for retiring a pin.
int AchievementTracked(lua_State* L) {
    auto* c = connection(L);
    if (!c || !lua_istable(L, 1)) { lua_pushnil(L); return 1; }
    const auto& model = c->achievements();
    lua_settop(L, 3);
    const Decimal revision(model.revision());
    lua_pushlstring(L, revision.buf, revision.n);
    std::uint64_t cached = 0;
    if (token(L, 2, cached) && cached == model.revision()) { lua_pushnil(L); return 2; }
    lua_newtable(L);
    if (!model.catalog()) return 2;
    const int output = lua_gettop(L);
    // A caller can repeat an ID. Materialize a full list only once for each expanded achievement.
    const bool has_expansion = lua_istable(L, 3);
    if (has_expansion) lua_newtable(L);
    const auto& catalog = *model.catalog();
    const auto& states = model.states();
    const Decimal epoch(model.catalog_token());
    const auto n = static_cast<std::size_t>(std::min<lua_Unsigned>(lua_rawlen(L, 1), net::kMaxAchievementDefinitions));
    lua_Integer row = 0;
    for (std::size_t i = 0; i < n; ++i) {
        std::uint32_t id = 0;
        lua_rawgeti(L, 1, static_cast<lua_Integer>(i + 1));
        const bool valid = index(L, -1, id);
        lua_pop(L, 1);
        if (!valid) continue;
        const auto at = catalog.definition_indices.find(id);
        if (at == catalog.definition_indices.end() || at->second >= states.size()) continue;
        const auto& state = states[at->second];
        if (!state || state->status == net::AchievementStatus::Hidden) continue;

        bool expanded = false;
        if (has_expansion) {
            lua_rawgeti(L, 3, id);
            expanded = lua_isboolean(L, -1) && lua_toboolean(L, -1);
            lua_pop(L, 1);
            if (expanded) {
                if (lua_rawgeti(L, -1, id) == LUA_TTABLE) {
                    lua_rawseti(L, output, ++row);
                    continue;
                }
                lua_pop(L, 1);
            }
        }
        lua_createtable(L, 0, 9);
        integer(L, "id", id);
        integer(L, "definition_index", at->second);
        text(L, "catalog_token", epoch.view());
        text(L, "name", catalog.definitions[at->second].name);
        text(L, "status", status(state->status));
        if (state->status != net::AchievementStatus::Completed)
            push_tracked_progress(L, catalog.definitions[at->second], *state, expanded);
        if (expanded) {
            lua_pushvalue(L, -1);
            lua_rawseti(L, output + 1, id);
        }
        lua_rawseti(L, output, ++row);
    }
    if (has_expansion) lua_pop(L, 1);
    return 2;
}

bool arguments(lua_State* L, std::uint64_t& epoch, std::uint32_t& definition) {
    return token(L, 1, epoch) && index(L, 2, definition);
}
// ok, reason = hs.AchievementOpen(catalogToken, definitionIndex) opens the observed entry.
int AchievementOpen(lua_State* L) {
    auto* c = connection(L); std::uint64_t epoch = 0; std::uint32_t definition = 0;
    const bool accepted = c && arguments(L, epoch, definition) && c->open_achievement(epoch, definition);
    return result(L, accepted, accepted ? "" : "The achievement catalog changed or this entry is unavailable.");
}
// ok, reason = hs.AchievementRefresh() requests updated achievement state.
int AchievementRefresh(lua_State* L) {
    auto* c = connection(L); const bool accepted = c && c->request_achievements();
    return result(L, accepted, accepted ? "" : "Achievements cannot be refreshed in this session yet.");
}
// ok, reason = hs.AchievementCompare() asks to compare with the nearby targeted player.
int AchievementCompare(lua_State* L) {
    auto* c = connection(L); const bool accepted = c && c->compare_achievements();
    return result(L, accepted, accepted ? "" : "Select a nearby player and wait for any earlier comparison reply.");
}
// ok, reason = hs.AchievementClearCompare() clears the comparison. The reason is nil.
int AchievementClearCompare(lua_State* L) {
    auto* c = connection(L); if (c) c->clear_achievement_comparison();
    return result(L, c != nullptr);
}
// ok, reason = hs.AchievementReward(catalogToken, definitionIndex) requests the selected reward.
int AchievementReward(lua_State* L) {
    auto* c = connection(L); std::uint64_t epoch = 0; std::uint32_t definition = 0;
    const bool accepted = c && arguments(L, epoch, definition) && c->achievement_reward(epoch, definition);
    return result(L, accepted, accepted ? "" : "The selected achievement reward is unavailable in this view.");
}
// ok, reason = hs.AchievementLink(catalogToken, definitionIndex) inserts the achievement link in chat.
int AchievementLink(lua_State* L) {
    auto* c = connection(L); std::uint64_t epoch = 0; std::uint32_t definition = 0;
    if (c && arguments(L, epoch, definition)) {
        if (auto link = c->achievement_chat_link(epoch, definition)) {
            request_chat_link_all({std::move(*link)}); return result(L, true);
        }
    }
    return result(L, false, "The selected achievement state is not ready to link.");
}
class AchievementsWindow final : public StockWindow {
public:
    AchievementsWindow() : StockWindow("AchievementsWnd", false) {}
    bool shown(UiHost& h) override { return h.conn && h.in_game && h.conn->achievements().shown(); }
    void set_shown(UiHost& h, bool show) override { if (h.conn) h.conn->show_achievements(show); }
    std::string title(UiHost&) override { return "Achievements"; }
};
class AchievementWindow final : public StockWindow {
public:
    AchievementWindow() : StockWindow("AchievementWnd", false) {}
    bool shown(UiHost& h) override { return h.conn && h.in_game && h.conn->achievements().detail_shown(); }
    void set_shown(UiHost& h, bool show) override {
        if (!h.conn) return;
        if (!show) h.conn->close_achievement_detail();
        else h.conn->reopen_achievement_detail();
    }
    std::string title(UiHost&) override { return "Achievement"; }
};
} // namespace
void add_achievement_windows(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<AchievementsWindow>()); out.push_back(std::make_unique<AchievementWindow>());
}
void register_achievement_api(lua_State* L, UiHost& h) {
    static const luaL_Reg functions[] = {{"Achievements", Achievements}, {"Achievement", Achievement},
        {"AchievementTracked", AchievementTracked},
        {"AchievementOpen", AchievementOpen}, {"AchievementRefresh", AchievementRefresh},
        {"AchievementCompare", AchievementCompare}, {"AchievementClearCompare", AchievementClearCompare},
        {"AchievementReward", AchievementReward}, {"AchievementLink", AchievementLink}, {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h); luaL_setfuncs(L, functions, 1);
}
} // namespace hailstone::app
