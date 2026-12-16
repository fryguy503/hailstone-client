// The Advanced Inventory (Hailstone's own window, InventoryManagerWnd; ui/<name>/inventorymanager.lua): every item
// the character has, worn, carried and banked, in one list, and the Keep marks (game/kept_items.h).
//   list = hs.AllItems()         -- { { item, place, where, slot, sub, bag, kept }, ... } in place order: worn, carried
//                                   (the general slots, each bag after its slot), bank, shared bank. item: hs.Item's
//                                   table and value (copper), noTrade, temporary, attuned, reqLevel, recLevel,
//                                   equipSlots (bit n: possessions slot n), tradeskill, augment, usable (the
//                                   character may equip or use it: CharacterZoneClient::CanUseItem(item, 1, 0));
//                                   place: "i:<slot>[:<sub>]" (worn and carried), "b:..." (bank), "s:..." (shared
//                                   bank); where: "worn", "carried", "bank", "shared"; bag: the bag's name, for an
//                                   item in one; kept: marked Keep (or a bag holding a kept item); stale: a banked
//                                   row from the bank as last seen (below), which nothing can reach
//                                   item also has serial (the server's exact instance id as text), tribute (its favour),
//                                   noDestroy and stats: { [key] = value }, the
//                                   stats it has (not 0), keyed as hs.ItemStats names them
//   list = hs.ItemStats()        -- { { key, label }, ... }: the stats the window filters and sorts by, in its order
//   count, err, plan = hs.BulkItems(mode, { place, ... } [, dry [, details]])
//                                -- the Advanced Inventory's bulk actions ("sell", "destroy", "tribute", "withdraw");
//                                   destroy also accepts banked items while the bank is open; withdraw takes banked
//                                   items through the cursor into inventory. GameConnection::start_bulk_job:
//                                   count is how many of them the action takes, err why it cannot run (nil: it started,
//                                   or with dry, it could). With dry and details the third result lists the places
//                                   the job would act on, in order. A destroy from code other than a shipped
//                                   pack's own (which asks first itself) asks the client's confirmation (the count, and
//                                   how many are No Trade or attuned) unless Options Destroy (FastItemDestroy) is on:
//                                   then count, nil, true (asked), and the job starts on its Yes if the same items are
//                                   still in the same places
//   text = hs.TakeItemSearch()   -- /finditem's search, once (nil when there is none)
//   inv, keep, sell = hs.ItemsRevision() -- change counters: the inventory's, the Keep marks' and the Sell marks'
//                                   (a window's cache; sell since UI API 1.23)
//   live, age = hs.BankSeen()    -- live: the bank's rows are the bank as the server has it now; else they are the copy
//                                   as last seen at a bank, age seconds ago (nil: never seen)
//   on = hs.ItemKept(id)
//   hs.SetItemKept(id, name, on)    -- marks or unmarks every copy of the item (kept per character)
//   hs.SetItemsKept({{id=..., name=...}, ...}, on) -- one validated batch and one persistence/revision update
// The Sell marks (net/sell_items.h; UI API 1.23), kept by the client per character so both packs share them; an
// item is marked Keep or Sell, not both (marking Keep takes Sell off; a kept item is not marked Sell):
//   on = hs.ItemSellMarked(id)
//   ids = hs.SellMarkedItems()      -- { id, ... } in id order
//   stored = hs.SetItemSellMarked(id, name, on)  -- stored: kept for the character (false before one is in the
//                                                   world: they last this session only)
//   stored = hs.SetItemsSellMarked({{id=..., name=...}, ...}, on) -- one validated batch, one write (name optional)
// The bank's and shared bank's items: EQEmu's Inventory:LazyLoadBank rule (on by default) leaves them out of the
// zone-in inventory and sends them only near a banker, so until then the rows are the bank as last seen
// (game/bank_snapshot.h), marked stale. Acting on banked items needs the bank open (hs.BankSlotClick); the stale copy
// is never in the inventory, so no click, job or rule can reach it.

#include <charconv>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/log.h"
#include "game/bank.h"
#include "game/inventory.h"
#include "net/game_connection.h"
#include "plugin/lua_keep.h"
#include "ui/lua/lua_host.h"

