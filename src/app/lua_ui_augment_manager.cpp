// The finder and optimizer share one read-only snapshot. Source and socket indices are
// scoped to that snapshot. No planner operation is an inventory action.
#include "app/lua_ui_augment_manager.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <lua.hpp>

#include "app/lua_ui.h"
#include "core/latest_jobs.h"
#include "game/augment_planner.h"
#include "connection/game_connection.h"
#include "plugin/lua_keep.h"

namespace hailstone::app {
namespace {

struct Move {
    std::string label, location;
    std::uint32_t icon;
};

struct Proposal {
    game::AugmentPlan plan;
    int withdrawals = 0;
    std::vector<Move> steps;
};

Proposal propose(const game::AugmentPlanner& data, const game::AugmentOptions& options) {
    Proposal result;
    auto& plan = result.plan;
    plan = data.optimize(options);
    if (!plan.valid) return result;

    // Withdraw a banked host or stack once even if the plan uses several of its augments. Clear
    // the sources and destinations before insertion so that cycles never imply a swap.
    std::vector<net::ItemSlot> withdrawn;
    for (int id : plan.proposed) {
        if (id < 0) continue;
        const auto& a = data.augments[id];
        if (!a.bank) continue;
        const auto& location = a.source < 0 ? a.at : data.sockets[a.source].at;
        if (std::any_of(withdrawn.begin(), withdrawn.end(), [&](const auto& at) { return at.same(location); }))
            continue;
        withdrawn.push_back(location);
        if (a.source < 0) {
            const auto units = std::count(plan.proposed.begin(), plan.proposed.end(), id);
            const auto label = a.quantity > 1 ? std::format("Withdraw {} × {}", units, a.name) : "Withdraw " + a.name;
            result.steps.push_back({label, a.location, a.icon});
        } else {
            const auto& host = data.sockets[a.source];
            result.steps.push_back({"Withdraw " + host.host, host.location, host.icon});
        }
    }
    result.withdrawals = static_cast<int>(result.steps.size());
    for (int id : plan.remove) {
        const auto& a = data.augments[id];
        const bool reuse = std::find(plan.proposed.begin(), plan.proposed.end(), id) != plan.proposed.end();
        std::string from = a.bank ? std::format("{} · Socket {}", a.host, data.sockets[a.source].index + 1) : a.location;
        if (a.distiller) from += std::format(" · Distiller #{}", a.distiller);
        from += reuse ? " · Set aside" : " · Store loose";
        result.steps.push_back({"Remove " + a.name, std::move(from), a.icon});
    }
    for (int i = 0; i < data.worn_count; ++i) {
        const int id = plan.proposed[i];
        const auto& s = data.sockets[i];
        if (id < 0 || s.current == id) continue;
        const auto& a = data.augments[id];
        std::string to = std::format("{} · {} · Socket {}", s.location, s.host, s.index + 1);
        if (a.source < 0 && !a.bank) to += " · From " + a.location;
        result.steps.push_back({(a.quantity > 1 ? "Insert one " : "Insert ") + a.name, std::move(to), a.icon});
    }
    return result;
}

} // namespace

struct AugmentView {
    const net::GameConnection* owner = nullptr;
    std::string character;
    std::uint64_t inventory = 0, bank = 0;
    std::uint32_t classes = 0;
    lua_Integer session = 0, revision = 0, request = 0;
    int target = 0;
    std::optional<std::string> query;
    std::shared_ptr<const game::AugmentPlanner> data;
    std::unique_ptr<core::LatestJobs<int, Proposal>> jobs;
    std::optional<game::AugmentOptions> options;
    std::optional<Proposal> result;

    void invalidate() {
        ++revision;
        target = 0;
        query.reset();
        data.reset();
        if (jobs && options) jobs->cancel(0);
        options.reset();
        result.reset();
    }

    void refresh(const net::GameConnection& c) {
        const auto mask = c.player_class_mask();
        const bool changed_player = owner != &c || character != c.character_name();
        if (changed_player || inventory != c.inventory().revision() ||
            bank != c.bank_view_revision() || classes != mask) {
            if (changed_player) ++session;
            invalidate();
            owner = &c;
            character = c.character_name();
            inventory = c.inventory().revision();
            bank = c.bank_view_revision();
            classes = mask;
        }
        if (!data)
            data = std::make_shared<game::AugmentPlanner>(c.inventory(), c.bank_live() ? nullptr : &c.bank_seen(),
                                                          c.augment_context());
    }