namespace hailstone::app {

namespace {

UiHost& host(lua_State* L) { return *static_cast<UiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

// The stats of hs.ItemStats, in the window's order (STR before Heroic STR, the resists after the attributes).
struct StatDef {
    const char* key;
    const char* label;
    double (*get)(const net::Item&);
};
#define HAILSTONE_STAT(key, label, expr) {key, label, [](const net::Item& i) -> double { return static_cast<double>(expr); }}
constexpr StatDef kStats[] = {
    HAILSTONE_STAT("ac", "AC", i.ac),
    HAILSTONE_STAT("hp", "HP", i.hp),
    HAILSTONE_STAT("mana", "Mana", i.mana),
    HAILSTONE_STAT("endurance", "Endurance", i.endurance),
    HAILSTONE_STAT("str", "STR", i.astr),
    HAILSTONE_STAT("sta", "STA", i.asta),
    HAILSTONE_STAT("agi", "AGI", i.aagi),
    HAILSTONE_STAT("dex", "DEX", i.adex),
    HAILSTONE_STAT("wis", "WIS", i.awis),
    HAILSTONE_STAT("int", "INT", i.aint),
    HAILSTONE_STAT("cha", "CHA", i.acha),
    HAILSTONE_STAT("hstr", "Heroic STR", i.heroic_str),
    HAILSTONE_STAT("hsta", "Heroic STA", i.heroic_sta),
    HAILSTONE_STAT("hagi", "Heroic AGI", i.heroic_agi),
    HAILSTONE_STAT("hdex", "Heroic DEX", i.heroic_dex),
    HAILSTONE_STAT("hwis", "Heroic WIS", i.heroic_wis),
    HAILSTONE_STAT("hint", "Heroic INT", i.heroic_int),
    HAILSTONE_STAT("hcha", "Heroic CHA", i.heroic_cha),
    HAILSTONE_STAT("mr", "Magic resist", i.mr),
    HAILSTONE_STAT("fr", "Fire resist", i.fr),
    HAILSTONE_STAT("cr", "Cold resist", i.cr),
    HAILSTONE_STAT("pr", "Poison resist", i.pr),
    HAILSTONE_STAT("dr", "Disease resist", i.dr),
    HAILSTONE_STAT("corrupt", "Corruption resist", i.sv_corruption),
    HAILSTONE_STAT("hmr", "Heroic magic resist", i.heroic_mr),
    HAILSTONE_STAT("hfr", "Heroic fire resist", i.heroic_fr),
    HAILSTONE_STAT("hcr", "Heroic cold resist", i.heroic_cr),
    HAILSTONE_STAT("hpr", "Heroic poison resist", i.heroic_pr),
    HAILSTONE_STAT("hdr", "Heroic disease resist", i.heroic_dr),
    HAILSTONE_STAT("hcorrupt", "Heroic corruption resist", i.heroic_sv_corrup),
    HAILSTONE_STAT("attack", "Attack", i.attack),
    HAILSTONE_STAT("haste", "Haste", i.haste),
    HAILSTONE_STAT("regen", "HP regen", i.regen),
    HAILSTONE_STAT("manaRegen", "Mana regen", i.mana_regen),
    HAILSTONE_STAT("endRegen", "Endurance regen", i.end_regen),
    HAILSTONE_STAT("damageShield", "Damage shield", i.damage_shield),
    HAILSTONE_STAT("dsMitigation", "Damage shield mitigation", i.ds_mitigation),
    HAILSTONE_STAT("shielding", "Shielding", i.shielding),
    HAILSTONE_STAT("spellShield", "Spell shield", i.spell_shield),
    HAILSTONE_STAT("dotShield", "DoT shielding", i.dot_shield),
    HAILSTONE_STAT("avoidance", "Avoidance", i.avoidance),
    HAILSTONE_STAT("accuracy", "Accuracy", i.accuracy),
    HAILSTONE_STAT("strikethrough", "Strikethrough", i.strike_through),
    HAILSTONE_STAT("stunResist", "Stun resist", i.stun_resist),
    HAILSTONE_STAT("combatEffects", "Combat effects", i.combat_effects),
    HAILSTONE_STAT("healAmount", "Heal amount", i.heal_amt),
    HAILSTONE_STAT("spellDamage", "Spell damage", i.spell_dmg),
    HAILSTONE_STAT("clairvoyance", "Clairvoyance", i.clairvoyance),
    HAILSTONE_STAT("damage", "Damage", i.damage),
    HAILSTONE_STAT("delay", "Delay", i.delay),
    // damage per delay, as players compare weapons (two places; arithmetic, not a game rule)
    HAILSTONE_STAT("ratio", "Ratio", i.damage > 0 && i.delay > 0 ? std::round(100.0 * i.damage / i.delay) / 100.0 : 0.0),
    HAILSTONE_STAT("range", "Range", i.range),
    HAILSTONE_STAT("backstab", "Backstab damage", i.backstab_dmg),
    HAILSTONE_STAT("elemDamage", "Elemental damage", i.elem_dmg_amt),
    HAILSTONE_STAT("baneDamage", "Bane damage", i.bane_dmg_amt),
    HAILSTONE_STAT("bagSlots", "Bag slots", i.is_bag() ? i.bag_slots : 0),
    HAILSTONE_STAT("weightReduction", "Weight reduction", i.is_bag() ? i.weight_reduction : 0),
    HAILSTONE_STAT("tribute", "Tribute", i.favor),
};
#undef HAILSTONE_STAT

void set_int(lua_State* L, const char* k, lua_Integer v) {
    lua_pushinteger(L, v);
    lua_setfield(L, -2, k);
}
void set_bool(lua_State* L, const char* k, bool v) {
    lua_pushboolean(L, v);
    lua_setfield(L, -2, k);
}

// hs.Item's table and what the window filters and sorts by.
void push_full_item(lua_State* L, const net::GameConnection& c, const net::Item& it) {
    push_item(L, &it);
    lua_pushlstring(L, it.serial.data(), it.serial.size());
    lua_setfield(L, -2, "serial"); // preserve the server's instance identifier as text, including leading zeros
    set_int(L, "value", it.value);
    set_bool(L, "noTrade", it.no_trade());
    set_bool(L, "temporary", it.no_rent == 0);
    set_bool(L, "attuned", it.attuned != 0);
    set_int(L, "reqLevel", it.req_level);
    set_int(L, "recLevel", it.rec_level);
    set_int(L, "equipSlots", it.equip_slots);
    set_bool(L, "tradeskill", it.tradeskills != 0);
    set_bool(L, "augment", it.aug_type != 0 && it.item_type == 54); // ItemType 54: augmentation
    set_bool(L, "usable", c.item_usable(it));
    set_int(L, "tribute", it.favor);
    set_bool(L, "noDestroy", it.no_destroy());
    lua_createtable(L, 0, 4);
    for (const StatDef& d : kStats) {
        double v = d.get(it);
        if (v == 0) continue;
        if (v == std::floor(v)) lua_pushinteger(L, static_cast<lua_Integer>(v));
        else lua_pushnumber(L, v);
        lua_setfield(L, -2, d.key);
    }
    lua_setfield(L, -2, "stats");
}

void push_place(lua_State* L, const net::ItemSlot& at) {
    const char kind = at.type == net::kInvBank ? 'b' : at.type == net::kInvSharedBank ? 's' : 'i';
    char place[32]; // (no heap: "i:<slot>[:<sub>]")
    if (at.sub >= 0) std::snprintf(place, sizeof place, "%c:%d:%d", kind, at.slot, at.sub);
    else std::snprintf(place, sizeof place, "%c:%d", kind, at.slot);
    lua_pushstring(L, place);
}

// hs.AllItems() returns worn, carried and bank rows with item, place, where, slot, sub, optional bag and kept.
// Bank rows from the last snapshot have stale=true. The array is empty outside a game.
int AllItems(lua_State* L) {
    auto& h = host(L);
    lua_newtable(L);
    if (!h.conn || !h.in_game) return 1;
    const net::GameConnection& c = *h.conn;
    // The bank's slots: the inventory's while it holds the bank as the server has it now, else the copy as last seen
    // (game/bank_snapshot.h), whose rows are marked stale.
    // (in a box the state owns, filled inside cxx_guard: hundreds of pushes follow, and one that raises would skip a
    // destructor in this frame; plugin/lua_keep.h)
    auto& seen = plugin::lua_keep<std::optional<game::Inventory>>(L);
    lua_insert(L, -2); // (the box under the list, which stays on top for the rows)
    if (!c.bank_live()) plugin::cxx_guard(L, [&] {
        seen.emplace();
        seen->load(c.bank_seen().items);
    });
    lua_Integer n = 0;
    auto row = [&](const net::Item& it, const net::ItemSlot& at, const char* where, const net::Item* bag, bool stale) {
        lua_createtable(L, 0, 7);
        push_full_item(L, c, it);
        lua_setfield(L, -2, "item");
        push_place(L, at);
        lua_setfield(L, -2, "place");
        lua_pushstring(L, where);
        lua_setfield(L, -2, "where");
        set_int(L, "slot", at.slot);
        set_int(L, "sub", at.sub);
        if (bag) {
            lua_pushstring(L, bag->name.c_str());
            lua_setfield(L, -2, "bag");
        }
        set_bool(L, "kept", c.item_kept(it));
        if (stale) set_bool(L, "stale", true);
        lua_rawseti(L, -2, ++n);
    };
    auto scan = [&](std::int16_t type, int first, int last, const char* where, bool bags) {
        const bool banked = type == net::kInvBank || type == net::kInvSharedBank;
        const bool stale = banked && seen.has_value();
        const game::Inventory& inv = stale ? *seen : c.inventory();
        for (int s = first; s <= last; ++s) {
            const net::ItemSlot top{type, static_cast<std::int16_t>(s), -1, -1, 0, 0};
            const net::Item* it = inv.at(top);
            if (!it) continue;
            row(*it, top, where, nullptr, stale);
            if (!bags || !it->is_bag()) continue;
            for (int i = 0; i < it->bag_slots; ++i) {
                net::ItemSlot in = top;
                in.sub = static_cast<std::int16_t>(i);
                if (const net::Item* ci = inv.at(in)) row(*ci, in, where, it, stale);
            }
        }
    };
    scan(net::kInvPossessions, net::kSlotCharm, net::kSlotAmmo, "worn", false);
    scan(net::kInvPossessions, net::kSlotGeneral1, net::kSlotGeneral10, "carried", true);
    scan(net::kInvBank, 0, (c.bank() ? c.bank()->slots : 24) - 1, "bank", true);
    scan(net::kInvSharedBank, 0, game::kSharedBankSlots - 1, "shared", true);
    seen.reset(); // (what it holds goes now; the box itself to the collector)
    return 1;
}

// hs.ItemsRevision() returns three revisions for inventory (including the bank view), Keep marks and Sell marks.
int ItemsRevision(lua_State* L) {
    auto& h = host(L);
    // (the bank's view counts too: the copy as last seen is listed in the bank's place until the bank is known)
    lua_pushinteger(L, h.conn ? static_cast<lua_Integer>(h.conn->inventory().revision() + h.conn->bank_view_revision()) : 0);
    lua_pushinteger(L, h.conn ? static_cast<lua_Integer>(h.conn->kept_items_revision()) : 0);
    lua_pushinteger(L, h.conn ? static_cast<lua_Integer>(h.conn->sell_items_revision()) : 0);
    return 3;
}

// live, age = hs.BankSeen(): live, the bank's rows are the bank as the server has it now; else they are the copy as
// last seen at a bank, age seconds ago (nil: never seen, so no bank rows)
int BankSeen(lua_State* L) {
    auto& h = host(L);
    const bool live = h.conn && h.in_game && h.conn->bank_live();
    lua_pushboolean(L, live);
    if (live || !h.conn || h.conn->bank_seen().seen == 0) {
        lua_pushnil(L);
    } else {
        const auto age = static_cast<std::int64_t>(std::time(nullptr)) - h.conn->bank_seen().seen;
        lua_pushinteger(L, static_cast<lua_Integer>(age < 0 ? 0 : age));
    }
    return 2;
}

// hs.ItemStats() returns an array of {key, label} pairs in display order.
int ItemStats(lua_State* L) {
    lua_createtable(L, static_cast<int>(std::size(kStats)), 0);
    lua_Integer n = 0;
    for (const StatDef& d : kStats) {
        lua_createtable(L, 2, 0);
        lua_pushstring(L, d.key);
        lua_rawseti(L, -2, 1);
        lua_pushstring(L, d.label);
        lua_rawseti(L, -2, 2);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// The AllItems place keys, including banked selections while the bank is open.
std::optional<net::ItemSlot> carried_place(std::string_view text) {
    if (text.size() < 3 || text[1] != ':') return std::nullopt;
    std::int16_t type = 0;
    if (text[0] == 'i') type = net::kInvPossessions;
    else if (text[0] == 'b') type = net::kInvBank;
    else if (text[0] == 's') type = net::kInvSharedBank;
    else return std::nullopt;
    text.remove_prefix(2);
    int slot = 0, sub = -1;
    auto r = std::from_chars(text.data(), text.data() + text.size(), slot);
    if (r.ec != std::errc{}) return std::nullopt;
    if (r.ptr != text.data() + text.size()) {
        if (*r.ptr != ':') return std::nullopt;
        auto r2 = std::from_chars(r.ptr + 1, text.data() + text.size(), sub);
        if (r2.ec != std::errc{} || r2.ptr != text.data() + text.size() || sub < 0) return std::nullopt;
    }
    if (slot < 0 || slot > 0x7fff || sub > 0x7fff) return std::nullopt;
    return net::ItemSlot{type, static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub), -1};
}

bool can_place_cursor(const net::GameConnection& c, const net::ItemSlot& at) {
    if (c.state() != net::ConnectionState::InZone || c.player_status().dead || c.quantity_request() ||
        (c.merchant() && c.merchant()->open)) return false;

    const auto& inventory = c.inventory();
    const net::Item* held = inventory.cursor();
    if (!held || inventory.at(at)) return false;

    if (at.type == net::kInvPossessions) {
        if (at.slot < net::kSlotGeneral1 || at.slot > net::kSlotGeneral10 || !c.slot_available(at.slot)) return false;
    } else if (!c.bank()) {
        return false;
    } else if (at.type == net::kInvBank) {
        if (at.slot >= c.bank()->slots || game::bank_refusal(*held)) return false;
    } else if (at.slot >= game::kSharedBankSlots || game::shared_bank_refusal(*held, inventory)) {
        return false;
    }

    if (at.sub < 0) return true;
    const net::Item* bag = inventory.at(at.parent());
    return bag && at.sub < bag->bag_slots && game::bag_fit(*bag, *held) == 1;
}

// ok = hs.CanPlace(place)   -- whether the cursor item fits an empty carried, bank or shared bank slot now.
// Uses the same place keys as hs.AllItems (e.g. "i:26:0", "b:3", "s:0:5"). Bank slots require an open bank.
// This preview changes no items. The game's slot action validates the move again.
int CanPlace(lua_State* L) {
    std::size_t size = 0;
    const char* text = luaL_checklstring(L, 1, &size);
    const auto at = carried_place(std::string_view(text, size));
    const auto& h = host(L);
    lua_pushboolean(L, at && h.conn && h.in_game && can_place_cursor(*h.conn, *at));
    return 1;
}

// What a bulk destroy would take, item by item, to tell on the confirmation's Yes that nothing moved meanwhile.
struct PlannedItem {
    net::ItemSlot at;
    std::uint32_t id = 0;
    std::string serial;
    std::uint32_t count = 0;
    bool operator==(const PlannedItem& o) const {
        return at.same(o.at) && id == o.id && serial == o.serial && count == o.count;
    }
};

std::vector<PlannedItem> planned_items(const net::GameConnection& c, const std::vector<net::ItemSlot>& plan) {
    std::vector<PlannedItem> out;
    for (const net::ItemSlot& at : plan)
        if (const net::Item* it = c.inventory().at(at)) out.push_back({at, it->id, it->serial, it->stack_count});
    return out;
}

// A bulk destroy asked by code other than a shipped pack's own (which asks in its own look first: the modern pack's
// inventorymanager.lua): the client's own question in its own window (ask_client_confirm), with the count and how many are No Trade or attuned; its Yes
// starts the job only if the same items are still where they were. Hailstone's own (the Advanced Inventory is not the
// original's); Options Destroy (FastItemDestroy) skips it, as it does the single item's.
std::string ask_bulk_destroy(UiHost& h, net::GameConnection& c, const std::vector<net::ItemSlot>& slots) {
    if (auto why = c.bulk_items_blocked(net::GameConnection::ItemJobMode::Destroy); !why.empty()) return why;
    const std::vector<net::ItemSlot> plan = c.bulk_items_plan(net::GameConnection::ItemJobMode::Destroy, slots);
    if (plan.empty()) return c.start_bulk_job(net::GameConnection::ItemJobMode::Destroy, slots); // (its own answer)
    if (confirm_open(h)) return "Answer the open question first.";
    std::size_t bound = 0;
    for (const net::ItemSlot& at : plan)
        if (const net::Item* it = c.inventory().at(at); it && (it->no_trade() || it->attuned)) ++bound;
    UiHost::Confirm q;
    q.text = "Destroy " + std::to_string(plan.size()) + (plan.size() == 1 ? " item" : " items") + "?";
    if (bound)
        q.text += " " + std::to_string(bound) + (bound == 1 ? " of them is" : " of them are") +
                  " No Trade or attuned and cannot be had back.";
    q.text += " This cannot be undone.";
    q.done = [&h, slots, before = planned_items(c, plan)](bool yes) {
        if (!yes || !h.conn || !h.in_game) return;
        net::GameConnection& now = *h.conn;
        const auto plan_now = now.bulk_items_plan(net::GameConnection::ItemJobMode::Destroy, slots);
        if (planned_items(now, plan_now) != before) {
            log::debug("bulk destroy: the items changed before the confirmation's Yes; nothing destroyed");
            return;
        }
        if (auto why = now.start_bulk_job(net::GameConnection::ItemJobMode::Destroy, slots); !why.empty())
            log::debug("bulk destroy: {}", why);
    };
    ask_client_confirm(h, std::move(q)); // the client's own window: no script can answer it
    return {};
}

// hs.BulkItems(mode, places [, dryRun [, details]]) takes hs.AllItems place keys for sell, destroy, tribute or
// withdraw. Returns a count, an error or nil, and true when awaiting confirmation. A dry run starts no job.
// With dryRun and details both true, the third result lists eligible places in job order (UI API 1.28).
int BulkItems(lua_State* L) {
    auto& h = host(L);
    using M = net::GameConnection::ItemJobMode;
    std::string_view mode_arg = luaL_checkstring(L, 1);
    std::optional<M> mode = mode_arg == "sell"      ? std::optional<M>(M::Sell)
                            : mode_arg == "destroy" ? std::optional<M>(M::Destroy)
                            : mode_arg == "tribute" ? std::optional<M>(M::Tribute)
                            : mode_arg == "withdraw" ? std::optional<M>(M::Withdraw)
                                                    : std::nullopt;
    if (!mode) return luaL_argerror(L, 1, "\"sell\", \"destroy\", \"tribute\" or \"withdraw\"");
    ui::lua::unview(L, 2);
    const bool dry = lua_toboolean(L, 3) != 0;
    const bool details = dry && lua_toboolean(L, 4) != 0;
    // The places and the answer in a box the state owns across the pushes (plugin/lua_keep.h).
    struct Job {
        std::vector<net::ItemSlot> slots, plan;
        std::string err;
    };
    Job& job = plugin::lua_keep<Job>(L);
    auto& slots = job.slots;
    if (lua_istable(L, 2))
        for (lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, 2, i);
            bool more = lua_type(L, -1) == LUA_TSTRING;
            if (more)
                if (auto at = carried_place(lua_tostring(L, -1))) plugin::cxx_guard(L, [&] { slots.push_back(*at); });
            lua_pop(L, 1);
            if (!more) break;
        }
    if (!h.conn || !h.in_game) {
        lua_pushinteger(L, 0);
        lua_pushstring(L, "Not in game.");
        if (details) {
            lua_newtable(L);
            return 3;
        }
        return 2;
    }
    net::GameConnection& c = *h.conn;
    // A destroy is permanent: the shipped packs' own code has asked first; anyone else's goes through the client's
    // question (ask_bulk_destroy), unless Options Destroy (FastItemDestroy) is on.
    const bool ask = *mode == M::Destroy && !dry && !(h.trusted_ui && ui::lua::pack_code(L)) &&
                     !c.client_option(game::ClientOption::FastItemDestroy);
    plugin::cxx_guard(L, [&] {
        job.plan = c.bulk_items_plan(*mode, slots);
        job.err = dry ? c.bulk_items_blocked(*mode) : ask ? ask_bulk_destroy(h, c, slots) : c.start_bulk_job(*mode, slots);
    });
    lua_pushinteger(L, static_cast<lua_Integer>(job.plan.size()));
    if (details) {
        if (job.err.empty()) lua_pushnil(L);
        else lua_pushstring(L, job.err.c_str());
        lua_createtable(L, static_cast<int>(job.plan.size()), 0);
        lua_Integer n = 0;
        for (const auto& at : job.plan) {
            push_place(L, at);
            lua_rawseti(L, -2, ++n);
        }
        return 3;
    }
    if (job.err.empty()) {
        if (!ask) return 1;
        lua_pushnil(L);
        lua_pushboolean(L, 1); // asked: the job starts on the client's Yes
        return 3;
    }
    lua_pushstring(L, job.err.c_str());
    return 2;
}

// hs.TakeItemSearch() consumes and returns the pending search text, or returns nothing if there is none.
int TakeItemSearch(lua_State* L) {
    auto& h = host(L);
    if (!h.item_search) return 0;
    lua_pushstring(L, h.item_search->c_str());
    h.item_search.reset();
    return 1;
}

// hs.ItemKept(id) returns whether the item id is marked Keep.
int ItemKept(lua_State* L) {
    auto& h = host(L);
    auto id = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, h.conn && h.conn->kept_items().kept(id));
    return 1;
}

// hs.SetItemKept(id, name, on) sets or clears Keep. Setting Keep removes Sell. Returns nothing.
int SetItemKept(lua_State* L) {
    auto& h = host(L);
    auto id = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    const char* name = luaL_optstring(L, 2, "");
    if (h.conn) h.conn->set_item_kept(id, name, lua_toboolean(L, 3) != 0);
    return 0;
}

// The list argument of hs.SetItemsKept and hs.SetItemsSellMarked ({{id=..., name=...}, ...} at `arg`), validated
// whole before anything is marked: a Lua argument error must not strand partial marks.
std::vector<std::pair<std::uint32_t, std::string>>& read_item_list(lua_State* L, int arg) {
    ui::lua::unview(L, arg);
    luaL_checktype(L, arg, LUA_TTABLE);
    const std::size_t count = lua_rawlen(L, arg);
    if (count > 4096) luaL_argerror(L, arg, "too many items");
    for (std::size_t i = 1; i <= count; ++i) {
        lua_rawgeti(L, arg, static_cast<lua_Integer>(i));
        ui::lua::unview(L, -1);
        luaL_checktype(L, -1, LUA_TTABLE);
        lua_pushliteral(L, "id");
        lua_rawget(L, -2);
        const lua_Integer id = luaL_checkinteger(L, -1);
        lua_pop(L, 1);
        if (id < 1 || static_cast<std::uint64_t>(id) > 0xffffffffu)
            luaL_argerror(L, arg, "an item id is out of range");
        lua_pushliteral(L, "name");
        lua_rawget(L, -2);
        luaL_optstring(L, -1, "");
        lua_pop(L, 2);
    }
    // In a box the state owns (plugin/lua_keep.h): reading a name that is a number converts it on the stack, which
    // allocates and so may raise.
    auto& items = plugin::lua_keep<std::vector<std::pair<std::uint32_t, std::string>>>(L);
    plugin::cxx_guard(L, [&] { items.reserve(count); });
    for (std::size_t i = 1; i <= count; ++i) {
        lua_rawgeti(L, arg, static_cast<lua_Integer>(i));
        ui::lua::unview(L, -1);
        lua_pushliteral(L, "id");
        lua_rawget(L, -2);
        const auto id = static_cast<std::uint32_t>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_pushliteral(L, "name");
        lua_rawget(L, -2);
        const char* name = lua_tostring(L, -1);
        plugin::cxx_guard(L, [&] { items.emplace_back(id, name ? name : ""); });
        lua_pop(L, 2);
    }
    return items;
}

// hs.SetItemsKept(items, on) sets or clears Keep for up to 4096 records with id and optional name. Returns nothing.
int SetItemsKept(lua_State* L) {
    auto& h = host(L);
    auto& items = read_item_list(L, 1);
    const bool keep = lua_toboolean(L, 2) != 0;
    if (h.conn) plugin::cxx_guard(L, [&] { h.conn->set_items_kept(items, keep); });
    return 0;
}

// on = hs.ItemSellMarked(id): the item is marked Sell
int ItemSellMarked(lua_State* L) {
    auto& h = host(L);
    auto id = static_cast<std::uint32_t>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, h.conn && h.conn->sell_items().marked(id));
    return 1;
}

// ids = hs.SellMarkedItems(): every item id marked Sell, in id order
int SellMarkedItems(lua_State* L) {
    auto& h = host(L);
    const auto* items = h.conn ? &h.conn->sell_items().items() : nullptr;
    lua_createtable(L, items ? static_cast<int>(items->size()) : 0, 0);
    if (!items) return 1;
    lua_Integer n = 0;
    for (const auto& entry : *items) {
        lua_pushinteger(L, static_cast<lua_Integer>(entry.first));
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

// stored = hs.SetItemSellMarked(id, name, on): marks or unmarks every copy (a kept item is not marked); stored: kept
// for the character, false before one is in the world
int SetItemSellMarked(lua_State* L) {
    auto& h = host(L);
    const lua_Integer id = luaL_checkinteger(L, 1);
    const char* name = luaL_optstring(L, 2, "");
    const bool on = lua_toboolean(L, 3) != 0;
    if (id < 1 || static_cast<std::uint64_t>(id) > 0xffffffffu) return luaL_argerror(L, 1, "item id out of range");
    bool stored = false;
    if (h.conn)
        plugin::cxx_guard(L, [&] {
            stored = h.conn->set_items_sell_marked({{static_cast<std::uint32_t>(id), std::string(name)}}, on);
        });
    lua_pushboolean(L, stored);
    return 1;
}

// stored = hs.SetItemsSellMarked({{id=..., name=...}, ...}, on): hs.SetItemSellMarked for up to 4096 items, one write
int SetItemsSellMarked(lua_State* L) {
    auto& h = host(L);
    auto& items = read_item_list(L, 1);
    const bool on = lua_toboolean(L, 2) != 0;
    bool stored = false;
    if (h.conn) plugin::cxx_guard(L, [&] { stored = h.conn->set_items_sell_marked(items, on); });
    lua_pushboolean(L, stored);
    return 1;
}

class InventoryManagerWindow : public StockWindow {
public:
    InventoryManagerWindow() : StockWindow("InventoryManagerWnd", false) {}
};

} // namespace

void add_inventory_manager_window(std::vector<std::unique_ptr<StockWindow>>& out) {
    out.push_back(std::make_unique<InventoryManagerWindow>());
}

void register_inventory_manager_api(lua_State* L, UiHost& h) {
    static const luaL_Reg fns[] = {{"AllItems", AllItems}, {"BankSeen", BankSeen},
                                   {"CanPlace", CanPlace},
                                   {"ItemsRevision", ItemsRevision},
                                   {"ItemKept", ItemKept},
                                   {"SetItemKept", SetItemKept},
                                   {"SetItemsKept", SetItemsKept},
                                   {"ItemSellMarked", ItemSellMarked},
                                   {"SellMarkedItems", SellMarkedItems},
                                   {"SetItemSellMarked", SetItemSellMarked},
                                   {"SetItemsSellMarked", SetItemsSellMarked},
                                   {"ItemStats", ItemStats},
                                   {"BulkItems", BulkItems},
                                   {"TakeItemSearch", TakeItemSearch},
                                   {nullptr, nullptr}};
    lua_pushlightuserdata(L, &h);
    luaL_setfuncs(L, fns, 1);
}

} // namespace hailstone::app