    void poll(const game::AugmentOptions& next) {
        if (!jobs) jobs = std::make_unique<core::LatestJobs<int, Proposal>>("augment planner");
        if (!options || options->goal != next.goal || options->bank != next.bank ||
            options->removals != next.removals || options->pins != next.pins) {
            jobs->submit(0, [snapshot = data, next] { return propose(*snapshot, next); });
            options = next;
            result.reset();
        }
        if (result) return;
        for (auto& entry : jobs->take()) result = std::move(entry.second);
        if (!result && !jobs->pending(0)) result.emplace(); // A worker exception cannot leave the UI polling forever.
    }
};

namespace {

AugmentView* view(UiHost& h) {
    if (!h.conn || !h.in_game) return nullptr;
    if (!h.augment_view) h.augment_view = std::make_shared<AugmentView>();
    h.augment_view->refresh(*h.conn);
    return h.augment_view.get();
}

UiHost& host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

AugmentView* read_view(lua_State* L) {
    AugmentView* v = nullptr;
    plugin::cxx_guard(L, [&] { v = view(host(L)); });
    return v;
}

void integer(lua_State* L, const char* key, lua_Integer n) {
    lua_pushinteger(L, n);
    lua_setfield(L, -2, key);
}
void flag(lua_State* L, const char* key, bool value) {
    lua_pushboolean(L, value);
    lua_setfield(L, -2, key);
}
void text(lua_State* L, const char* key, const std::string& value) {
    lua_pushlstring(L, value.data(), value.size());
    lua_setfield(L, -2, key);
}
template <class T> void numbers(lua_State* L, const char* key, const T& values, int offset = 0) {
    lua_createtable(L, static_cast<int>(values.size()), 0);
    lua_Integer n = 0;
    for (auto value : values) {
        lua_pushinteger(L, value + offset);
        lua_rawseti(L, -2, ++n);
    }
    if (key) lua_setfield(L, -2, key);
}

// hs.AugmentRevision() returns the inventory snapshot revision and the latest socket or query request number.
int AugmentRevision(lua_State* L) {
    const auto* v = read_view(L);
    lua_pushinteger(L, v ? v->revision : 0);
    lua_pushinteger(L, v ? v->request : 0);
    return 2;
}

// hs.AugmentItems() returns a snapshot of sockets and owned augments, or nil outside the world.
int AugmentItems(lua_State* L) {
    const auto* v = read_view(L);
    if (!v) return 0;
    const auto& data = *v->data;
    lua_createtable(L, 0, 8);
    integer(L, "session", v->session);
    integer(L, "revision", v->revision);
    flag(L, "bankLive", host(L).conn->bank_live());
    flag(L, "bankSeen", host(L).conn->bank_seen().seen != 0);
    integer(L, "target", v->target);
    if (v->query) text(L, "query", *v->query);
    integer(L, "wornCount", data.worn_count);
    lua_createtable(L, static_cast<int>(data.sockets.size()), 0);
    lua_Integer n = 0;
    for (const auto& s : data.sockets) {
        lua_createtable(L, 0, 8);
        text(L, "host", s.host);
        text(L, "location", s.location);
        integer(L, "icon", s.icon);
        integer(L, "number", s.index + 1);
        integer(L, "type", s.type);
        integer(L, "current", s.current + 1);
        flag(L, "worn", s.worn);
        flag(L, "stale", s.stale);
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "sockets");
    n = 0;
    lua_createtable(L, static_cast<int>(data.augments.size()), 0);
    for (const auto& a : data.augments) {
        lua_createtable(L, 0, 11);
        integer(L, "id", a.id);
        integer(L, "quantity", a.quantity);
        integer(L, "icon", a.icon);
        text(L, "name", a.name);
        text(L, "location", a.location);
        text(L, "host", a.host);
        integer(L, "source", a.source + 1);
        integer(L, "distiller", a.distiller);
        flag(L, "bank", a.bank);
        flag(L, "stale", a.stale);
        numbers(L, "stats", a.stats);
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "augments");
    return 1;
}

bool contains(std::string_view name, std::string_view query) {
    return query.empty() || std::search(name.begin(), name.end(), query.begin(), query.end(),
        [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != name.end();
}

// hs.AugmentMatches(revision, socket, filter, sort, query) returns ranked matches and all/loose/socketed counts.
int AugmentMatches(lua_State* L) {
    const auto revision = luaL_checkinteger(L, 1);
    const auto socket = luaL_checkinteger(L, 2);
    const auto filter = luaL_optinteger(L, 3, 1);
    const auto sort = luaL_optinteger(L, 4, 1);
    const std::string_view query = luaL_optstring(L, 5, "");
    const auto* v = read_view(L);
    if (!v || revision != v->revision || socket < 0 || std::cmp_greater(socket, v->data->sockets.size()) ||
        filter < 1 || filter > 3 || sort < 1 || sort > 3) return 0;
    const auto& data = *v->data;
    auto& matches = plugin::lua_keep<std::vector<game::AugmentMatch>>(L);
    std::array<lua_Integer, 3> counts{};
    plugin::cxx_guard(L, [&] {
        if (socket) matches = data.matches(static_cast<int>(socket) - 1);
        else {
            for (int i = 0; std::cmp_less(i, data.augments.size()); ++i)
                matches.push_back({i, {}, data.augments[i].distiller ? 1 : 0});
        }
        std::erase_if(matches, [&](const auto& match) {
            const auto& aug = data.augments[match.augment];
            if (!contains(aug.name, query)) return true;
            const int group = aug.source < 0 ? 2 : 3;
            counts[0] += aug.quantity;
            counts[group - 1] += aug.quantity;
            return filter != 1 && filter != group;
        });
        std::stable_sort(matches.begin(), matches.end(), [&](const auto& left, const auto& right) {
            const auto& a = data.augments[left.augment];
            const auto& b = data.augments[right.augment];
            const auto j = static_cast<std::size_t>(sort - 1);
            if (a.stats[j] != b.stats[j]) return a.stats[j] > b.stats[j];
            return a.name < b.name;
        });
    });
    lua_createtable(L, static_cast<int>(matches.size()), 0);
    lua_Integer n = 0;
    for (const auto& m : matches) {
        lua_createtable(L, 0, 3);
        integer(L, "augment", m.augment + 1);
        integer(L, "distillers", m.distillers);
        numbers(L, "change", m.change);
        lua_rawseti(L, -2, ++n);
    }
    numbers(L, nullptr, counts);
    return 2;
}

// hs.AugmentPlan(revision, goal, bank, removals, pins) starts or polls a background assignment for worn sockets.
int AugmentPlan(lua_State* L) {
    const auto revision = luaL_checkinteger(L, 1);
    const auto goal = luaL_checkinteger(L, 2);
    luaL_checktype(L, 3, LUA_TBOOLEAN);
    const auto removals = luaL_checkinteger(L, 4);
    luaL_checktype(L, 5, LUA_TTABLE);
    auto* v = read_view(L);
    if (!v || revision != v->revision || goal < 1 || goal > 3 || removals < 1 || removals > 3) return 0;
    auto& next = plugin::lua_keep<game::AugmentOptions>(L);
    next.goal = static_cast<int>(goal) - 1;
    next.bank = lua_toboolean(L, 3) != 0;
    next.removals = static_cast<int>(removals) - 1;
    lua_pushnil(L);
    while (lua_next(L, 5)) {
        if (!lua_isinteger(L, -2) || !lua_isinteger(L, -1)) return luaL_error(L, "Expected numeric socket and augment indices");
        const auto s = lua_tointeger(L, -2), id = lua_tointeger(L, -1);
        if (s < 1 || s > v->data->worn_count || id < 0 || std::cmp_greater(id, v->data->augments.size()))
            return luaL_error(L, "Invalid augment pin");
        plugin::cxx_guard(L, [&] { next.pins.emplace(static_cast<int>(s) - 1, static_cast<int>(id) - 1); });
        lua_pop(L, 1);
    }
    plugin::cxx_guard(L, [&] { v->poll(next); });
    if (!v->result) return 0;
    const auto& result = *v->result;
    const auto& plan = result.plan;
    lua_createtable(L, 0, 9);
    flag(L, "valid", plan.valid);
    flag(L, "approximate", plan.approximate);
    integer(L, "distillers", plan.distillers);
    integer(L, "withdrawals", result.withdrawals);
    numbers(L, "before", plan.before);
    numbers(L, "after", plan.after);
    numbers(L, "proposed", plan.proposed, 1);
    numbers(L, "remove", plan.remove, 1);
    lua_createtable(L, static_cast<int>(result.steps.size()), 0);
    lua_Integer n = 0;
    for (const auto& step : result.steps) {
        lua_createtable(L, 0, 3);
        text(L, "label", step.label);
        text(L, "location", step.location);
        integer(L, "icon", step.icon);
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "steps");
    return 1;
}

// hs.InspectAugment(revision, index) opens an item display for this snapshot's augment.
int InspectAugment(lua_State* L) {
    const auto revision = luaL_checkinteger(L, 1), id = luaL_checkinteger(L, 2);
    auto* v = read_view(L);
    auto& h = host(L);
    const bool ok = v && revision == v->revision && id >= 1 &&
                    std::cmp_less_equal(id, v->data->augments.size()) && h.inspect_item;
    if (ok) plugin::cxx_guard(L, [&] {
        net::Item copy = v->data->gem(static_cast<int>(id) - 1);
        if (v->data->augments[static_cast<std::size_t>(id) - 1].stale) copy.slot = net::ItemSlot::invalid();
        h.inspect_item(copy);
    });
    lua_pushboolean(L, ok);
    return 1;
}

// hs.OpenAugments(query) opens the name search without passing player text through the command interpreter.
int OpenAugments(lua_State* L) {
    const std::string_view query = luaL_optstring(L, 1, "");
    bool ok = false;
    plugin::cxx_guard(L, [&] { ok = open_augments(host(L), query); });
    lua_pushboolean(L, ok);
    return 1;
}

} // namespace

void reset_augment_view(UiHost& h) {
    if (auto* v = h.augment_view.get(); v && v->owner) {
        v->owner = nullptr;
        v->invalidate();
    }
}

bool open_augments(UiHost& h, std::string_view search) {
    auto* v = view(h);
    if (!v || !h.show_window) return false;
    v->target = 0;
    v->query = search;
    ++v->request;
    h.show_window("AugmentManagerWnd");
    return true;
}

bool can_find_augments(const UiHost& h, const net::Item& item, int socket) {
    if (!h.in_game || !h.conn || !h.show_window || !item.slot.valid() || item.slot.aug >= 0 ||
        item.item_class != 0 || item.aug_type != 0 ||
        !game::aug_socket_valid(item, socket) || !game::aug_socket_visible(item, socket) ||
        game::augment_in(item, socket)) return false;
    // The item display also opens from trades, merchants and links. Only offer
    // this action where the planner can actually locate the same owned host.
    if (item.slot.type == net::kInvPossessions) {
        if (item.slot.slot < 0 || item.slot.slot > net::kSlotCursor ||
            (!item.slot.top_level() && item.slot.slot <= net::kSlotAmmo)) return false;
    } else if (!h.conn->bank_live() || (item.slot.type != net::kInvBank && item.slot.type != net::kInvSharedBank)) {
        return false;
    }
    const auto* live = h.conn->inventory().at(item.slot);
    return live && live->id == item.id && live->instance_id == item.instance_id &&
           live->parcel_item_id == item.parcel_item_id && game::aug_socket_visible(*live, socket) &&
           game::aug_socket_type(*live, socket) == game::aug_socket_type(item, socket) && !game::augment_in(*live, socket);
}

void find_augments(UiHost& h, const net::Item& item, int socket) {
    auto* v = view(h);
    if (!v || !h.show_window) return;
    for (std::size_t i = 0; i < v->data->sockets.size(); ++i) {
        const auto& s = v->data->sockets[i];
        if (s.index != socket || !s.at.same(item.slot)) continue;
        v->target = static_cast<int>(i) + 1;
        v->query.reset();
        ++v->request;
        h.show_window("AugmentManagerWnd");
        return;
    }
}

void register_augment_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"AugmentRevision", AugmentRevision}, {"AugmentItems", AugmentItems},
                                   {"AugmentMatches", AugmentMatches}, {"AugmentPlan", AugmentPlan},
                                   {"InspectAugment", InspectAugment}, {"OpenAugments", OpenAugments}, {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
