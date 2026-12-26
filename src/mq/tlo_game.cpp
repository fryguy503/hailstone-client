// SPDX-License-Identifier: GPL-2.0-only
// The game's MacroQuest TLOs and data types (mq/tlo.h), from GameConnection's state.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <random>

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include "core/build_info.h"
#include "game/bank.h"
#include "game/combat.h"
#include "game/counter_spas.h"
#include "game/coords.h"
#include "game/doors.h"
#include "game/eq_names.h"
#include "game/group.h"
#include "game/inventory.h"
#include "game/hot_button_menu.h"
#include "game/hotbuttons.h"
#include "game/item_links.h"
#include "game/mechanics/abilities.h"
#include "game/mechanics/character.h"
#include "game/mechanics/tables.h"
#include "game/mercenary.h"
#include "game/server_ext.h"
#include "game/spa_ids.h"
#include "game/spell_effect_text.h"
#include "game/spells.h"
#include "game/world_state.h"
#include "game/zone_names.h"
#include "game/xtarget.h"
#include "mq/buff_search.h"
#include "mq/calc.h"
#include "mq/spawn_search.h"
#include "mq/tlo.h"
#include "nav/nav_control.h"
#include "net/game_connection.h"

namespace hailstone::mq {

namespace {

using V = Value;
using net::GameConnection;

struct Types {
    const Type *spawn, *character, *cls, *race, *heading, *spell, *buff, *timestamp, *item, *zone, *group, *member,
        *everquest, *macroquest, *hailstone, *window, *plugin, *time, *gametime, *navigation, *stick, *debuff, *moveto, *moveutils,
        *bandolier, *bandolier_item, *advpath, *target, *xtarget, *altability, *aug, *ticks, *body, *raid, *raidmember, *corpse, *pet, *invslot, *merchant, *door, *grounditem, *mercenary, *aura, *lua, *luainfo, *skill, *cursor_attachment, *itemspell, *deity;
};

Types g; // set once by register_game_tlos (the types live in the registry that registered them)

// Which of the 16 compass points (N, NNE, ...) a heading in degrees is nearest; N for NaN or an infinity.
int heading_point(double deg) {
    if (!std::isfinite(deg)) return 0;
    const double t = std::fmod(std::fmod(deg + 11.25, 360.0) + 360.0, 360.0); // [0, 360)
    return static_cast<int>(t / 22.5) % 16;
}

const game::Spawn* spawn_of(const Context& c, std::int64_t id) {
    // (an id past 32 bits is none, not the id it wraps to)
    if (!c.conn || id <= 0 || id > std::numeric_limits<std::uint32_t>::max()) return nullptr;
    const auto& spawns = c.conn->world().spawns;
    auto it = spawns.find(static_cast<std::uint32_t>(id));
    return it == spawns.end() ? nullptr : &it->second;
}

const game::Spawn* self_spawn(const Context& c, const Value& v) { return spawn_of(c, v.i); }

V spawn_value(const game::Spawn* s) { return s ? V::object(g.spawn, s->id) : V::nil(); }

bool is_me(const Context& c, const game::Spawn& s) { return c.conn && s.id == c.conn->world().player_id; }

const game::Spawn* me(const Context& c) { return c.conn ? c.conn->world().player() : nullptr; }

// MQ's headings: degrees clockwise from north. EQ's are 0..512 counter-clockwise from north (game/coords.h).
double eq_heading_to_degrees(double h) {
    double d = 360.0 - h * 360.0 / 512.0;
    d = std::fmod(d, 360.0);
    return d < 0 ? d + 360.0 : d;
}

V heading_value(double degrees) { return V::object(g.heading, 0, degrees); }

// The heading from a to b (world coordinates; world +x is the server's +y, north).
double heading_between(const glm::vec3& a, const glm::vec3& b) {
    glm::vec3 sa = game::world_to_server(a), sb = game::world_to_server(b);
    // Server: +y north, +x west (EQ's mirrored x). Clockwise from north: east is -x.
    double dx = -(sb.x - sa.x), dy = sb.y - sa.y;
    double deg = std::atan2(dx, dy) * 180.0 / 3.14159265358979323846;
    return deg < 0 ? deg + 360.0 : deg;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

// ---------------------------------------------------------------- spells and buffs

const game::SpellData* spell_data(const Context& c, std::int64_t id) {
    if (!c.conn || id < 0 || id > std::numeric_limits<std::uint32_t>::max() || id == game::kNoSpell) return nullptr;
    return c.conn->spell_table().get(static_cast<std::uint32_t>(id));
}

V spell_value(const Context& c, std::uint32_t id) {
    return spell_data(c, id) ? V::object(g.spell, id) : V::nil();
}

V spell_by_index(const Context& c, std::string_view index) {
    if (!c.conn) return V::nil();
    std::int64_t id = 0;
    if (parse_int(index, id)) return spell_data(c, id) ? V::object(g.spell, id) : V::nil(); // (no 32-bit wrap)
    const game::SpellData* s = c.conn->spell_table().find_by_name(index);
    return s ? V::object(g.spell, s->id) : V::nil();
}

// The buff slots (long buffs or songs: the spell's short buff box flag) that hold a spell, in slot order.
std::vector<int> buff_slots(const Context& c, bool songs) {
    std::vector<int> out;
    if (!c.conn) return out;
    const auto& buffs = c.conn->spell_state().buffs;
    for (int i = 0; i < game::kBuffSlots; ++i) {
        if (buffs[static_cast<std::size_t>(i)].empty()) continue;
        const game::SpellData* s = spell_data(c, buffs[static_cast<std::size_t>(i)].spell);
        bool song = s && s->duration_window;
        if (song == songs) out.push_back(i);
    }
    return out;
}

V buff_by_index(const Context& c, std::string_view index, bool songs) {
    auto slots = buff_slots(c, songs);
    std::int64_t n = 0;
    if (parse_int(index, n)) {
        if (n < 1 || n > static_cast<std::int64_t>(slots.size())) return V::nil();
        return V::object(g.buff, slots[static_cast<std::size_t>(n - 1)]);
    }
    for (int slot : slots) {
        const game::SpellData* s = spell_data(c, c.conn->spell_state().buffs[static_cast<std::size_t>(slot)].spell);
        if (s && (iequals(s->name, index) || (!index.empty() && index.front() != '=' && icontains(s->name, index))))
            return V::object(g.buff, slot);
    }
    return V::nil();
}

// A buff value is one of the player's buff slots, or (a second number, the spawn's id) an entry of the buffs
// OP_TargetBuffs last gave for that spawn (Target.Buff), or (the second number kPetBuffs) the pet window's slot
// (OP_PetBuffWindow). Once target buffs are another spawn's, it reads as nothing.
constexpr double kPetBuffs = -1;
const game::BuffSlot* buff_of(const Context& c, const Value& v) {
    if (!c.conn || v.i < 0) return nullptr;
    const auto& st = c.conn->spell_state();
    if (v.f == kPetBuffs) {
        for (const auto& [slot, b] : c.conn->pet_buffs())
            if (static_cast<std::int64_t>(slot) == v.i) return b.empty() ? nullptr : &b;
        return nullptr;
    }
    if (v.f != 0) {
        if (st.target_buffs_entity != static_cast<std::uint32_t>(v.f) ||
            v.i >= static_cast<std::int64_t>(st.target_buffs.size()))
            return nullptr;
        const auto& b = st.target_buffs[static_cast<std::size_t>(v.i)].second;
        return b.empty() ? nullptr : &b;
    }
    if (v.i >= game::kBuffSlots) return nullptr;
    const auto& b = st.buffs[static_cast<std::size_t>(v.i)];
    return b.empty() ? nullptr : &b;
}

// A spawn's buffs as buff values, in slot order: the player's own, or what OP_TargetBuffs last gave for this spawn
// (none for any other: the client is told only its target's, and only when the server sends them).
struct SpawnBuff {
    V value;
    const game::BuffSlot* buff;
};
// The player's pet: the one the pet window shows, else the first the player owns (MQ's Me.Pet and Pet).
const game::Spawn* my_pet(const Context& c) {
    if (!c.conn) return nullptr;
    if (c.conn->pets().focused) return spawn_of(c, c.conn->pets().focused);
    for (const auto& [id, o] : c.conn->world().spawns)
        if (o.pet_owner_id == c.conn->world().player_id && !o.is_corpse) return &o;
    return nullptr;
}

// The pet as MQ's pet type (a spawn whose Buff reads the pet window), NULL without one.
V pet_value(const game::Spawn* pet) { return pet ? V::object(g.pet, pet->id) : V::nil(); }

std::vector<SpawnBuff> spawn_buffs(const Context& c, const game::Spawn& s) {
    std::vector<SpawnBuff> out;
    if (!c.conn) return out;
    const auto& st = c.conn->spell_state();
    if (is_me(c, s)) {
        for (int i = 0; i < game::kBuffSlots; ++i)
            if (!st.buffs[static_cast<std::size_t>(i)].empty())
                out.push_back({V::object(g.buff, i), &st.buffs[static_cast<std::size_t>(i)]});
    } else if (s.id != 0 && st.target_buffs_entity == s.id) {
        for (std::size_t i = 0; i < st.target_buffs.size(); ++i)
            if (!st.target_buffs[i].second.empty())
                out.push_back({V::object(g.buff, static_cast<std::int64_t>(i), s.id), &st.target_buffs[i].second});
    } else if (const game::Spawn* pet = my_pet(c); pet && pet->id == s.id) {
        // the player's own pet, not targeted: the pet window's buffs (OP_PetBuffWindow), in slot order
        std::vector<std::pair<std::uint32_t, const game::BuffSlot*>> list;
        for (const auto& [slot, b] : c.conn->pet_buffs())
            if (!b.empty()) list.emplace_back(slot, &b);
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b2) { return a.first < b2.first; });
        for (const auto& [slot, b] : list) out.push_back({V::object(g.buff, slot, kPetBuffs), b});
    }
    return out;
}

// The first of a spawn's buffs with this spell effect (SPA, EQEmu's spdat.h) whose base value passes `pass`.
template <typename Pass> V buff_with_effect(const Context& c, const game::Spawn& s, std::int32_t spa, Pass pass) {
    for (const auto& b : spawn_buffs(c, s)) {
        const game::SpellData* d = spell_data(c, b.buff->spell);
        if (!d) continue;
        for (std::size_t e = 0; e < d->effect.size(); ++e)
            if (d->effect[e] == spa && pass(d->base[e])) return b.value;
    }
    return V::nil();
}

// Debuff[...]: the disease, poison, curse and corruption counters on the player (Debuff) or the player's pet
// (Debuff[pet]), summed over every detrimental buff (spell type 0). Each counter effect with a positive base (a cure's own is negative) adds
// the counters left once the client knows them (the effect's slot data, as the buff window's counter overlay), else
// the counters the spell starts with (a zone-in list or the profile fills no slot data). The pet's buffs
// (OP_PetBuffWindow) carry no slot data, so they always count the starting counters.
struct DebuffCounters {
    std::int64_t poison = 0, disease = 0, curse = 0, corruption = 0;
    std::int64_t total() const { return poison + disease + curse + corruption; }
};
DebuffCounters debuff_counters(const Context& c, bool pet) {
    DebuffCounters out;
    if (!c.conn) return out;
    auto add_buff = [&](const game::BuffSlot& b) {
        if (b.empty()) return;
        const game::SpellData* d = spell_data(c, b.spell);
        if (!d || d->beneficial()) return; // a beneficial spell's counter effect (some buffs carry one) is no debuff
        for (std::size_t e = 0; e < d->effect.size(); ++e) {
            if (!game::is_counter_spa(d->effect[e]) || d->base[e] <= 0) continue;
            const std::int64_t n = b.counters_known && e < b.slot_data.size() ? b.slot_data[e] : d->base[e];
            switch (d->effect[e]) {
            case game::kSpaPoisonCounter: out.poison += n; break;
            case game::kSpaDiseaseCounter: out.disease += n; break;
            case game::kSpaCurseCounter: out.curse += n; break;
            default: out.corruption += n; break;
            }
        }
    };
    if (pet)
        for (const auto& [slot, b] : c.conn->pet_buffs()) add_buff(b);
    else
        for (const auto& b : c.conn->spell_state().buffs) add_buff(b);
    return out;
}

// Whether any of the player's (or the pet's) buffs has this spell effect: Debuff.Silenced (SPA 96).
bool debuff_has_effect(const Context& c, bool pet, std::int32_t spa) {
    if (!c.conn) return false;
    auto has = [&](const game::BuffSlot& b) {
        if (b.empty()) return false;
        const game::SpellData* d = spell_data(c, b.spell);
        return d && std::find(d->effect.begin(), d->effect.end(), spa) != d->effect.end();
    };
    if (pet) {
        const auto& list = c.conn->pet_buffs();
        return std::any_of(list.begin(), list.end(), [&](const auto& sb) { return has(sb.second); });
    }
    const auto& list = c.conn->spell_state().buffs;
    return std::any_of(list.begin(), list.end(), has);
}

// Buff ticks are 6 s; the countdown the client keeps (BuffSlot::tics) is as the server last sent it. A held countdown
// (game::buff_countdown_held) stays at it: the zone's buff suspension holds anyone's suspendable buffs, the player's
// buff-timer hold only the player's own.
std::int64_t buff_ms_left(const Context& c, const game::BuffSlot& b) {
    if (b.tics < 0) return -1; // permanent
    if (!c.conn) return static_cast<std::int64_t>(game::buff_ms_left(b.tics, b.received_ms, GameConnection::now_ms()));
    const auto& st = c.conn->spell_state();
    const std::less<const game::BuffSlot*> before;
    const bool own = !before(&b, st.buffs.data()) && before(&b, st.buffs.data() + st.buffs.size());
    return static_cast<std::int64_t>(game::buff_ms_left(b, spell_data(c, b.spell), own && st.buff_timers_on_hold,
                                                        st.zone_suspends_buffs, GameConnection::now_ms()));
}

// ---------------------------------------------------------------- items

// An item's place packed into a value: (aug + 1) << 48 | type << 32 | slot << 16 | (sub + 1). The augment is a
// common item's content (an AugSlot); the inventory itself is looked up without it.
std::int64_t pack_slot(const net::ItemSlot& s) {
    return (static_cast<std::int64_t>(static_cast<std::uint8_t>(s.aug + 1)) << 48) |
           (static_cast<std::int64_t>(static_cast<std::uint16_t>(s.type)) << 32) |
           (static_cast<std::int64_t>(static_cast<std::uint16_t>(s.slot)) << 16) | static_cast<std::uint16_t>(s.sub + 1);
}
net::ItemSlot unpack_slot(std::int64_t v) {
    net::ItemSlot s;
    s.type = static_cast<std::int16_t>(static_cast<std::uint16_t>(v >> 32));
    s.slot = static_cast<std::int16_t>(static_cast<std::uint16_t>(v >> 16));
    s.sub = static_cast<std::int16_t>(static_cast<std::int32_t>(v & 0xffff) - 1);
    s.aug = static_cast<std::int16_t>(static_cast<std::int32_t>((v >> 48) & 0xff) - 1);
    return s;
}

const net::Item* item_of(const Context& c, const Value& v) {
    if (!c.conn) return nullptr;
    net::ItemSlot s = unpack_slot(v.i);
    if (s.type == net::kInvMerchant) { // the open merchant's stock (Merchant.Item): not in the inventory
        const auto& m = c.conn->merchant();
        if (!m || !m->open || s.sub >= 0 || s.aug >= 0) return nullptr;
        auto it = m->items.find(static_cast<std::uint32_t>(static_cast<std::uint16_t>(s.slot)));
        return it == m->items.end() ? nullptr : &it->second;
    }
    if (s.type == net::kInvCorpse) { // the open loot window's (Corpse.Item): not in the inventory
        const auto& loot = c.conn->loot_session();
        if (!loot || !loot->open || s.sub >= 0) return nullptr;
        auto it = loot->items.find(s.slot);
        if (it == loot->items.end()) return nullptr;
        if (s.aug < 0) return &it->second;
        return it->second.item_class == 0 ? it->second.content(static_cast<std::uint32_t>(s.aug)) : nullptr;
    }
    const std::int16_t aug = s.aug;
    s.aug = -1;
    const net::Item* it = c.conn->inventory().at(s);
    if (!it || aug < 0) return it;
    return it->item_class == 0 ? it->content(static_cast<std::uint32_t>(aug)) : nullptr;
}

V item_value(const Context& c, const net::ItemSlot& s) {
    return c.conn && c.conn->inventory().at(s) ? V::object(g.item, pack_slot(s)) : V::nil();
}

// The player's carried items (worn, general slots and their bags, the cursor), in slot order.
template <typename F> void each_carried(const Context& c, F&& fn) {
    if (!c.conn) return;
    for (const auto& [key, it] : c.conn->inventory().items()) {
        if (key.first != net::kInvPossessions) continue;
        net::ItemSlot top = net::ItemSlot::possessions(key.second);
        if (fn(top, it)) return;
        for (const auto& b : it.contents)
            if (fn(net::ItemSlot::possessions(key.second, static_cast<std::int16_t>(b.index)), b.item)) return;
    }
}

bool item_name_matches(const net::Item& it, std::string_view query) {
    if (!query.empty() && query.front() == '=') return iequals(it.name, query.substr(1));
    return icontains(it.name, query);
}

// The bank's items, then the shared bank's (MQ's FindBankItem / CountBankItems: BankItems, then SharedBankItems),
// each slot with its bag's contents after it. The client holds them whether or not a banker is open.
template <typename F> void each_banked(const Context& c, F&& fn) {
    if (!c.conn) return;
    for (const std::int16_t type : {net::kInvBank, net::kInvSharedBank}) {
        for (const auto& [key, it] : c.conn->inventory().items()) {
            if (key.first != type) continue;
            if (fn(net::ItemSlot{type, key.second, -1, -1, 0, 0}, it)) return;
            for (const auto& b : it.contents)
                if (fn(net::ItemSlot{type, key.second, static_cast<std::int16_t>(b.index), -1, 0, 0}, b.item)) return;
        }
    }
}

// FindItem's, FindItemCount's, FindItemBank's and FindItemBankCount's index: a number is the item's id (MQ's
// IsNumber), else its name as item_name_matches takes it ("=name" the whole name).
bool item_query_matches(const net::Item& it, std::string_view index) {
    std::int64_t id = 0;
    if (parse_int(index, id)) return id == static_cast<std::int64_t>(it.id);
    return item_name_matches(it, index);
}

constexpr const char* kSlotNames[] = {"charm",     "leftear",   "head",     "face",      "rightear", "neck",
                                      "shoulder",  "arms",      "back",     "leftwrist", "rightwrist", "range",
                                      "hands",     "mainhand",  "offhand",  "leftfinger", "rightfinger", "chest",
                                      "legs",      "feet",      "waist",    "powersource", "ammo",   "pack1",
                                      "pack2",     "pack3",     "pack4",    "pack5",     "pack6",    "pack7",
                                      "pack8",     "pack9",     "pack10",   "cursor"};

int slot_by_name(std::string_view index) {
    std::int64_t n = 0;
    // A number past the slots' 16 bits is no slot (Inventory[65536] is not the charm).
    if (parse_int(index, n)) return n >= 0 && n <= std::numeric_limits<std::int16_t>::max() ? static_cast<int>(n) : -1;
    for (int i = 0; i < static_cast<int>(std::size(kSlotNames)); ++i)
        if (iequals(index, kSlotNames[i])) return i;
    return -1;
}

const char* item_type_name(int t) {
    switch (t) {
    case 0: return "1H Slashing";
    case 1: return "2H Slashing";
    case 2: return "1H Piercing";
    case 3: return "1H Blunt";
    case 4: return "2H Blunt";
    case 5: return "Archery";
    case 7: return "Throwing range items";
    case 8: return "Shield";
    case 10: return "Armor";
    case 11: return "Misc";
    case 12: return "Lockpicks";
    case 14: return "Food";
    case 15: return "Drink";
    case 16: return "Light";
    case 17: return "Combinable";
    case 18: return "Bandages";
    case 19: return "Throwing";
    case 20: return "Scroll";
    case 21: return "Potion";
    case 23: return "Wind Instrument";
    case 24: return "Stringed Instrument";
    case 25: return "Brass Instrument";
    case 26: return "Percussion Instrument";
    case 27: return "Arrow";
    case 29: return "Jewelry";
    case 35: return "2H Piercing";
    case 38: return "Alcohol";
    case 45: return "Martial";
    case 52: return "Charm";
    case 54: return "Augmentation";
    default: return "Unknown";
    }
}

// ---------------------------------------------------------------- group

// MQ's group order: 0 is the player, then the other members in slot order.
std::vector<const game::GroupMember*> group_members(const Context& c) {
    std::vector<const game::GroupMember*> out;
    if (!c.conn || !c.conn->group().active) return out;
    const auto& grp = c.conn->group();
    const std::string& my_name = c.conn->character_name();
    for (const auto& m : grp.slots)
        if (iequals(m.name, my_name)) out.push_back(&m);
    if (out.empty()) out.push_back(nullptr); // the player before the server listed them
    for (const auto& m : grp.slots)
        if (!m.name.empty() && !iequals(m.name, my_name)) out.push_back(&m);
    return out;
}

const game::Spawn* spawn_named(const Context& c, std::string_view name) {
    if (!c.conn) return nullptr;
    for (const auto& [id, s] : c.conn->world().spawns)
        if (!s.is_npc && !s.is_corpse && iequals(s.name, name)) return &s;
    // Mercenaries and other virtual members go by their clean name.
    for (const auto& [id, s] : c.conn->world().spawns)
        if (!s.is_corpse && iequals(game::display_name(s.name), name)) return &s;
    return nullptr;
}

V member_value(const Context& c, int index) {
    auto members = group_members(c);
    if (index < 0 || index >= static_cast<int>(members.size())) return V::nil();
    std::string name = members[static_cast<std::size_t>(index)] ? members[static_cast<std::size_t>(index)]->name
                                                                 : c.conn->character_name();
    return V::object(g.member, index, 0, name);
}

const game::GroupMember* member_of(const Context& c, const Value& v) {
    auto members = group_members(c);
    if (v.i < 0 || v.i >= static_cast<std::int64_t>(members.size())) return nullptr;
    return members[static_cast<std::size_t>(v.i)];
}

// ---------------------------------------------------------------- registration helpers

template <typename F> void add(const Type* t, const char* name, F fn) {
    const_cast<Type*>(t)->members[name] = MemberFn(std::move(fn));
}

// A spawn member reading only the spawn.
template <typename F> void spawn_member(const char* name, F fn) {
    add(g.spawn, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
        const game::Spawn* s = self_spawn(c, v);
        return s ? fn(c, *s, index) : V::nil();
    });
}

// A character member (the player: the connection's own state).
template <typename F> void me_member(const char* name, F fn) {
    add(g.character, name, [fn](const Context& c, const Value&, std::string_view index) -> V {
        return c.conn ? fn(c, *c.conn, index) : V::nil();
    });
}

void register_spawn() {
    Type& t = const_cast<Type&>(*g.spawn);
    t.to_value = [](const Context& c, const Value& v) {
        const game::Spawn* s = self_spawn(c, v);
        return s ? V::string(game::display_name(s->name)) : V::nil();
    };
    spawn_member("ID", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.id); });
    spawn_member("Name", [](const Context&, const game::Spawn& s, std::string_view) { return V::string(s.name); });
    spawn_member("CleanName", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::string(game::display_name(s.name));
    });
    spawn_member("DisplayName", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::string(game::display_name(s.name));
    });
    spawn_member("Surname", [](const Context&, const game::Spawn& s, std::string_view) { return V::string(s.last_name); });
    spawn_member("Title", [](const Context&, const game::Spawn& s, std::string_view) { return V::string(s.title); });
    spawn_member("Suffix", [](const Context&, const game::Spawn& s, std::string_view) { return V::string(s.suffix); });
    spawn_member("Level", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.level); });
    spawn_member("Class", [](const Context&, const game::Spawn& s, std::string_view) { return V::object(g.cls, s.class_id); });
    spawn_member("Race", [](const Context&, const game::Spawn& s, std::string_view) { return V::object(g.race, s.race); });
    spawn_member("Gender", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::string(s.gender == 0 ? "male" : s.gender == 1 ? "female" : "neuter");
    });
    spawn_member("Type", [](const Context&, const game::Spawn& s, std::string_view) {
        if (s.is_corpse) return V::string("Corpse");
        if (s.mercenary) return V::string("Mercenary");
        if (s.pet_owner_id) return V::string("Pet");
        return V::string(s.is_npc ? "NPC" : "PC");
    });
    spawn_member("PctHPs", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.hp_percent); });
    spawn_member("CurrentHPs", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.hp_percent); });
    spawn_member("MaxHPs", [](const Context&, const game::Spawn&, std::string_view) { return V::integer(100); });
    spawn_member("PctMana", [](const Context& c, const game::Spawn& s, std::string_view) {
        const auto& t2 = c.conn->group().mana_percent;
        auto it = t2.find(s.id);
        return it == t2.end() ? V::nil() : V::integer(it->second);
    });
    spawn_member("PctEndurance", [](const Context& c, const game::Spawn& s, std::string_view) {
        const auto& t2 = c.conn->group().endurance_percent;
        auto it = t2.find(s.id);
        return it == t2.end() ? V::nil() : V::integer(it->second);
    });
    // MQ's X and Y are the server's (the /loc numbers, Y first there).
    spawn_member("X", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::number(game::world_to_server(spawn_position(s)).x);
    });
    spawn_member("Y", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::number(game::world_to_server(spawn_position(s)).y);
    });
    spawn_member("Z", [](const Context&, const game::Spawn& s, std::string_view) { return V::number(spawn_position(s).z); });
    spawn_member("Loc", [](const Context&, const game::Spawn& s, std::string_view) {
        glm::vec3 p = game::world_to_server(spawn_position(s));
        return V::string(std::format("{:.2f}, {:.2f}, {:.2f}", p.y, p.x, p.z));
    });
    spawn_member("LocYX", [](const Context&, const game::Spawn& s, std::string_view) {
        glm::vec3 p = game::world_to_server(spawn_position(s));
        return V::string(std::format("{:.0f}, {:.0f}", p.y, p.x));
    });
    spawn_member("Heading", [](const Context& c, const game::Spawn& s, std::string_view) {
        double h = is_me(c, s) ? c.conn->player_heading() : (s.display_valid ? s.display_heading : s.heading);
        return heading_value(eq_heading_to_degrees(h));
    });
    spawn_member("HeadingTo", [](const Context& c, const game::Spawn& s, std::string_view) {
        const game::Spawn* m = me(c);
        return m ? heading_value(heading_between(spawn_position(*m), spawn_position(s))) : V::nil();
    });
    spawn_member("Distance", [](const Context& c, const game::Spawn& s, std::string_view) {
        const game::Spawn* m = me(c);
        if (!m) return V::nil();
        glm::vec3 a = spawn_position(*m), b = spawn_position(s);
        return V::number(std::hypot(a.x - b.x, a.y - b.y));
    });
    spawn_member("Distance3D", [](const Context& c, const game::Spawn& s, std::string_view) {
        const game::Spawn* m = me(c);
        return m ? V::number(glm::distance(spawn_position(*m), spawn_position(s))) : V::nil();
    });
    spawn_member("DistanceZ", [](const Context& c, const game::Spawn& s, std::string_view) {
        const game::Spawn* m = me(c);
        return m ? V::number(std::abs(spawn_position(*m).z - spawn_position(s).z)) : V::nil();
    });
    spawn_member("Moving", [](const Context& c, const game::Spawn& s, std::string_view) {
        if (is_me(c, s)) return V::boolean(c.conn->player_moving());
        return V::boolean(glm::dot(s.velocity, s.velocity) > 1e-4f);
    });
    // MQ's FeetWet: the region at the feet is not dry (+0xa1). Levitating: the physics' fly mode is 2
    // (mPlayerPhysicsClient.Levitate == 2), so not flying, nor 5 (levitating while running). The player's mode is
    // the one its movement works out; another spawn's the one the server gave it.
    spawn_member("FeetWet", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.feet_wet != 0); });
    spawn_member("Levitating", [](const Context& c, const game::Spawn& s, std::string_view) {
        return V::boolean((is_me(c, s) ? s.local_fly_mode : s.fly_mode) == 2);
    });
    spawn_member("StandState", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.stand_state); });
    spawn_member("Sitting", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.stand_state == 110); });
    spawn_member("Standing", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.stand_state == 100); });
    spawn_member("Ducking", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.stand_state == 111); });
    spawn_member("Feigning", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.stand_state == 115); });
    spawn_member("Dead", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.is_corpse); });
    spawn_member("Targetable", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.targetable); });
    // The buffs: the player's own, or the target's as OP_TargetBuffs gave them. A server sends those only for some
    // players (EQEmu: GMs, the Inspect Buffs AA or leadership, or its AlwaysSendTargetsBuffs rule), so a script asks
    // BuffsPopulated first.
    spawn_member("BuffsPopulated", [](const Context& c, const game::Spawn& s, std::string_view) {
        return V::boolean(is_me(c, s) || (c.conn && s.id != 0 && c.conn->spell_state().target_buffs_entity == s.id));
    });
    spawn_member("BuffCount", [](const Context& c, const game::Spawn& s, std::string_view) {
        return V::integer(static_cast<std::int64_t>(spawn_buffs(c, s).size()));
    });
    // Buff[n] the nth, Buff[name] by name (exact, else a part of it; "=name" exact only); MyBuff only the player's.
    auto find_buff = [](const Context& c, const game::Spawn& s, std::string_view index, bool mine) -> V {
        auto list = spawn_buffs(c, s);
        if (mine) {
            const std::uint32_t self = c.conn ? c.conn->world().player_id : 0;
            const std::string_view player_name =
                c.conn ? std::string_view(c.conn->character_name()) : std::string_view{};
            std::erase_if(list, [&](const SpawnBuff& b) { return !game::buff_is_mine(*b.buff, self, player_name); });
        }
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > static_cast<std::int64_t>(list.size())) return V::nil();
            return list[static_cast<std::size_t>(n - 1)].value;
        }
        const bool exact = !index.empty() && index.front() == '=';
        const std::string_view name = exact ? index.substr(1) : index;
        if (name.empty()) return V::nil();
        for (const auto& b : list)
            if (const game::SpellData* d = spell_data(c, b.buff->spell); d && iequals(d->name, name)) return b.value;
        if (!exact)
            for (const auto& b : list)
                if (const game::SpellData* d = spell_data(c, b.buff->spell); d && icontains(d->name, name))
                    return b.value;
        return V::nil();
    };
    auto duration = [](const Context& c, const V& b) -> V {
        const game::BuffSlot* s = b.kind == Value::Kind::Object ? buff_of(c, b) : nullptr;
        const std::int64_t ms = s ? buff_ms_left(c, *s) : -1;
        return ms < 0 ? V::nil() : V::object(g.timestamp, ms);
    };
    spawn_member("Buff", [find_buff](const Context& c, const game::Spawn& s, std::string_view index) -> V {
        if (index.empty()) return V::integer(static_cast<std::int64_t>(spawn_buffs(c, s).size()));
        return find_buff(c, s, index, false);
    });
    spawn_member("MyBuff", [find_buff](const Context& c, const game::Spawn& s, std::string_view index) {
        return find_buff(c, s, index, true);
    });
    spawn_member("BuffDuration", [find_buff, duration](const Context& c, const game::Spawn& s, std::string_view index) {
        return duration(c, find_buff(c, s, index, false));
    });
    spawn_member("MyBuffDuration", [find_buff, duration](const Context& c, const game::Spawn& s, std::string_view index) {
        return duration(c, find_buff(c, s, index, true));
    });
    // The state a buff puts a spawn in, as the buff (MQ's): by its spell effects (SPA, EQEmu's spdat.h).
    spawn_member("Mezzed", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, 31, [](std::int32_t) { return true; });
    });
    spawn_member("Charmed", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, 22, [](std::int32_t) { return true; });
    });
    spawn_member("Feared", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, 23, [](std::int32_t) { return true; });
    });
    spawn_member("Rooted", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, 99, [](std::int32_t) { return true; });
    });
    spawn_member("Snared", [](const Context& c, const game::Spawn& s, std::string_view) { // movement speed down
        return buff_with_effect(c, s, 3, [](std::int32_t base) { return base < 0; });
    });
    spawn_member("Slowed", [](const Context& c, const game::Spawn& s, std::string_view) { // attack speed under 100%
        return buff_with_effect(c, s, 11, [](std::int32_t base) { return base < 100; });
    });
    spawn_member("Silenced", [](const Context& c, const game::Spawn& s, std::string_view) { // MQ's SPA_SILENCE test
        return buff_with_effect(c, s, 96, [](std::int32_t) { return true; });
    });
    // What a cure takes off: a buff carrying counters of that kind (a positive base; a cure's own effect is negative).
    spawn_member("Poisoned", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, game::kSpaPoisonCounter, [](std::int32_t base) { return base > 0; });
    });
    spawn_member("Diseased", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, game::kSpaDiseaseCounter, [](std::int32_t base) { return base > 0; });
    });
    spawn_member("Cursed", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, game::kSpaCurseCounter, [](std::int32_t base) { return base > 0; });
    });
    spawn_member("Corrupted", [](const Context& c, const game::Spawn& s, std::string_view) {
        return buff_with_effect(c, s, game::kSpaCorruptionCounter, [](std::int32_t base) { return base > 0; });
    });
    spawn_member("LineOfSight", [](const Context& c, const game::Spawn& s, std::string_view) -> V {
        if (is_me(c, s)) return V::boolean(true);
        const auto seen = c.can_see ? c.can_see(s.id) : std::nullopt;
        return seen ? V::boolean(*seen) : V::nil();
    });
    spawn_member("Named", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(is_named(s)); });
    spawn_member("Height", [](const Context&, const game::Spawn& s, std::string_view) { return V::number(s.size); });
    spawn_member("MaxRangeTo", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::number(std::max(s.melee_radius, 14.0f));
    });
    spawn_member("AFK", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.afk); });
    spawn_member("LFG", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.lfg); });
    spawn_member("Linkdead", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.linkdead); });
    spawn_member("GM", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.gm); });
    spawn_member("Anonymous", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.anon == 1); });
    spawn_member("Roleplaying", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.anon == 2); });
    spawn_member("Trader", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.trader); });
    spawn_member("Buyer", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.buyer); });
    spawn_member("Mercenary", [](const Context&, const game::Spawn& s, std::string_view) { return V::boolean(s.mercenary); });
    spawn_member("Master", [](const Context& c, const game::Spawn& s, std::string_view) {
        return spawn_value(spawn_of(c, s.pet_owner_id));
    });
    spawn_member("Owner", [](const Context& c, const game::Spawn& s, std::string_view) {
        return spawn_value(spawn_of(c, s.pet_owner_id));
    });
    spawn_member("Pet", [](const Context& c, const game::Spawn& s, std::string_view) -> V {
        if (is_me(c, s)) return pet_value(my_pet(c));
        for (const auto& [id, o] : c.conn->world().spawns)
            if (o.pet_owner_id == s.id && !o.is_corpse) return spawn_value(&o);
        return V::nil();
    });
    spawn_member("ConColor", [](const Context& c, const game::Spawn& s, std::string_view) {
        const game::Spawn* m = me(c);
        if (!m) return V::nil();
        switch (game::con_level(s, m->level, 0)) {
        case game::Con::Gray: return V::string("GREY");
        case game::Con::Green: return V::string("GREEN");
        case game::Con::LightBlue: return V::string("LIGHT BLUE");
        case game::Con::DarkBlue: return V::string("BLUE");
        case game::Con::White: return V::string("WHITE");
        case game::Con::Yellow: return V::string("YELLOW");
        case game::Con::Red: return V::string("RED");
        case game::Con::None: break;
        }
        return V::nil();
    });
    spawn_member("Casting", [](const Context& c, const game::Spawn& s, std::string_view) -> V {
        if (is_me(c, s)) {
            const auto& cast = c.conn->spell_state().casting;
            return cast.casting() ? spell_value(c, cast.spell) : V::nil();
        }
        const auto& others = c.conn->spell_state().others;
        auto it = others.find(s.id);
        return it == others.end() ? V::nil() : spell_value(c, it->second.spell);
    });
    // MQ2SpawnType's Guild: a string, the guild's name (GetGuildByID). No guild (0 or -1, 0xffffffff here) and a
    // guild the client has no name for (MQ drops EQ's "Unknown Guild") are NULL.
    spawn_member("Guild", [](const Context& c, const game::Spawn& s, std::string_view) -> V {
        if (s.guild_id == 0 || s.guild_id == 0xffffffffu) return V::nil();
        std::string name = c.conn->guild().name_of(s.guild_id);
        if (name.empty() || iequals(name, "Unknown Guild")) return V::nil();
        return V::string(std::move(name));
    });
    spawn_member("Deity", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.deity); });
    spawn_member("BodyType", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.body_type); });
    spawn_member("xtarget", [](const Context& c, const game::Spawn& s, std::string_view) {
        for (const auto& x : c.conn->xtargets().slots)
            if (x.spawn_id == s.id) return V::boolean(true);
        return V::boolean(false);
    });
}

void register_character() {
    Type& t = const_cast<Type&>(*g.character);
    t.parent = g.spawn;
    t.to_value = [](const Context& c, const Value&) { return c.conn ? V::string(c.conn->character_name()) : V::nil(); };
    me_member("Name", [](const Context&, const GameConnection& c, std::string_view) { return V::string(c.character_name()); });
    me_member("Level", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.player_status().level ? c.player_status().level : (c.profile() ? c.profile()->level : 0));
    });
    me_member("Class", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::object(g.cls, c.profile()->class_) : V::nil();
    });
    me_member("Race", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::object(g.race, c.profile()->race) : V::nil();
    });
    me_member("Deity", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->deity) : V::nil();
    });
    // MQ2CharacterType's GuildID: pLocalPC->GuildID as an int64, always set; no guild is -1 (0xffffffff here), the
    // value MQ's spawn search copies from it and tests as none.
    me_member("GuildID", [](const Context&, const GameConnection& c, std::string_view) {
        const auto id = c.guild().guild_id;
        return V::integer(id == 0xffffffffu ? -1 : static_cast<std::int64_t>(id));
    });
    // Cur_HP and Max_HP, the items' HP included (GameConnection::own_hp), as the windows show them.
    me_member("PctHPs", [](const Context&, const GameConnection& c, std::string_view) {
        const auto hp = c.own_hp();
        return V::integer(hp.max > 0 ? hp.cur * 100 / hp.max : 0);
    });
    me_member("CurrentHPs", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.own_hp().cur); });
    me_member("MaxHPs", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.own_hp().max); });
    me_member("PctMana", [](const Context&, const GameConnection& c, std::string_view) {
        const auto& ps = c.player_status();
        return V::integer(ps.max_mana > 0 ? std::int64_t(ps.mana) * 100 / ps.max_mana : 0);
    });
    me_member("CurrentMana", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.player_status().mana); });
    me_member("MaxMana", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.player_status().max_mana); });
    me_member("PctEndurance", [](const Context&, const GameConnection& c, std::string_view) {
        const auto& ps = c.player_status();
        return V::integer(ps.max_endurance > 0 ? std::int64_t(ps.endurance) * 100 / ps.max_endurance : 0);
    });
    me_member("CurrentEndurance", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.player_status().endurance);
    });
    me_member("MaxEndurance", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.player_status().max_endurance);
    });
    me_member("Exp", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.player_status().exp); });
    me_member("PctExp", [](const Context&, const GameConnection& c, std::string_view) {
        return V::number(c.player_status().exp * 100.0 / 330.0);
    });
    me_member("AAExp", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.player_status().aa_exp); });
    me_member("PctAAExp", [](const Context&, const GameConnection& c, std::string_view) {
        return V::number(c.player_status().aa_exp * 100.0 / 330.0);
    });
    me_member("AAPoints", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->aa_points) : V::nil();
    });
    me_member("AAPointsSpent", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->aa_points_spent) : V::nil();
    });
    me_member("Buff", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        if (index.empty()) return V::integer(static_cast<std::int64_t>(buff_slots(ctx, false).size()));
        return buff_by_index(ctx, index, false);
    });
    me_member("Song", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        if (index.empty()) return V::integer(static_cast<std::int64_t>(buff_slots(ctx, true).size()));
        return buff_by_index(ctx, index, true);
    });
    me_member("CountBuffs", [](const Context& ctx, const GameConnection&, std::string_view) {
        return V::integer(static_cast<std::int64_t>(buff_slots(ctx, false).size()));
    });
    me_member("CountSongs", [](const Context& ctx, const GameConnection&, std::string_view) {
        return V::integer(static_cast<std::int64_t>(buff_slots(ctx, true).size()));
    });
    // The buff and song windows' slots: RoF2's 42 and 20, whatever the character's level or AAs.
    me_member("MaxBuffSlots", [](const Context&, const GameConnection&, std::string_view) {
        return V::integer(game::kLongBuffSlots);
    });
    me_member("MaxSongSlots", [](const Context&, const GameConnection&, std::string_view) {
        return V::integer(game::kShortBuffSlots);
    });
    me_member("FreeBuffSlots", [](const Context& ctx, const GameConnection&, std::string_view) {
        return V::integer(std::max<std::int64_t>(
            0, std::int64_t{game::kLongBuffSlots} - static_cast<std::int64_t>(buff_slots(ctx, false).size())));
    });
    me_member("Gem", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        const auto& gems = c.spell_state().gems;
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > game::kSpellGems) return V::nil();
            return spell_value(ctx, gems[static_cast<std::size_t>(n - 1)].spell);
        }
        for (int i = 0; i < game::kSpellGems; ++i) {
            const game::SpellData* s = spell_data(ctx, gems[static_cast<std::size_t>(i)].spell);
            if (s && iequals(s->name, index)) return V::integer(i + 1);
        }
        return V::nil();
    });
    me_member("NumGems", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.usable_gems()); });
    me_member("Book", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        const auto& book = c.spell_state().book;
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > static_cast<std::int64_t>(book.size())) return V::nil();
            return spell_value(ctx, book[static_cast<std::size_t>(n - 1)]);
        }
        for (std::size_t i = 0; i < book.size(); ++i) {
            const game::SpellData* s = spell_data(ctx, book[i]);
            if (s && iequals(s->name, index)) return V::integer(static_cast<std::int64_t>(i) + 1);
        }
        return V::nil();
    });
    me_member("SpellReady", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        const auto& st = c.spell_state();
        std::int64_t n = 0;
        int gem = -1;
        if (parse_int(index, n)) {
            if (n >= 1 && n <= game::kSpellGems) gem = static_cast<int>(n) - 1; // (2147483648 is no gem)
        } else {
            for (int i = 0; i < game::kSpellGems; ++i) {
                const game::SpellData* s = spell_data(ctx, st.gems[static_cast<std::size_t>(i)].spell);
                if (s && iequals(s->name, index)) gem = i;
            }
        }
        if (gem < 0 || gem >= game::kSpellGems || st.gems[static_cast<std::size_t>(gem)].spell == game::kNoSpell)
            return V::boolean(false);
        return V::boolean(st.gem_castable(gem, GameConnection::eq_time()) && !st.casting.casting());
    });
    me_member("Casting", [](const Context& ctx, const GameConnection& c, std::string_view) -> V {
        const auto& cast = c.spell_state().casting;
        return cast.casting() ? spell_value(ctx, cast.spell) : V::nil();
    });
    me_member("Combat", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.auto_attack()); });
    me_member("CombatState", [](const Context&, const GameConnection& c, std::string_view) {
        if (c.in_combat()) return V::string("COMBAT");
        if (c.resting_for_fast_regen()) return V::string("RESTING");
        return V::string("ACTIVE");
    });
    me_member("Sitting", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.player_status().stand_state == 110);
    });
    me_member("Standing", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.player_status().stand_state == 100);
    });
    me_member("Ducking", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.player_status().stand_state == 111);
    });
    me_member("Feigning", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.player_status().stand_state == 115);
    });
    me_member("Dead", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.player_status().dead); });
    me_member("Stunned", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.stunned()); });
    me_member("Invis", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.invisible()); });
    me_member("Sneaking", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.sneaking()); });
    me_member("Moving", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.player_moving()); });
    me_member("Hunger", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.spell_state().hunger); });
    me_member("Thirst", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.spell_state().thirst); });
    me_member("Platinum", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.coins().platinum); });
    me_member("Gold", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.coins().gold); });
    me_member("Silver", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.coins().silver); });
    me_member("Copper", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.coins().copper); });
    me_member("Cash", [](const Context&, const GameConnection& c, std::string_view) {
        const auto& m = c.coins();
        return V::integer(std::int64_t(m.platinum) * 1000 + std::int64_t(m.gold) * 100 + std::int64_t(m.silver) * 10 + m.copper);
    });
    me_member("Grouped", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.group().active); });
    me_member("GroupSize", [](const Context& ctx, const GameConnection&, std::string_view) {
        return V::integer(static_cast<std::int64_t>(group_members(ctx).size()));
    });
    me_member("XTarget", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        const auto& slots = c.xtargets().slots;
        std::int64_t n = 0;
        if (index.empty()) {
            std::int64_t count = 0;
            for (const auto& x : slots) count += x.spawn_id != 0;
            return V::integer(count);
        }
        if (!parse_int(index, n) || n < 1 || n > static_cast<std::int64_t>(slots.size())) return V::nil();
        // MQ's xtarget type: the slot's spawn, and the slot for its PctAggro.
        const game::Spawn* s = spawn_of(ctx, slots[static_cast<std::size_t>(n - 1)].spawn_id);
        return s ? V::object(g.xtarget, s->id, static_cast<double>(n - 1)) : V::nil();
    });
    me_member("Inventory", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        int slot = slot_by_name(index);
        if (slot < 0) return V::nil();
        return item_value(ctx, net::ItemSlot::possessions(static_cast<std::int16_t>(slot)));
    });
    me_member("FreeInventory", [](const Context& ctx, const GameConnection& c, std::string_view) {
        std::int64_t free = 0;
        for (int s = net::kSlotGeneral1; s <= net::kSlotGeneral10; ++s) {
            const net::Item* it = c.inventory().at(net::ItemSlot::possessions(static_cast<std::int16_t>(s)));
            if (!it) {
                ++free;
            } else if (it->is_bag()) {
                for (int i = 0; i < it->bag_slots; ++i)
                    if (!it->content(static_cast<std::uint32_t>(i))) ++free;
            }
        }
        (void)ctx;
        return V::integer(free);
    });
    me_member("Pet", [](const Context& ctx, const GameConnection&, std::string_view) -> V { return pet_value(my_pet(ctx)); });
}

// Me.AbilityReady and the rest: an ability by name through Context::ability (the Ability Book's view).
std::optional<AbilityState> ability(const Context& c, AbilityKind kind, std::string_view name) {
    if (!c.ability || name.empty()) return std::nullopt;
    return c.ability(kind, name);
}

void register_abilities() {
    struct Ready { const char* name; AbilityKind kind; };
    for (Ready r : {Ready{"AbilityReady", AbilityKind::Skill}, Ready{"CombatAbilityReady", AbilityKind::Discipline},
                    Ready{"AltAbilityReady", AbilityKind::AltAbility}}) {
        add(g.character, r.name, [kind = r.kind](const Context& c, const Value&, std::string_view index) -> V {
            auto a = ability(c, kind, index);
            return V::boolean(a && a->ready);
        });
    }
    struct Timer { const char* name; AbilityKind kind; };
    for (Timer t : {Timer{"AbilityTimer", AbilityKind::Skill}, Timer{"CombatAbilityTimer", AbilityKind::Discipline},
                    Timer{"AltAbilityTimer", AbilityKind::AltAbility}}) {
        add(g.character, t.name, [kind = t.kind](const Context& c, const Value&, std::string_view index) -> V {
            auto a = ability(c, kind, index);
            return a ? V::object(g.timestamp, std::max<std::int64_t>(a->remaining_ms, 0)) : V::nil();
        });
    }
}

void register_small_types() {
    Type& cls = const_cast<Type&>(*g.cls);
    cls.to_value = [](const Context&, const Value& v) { return V::string(game::class_name(static_cast<std::uint32_t>(v.i))); };
    add(g.cls, "ID", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.cls, "Name", [](const Context&, const Value& v, std::string_view) {
        return V::string(game::class_name(static_cast<std::uint32_t>(v.i)));
    });
    add(g.cls, "ShortName", [](const Context&, const Value& v, std::string_view) {
        return V::string(game::class_short_name(static_cast<std::uint32_t>(v.i)));
    });
    Type& race = const_cast<Type&>(*g.race);
    race.to_value = [](const Context&, const Value& v) { return V::string(game::race_name(static_cast<std::uint32_t>(v.i))); };
    add(g.race, "ID", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.race, "Name", [](const Context&, const Value& v, std::string_view) {
        return V::string(game::race_name(static_cast<std::uint32_t>(v.i)));
    });

    Type& heading = const_cast<Type&>(*g.heading);
    auto short_name = [](double deg) {
        static const char* kNames[] = {"N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE",
                                       "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"};
        return kNames[heading_point(deg)];
    };
    heading.to_value = [short_name](const Context&, const Value& v) { return V::string(short_name(v.f)); };
    add(g.heading, "Degrees", [](const Context&, const Value& v, std::string_view) { return V::number(v.f); });
    add(g.heading, "DegreesCCW", [](const Context&, const Value& v, std::string_view) {
        return V::number(v.f == 0 ? 0 : 360.0 - v.f);
    });
    add(g.heading, "ShortName", [short_name](const Context&, const Value& v, std::string_view) { return V::string(short_name(v.f)); });
    add(g.heading, "Name", [](const Context&, const Value& v, std::string_view) {
        static const char* kNames[] = {"north", "north by northeast", "northeast", "east by northeast",
                                       "east", "east by southeast", "southeast", "south by southeast",
                                       "south", "south by southwest", "southwest", "west by southwest",
                                       "west", "west by northwest", "northwest", "north by northwest"};
        return V::string(kNames[heading_point(v.f)]);
    });
    add(g.heading, "Clock", [](const Context&, const Value& v, std::string_view) {
        int h = static_cast<int>(std::lround(v.f / 30.0)) % 12;
        return V::integer(h == 0 ? 12 : h);
    });

    Type& ts = const_cast<Type&>(*g.timestamp);
    ts.to_value = [](const Context&, const Value& v) { return V::integer(v.i); };
    add(g.timestamp, "Raw", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.timestamp, "TotalSeconds", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i / 1000); });
    add(g.timestamp, "TotalMinutes", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i / 60000); });
    add(g.timestamp, "Seconds", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i / 1000 % 60); });
    add(g.timestamp, "Minutes", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i / 60000 % 60); });
    add(g.timestamp, "Hours", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i / 3600000); });
    add(g.timestamp, "Ticks", [](const Context&, const Value& v, std::string_view) { return V::integer((v.i + 5999) / 6000); });
    add(g.timestamp, "TimeHMS", [](const Context&, const Value& v, std::string_view) {
        std::int64_t s = v.i / 1000;
        return V::string(std::format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60));
    });
    add(g.timestamp, "Time", [](const Context&, const Value& v, std::string_view) {
        std::int64_t s = v.i / 1000;
        return V::string(std::format("{}:{:02}", s / 60, s % 60));
    });
}

void register_spell() {
    Type& t = const_cast<Type&>(*g.spell);
    t.to_value = [](const Context& c, const Value& v) {
        const game::SpellData* s = spell_data(c, v.i);
        return s ? V::string(s->name) : V::nil();
    };
    auto m = [](const char* name, auto fn) {
        add(g.spell, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::SpellData* s = spell_data(c, v.i);
            return s ? fn(c, *s, index) : V::nil();
        });
    };
    m("ID", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.id); });
    m("Name", [](const Context&, const game::SpellData& s, std::string_view) { return V::string(s.name); });
    m("Range", [](const Context&, const game::SpellData& s, std::string_view) { return V::number(s.range); });
    m("AERange", [](const Context&, const game::SpellData& s, std::string_view) { return V::number(s.ae_range); });
    m("Mana", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.mana); });
    // MQ's CastTime, RecastTime and RecoveryTime: timestamps (milliseconds), as MyCastTime.
    m("CastTime", [](const Context&, const game::SpellData& s, std::string_view) { return V::object(g.timestamp, s.cast_time); });
    m("MyCastTime", [](const Context&, const game::SpellData& s, std::string_view) { return V::object(g.timestamp, s.cast_time); });
    m("RecastTime", [](const Context&, const game::SpellData& s, std::string_view) { return V::object(g.timestamp, s.recast_time); });
    m("RecoveryTime", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::object(g.timestamp, s.recovery_time);
    });
    // MQ's Spell.Duration: ticks (a plain value of ticks, the timestamp members on their milliseconds) at the
    // player's level (GetSpellDuration), the record's cap without a connection.
    m("Duration", [](const Context& c, const game::SpellData& s, std::string_view) {
        const std::int64_t ticks = c.conn ? c.conn->spell_duration_ticks(s) : static_cast<std::int64_t>(s.duration_cap);
        return V::object(g.ticks, std::max<std::int64_t>(ticks, 0) * 6000);
    });
    m("DurationFormula", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.duration_formula); });
    m("DurationCap", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.duration_cap); });
    m("Level", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn || !c.conn->profile()) return V::nil();
        // The level the spell book shows: the server extension's answer (a multiclass server's), else the class's
        // byte (a new class: its stock class's).
        const std::uint8_t lvl = c.conn->spell_level_needed(s, c.conn->profile()->class_);
        return lvl == 255 ? V::nil() : V::integer(lvl);
    });
    m("TargetType", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::string(std::string(game::spell_target_type_desc(s.target_type))); // MacroQuest's text
    });
    m("SpellType", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::string(s.spell_type == 0 ? "Detrimental" : "Beneficial");
    });
    m("Beneficial", [](const Context&, const game::SpellData& s, std::string_view) { return V::boolean(s.spell_type != 0); });
    m("ResistType", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::string(std::string(game::spell_resist_type_desc(s.resist))); // MacroQuest's text
    });
    m("ResistAdj", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.resist_adj); });
    m("Skill", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.skill); });
    m("SpellIcon", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.spell_icon); });
    m("GemIcon", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.gem_icon); });
    // MQ's Category is the name (dbstr type 5), CategoryID the number; E3 groups its catalog by the name and checks
    // "Heals" and "Disciplines".
    m("Category", [](const Context& c, const game::SpellData& s, std::string_view) {
        std::string d = c.conn && s.category > 0 ? c.conn->strings().db_string(static_cast<std::uint32_t>(s.category), 5)
                                                 : std::string();
        return V::string(d.empty() ? "Unknown" : d);
    });

    Type& b = const_cast<Type&>(*g.buff);
    b.parent = g.spell;
    b.convert = [](const Context& c, const Value& v) {
        const game::BuffSlot* s = buff_of(c, v);
        return s ? V::object(g.spell, s->spell) : V::nil();
    };
    b.to_value = [](const Context& c, const Value& v) {
        const game::BuffSlot* s = buff_of(c, v);
        const game::SpellData* d = s ? spell_data(c, s->spell) : nullptr;
        return d ? V::string(d->name) : V::nil();
    };
    auto bm = [](const char* name, auto fn) {
        add(g.buff, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::BuffSlot* s = buff_of(c, v);
            return s ? fn(c, v, *s, index) : V::nil();
        });
    };
    bm("ID", [](const Context& c, const Value& v, const game::BuffSlot&, std::string_view) -> V {
        // The player's: the slot in its window (MQ2BuffType: a song's numbered from 1 in the song window; the
        // discipline slot has none). The pet window's: its slot.
        if (v.f == 0) {
            if (v.i < game::kLongBuffSlots) return V::integer(v.i + 1);
            if (v.i < game::kLongBuffSlots + game::kShortBuffSlots) return V::integer(v.i - game::kLongBuffSlots + 1);
            return V::nil();
        }
        if (v.f == kPetBuffs) return V::integer(v.i + 1);
        return V::integer(std::int64_t{c.conn->spell_state().target_buffs[static_cast<std::size_t>(v.i)].first} + 1);
    });
    bm("Spell", [](const Context& c, const Value&, const game::BuffSlot& s, std::string_view) { return spell_value(c, s.spell); });
    bm("Level", [](const Context&, const Value&, const game::BuffSlot& s, std::string_view) { return V::integer(s.level); });
    bm("Caster", [](const Context&, const Value&, const game::BuffSlot& s, std::string_view) { return V::string(s.caster_name); });
    bm("Counters", [](const Context&, const Value&, const game::BuffSlot& s, std::string_view) { return V::integer(s.num_hits); });
    bm("HitCount", [](const Context&, const Value&, const game::BuffSlot& s, std::string_view) { return V::integer(s.num_hits); });
    bm("Mod", [](const Context&, const Value&, const game::BuffSlot& s, std::string_view) { return V::number(s.modifier); });
    bm("Duration", [](const Context& c, const Value&, const game::BuffSlot& s, std::string_view) -> V {
        std::int64_t ms = buff_ms_left(c, s);
        return ms < 0 ? V::nil() : V::object(g.timestamp, ms);
    });
    bm("Dur", [](const Context& c, const Value&, const game::BuffSlot& s, std::string_view) -> V {
        std::int64_t ms = buff_ms_left(c, s);
        return ms < 0 ? V::nil() : V::object(g.timestamp, ms);
    });
}

void register_item() {
    Type& t = const_cast<Type&>(*g.item);
    t.to_value = [](const Context& c, const Value& v) {
        const net::Item* it = item_of(c, v);
        return it ? V::string(it->name) : V::nil();
    };
    auto m = [](const char* name, auto fn) {
        add(g.item, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const net::Item* it = item_of(c, v);
            return it ? fn(c, v, *it, index) : V::nil();
        });
    };
    m("ID", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(it.id); });
    m("Name", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::string(it.name); });
    m("Lore", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(!it.lore.empty() && it.lore[0] == '*'); });
    m("Stack", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(it.stack_count); });
    m("Stackable", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.stackable()); });
    m("StackSize", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(it.max_stack); });
    m("Charges", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::integer(it.charges == 0xffffffffu ? -1 : static_cast<std::int64_t>(it.charges));
    });
    m("TimerReady", [](const Context& c, const Value&, const net::Item& it, std::string_view) -> V {
        // MQ2ItemType's TimerReady: an int, the seconds left (GetItemTimer: GetItemRecastTimer less the fast time,
        // 0 once passed), NULL for an item without a click effect. MQ gives 0 for a click without a recast type
        // (TimerID -1); here the item's own timer still counts, as GetItemRecastTimer reads it.
        if (!c.conn || !it.effects[net::kEffectClick].present()) return V::nil();
        const auto ready_at = static_cast<std::int64_t>(c.conn->item_recast_timer(&it));
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        return V::integer(ready_at > now ? ready_at - now : 0);
    });
    m("Icon", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(it.icon); });
    m("Weight", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::number(it.weight / 10.0); });
    m("NoDrop", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.no_drop == 0); });
    m("NoRent", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.no_rent == 0); });
    m("Value", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(it.value); });
    m("Type", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::string(it.is_bag() ? "Container" : item_type_name(it.item_type));
    });
    m("Container", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::integer(it.is_bag() ? it.bag_slots : 0);
    });
    m("Items", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::integer(static_cast<std::int64_t>(it.contents.size()));
    });
    m("Item", [](const Context& c, const Value& v, const net::Item& it, std::string_view index) -> V {
        std::int64_t n = 0;
        net::ItemSlot at = unpack_slot(v.i);
        if (!parse_int(index, n) || n < 1 || n - 1 > std::numeric_limits<std::int16_t>::max() || at.sub >= 0 ||
            !it.is_bag())
            return V::nil();
        net::ItemSlot inner = at;
        inner.sub = static_cast<std::int16_t>(n - 1);
        return item_value(c, inner);
    });
    m("ItemSlot", [](const Context&, const Value& v, const net::Item&, std::string_view) { return V::integer(unpack_slot(v.i).slot); });
    m("ItemSlot2", [](const Context&, const Value& v, const net::Item&, std::string_view) { return V::integer(unpack_slot(v.i).sub); });
}

void register_group() {
    Type& grp = const_cast<Type&>(*g.group);
    grp.to_value = [](const Context& c, const Value&) {
        auto n = static_cast<std::int64_t>(group_members(c).size());
        return V::integer(n ? n - 1 : 0);
    };
    add(g.group, "Members", [](const Context& c, const Value&, std::string_view) {
        auto n = static_cast<std::int64_t>(group_members(c).size());
        return V::integer(n ? n - 1 : 0);
    });
    add(g.group, "GroupSize", [](const Context& c, const Value&, std::string_view) {
        return V::integer(static_cast<std::int64_t>(group_members(c).size()));
    });
    add(g.group, "Member", [](const Context& c, const Value&, std::string_view index) -> V {
        std::int64_t n = 0;
        if (parse_int(index, n))
            return n >= 0 && n <= std::numeric_limits<int>::max() ? member_value(c, static_cast<int>(n)) : V::nil();
        // A name is that member (MQ2GroupType's Member: a groupmember, not its number; .Index gives the number).
        auto members = group_members(c);
        for (std::size_t i = 0; i < members.size(); ++i) {
            std::string name = members[i] ? members[i]->name : c.conn->character_name();
            if (!index.empty() && iequals(name, index)) return member_value(c, static_cast<int>(i));
        }
        return V::nil();
    });
    add(g.group, "Leader", [](const Context& c, const Value&, std::string_view) -> V {
        auto members = group_members(c);
        for (std::size_t i = 0; i < members.size(); ++i) {
            std::string name = members[i] ? members[i]->name : c.conn->character_name();
            if (c.conn->group().is_leader(name)) return member_value(c, static_cast<int>(i));
        }
        return V::nil();
    });
    auto role = [](bool game::GroupMember::*flag) {
        return [flag](const Context& c, const Value&, std::string_view) -> V {
            auto members = group_members(c);
            for (std::size_t i = 0; i < members.size(); ++i)
                if (members[i] && members[i]->*flag) return member_value(c, static_cast<int>(i));
            return V::nil();
        };
    };
    add(g.group, "MainTank", role(&game::GroupMember::main_tank));
    add(g.group, "MainAssist", role(&game::GroupMember::main_assist));
    add(g.group, "Puller", role(&game::GroupMember::puller));

    Type& mem = const_cast<Type&>(*g.member);
    mem.parent = g.spawn;
    mem.convert = [](const Context& c, const Value& v) { return spawn_value(spawn_named(c, v.s)); };
    mem.to_value = [](const Context&, const Value& v) { return V::string(v.s); };
    add(g.member, "Name", [](const Context&, const Value& v, std::string_view) { return V::string(v.s); });
    add(g.member, "Index", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.member, "Spawn", [](const Context& c, const Value& v, std::string_view) { return spawn_value(spawn_named(c, v.s)); });
    add(g.member, "Leader", [](const Context& c, const Value& v, std::string_view) {
        return V::boolean(c.conn && c.conn->group().is_leader(v.s));
    });
    add(g.member, "Level", [](const Context& c, const Value& v, std::string_view) -> V {
        if (const game::Spawn* s = spawn_named(c, v.s)) return V::integer(s->level);
        const game::GroupMember* m = member_of(c, v);
        return m ? V::integer(m->level) : V::nil();
    });
    add(g.member, "Mercenary", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && m->merc);
    });
    add(g.member, "Offline", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && m->offline);
    });
    add(g.member, "OtherZone", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && !m->offline && !spawn_named(c, v.s));
    });
    add(g.member, "MainTank", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && m->main_tank);
    });
    add(g.member, "MainAssist", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && m->main_assist);
    });
    add(g.member, "Puller", [](const Context& c, const Value& v, std::string_view) {
        const game::GroupMember* m = member_of(c, v);
        return V::boolean(m && m->puller);
    });
}


// Whether Plugin[name] answers: a plugin of that name is loaded. MQ2Mono answers for HSMono, the client's .NET host
// that runs MQ2Mono's programs (E3Next): scripts check Plugin[mq2mono] to know E3's commands (/e3bca ...) are there.
bool plugin_answers(const Context& c, std::string_view name) {
    if (!c.plugin_loaded) return false;
    if (c.plugin_loaded(name)) return true;
    return iequals(name, "mq2mono") && c.plugin_loaded("HSMono");
}

// A Window value's name: the window's, then, for a child, kChildMark and the child's (Window.Child below).
constexpr char kChildMark = '\x1f';
std::string_view window_part(std::string_view s) { return s.substr(0, s.find(kChildMark)); }
std::string_view child_part(std::string_view s) {
    const auto at = s.find(kChildMark);
    return at == std::string_view::npos ? std::string_view{} : s.substr(at + 1);
}

// MQ's MaybeExactCompare: "=text" the whole text in any case, else the text anywhere in it in any case.
bool maybe_exact_compare(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return haystack.empty();
    if (needle.front() == '=') return iequals(haystack, needle.substr(1));
    if (needle.size() > haystack.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i)
        if (iequals(haystack.substr(i, needle.size()), needle)) return true;
    return false;
}

// A child value's state (Context::window_child); nothing for a window value or without the hook.
std::optional<WindowChild> child_state(const Context& c, const Value& v, bool rows) {
    if (v.i != 1 || !c.window_child) return std::nullopt;
    return c.window_child(window_part(v.s), child_part(v.s), rows);
}

// Whether stock window `name` shows, from the connection's state where the window only mirrors it (MacroQuest's
// scripts ask the UI what the client knows: ${Window[CastingWindow].Open} for "casting"). These answer with no UI
// at all (a headless client) and agree with the stock windows' own shown() (app/lua_ui_*.cpp). pack1..pack10 are
// MQ's container windows: with a UI (Context::window_open) its answer, whether that bag's window shows
// (game::canonical_window: Pack<n>), as MQ's FindMQ2Window finds the container showing the bag; FALSE without a bag.
// Without a UI, TRUE while that slot holds a bag: a Hailstone bag's slots can be clicked with its window closed
// (/itemnotify), which is what a script opens it for. Nothing for any other name.
std::optional<bool> game_window_open(const Context& c, std::string_view name) {
    if (!c.conn) return std::nullopt;
    const GameConnection& k = *c.conn;
    auto is = [&](std::string_view w) { return iequals(name, w); };
    if (is("CastingWindow")) {
        // Shown while the casting gauge has a value (GetCastingGaugeValue, app/lua_ui_values.cpp case 7): until the
        // cast's ETA. A bard's song stays the spell being cast while it pulses, but the bar is gone by then; scripts
        // (E3's Bard twist) wait on this window to start the next song.
        const auto& cast = k.spell_state().casting;
        if (!cast.casting() || cast.eta_ms == 0 || cast.eta_ms < GameConnection::now_ms()) return false;
        const game::SpellData* s = k.spell_table().get(cast.spell);
        return s && (s->cast_time > 0 || cast.cast_time > 0);
    }
    if (is("SpellBookWnd")) return k.spell_book_open();
    if (is("LootWnd")) return k.loot_session() && k.loot_session()->open;
    if (is("MerchantWnd")) return k.merchant() && k.merchant()->open;
    // CBankWnd is built from BigBankWnd (24 slots) or BankWnd (16), by the account's bank size.
    if (is("BigBankWnd") || is("BankWnd")) return k.bank() && k.bank()->slots == (is("BankWnd") ? 16 : 24);
    if (is("GuildBankWnd")) return k.guild_bank().banker != 0;
    if (is("TradeWnd") || is("GiveWnd")) return k.trade() && k.trade()->open && k.trade()->with_npc == is("GiveWnd");
    if (is("ConfirmationDialogBox")) return k.confirmation().has_value();
    if (is("LargeDialogWindow")) return k.large_dialog().has_value();
    if (is("TaskSelectWnd")) return k.tasks().offers.has_value();
    if (is("RespawnWnd")) return k.respawn_window().has_value();
    if (is("ProgressionSelectionWnd") || is("TaskTemplateSelectWnd")) {
        const auto& sel = k.shroud_selection();
        return k.shroud_selection_open() && sel && sel->status == 0 && (sel->context_id != 0) == is("TaskTemplateSelectWnd");
    }
    if (name.size() > 4 && iequals(name.substr(0, 4), "pack")) {
        std::int64_t n = 0;
        if (!parse_int(name.substr(4), n) || n < 1 || n > net::kSlotGeneral10 - net::kSlotGeneral1 + 1) return std::nullopt;
        const net::Item* it = k.inventory().at(net::ItemSlot::possessions(static_cast<std::int16_t>(net::kSlotGeneral1 + n - 1)));
        if (!it || !it->is_bag()) return false;
        if (c.window_open) return std::nullopt; // the UI's: whether the bag's window shows
        return true;
    }
    return std::nullopt;
}

// The connection's answer, else the UI's (UiApi::shown), else FALSE.
bool window_is_open(const Context& c, std::string_view name) {
    if (auto open = game_window_open(c, name)) return *open;
    return c.window_open && c.window_open(name);
}

// Open on a window value, or on a child: its window shows and the child is not hidden.
bool window_open_member(const Context& c, const Value& v) {
    if (!window_is_open(c, window_part(v.s))) return false;
    if (v.i != 1) return true;
    auto ch = child_state(c, v, false);
    return ch && ch->shown.value_or(true);
}

void register_misc_types() {
    // A zone value holds its id: the current zone names itself as the server sent it, another (Me.ZoneBound) from
    // the client's zone table.
    Type& zone = const_cast<Type&>(*g.zone);
    auto current = [](const Context& c, const Value& v) { return c.conn && v.i == c.conn->zone_id(); };
    auto long_name = [current](const Context& c, const Value& v) -> V {
        if (!c.conn) return V::nil();
        return V::string(current(c, v) ? c.conn->world().zone_long_name : game::zone_long_name(static_cast<std::uint32_t>(v.i)));
    };
    zone.to_value = long_name;
    add(g.zone, "ID", [](const Context& c, const Value& v, std::string_view) { return c.conn ? V::integer(v.i) : V::nil(); });
    add(g.zone, "Name", [long_name](const Context& c, const Value& v, std::string_view) { return long_name(c, v); });
    add(g.zone, "ShortName", [current](const Context& c, const Value& v, std::string_view) -> V {
        if (!c.conn) return V::nil();
        return V::string(current(c, v) ? c.conn->world().zone_short_name : game::zone_short_name(static_cast<std::uint32_t>(v.i)));
    });

    Type& eq = const_cast<Type&>(*g.everquest);
    eq.to_value = [](const Context&, const Value&) { return V::string("EverQuest"); };
    add(g.everquest, "GameState", [](const Context& c, const Value&, std::string_view) -> V {
        if (!c.conn) return V::string("PRECHARSELECT");
        switch (c.conn->state()) {
        case net::ConnectionState::InZone:
        case net::ConnectionState::Camping:
        case net::ConnectionState::Zoning:
        case net::ConnectionState::ZoneConnecting:
        case net::ConnectionState::ZoneEntering: return V::string("INGAME");
        // A zone change passes through world: still in game, as the plugins' game state says.
        case net::ConnectionState::EnteringWorld:
            return V::string(c.conn->zone_reentry() ? "INGAME" : "CHARSELECT");
        case net::ConnectionState::CharacterSelect:
        case net::ConnectionState::Creating: return V::string("CHARSELECT");
        default: return V::string("PRECHARSELECT");
        }
    });
    add(g.everquest, "Server", [](const Context& c, const Value&, std::string_view) { return V::string(c.server_name); });
    add(g.everquest, "UIScale", [](const Context&, const Value&, std::string_view) { return V::number(1.0); });

    // MacroQuest.Path[name]: MQ's folders by name. "config" is the scripts' settings folder; so is "resources",
    // MQ's shared data folder, where scripts keep their databases (lazbis' lazbis.db). A script asking gets its own
    // folder in it (its mq.configDir), the only one its sandbox writes in (docs/plugins.md "Databases and files").
    // MQ's other names (root, macros, logs, plugins, ...) and no name answer nil until one is settled.
    // Hailstone.Path[name] is the same member under the client's own name.
    auto path = [](const Context& c, const Value&, std::string_view index) -> V {
        if (!iequals(index, "config") && !iequals(index, "resources")) return V::nil();
        if (c.caller_config_path)
            if (auto own = c.caller_config_path()) return V::string(std::move(*own));
        return c.config_path.empty() ? V::nil() : V::string(c.config_path);
    };
    add(g.macroquest, "Path", path);
    add(g.hailstone, "Path", path);
    // Members neither has are EverQuest's, as MQ's MacroQuest type passes them on (MQ2MacroQuestType::GetMember):
    // MacroQuest.Server is EverQuest.Server, the server the player logged in to; GameState too.
    const_cast<Type&>(*g.macroquest).parent = g.everquest;
    const_cast<Type&>(*g.hailstone).parent = g.everquest;
    // Build is MQ's build target, an int (BuildTarget: 1 Live, 2 Test, 3 Beta, 4 Emu), not a version: Hailstone is an
    // emulator client, so 4. E3 reads it as its MQBuild and takes any other value for live. BuildDate is the day the
    // client was built as yyyymmdd (MQ's is MQ2Main.dll's file date); Version Hailstone's release version
    // ("0.7.2-beta"), where MQ gives its own file version. BuildName is the build target's name
    // (GetBuildTargetName): "Emu" for 4; scripts test it to choose between Live's and the emulator's rules.
    for (const Type* t : {g.macroquest, g.hailstone}) {
        add(t, "Build", [](const Context&, const Value&, std::string_view) { return V::integer(4); });
        add(t, "BuildName", [](const Context&, const Value&, std::string_view) { return V::string("Emu"); });
        add(t, "BuildDate", [](const Context&, const Value&, std::string_view) { return V::integer(build_date()); });
        add(t, "Version", [](const Context&, const Value&, std::string_view) { return V::string(release_version()); });
    }
    add(g.hailstone, "NativeNameplateManager", [](const Context&, const Value&, std::string_view) {
        return V::boolean(true);
    });

    // Debuff (MQ2Debuffs' TLO, which E3 reads): i 0 the player, 1 the pet (debuff_counters). Its text is Count.
    Type& deb = const_cast<Type&>(*g.debuff);
    deb.to_value = [](const Context& c, const Value& v) { return V::integer(debuff_counters(c, v.i != 0).total()); };
    add(g.debuff, "Count", [](const Context& c, const Value& v, std::string_view) {
        return V::integer(debuff_counters(c, v.i != 0).total());
    });
    add(g.debuff, "Poisoned", [](const Context& c, const Value& v, std::string_view) {
        return V::integer(debuff_counters(c, v.i != 0).poison);
    });
    add(g.debuff, "Diseased", [](const Context& c, const Value& v, std::string_view) {
        return V::integer(debuff_counters(c, v.i != 0).disease);
    });
    add(g.debuff, "Cursed", [](const Context& c, const Value& v, std::string_view) {
        return V::integer(debuff_counters(c, v.i != 0).curse);
    });
    add(g.debuff, "Corrupted", [](const Context& c, const Value& v, std::string_view) {
        return V::integer(debuff_counters(c, v.i != 0).corruption);
    });
    // Silenced: TRUE while a buff silences (SPA 96, as Me.Silenced); E3 asks it before casting.
    add(g.debuff, "Silenced", [](const Context& c, const Value& v, std::string_view) {
        return V::boolean(debuff_has_effect(c, v.i != 0, 96));
    });

    // MQ's window type (MQ2WindowType.cpp) for a window and, through Child[name], one of its children: the value's
    // name is the window's, and a child's (i == 1) follows it after kChildMark. A child's members come from the
    // window's own state (Context::window_child: the stock windows' answers, with no drawing needed, so a client
    // without a UI answers alike); the methods act as they are read (Context::window_act).
    Type& win = const_cast<Type&>(*g.window);
    win.to_value = [](const Context& c, const Value& v) { return V::string(window_open_member(c, v) ? "TRUE" : "FALSE"); };
    add(g.window, "Open", [](const Context& c, const Value& v, std::string_view) { return V::boolean(window_open_member(c, v)); });
    add(g.window, "Name", [](const Context&, const Value& v, std::string_view) {
        return V::string(std::string(v.i == 1 ? child_part(v.s) : window_part(v.s)));
    });
    // Child[name]: MQ's GetChildItem finds it by its XML item name or ScreenID. Hailstone's windows key their
    // children by ScreenID (game::canonical_child maps the item names E3 sends); whether such a child exists is
    // not known here, so a name the window has no child for reads as one that shows nothing.
    add(g.window, "Child", [](const Context&, const Value& v, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        return V::object(g.window, 1, 0, std::string(window_part(v.s)) + kChildMark + std::string(index));
    });
    // Text: the child's text (MQ's GetWindowText, an STML box's text, a page's tab text); "" when it has none.
    add(g.window, "Text", [](const Context& c, const Value& v, std::string_view) -> V {
        auto ch = child_state(c, v, false);
        return ch ? V::string(ch->text.value_or(std::string())) : V::nil();
    });
    // Enabled: IsEnabled. A child the window leaves as its XML has it reads as enabled (most are; the XML's own
    // state is not read here).
    add(g.window, "Enabled", [](const Context& c, const Value& v, std::string_view) -> V {
        auto ch = child_state(c, v, false);
        return ch ? V::boolean(ch->enabled.value_or(true)) : V::nil();
    });
    // Value: a gauge's value, 0..1000 (CGaugeWnd LastFrameVal, the value it drew; here the value it is set to);
    // NULL for anything else.
    add(g.window, "Value", [](const Context& c, const Value& v, std::string_view) -> V {
        auto ch = child_state(c, v, false);
        return ch && ch->gauge ? V::number(*ch->gauge) : V::nil();
    });
    // List[row(,column)]: that cell's text; List[text(,column)]: the 1-based row whose cell holds the text
    // (MaybeExactCompare: "=text" the whole text, any case). The column is 1-based, 1 by default; one past the
    // list's columns, a row past its end or text in no row is NULL, as in MQ. The rows are the window's own, in
    // its order (the merchant's: as listselect counts them).
    add(g.window, "List", [](const Context& c, const Value& v, std::string_view index) -> V {
        auto ch = child_state(c, v, true);
        if (!ch || !ch->is_list || index.empty()) return V::nil();
        std::string_view key = index;
        int column = 0;
        if (const auto comma = index.find(','); comma != std::string_view::npos) {
            key = index.substr(0, comma);
            // Read wide and range-checked before it is narrowed: "-2147483648" or a column past int's range is no
            // overflow.
            const std::int64_t wanted = int64_from_text(index.substr(comma + 1), 0);
            const std::int64_t col = wanted < 1 ? 0 : wanted - 1;
            if (col >= ch->columns) return V::nil();
            column = static_cast<int>(col);
        }
        auto cell = [&](const std::vector<std::string>& row) -> std::optional<std::string_view> {
            if (static_cast<std::size_t>(column) >= row.size()) return std::nullopt;
            return std::string_view(row[static_cast<std::size_t>(column)]);
        };
        std::int64_t n = 0;
        if (parse_int(key, n)) {
            if (n < 1 || n > static_cast<std::int64_t>(ch->rows.size())) return V::nil();
            auto text = cell(ch->rows[static_cast<std::size_t>(n - 1)]);
            return text ? V::string(std::string(*text)) : V::nil();
        }
        for (std::size_t r = 0; r < ch->rows.size(); ++r) {
            auto text = cell(ch->rows[r]);
            if (!text) return V::nil(); // MQ stops at a row without that column
            if (maybe_exact_compare(*text, key)) return V::integer(static_cast<std::int64_t>(r) + 1);
        }
        return V::nil();
    });
    // The methods: MQ sends the click (SendWndClick2) or shows / hides the window (Show) as the member is read.
    auto method = [](const char* name, const char* action, bool on_window) {
        add(g.window, name, [action, on_window](const Context& c, const Value& v, std::string_view) -> V {
            if (!c.window_act) return V::nil();
            const std::string_view child = v.i == 1 && !on_window ? child_part(v.s) : std::string_view{};
            return V::boolean(c.window_act(window_part(v.s), child, action));
        });
    };
    method("LeftMouseUp", "leftmouseup", false);
    method("RightMouseUp", "rightmouseup", false);
    method("DoOpen", "doopen", true);
    method("DoClose", "doclose", true);

    Type& plug = const_cast<Type&>(*g.plugin);
    plug.to_value = [](const Context& c, const Value& v) {
        return plugin_answers(c, v.s) ? V::string(v.s) : V::nil();
    };
    add(g.plugin, "IsLoaded", [](const Context& c, const Value& v, std::string_view) {
        return V::boolean(plugin_answers(c, v.s));
    });
    add(g.plugin, "Name", [](const Context& c, const Value& v, std::string_view) {
        return plugin_answers(c, v.s) ? V::string(v.s) : V::nil();
    });

    // Time: the computer's local time (MQ's Time TLO); i = Unix seconds.
    auto tm_of = [](const Value& v) {
        std::time_t t = static_cast<std::time_t>(v.i);
        std::tm out{};
#ifdef _WIN32
        localtime_s(&out, &t);
#else
        localtime_r(&t, &out);
#endif
        return out;
    };
    Type& time = const_cast<Type&>(*g.time);
    time.to_value = [tm_of](const Context&, const Value& v) {
        std::tm t = tm_of(v);
        return V::string(std::format("{:02}:{:02}:{:02}", t.tm_hour, t.tm_min, t.tm_sec));
    };
    auto tf = [tm_of](const char* name, auto fn) {
        add(g.time, name, [tm_of, fn](const Context&, const Value& v, std::string_view) { return fn(tm_of(v)); });
    };
    tf("Hour", [](const std::tm& t) { return V::integer(t.tm_hour); });
    tf("Minute", [](const std::tm& t) { return V::integer(t.tm_min); });
    tf("Second", [](const std::tm& t) { return V::integer(t.tm_sec); });
    tf("Day", [](const std::tm& t) { return V::integer(t.tm_mday); });
    tf("Month", [](const std::tm& t) { return V::integer(t.tm_mon + 1); });
    tf("Year", [](const std::tm& t) { return V::integer(t.tm_year + 1900); });
    tf("DayOfWeek", [](const std::tm& t) { return V::integer(t.tm_wday + 1); });
    tf("Time24", [](const std::tm& t) { return V::string(std::format("{:02}:{:02}:{:02}", t.tm_hour, t.tm_min, t.tm_sec)); });
    tf("Date", [](const std::tm& t) { return V::string(std::format("{:02}/{:02}/{:04}", t.tm_mon + 1, t.tm_mday, t.tm_year + 1900)); });
    tf("SecondsSinceMidnight", [](const std::tm& t) { return V::integer(t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec); });
    add(g.time, "Night", [tm_of](const Context&, const Value& v, std::string_view) {
        std::tm t = tm_of(v);
        return V::boolean(t.tm_hour < 6 || t.tm_hour >= 19);
    });

    // GameTime: Norrath's clock, advancing between OP_TimeOfDay packets.
    Type& gt = const_cast<Type&>(*g.gametime);
    gt.to_value = [](const Context& c, const Value&) -> V {
        const auto t = c.conn ? c.conn->current_time_of_day() : std::nullopt;
        if (!t) return V::nil();
        return V::string(std::format("{:02}:{:02}", t->hour, t->minute));
    };
    auto gf = [](const char* name, auto fn) {
        add(g.gametime, name, [fn](const Context& c, const Value&, std::string_view) -> V {
            const auto t = c.conn ? c.conn->current_time_of_day() : std::nullopt;
            return t ? fn(*t) : V::nil();
        });
    };
    gf("Hour", [](const net::TimeOfDay& t) { return V::integer(t.hour); });
    gf("Minute", [](const net::TimeOfDay& t) { return V::integer(t.minute); });
    gf("Day", [](const net::TimeOfDay& t) { return V::integer(t.day); });
    gf("Month", [](const net::TimeOfDay& t) { return V::integer(t.month); });
    gf("Year", [](const net::TimeOfDay& t) { return V::integer(t.year); });
    gf("Night", [](const net::TimeOfDay& t) { return V::boolean(t.hour < 6 || t.hour >= 19); });
    gf("Time24", [](const net::TimeOfDay& t) { return V::string(std::format("{:02}:{:02}", t.hour, t.minute)); });
}

// ---------------------------------------------------------------- the members E3 reads (MacroQuest's meanings)

// A member of the player's character (Me.PctHPs and the like) read through the registry, for the group's sums.
V character_member(const Context& c, const char* name) {
    if (!c.conn || !c.conn->world().player()) return V::nil();
    auto it = g.character->members.find(name);
    return it == g.character->members.end() ? V::nil() : it->second(c, V::object(g.character, c.conn->world().player_id), {});
}

// The aggro meter's reading of entry `type` (net/aggro_packets.h: 0 the player, 1 the secondary, 2..6 the group,
// 7..26 the extended targets); 0 until the server sends one, as MQ's pAggroInfo reads.
V aggro_pct(const Context& c, int type) {
    if (!c.conn || type < 0 || type >= net::kAggroTypes) return V::integer(0);
    return V::integer(c.conn->aggro().pct[static_cast<std::size_t>(type)]);
}

// MQ's FindItemByID / FindItemByName over the carried items (worn, packs and their bags, the cursor): a number is an
// item id, "=name" the exact name, else part of the name.
std::optional<net::ItemSlot> find_carried(const Context& c, std::string_view index) {
    std::optional<net::ItemSlot> found;
    std::int64_t id = 0;
    const bool by_id = parse_int(index, id);
    // An id past uint32 is no item's (4294967296 + id would otherwise match id, -1 would match 0xffffffff).
    if (by_id && (id < 0 || id > std::numeric_limits<std::uint32_t>::max())) return std::nullopt;
    each_carried(c, [&](const net::ItemSlot& s, const net::Item& it) {
        if (by_id ? it.id == static_cast<std::uint32_t>(id) : item_name_matches(it, index)) {
            found = s;
            return true;
        }
        return false;
    });
    return found;
}

// The seconds until an item's click effect may be used again (GetItemTimer); nullopt without a click effect.
std::optional<std::int64_t> item_click_seconds(const Context& c, const net::Item& it) {
    if (!c.conn || !it.effects[net::kEffectClick].present()) return std::nullopt;
    const auto ready_at = static_cast<std::int64_t>(c.conn->item_recast_timer(&it));
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    return ready_at > now ? ready_at - now : 0;
}

// Each item in the general slots and their bags (MQ's InvSlot_FirstBagSlot .. the last), for StackCount and FreeStack.
template <typename F> void each_pack_item(const Context& c, F&& fn) {
    if (!c.conn) return;
    for (int s = net::kSlotGeneral1; s <= net::kSlotGeneral10; ++s) {
        const net::Item* it = c.conn->inventory().at(net::ItemSlot::possessions(static_cast<std::int16_t>(s)));
        if (!it) continue;
        if (it->is_bag()) {
            for (const auto& b : it->contents) fn(b.item);
        } else {
            fn(*it);
        }
    }
}

// The player's owned AA rank by name (dbstr type 1, or the name the windows show) or by its ability's group id.
const game::AltAbility* owned_aa(const Context& c, std::string_view index) {
    if (!c.conn || index.empty()) return nullptr;
    const auto& aa = c.conn->alt_adv();
    std::int64_t group = 0;
    if (parse_int(index, group)) // a group id past int32 is no group (it would wrap onto one)
        return group >= 0 && group <= std::numeric_limits<std::int32_t>::max()
                   ? aa.owned_rank(static_cast<std::int32_t>(group)) : nullptr;
    for (const auto& o : aa.owned) {
        const game::AltAbility* a = o.id ? aa.get(o.id) : nullptr;
        if (a && (iequals(c.conn->aa_name(*a), index) || iequals(c.conn->aa_display_name(*a), index))) return a;
    }
    return nullptr;
}

// The AltAbility TLO's ability. A number is its group id: the first rank of that group the table holds, in rank id
// order (MQ: the first in its table's order, with no level). A name (any case, as owned_aa matches it): the
// player's own rank of it when they have one, else the first rank the table holds. MQ asks the game for a name's
// "level appropriate" rank (AltAdvManager::GetAAById with the player's level), which is not decoded
// (docs/unknowns.md); the owned rank is the one the player casts.
const game::AltAbility* any_aa(const Context& c, std::string_view index) {
    if (!c.conn || index.empty()) return nullptr;
    const auto& aa = c.conn->alt_adv();
    std::int64_t group = 0;
    if (parse_int(index, group)) {
        for (const auto& [id, a] : aa.table)
            if (a.group == group) return &a;
        return nullptr;
    }
    if (const game::AltAbility* own = owned_aa(c, index)) return own;
    for (const auto& [id, a] : aa.table)
        if (iequals(c.conn->aa_name(a), index) || iequals(c.conn->aa_display_name(a), index)) return &a;
    return nullptr;
}

// MQ's IsSpellTooPowerful with the player casting on `target`.
bool spell_too_powerful(const Context& c, const game::Spawn& target, const game::SpellData& s) {
    const game::Spawn* caster = me(c);
    if (!caster || caster->id == target.id) return false;
    if (s.target_type == 6 || s.spell_type == 0 || s.duration_formula == 0) return false; // self, detrimental, instant
    const std::uint8_t level = s.level_needed(caster->class_id);
    if (level == 0 || level > 254) return false;
    int target_level = target.level;
    if (target.is_npc && target.pet_owner_id)
        if (const game::Spawn* master = spawn_of(c, target.pet_owner_id)) target_level = master->level;
    if (level > 65 && target_level < 61) return true;
    return level > 50 && target_level < level / 2 + 15;
}

// MQ's GetMeleeSpeedPctFromSpell(spell, increase): the haste (increase) or slow of the spell's first SPA 11 above
// (below) 100%, at the player's level. Hailstone leaves out MQ's look into a triggered spell's effects.
std::int64_t melee_speed_pct(const Context& c, const game::SpellData& s, bool increase) {
    for (std::size_t e = 0; e < s.effect.size(); ++e) {
        if (s.effect[e] != 11) continue;
        const std::int64_t base = std::int64_t{s.base[e]} - 100;
        if (increase ? base <= 0 : base >= 0) continue;
        int min_level = 255;
        for (std::uint8_t l : s.class_level)
            if (l < min_level) min_level = l;
        const int level = c.conn ? c.conn->player_status().level : 1;
        return std::llabs(game::spell_calc_value(s.formula[e], s.base[e] - 100, s.max[e] - 100, 0,
                                                 min_level == 255 ? 1 : min_level, level));
    }
    return 0;
}
std::int64_t slow_pct(const Context& c, const game::SpellData& s) { return melee_speed_pct(c, s, false); }

void register_e3_members() {
    // ---- Me
    const_cast<Type*>(g.character)->members["Endurance"] = g.character->members.at("CurrentEndurance"); // MQ's old name
    me_member("PctAggro", [](const Context& ctx, const GameConnection&, std::string_view) { return aggro_pct(ctx, net::kAggroPlayer); });
    me_member("SecondaryPctAggro", [](const Context& ctx, const GameConnection&, std::string_view) {
        return aggro_pct(ctx, net::kAggroSecondary);
    });
    me_member("XTargetSlots", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(static_cast<std::int64_t>(c.xtargets().slots.size()));
    });
    me_member("AutoFire", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.auto_fire()); });
    me_member("AAPointsTotal", [](const Context&, const GameConnection& c, std::string_view) -> V {
        return c.profile() ? V::integer(std::int64_t{c.profile()->aa_points} + c.profile()->aa_points_spent) : V::nil();
    });
    me_member("AAPointsAssigned", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.alt_adv().assigned[0]);
    });
    // MQ: the time left on the cast bar.
    me_member("CastTimeLeft", [](const Context&, const GameConnection& c, std::string_view) {
        const auto& cast = c.spell_state().casting;
        const std::int64_t left = cast.eta_ms ? cast.eta_ms - GameConnection::now_ms() : 0;
        return V::object(g.timestamp, std::max<std::int64_t>(left, 0));
    });
    // MQ's GemTimer: the longer of the gem's own recast and the spell's linked reuse timer. MQ answers the whole
    // recast instead of what is left for a timer it has just seen change; here it is always what is left.
    me_member("GemTimer", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        const auto& st = c.spell_state();
        std::int64_t n = 0;
        int gem = -1;
        if (parse_int(index, n)) {
            if (n >= 1 && n <= game::kSpellGems) gem = static_cast<int>(n) - 1; // as SpellReady (2147483648 is no gem)
        } else {
            for (int i = 0; i < game::kSpellGems && gem < 0; ++i) {
                const game::SpellData* s = spell_data(ctx, st.gems[static_cast<std::size_t>(i)].spell);
                if (s && iequals(s->name, index)) gem = i;
            }
        }
        if (gem < 0 || gem >= game::kSpellGems) return V::nil();
        const game::SpellData* s = spell_data(ctx, st.gems[static_cast<std::size_t>(gem)].spell);
        if (!s) return V::nil();
        const std::int64_t now = GameConnection::eq_time();
        std::int64_t left = std::max<std::int64_t>(std::int64_t{st.gems[static_cast<std::size_t>(gem)].ready} - now, 0);
        const int linked = s->reuse_timer_index;
        if (linked > 0 && linked < static_cast<int>(st.linked_ready.size())) {
            const auto fast = static_cast<std::int64_t>(std::time(nullptr));
            const std::int64_t ready = st.linked_ready[static_cast<std::size_t>(linked)];
            if (ready > fast) left = std::max(left, (ready - fast) * 1000);
        }
        return V::object(g.timestamp, left);
    });
    // MQ's ItemReady: the carried item has a click effect whose timer has run out.
    me_member("ItemReady", [](const Context& ctx, const GameConnection& c, std::string_view index) {
        auto at = find_carried(ctx, index);
        const net::Item* it = at ? c.inventory().at(*at) : nullptr;
        auto secs = it ? item_click_seconds(ctx, *it) : std::nullopt;
        return V::boolean(secs && *secs == 0);
    });
    // MQ: Ability[name] is whether the player has the skill (an activatable one, as AbilityReady finds it).
    me_member("Ability", [](const Context& ctx, const GameConnection&, std::string_view index) {
        return V::boolean(ability(ctx, AbilityKind::Skill, index).has_value());
    });
    // MQ: CombatAbility[#] is the spell of the player's n-th combat ability, CombatAbility[name] its number.
    me_member("CombatAbility", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        constexpr int kCombatAbilities = 300; // PcProfile's list (the profile ends sooner when it is shorter)
        std::int64_t n = 0;
        if (parse_int(index, n)) return n < 1 || n > kCombatAbilities ? V::nil() : spell_value(ctx, c.combat_ability(static_cast<std::int32_t>(n - 1)));
        for (int i = 0; i < kCombatAbilities; ++i) {
            const game::SpellData* s = spell_data(ctx, c.combat_ability(i));
            if (s && iequals(s->name, index)) return V::integer(i + 1);
        }
        return V::nil();
    });
    // MQ reads the Combat Abilities window's effect label: the discipline in the last buff slot.
    me_member("ActiveDisc", [](const Context& ctx, const GameConnection& c, std::string_view) -> V {
        if (!c.discipline_active()) return V::nil();
        return spell_value(ctx, c.spell_state().buffs[game::kBuffSlots - 1].spell);
    });
    me_member("AltAbility", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        const game::AltAbility* a = owned_aa(ctx, index);
        return a ? V::object(g.altability, a->id) : V::nil();
    });

    // ---- altability (MQ2AltAbilityType): its plain value is the ability's group id
    Type& aa = const_cast<Type&>(*g.altability);
    auto aa_of = [](const Context& c, const Value& v) -> const game::AltAbility* {
        return c.conn ? c.conn->alt_adv().get(static_cast<std::uint32_t>(v.i)) : nullptr;
    };
    aa.to_value = [aa_of](const Context& c, const Value& v) {
        const game::AltAbility* a = aa_of(c, v);
        return a ? V::integer(a->group) : V::nil();
    };
    auto aam = [aa_of](const char* name, auto fn) {
        add(g.altability, name, [aa_of, fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::AltAbility* a = aa_of(c, v);
            return a ? fn(c, *a, index) : V::nil();
        });
    };
    aam("ID", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.group); });
    aam("GroupID", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.group); });
    aam("Name", [](const Context& c, const game::AltAbility& a, std::string_view) {
        std::string n = c.conn->aa_name(a);
        return V::string(n.empty() ? c.conn->aa_display_name(a) : n);
    });
    aam("Description", [](const Context& c, const game::AltAbility& a, std::string_view) -> V {
        std::string d = c.conn->aa_description(a);
        return d.empty() ? V::nil() : V::string(std::move(d));
    });
    aam("Rank", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.rank); });
    aam("MaxRank", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.max_rank); });
    aam("ReuseTime", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.refresh); });
    aam("Cost", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.cost); });
    aam("MinLevel", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.level_req); });
    aam("Type", [](const Context&, const game::AltAbility& a, std::string_view) { return V::integer(a.type); });
    aam("Passive", [](const Context&, const game::AltAbility& a, std::string_view) { return V::boolean(!a.activated()); });
    aam("Spell", [](const Context& c, const game::AltAbility& a, std::string_view) -> V {
        return a.spell > 0 ? spell_value(c, static_cast<std::uint32_t>(a.spell)) : V::nil();
    });

    // ---- ticks (MQ2TicksType): a timestamp whose plain value is ticks
    Type& ticks = const_cast<Type&>(*g.ticks);
    ticks.parent = g.timestamp;
    ticks.to_value = [](const Context&, const Value& v) { return V::integer(v.i / 6000); };

    // ---- spell
    auto sm = [](const char* name, auto fn) {
        add(g.spell, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::SpellData* s = spell_data(c, v.i);
            return s ? fn(c, *s, index) : V::nil();
        });
    };
    sm("Description", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn) return V::nil();
        std::string d = c.conn->strings().db_string(static_cast<std::uint32_t>(s.description_id), 6);
        return d.empty() ? V::nil() : V::string(std::move(d));
    });
    sm("Subcategory", [](const Context& c, const game::SpellData& s, std::string_view) {
        std::string d = c.conn && s.subcategory > 0 ? c.conn->strings().db_string(static_cast<std::uint32_t>(s.subcategory), 5)
                                                    : std::string();
        return V::string(d.empty() ? "Unknown" : d);
    });
    sm("SubcategoryID", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.subcategory); });
    sm("DurationWindow", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.duration_window ? 1 : 0); });
    sm("EnduranceCost", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.endurance_cost); });
    sm("Dispellable", [](const Context&, const game::SpellData& s, std::string_view) { return V::boolean(!s.no_dispell); });
    sm("MyRange", [](const Context& c, const game::SpellData& s, std::string_view) {
        return V::number(s.range + (c.conn ? static_cast<float>(c.conn->spell_range_focus(s)) : 0.0f));
    });
    sm("Base", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!parse_int(index, n) || n < 1 || n > static_cast<std::int64_t>(s.base.size())) return V::nil();
        return V::integer(s.base[static_cast<std::size_t>(n - 1)]);
    });
    sm("SlowPct", [](const Context& c, const game::SpellData& s, std::string_view) { return V::integer(slow_pct(c, s)); });
    // MQ's WillLand: FindAffectSlot's slot + 1 on the player's buffs (0: it would not land).
    sm("WillLand", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn) return V::nil();
        return V::integer(c.conn->spell_landing_slot(s.id) + 1);
    });
    // MQ's StacksWith[name]: WillStackWith(this, that): it would land over a buff of that spell alone.
    sm("StacksWith", [](const Context& c, const game::SpellData& s, std::string_view index) -> V {
        if (!c.conn || index.empty()) return V::nil();
        const game::SpellData* other = c.conn->spell_table().find_by_name(index);
        if (!other) {
            std::int64_t id = 0;
            if (parse_int(index, id)) other = spell_data(c, id);
        }
        if (!other) return V::nil();
        return V::boolean(c.conn->spell_landing_slot(s.id, other->id) != -1);
    });
    // MQ's StacksTarget: not too powerful for the target, and stacking with each buff the target is known to have.
    sm("StacksTarget", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn) return V::nil();
        const game::Spawn* t = spawn_of(c, c.conn->world().target_id);
        if (!t) return V::nil();
        if (spell_too_powerful(c, *t, s)) return V::boolean(false);
        for (const auto& b : spawn_buffs(c, *t)) {
            const game::SpellData* d = spell_data(c, b.buff->spell);
            if (d && c.conn->spell_landing_slot(s.id, d->id) == -1) return V::boolean(false);
        }
        return V::boolean(true);
    });
    // MQ's WillLandPet: 0 when a pet buff will not stack with it, else the first empty pet buff slot + 1 (the
    // buffs after that slot are not looked at, as in MQ). Without a pet, 0.
    sm("WillLandPet", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn) return V::nil();
        std::vector<std::pair<std::uint32_t, std::uint32_t>> buffs; // slot, spell
        for (const auto& [slot, b] : c.conn->pet_buffs())
            if (!b.empty()) buffs.emplace_back(slot, b.spell);
        std::sort(buffs.begin(), buffs.end());
        std::uint32_t next = 0;
        for (const auto& [slot, spell] : buffs) {
            if (slot != next) break; // an empty slot before this one
            if (c.conn->spell_landing_slot(s.id, spell) == -1) return V::integer(0);
            ++next;
        }
        return V::integer(std::int64_t{next} + 1);
    });

    // ---- item
    auto im = [](const char* name, auto fn) {
        add(g.item, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const net::Item* it = item_of(c, v);
            return it ? fn(c, v, *it, index) : V::nil();
        });
    };
    im("NoTrade", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.no_trade()); });
    im("Tradeskills", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.tradeskills != 0); });
    im("Clicky", [](const Context& c, const Value&, const net::Item& it, std::string_view) -> V {
        const auto& e = it.effects[net::kEffectClick];
        return e.present() ? spell_value(c, static_cast<std::uint32_t>(e.effect)) : V::nil();
    });
    // MQ's CastTime (ItemMembers::CastTime): the click effect's cast time, a timestamp (milliseconds); NULL without a
    // click effect. (A negative one from a server is 0.)
    im("CastTime", [](const Context&, const Value&, const net::Item& it, std::string_view) -> V {
        const auto& e = it.effects[net::kEffectClick];
        return e.present() ? V::object(g.timestamp, std::max<std::int64_t>(e.cast_time(), 0)) : V::nil();
    });
    // MQ's Spell (ItemMembers::Spell): the first of the click, scroll, proc, focus and worn effects whose spell the
    // table has (GetSpellByID), NULL when none. The order and the skipping of an id the table lacks are not checked
    // against MacroQuest (docs/unknowns.md "Item.Spell's order").
    im("Spell", [](const Context& c, const Value&, const net::Item& it, std::string_view) -> V {
        for (auto kind : {net::kEffectClick, net::kEffectScroll, net::kEffectProc, net::kEffectFocus, net::kEffectWorn}) {
            const auto& e = it.effects[kind];
            if (!e.present()) continue;
            if (V spell = spell_value(c, static_cast<std::uint32_t>(e.effect)); !spell.is_nil()) return spell;
        }
        return V::nil();
    });
    // MQ's EffectType: the first of scroll, click (worn / inventory), worn or focus, combat.
    im("EffectType", [](const Context&, const Value&, const net::Item& it, std::string_view) -> V {
        if (it.effects[net::kEffectScroll].present()) return V::string("Spell Scroll");
        if (it.effects[net::kEffectClick].present()) {
            switch (it.effects[net::kEffectClick].type) {
            case 4: return V::string("Click Worn");
            case 1:
            case 5: return V::string("Click Inventory");
            default: return V::string("Click Unknown");
            }
        }
        if (it.effects[net::kEffectFocus].present() || it.effects[net::kEffectWorn].present()) return V::string("Worn");
        if (it.effects[net::kEffectProc].present()) return V::string("Combat");
        return V::nil();
    });
    // MQ's Timer: ticks until the click effect is ready, rounded up; 0 for one without a recast; NULL without one.
    im("Timer", [](const Context& c, const Value&, const net::Item& it, std::string_view) -> V {
        auto secs = item_click_seconds(c, it);
        return secs ? V::object(g.ticks, (*secs + 5) / 6 * 6000) : V::nil();
    });
    im("StackCount", [](const Context& c, const Value&, const net::Item& it, std::string_view) {
        std::int64_t n = 0;
        if (it.stackable())
            each_pack_item(c, [&](const net::Item& o) {
                if (o.id == it.id) n += o.stack_count;
            });
        return V::integer(n);
    });
    im("FreeStack", [](const Context& c, const Value&, const net::Item& it, std::string_view) {
        std::int64_t n = 0;
        if (it.stackable())
            each_pack_item(c, [&](const net::Item& o) {
                if (o.id == it.id) n += std::max<std::int64_t>(std::int64_t{o.max_stack} - o.stack_count, 0);
            });
        return V::integer(n);
    });
    // MQ's WornSlot[n]: the n-th slot the item may be worn in; WornSlot[name]: whether it may be worn there.
    im("WornSlot", [](const Context&, const Value&, const net::Item& it, std::string_view index) -> V {
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1) return V::nil();
            for (int bit = 0; bit < 32; ++bit)
                if ((it.equip_slots & (1u << bit)) && --n == 0) return V::integer(bit);
            return V::nil();
        }
        const int slot = slot_by_name(index);
        return V::boolean(slot >= 0 && slot < 32 && (it.equip_slots & (1u << slot)));
    });
    im("ItemLink", [](const Context& c, const Value&, const net::Item& it, std::string_view index) {
        std::string link = game::make_item_link(it, c.conn->server_ext().wide_item_links(*c.conn));
        // Without CLICKABLE, the link's text without the \x12 tags around it (MQ's GetItemLink).
        if (!iequals(index, "CLICKABLE") && link.size() >= 2 && link.front() == '\x12' && link.back() == '\x12')
            link = link.substr(1, link.size() - 2);
        return V::string(std::move(link));
    });
    // The augment sockets of a common item: Augs counts the visible ones, AugSlot[n] is socket n.
    im("Augs", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        std::int64_t n = 0;
        if (it.item_class == 0)
            for (const auto& s : it.aug_sockets) n += s.type != 0 && s.visible;
        return V::integer(n);
    });
    im("AugSlot", [](const Context&, const Value& v, const net::Item& it, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!parse_int(index, n) || n < 1 || n > static_cast<std::int64_t>(it.aug_sockets.size()) || it.item_class != 0)
            return V::nil();
        net::ItemSlot at = unpack_slot(v.i);
        if (at.aug >= 0) return V::nil(); // an augment has no sockets
        at.aug = static_cast<std::int16_t>(n - 1);
        return V::object(g.aug, pack_slot(at));
    });

    // ---- augtype (MQ2AugType): a socket; its plain value is the augment's name
    Type& aug = const_cast<Type&>(*g.aug);
    aug.to_value = [](const Context& c, const Value& v) {
        const net::Item* it = item_of(c, v);
        return it ? V::string(it->name) : V::nil();
    };
    auto socket_of = [](const Context& c, const Value& v) -> const net::Item::AugSocket* {
        net::ItemSlot at = unpack_slot(v.i);
        const std::int16_t n = at.aug;
        at.aug = -1;
        const net::Item* host = item_of(c, V::object(g.item, pack_slot(at))); // a corpse's item too
        return host && n >= 0 && n < static_cast<std::int16_t>(host->aug_sockets.size())
                   ? &host->aug_sockets[static_cast<std::size_t>(n)] : nullptr;
    };
    add(g.aug, "Name", [](const Context& c, const Value& v, std::string_view) -> V {
        const net::Item* it = item_of(c, v);
        return it ? V::string(it->name) : V::nil();
    });
    add(g.aug, "Item", [](const Context& c, const Value& v, std::string_view) -> V {
        return item_of(c, v) ? V::object(g.item, v.i) : V::nil();
    });
    add(g.aug, "Empty", [](const Context& c, const Value& v, std::string_view) { return V::boolean(item_of(c, v) == nullptr); });
    add(g.aug, "Slot", [](const Context&, const Value& v, std::string_view) { return V::integer(unpack_slot(v.i).aug + 1); });
    add(g.aug, "Type", [socket_of](const Context& c, const Value& v, std::string_view) -> V {
        const auto* s = socket_of(c, v);
        return s ? V::integer(s->type) : V::nil();
    });
    add(g.aug, "Visible", [socket_of](const Context& c, const Value& v, std::string_view) -> V {
        const auto* s = socket_of(c, v);
        return s ? V::boolean(s->visible != 0) : V::nil();
    });

    // ---- spawns
    spawn_member("Aggressive", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::boolean((s.player_state & 0xcu) != 0); // PlayerState 4 or 8, as MQ tests it
    });
    spawn_member("Primary", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.appearance.material[7]); });
    spawn_member("Secondary", [](const Context&, const game::Spawn& s, std::string_view) { return V::integer(s.appearance.material[8]); });
    // Equipment[slot]: the model id worn in a slot (MQ2SpawnType's Equipment, Equipment.Item[n].ID), 0 when bare. The
    // slot is 0..8 or szEquipmentSlot's name; a number is read as MQ reads it (IsNumber, then GetIntFromString's
    // leading digits: "1.5" is 1, ".5" is 0). No index, another name or a slot past 8 is NULL, as in MQ, and so is a
    // negative one, which MQ reads from before its array.
    spawn_member("Equipment", [](const Context&, const game::Spawn& s, std::string_view index) -> V {
        static constexpr std::string_view kSlots[] = {"head", "chest", "arms", "wrists", "hands",
                                                      "legs", "feet", "primary", "offhand"};
        std::string_view text = index; // (trimmed of spaces, as GetIntFromString trims)
        while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
        if (text.empty()) return V::nil();
        double number = 0;
        if (parse_float(text, number)) {
            int slot = 0;
            std::from_chars(text.data(), text.data() + text.size(), slot);
            if (slot < 0 || slot >= static_cast<int>(std::size(kSlots))) return V::nil();
            return V::integer(s.appearance.material[static_cast<std::size_t>(slot)]);
        }
        for (std::size_t slot = 0; slot < std::size(kSlots); ++slot)
            if (iequals(text, kSlots[slot])) return V::integer(s.appearance.material[slot]);
        return V::nil();
    });
    spawn_member("Body", [](const Context&, const game::Spawn& s, std::string_view) { return V::object(g.body, s.body_type); });
    Type& body = const_cast<Type&>(*g.body);
    auto body_name = [](std::int64_t id) -> V {
        if (id < 0 || id >= static_cast<std::int64_t>(std::size(game::szBodyType))) return V::nil();
        return V::string(std::string(game::szBodyType[static_cast<std::size_t>(id)]));
    };
    body.to_value = [body_name](const Context&, const Value& v) { return body_name(v.i); };
    add(g.body, "ID", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.body, "Name", [body_name](const Context&, const Value& v, std::string_view) { return body_name(v.i); });

    // ---- target (MQ2TargetType) and xtarget (MQ2XTargetType): a spawn with the aggro meter's readings
    const_cast<Type&>(*g.target).parent = g.spawn;
    add(g.target, "PctAggro", [](const Context& c, const Value&, std::string_view) { return aggro_pct(c, net::kAggroPlayer); });
    add(g.target, "SecondaryPctAggro", [](const Context& c, const Value&, std::string_view) {
        return aggro_pct(c, net::kAggroSecondary);
    });
    add(g.target, "SecondaryAggroPlayer", [](const Context& c, const Value&, std::string_view) -> V {
        return c.conn && c.conn->aggro().secondary_id ? spawn_value(spawn_of(c, c.conn->aggro().secondary_id)) : V::nil();
    });
    // Target.AggroHolder: the target's current target, the spawn holding its aggro (MQ's documented meaning), from
    // the aggro meter while it is on the target. EQEmu (Client::ProcessAggroMeter, HateList::GetHateRatio) sends:
    // with the player as the NPC's target, the player's percent exactly 100 and the secondary's (the next on the
    // list) its hate over the player's; otherwise the secondary is the NPC's target at exactly 100 and the player's
    // percent its hate over that target's, which may pass 100 before the NPC turns. So the player holds it when its
    // percent is 100 and the secondary's is not; with both at 100 (equal hate) the meter cannot tell, and the
    // target's target the server last sent (OP_TargetHoTT) decides when it is one of the two, else NULL. NULL while
    // the meter is on another spawn or has not sent the player's percent. (MQ's code reads the meter's secondary
    // label, AggroMostHatedNameNoLock, which names the next on the list while the player holds aggro.)
    add(g.target, "AggroHolder", [](const Context& c, const Value& v, std::string_view) -> V {
        if (!c.conn) return V::nil();
        const auto& a = c.conn->aggro();
        const std::uint32_t meter = a.lock_id ? a.lock_id : a.target_id;
        if (meter == 0 || static_cast<std::int64_t>(meter) != v.i || !a.received[net::kAggroPlayer]) return V::nil();
        const game::Spawn* player = me(c);
        const game::Spawn* secondary = a.secondary_id ? spawn_of(c, a.secondary_id) : nullptr;
        const bool player_at_100 = a.pct[net::kAggroPlayer] == 100;
        const bool secondary_at_100 = secondary && a.received[net::kAggroSecondary] && a.pct[net::kAggroSecondary] == 100;
        if (player_at_100 && secondary_at_100) {
            const std::uint32_t tot = c.conn->target_of_target();
            if (player && tot == player->id) return spawn_value(player);
            if (tot == secondary->id) return spawn_value(secondary);
            return V::nil();
        }
        if (player_at_100) return spawn_value(player);
        return spawn_value(secondary);
    });
    const_cast<Type&>(*g.xtarget).parent = g.spawn;
    add(g.xtarget, "PctAggro", [](const Context& c, const Value& v, std::string_view) {
        return aggro_pct(c, net::kAggroXTarget1 + static_cast<int>(v.f));
    });

    // ---- group
    // Present: the members other than the player whose spawn is in the zone.
    add(g.group, "Present", [](const Context& c, const Value&, std::string_view) {
        auto members = group_members(c);
        std::int64_t n = 0;
        for (std::size_t i = 1; i < members.size(); ++i)
            if (members[i] && spawn_named(c, members[i]->name)) ++n;
        return V::integer(n);
    });
    // Injured[pct] and LowMana[pct]: the members in the zone (the player too) with HP or mana above 0 and under it.
    auto count_under = [](const char* mine, bool hp) {
        return [mine, hp](const Context& c, const Value&, std::string_view index) {
            std::int64_t threshold = 0, n = 0;
            if (!parse_int(index, threshold) || threshold == 0) return V::integer(0);
            auto members = group_members(c);
            for (std::size_t i = 0; i < members.size(); ++i) {
                std::int64_t pct = -1;
                if (i == 0) {
                    V v = character_member(c, mine);
                    if (v.kind == Value::Kind::Int) pct = v.i;
                } else if (members[i] && !members[i]->offline) {
                    const game::Spawn* s = spawn_named(c, members[i]->name);
                    if (s && hp) {
                        pct = s->hp_percent;
                    } else if (s) {
                        const auto& m = c.conn->group().mana_percent;
                        if (auto it = m.find(s->id); it != m.end()) pct = it->second;
                    }
                }
                if (pct > 0 && pct < threshold) ++n;
            }
            return V::integer(n);
        };
    };
    add(g.group, "Injured", count_under("PctHPs", true));
    add(g.group, "LowMana", count_under("PctMana", false));
    add(g.member, "PctAggro", [](const Context& c, const Value& v, std::string_view) -> V {
        if (v.i < 0 || v.i >= 6) return V::nil();
        return aggro_pct(c, v.i == 0 ? net::kAggroPlayer : net::kAggroGroup1 + static_cast<int>(v.i) - 1);
    });

    // The rest of MQ2GroupType and MQ2GroupMemberType. A member's spawn: the player's own, else the one of its name
    // in the zone (a corpse is none).
    auto member_spawn = [](const Context& c, std::size_t i, const game::GroupMember* m) -> const game::Spawn* {
        if (i == 0) return me(c);
        return m ? spawn_named(c, m->name) : nullptr;
    };
    // AnyoneMissing: a member other than the player offline, or not in the zone, or only a corpse here.
    add(g.group, "AnyoneMissing", [member_spawn](const Context& c, const Value&, std::string_view) -> V {
        auto members = group_members(c);
        if (members.empty()) return V::nil();
        for (std::size_t i = 1; i < members.size(); ++i)
            if (members[i] && (members[i]->offline || !member_spawn(c, i, members[i]))) return V::boolean(true);
        return V::boolean(false);
    });
    // MercenaryCount and the four by role (GetGroupMercenaryCount): the mercenaries in the zone of any class, or a
    // warrior (tank), cleric (healer), rogue (melee), wizard (caster), as MQ's class masks pick them.
    auto merc_count = [member_spawn](int wanted_class) {
        return [member_spawn, wanted_class](const Context& c, const Value&, std::string_view) -> V {
            auto members = group_members(c);
            if (members.empty()) return V::nil();
            std::int64_t n = 0;
            for (std::size_t i = 1; i < members.size(); ++i) {
                if (!members[i] || !members[i]->merc) continue;
                const game::Spawn* s = member_spawn(c, i, members[i]);
                if (s && (wanted_class == 0 || s->class_id == wanted_class)) ++n;
            }
            return V::integer(n);
        };
    };
    add(g.group, "MercenaryCount", merc_count(0));
    add(g.group, "TankMercCount", merc_count(game::Warrior));
    add(g.group, "HealerMercCount", merc_count(game::Cleric));
    add(g.group, "MeleeMercCount", merc_count(game::Rogue));
    add(g.group, "CasterMercCount", merc_count(game::Wizard));
    // AvgHPs: the player's HP percent and each other member's in the zone, averaged; 100 when they add up to 0.
    // A deliberate difference from MQ, whose player term is (current / max) * 100 in whole numbers (0 unless the
    // player is at full HP): here it is the player's percent.
    add(g.group, "AvgHPs", [member_spawn](const Context& c, const Value&, std::string_view) -> V {
        auto members = group_members(c);
        if (members.empty()) return V::nil();
        std::int64_t total = 0, count = 1;
        if (V mine = character_member(c, "PctHPs"); mine.kind == Value::Kind::Int) total = mine.i;
        for (std::size_t i = 1; i < members.size(); ++i) {
            if (!members[i]) continue;
            if (const game::Spawn* s = member_spawn(c, i, members[i])) {
                total += s->hp_percent;
                ++count;
            }
        }
        return V::integer(total != 0 ? total / count : 100);
    });
    // Cleric: the first member who is a player cleric in the zone (the player too), as a spawn.
    add(g.group, "Cleric", [member_spawn](const Context& c, const Value&, std::string_view) -> V {
        auto members = group_members(c);
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (members[i] && members[i]->merc) continue;
            const game::Spawn* s = member_spawn(c, i, members[i]);
            if (s && s->class_id == game::Cleric) return spawn_value(s);
        }
        return V::nil();
    });
    // MarkNpc: the member the leader delegated Mark NPC to (OP_DelegateAbility; Leadership::group_marker). MQ reads
    // a group role bit that RoF2's group roles (1..3: tank, assist, puller) do not have; the delegated marker is
    // RoF2's nearest (docs/unknowns.md "Group.MarkNpc and MasterLooter").
    auto is_marker = [member_spawn](const Context& c, std::size_t i, const game::GroupMember* m) {
        const game::Spawn* s = member_spawn(c, i, m);
        return s && c.conn && c.conn->leadership().group_marker != 0 && s->id == c.conn->leadership().group_marker;
    };
    add(g.group, "MarkNpc", [is_marker](const Context& c, const Value&, std::string_view) -> V {
        auto members = group_members(c);
        for (std::size_t i = 0; i < members.size(); ++i)
            if (is_marker(c, i, members[i])) return member_value(c, static_cast<int>(i));
        return V::nil();
    });
    add(g.member, "MarkNpc", [is_marker](const Context& c, const Value& v, std::string_view) -> V {
        auto members = group_members(c);
        if (v.i < 0 || v.i >= static_cast<std::int64_t>(members.size())) return V::nil();
        const auto i = static_cast<std::size_t>(v.i);
        return V::boolean(is_marker(c, i, members[i]));
    });
    // MasterLooter: RoF2's group has no master looter (CGroupBase_SetMemberRole takes roles 1..3 only), so no
    // member is one (docs/unknowns.md "Group.MarkNpc and MasterLooter").
    add(g.group, "MasterLooter", [](const Context&, const Value&, std::string_view) { return V::nil(); });
    add(g.member, "MasterLooter", [](const Context& c, const Value& v, std::string_view) -> V {
        auto members = group_members(c);
        if (v.i < 0 || v.i >= static_cast<std::int64_t>(members.size())) return V::nil();
        return V::boolean(false);
    });
    // Present: the member's spawn is in the zone (the player always).
    add(g.member, "Present", [member_spawn](const Context& c, const Value& v, std::string_view) -> V {
        auto members = group_members(c);
        if (v.i < 0 || v.i >= static_cast<std::int64_t>(members.size())) return V::nil();
        const auto i = static_cast<std::size_t>(v.i);
        return V::boolean(member_spawn(c, i, members[i]) != nullptr);
    });
    // MouseOver: the member whose Group window gauge the mouse is over. The TLOs cannot see the UI's hover, so it
    // is NULL, as MQ's is with the mouse anywhere else.
    add(g.group, "MouseOver", [](const Context&, const Value&, std::string_view) { return V::nil(); });
}

// ---------------------------------------------------------------- Raid, Corpse and more of Me (MacroQuest's meanings)

// A raid member by its value's name (the members' list moves as the raid changes; the name stays).
const game::RaidMember* raid_member_of(const Context& c, const Value& v) {
    if (!c.conn || !c.conn->raid().active) return nullptr;
    for (const auto& m : c.conn->raid().members)
        if (iequals(m.name, v.s)) return &m;
    return nullptr;
}

V raid_member_value(const game::RaidMember& m, std::size_t index) {
    return V::object(g.raidmember, static_cast<std::int64_t>(index) + 1, 0, m.name);
}

// The open loot window's corpse session, or null.
const net::GameConnection::LootSession* open_loot(const Context& c) {
    if (!c.conn) return nullptr;
    const auto& l = c.conn->loot_session();
    return l && l->open ? &*l : nullptr;
}

// The spell's counter effects (SPA 35, 36, 116, 369; game/counter_spas.h): MQ's CounterType names the last, its
// CounterNumber is the first one's base.
const char* counter_name(std::int32_t spa) {
    switch (spa) {
    case 35: return "Disease";
    case 36: return "Poison";
    case 116: return "Curse";
    case 369: return "Corruption";
    default: return nullptr;
    }
}

void register_e3_members2() {
    // ---- raid (MQ2RaidType): always there; its plain value is NULL, as MQ's
    Type& raid = const_cast<Type&>(*g.raid);
    raid.to_value = [](const Context&, const Value&) { return V::nil(); };
    auto members = [](const Context& c) -> const std::vector<game::RaidMember>* {
        return c.conn && c.conn->raid().active ? &c.conn->raid().members : nullptr;
    };
    add(g.raid, "Members", [members](const Context& c, const Value&, std::string_view) {
        const auto* m = members(c);
        return V::integer(m ? static_cast<std::int64_t>(m->size()) : 0);
    });
    add(g.raid, "Member", [members](const Context& c, const Value&, std::string_view index) -> V {
        const auto* m = members(c);
        if (!m || index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > static_cast<std::int64_t>(m->size())) return V::nil();
            return raid_member_value((*m)[static_cast<std::size_t>(n - 1)], static_cast<std::size_t>(n - 1));
        }
        for (std::size_t i = 0; i < m->size(); ++i)
            if (iequals((*m)[i].name, index)) return raid_member_value((*m)[i], i);
        return V::nil();
    });
    // MainAssist[n|name] (MQ2RaidType, the emulator build's path before CotF): a number 1..3 or a name that is no
    // main assist gives the first main assist in the list (MQ keeps no order of assists there); a main assist's
    // name gives that member; NULL past 1..3 or without one.
    add(g.raid, "MainAssist", [members](const Context& c, const Value&, std::string_view index) -> V {
        const auto* m = members(c);
        if (!m) return V::nil();
        std::int64_t n = 0;
        if (!index.empty() && parse_int(index, n)) {
            if (n <= 0 || n > 3) return V::nil();
        } else if (!index.empty()) {
            for (std::size_t i = 0; i < m->size(); ++i)
                if ((*m)[i].main_assist && iequals((*m)[i].name, index)) return raid_member_value((*m)[i], i);
        }
        for (std::size_t i = 0; i < m->size(); ++i)
            if ((*m)[i].main_assist) return raid_member_value((*m)[i], i);
        return V::nil();
    });
    add(g.raid, "Leader", [members](const Context& c, const Value&, std::string_view) -> V {
        const auto* m = members(c);
        if (!m) return V::nil();
        for (std::size_t i = 0; i < m->size(); ++i)
            if (iequals((*m)[i].name, c.conn->raid().leader)) return raid_member_value((*m)[i], i);
        return V::nil();
    });
    add(g.raid, "Target", [members](const Context& c, const Value&, std::string_view) -> V {
        const auto* m = members(c);
        if (!m) return V::nil();
        for (std::size_t i = 0; i < m->size(); ++i)
            if (iequals((*m)[i].name, c.conn->raid().target)) return raid_member_value((*m)[i], i);
        return V::nil();
    });
    add(g.raid, "Locked", [](const Context& c, const Value&, std::string_view) {
        return V::boolean(c.conn && c.conn->raid().active && c.conn->raid().locked);
    });
    add(g.raid, "LootType", [](const Context& c, const Value&, std::string_view) {
        return V::integer(c.conn && c.conn->raid().active ? c.conn->raid().loot_type : 0);
    });
    add(g.raid, "TotalLevels", [members](const Context& c, const Value&, std::string_view) {
        std::int64_t sum = 0;
        if (const auto* m = members(c))
            for (const auto& r : *m) sum += r.level;
        return V::integer(sum);
    });
    add(g.raid, "AverageLevel", [members](const Context& c, const Value&, std::string_view) {
        const auto* m = members(c);
        if (!m || m->empty()) return V::number(0.0);
        double sum = 0;
        for (const auto& r : *m) sum += r.level;
        return V::number(sum / static_cast<double>(m->size()));
    });

    // ---- raidmember (MQ2RaidMemberType): its plain value is the name; other members are its spawn's (in the zone)
    Type& rm = const_cast<Type&>(*g.raidmember);
    rm.parent = g.spawn;
    rm.convert = [](const Context& c, const Value& v) { return spawn_value(spawn_named(c, v.s)); };
    rm.to_value = [](const Context& c, const Value& v) { return raid_member_of(c, v) ? V::string(v.s) : V::nil(); };
    auto rmm = [](const char* name, auto fn) {
        add(g.raidmember, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::RaidMember* m = raid_member_of(c, v);
            return m ? fn(c, *m, index) : V::nil();
        });
    };
    rmm("Name", [](const Context&, const game::RaidMember& m, std::string_view) { return V::string(m.name); });
    // 1..12; 0 ungrouped (MQ's GroupNumber + 1, with the ungrouped 0xffffffff wrapping to 0).
    rmm("Group", [](const Context&, const game::RaidMember& m, std::string_view) {
        return V::integer(m.group == 0xffffffffu ? 0 : std::int64_t{m.group} + 1);
    });
    rmm("GroupLeader", [](const Context&, const game::RaidMember& m, std::string_view) { return V::boolean(m.group_leader); });
    rmm("RaidLeader", [](const Context& c, const game::RaidMember& m, std::string_view) {
        return V::boolean(iequals(m.name, c.conn->raid().leader));
    });
    // MQ's Looter: the leader; with loot type 2 the group leaders; with 3 the named looters.
    rmm("Looter", [](const Context& c, const game::RaidMember& m, std::string_view) {
        const auto& r = c.conn->raid();
        if (iequals(m.name, r.leader)) return V::boolean(true);
        if (r.loot_type == 2) return V::boolean(m.group_leader);
        if (r.loot_type == 3)
            for (const auto& name : r.looters)
                if (iequals(name, m.name)) return V::boolean(true);
        return V::boolean(false);
    });
    rmm("Spawn", [](const Context& c, const game::RaidMember& m, std::string_view) { return spawn_value(spawn_named(c, m.name)); });
    rmm("Level", [](const Context&, const game::RaidMember& m, std::string_view) { return V::integer(m.level); });
    rmm("Class", [](const Context&, const game::RaidMember& m, std::string_view) { return V::object(g.cls, m.class_); });

    // ---- corpse (MQ2CorpseType): the loot window's corpse; its plain value is TRUE while one is open. Other members
    // are the corpse spawn's.
    Type& corpse = const_cast<Type&>(*g.corpse);
    corpse.parent = g.spawn;
    corpse.convert = [](const Context& c, const Value&) {
        const auto* l = open_loot(c);
        return l ? spawn_value(spawn_of(c, l->corpse_id)) : V::nil();
    };
    corpse.to_value = [](const Context& c, const Value&) { return V::boolean(open_loot(c) != nullptr); };
    add(g.corpse, "Open", [](const Context& c, const Value&, std::string_view) { return V::boolean(open_loot(c) != nullptr); });
    add(g.corpse, "Items", [](const Context& c, const Value&, std::string_view) -> V {
        const auto* l = open_loot(c);
        return l ? V::integer(static_cast<std::int64_t>(l->items.size())) : V::nil();
    });
    // Item[n]: loot window slot n (1-based, as the window numbers its slots); Item[name], or [=name], by name.
    add(g.corpse, "Item", [](const Context& c, const Value&, std::string_view index) -> V {
        const auto* l = open_loot(c);
        if (!l || index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > net::kCorpseSlotEnd - net::kCorpseSlotBegin + 1) return V::nil();
            const auto slot = static_cast<std::int16_t>(net::kCorpseSlotBegin + n - 1);
            return l->items.contains(slot) ? V::object(g.item, pack_slot(net::ItemSlot::corpse(slot))) : V::nil();
        }
        for (const auto& [slot, it] : l->items)
            if (item_name_matches(it, index)) return V::object(g.item, pack_slot(net::ItemSlot::corpse(slot)));
        return V::nil();
    });

    // ---- pet (MQ2PetType): the player's pet, a spawn whose Buff and BuffDuration read the pet window (MQ's
    // pPetInfoWnd), whether or not the server sent its buffs as a target's
    Type& pet = const_cast<Type&>(*g.pet);
    pet.parent = g.spawn;
    // Buff[n]: pet window slot n (NULL when empty); Buff[name]: the slot (1-based) of the first whose name starts so.
    auto pet_buff = [](const Context& c, std::string_view index) -> V {
        if (!c.conn || index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1) return V::nil();
            V v = V::object(g.buff, n - 1, kPetBuffs);
            return buff_of(c, v) ? v : V::nil();
        }
        std::vector<std::pair<std::uint32_t, std::uint32_t>> list; // slot, spell
        for (const auto& [slot, b] : c.conn->pet_buffs())
            if (!b.empty()) list.emplace_back(slot, b.spell);
        std::sort(list.begin(), list.end());
        for (const auto& [slot, spell] : list) {
            const game::SpellData* d = spell_data(c, spell);
            if (d && d->name.size() >= index.size() && iequals(std::string_view(d->name).substr(0, index.size()), index))
                return V::integer(std::int64_t{slot} + 1);
        }
        return V::nil();
    };
    add(g.pet, "Buff", [pet_buff](const Context& c, const Value&, std::string_view index) { return pet_buff(c, index); });
    // The spawn the pet is attacking (OP_PetHoTT), known only for the focused pet. The original keeps it as the pet's
    // follow link (+0xe40), set by OP_PetHoTT and cleared when that spawn is removed, so a gone spawn counts as none.
    auto pet_target = [](const Context& c, const Value& v) -> const game::Spawn* {
        if (!c.conn) return nullptr;
        const auto& p = c.conn->pets();
        if (!p.pet_target || p.focused != v.i) return nullptr;
        return spawn_of(c, p.pet_target);
    };
    // Target: that spawn, NULL when none.
    add(g.pet, "Target", [pet_target](const Context& c, const Value& v, std::string_view) { return spawn_value(pet_target(c, v)); });
    // Combat: TRUE while the pet has a target (MQ reads the same follow link as Target).
    add(g.pet, "Combat", [pet_target](const Context& c, const Value& v, std::string_view) {
        return V::boolean(pet_target(c, v) != nullptr);
    });
    // BuffDuration[n|name]: the time left on that pet buff; NULL for none or a permanent one.
    add(g.pet, "BuffDuration", [pet_buff](const Context& c, const Value&, std::string_view index) -> V {
        V b = pet_buff(c, index);
        if (b.kind == Value::Kind::Int) b = V::object(g.buff, b.i - 1, kPetBuffs);
        const game::BuffSlot* s = b.kind == Value::Kind::Object ? buff_of(c, b) : nullptr;
        const std::int64_t ms = s ? buff_ms_left(c, *s) : -1;
        return ms < 0 ? V::nil() : V::object(g.timestamp, ms);
    });

    // ---- Me
    // MQ: the buff that makes the player invulnerable (SPA 40), NULL when none does.
    me_member("Invulnerable", [](const Context& ctx, const GameConnection&, std::string_view) -> V {
        const game::Spawn* s = me(ctx);
        return s ? buff_with_effect(ctx, *s, 40, [](std::int32_t) { return true; }) : V::nil();
    });
    me_member("CurrentFavor", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.tribute().points); });
    me_member("CareerFavor", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.tribute().career); });
    me_member("TributeActive", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.tribute().settings.active);
    });
    // MQ's TributeTimer: the active time left in whole ticks of 6 s (TributeTimer / 60 / 100), so its timestamp
    // members read the ticks' time, as MQ's do. While tribute is off it is the full period the server last sent.
    me_member("TributeTimer", [](const Context&, const GameConnection& c, std::string_view) {
        const std::int64_t ticks = c.tribute().time_left(GameConnection::now_ms()) / 6000;
        return V::object(g.ticks, ticks * 6000);
    });
    // MQ's ActiveFavorCost: the chosen benefits' cost (GetActiveFavorCost, the benefit window's Active Cost). A
    // deliberate difference: MQ gives NULL while tribute is off; Hailstone gives the cost then too, as the benefit
    // window shows it, so a script can show what turning tribute on would cost.
    me_member("ActiveFavorCost", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.tribute().active_cost());
    });
    me_member("SpellShieldBonus", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.spell_shield_bonus()); });
    me_member("SpellDamageBonus", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.spell_damage_bonus()); });
    // MQ: PetBuff[n] is the spell in pet buff slot n, PetBuff[name] the slot (1-based) that holds it.
    me_member("PetBuff", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1) return V::nil();
            for (const auto& [slot, b] : c.pet_buffs())
                if (static_cast<std::int64_t>(slot) == n - 1 && !b.empty()) return spell_value(ctx, b.spell);
            return V::nil();
        }
        for (const auto& [slot, b] : c.pet_buffs()) {
            const game::SpellData* s = b.empty() ? nullptr : spell_data(ctx, b.spell);
            if (s && iequals(s->name, index)) return V::integer(std::int64_t{slot} + 1);
        }
        return V::nil();
    });
    // MQ's spawn Mount: the spawn it rides.
    spawn_member("Mount", [](const Context& c, const game::Spawn& s, std::string_view) -> V {
        return s.mount_id ? spawn_value(spawn_of(c, s.mount_id)) : V::nil();
    });

    // ---- spell: the counters it carries
    add(g.spell, "CounterType", [](const Context& c, const Value& v, std::string_view) -> V {
        const game::SpellData* s = spell_data(c, v.i);
        if (!s) return V::nil();
        const char* name = "None";
        for (std::int32_t spa : s->effect)
            if (const char* n = counter_name(spa)) name = n;
        return V::string(name);
    });
    add(g.spell, "CounterNumber", [](const Context& c, const Value& v, std::string_view) -> V {
        const game::SpellData* s = spell_data(c, v.i);
        if (!s) return V::nil();
        for (std::size_t e = 0; e < s->effect.size(); ++e)
            if (counter_name(s->effect[e])) return V::integer(s->base[e]);
        return V::integer(0);
    });
}

// ---------------------------------------------------------------- the bank, InvSlot (MacroQuest's meanings)

// RoF2's bank slots (NUM_BANK_SLOTS) and MQ's InvSlot numbers: 0..33 the player's slots, 262.. the slots in the
// packs (ten a pack), 2000.. the bank, 2032.. the slots in the bank's bags, 2500.. the shared bank, 2532.. the slots in
// its bags.
constexpr int kBankSlots = game::kBankSlotsBig;
constexpr int kInvSlotPackItems = 262, kInvSlotBank = 2000, kInvSlotBankItems = 2032, kInvSlotShared = 2500,
              kInvSlotSharedItems = 2532;

// An InvSlot number as a place in the client's inventory; nullopt for one it does not hold (the trade and world
// container slots MQ also numbers).
std::optional<net::ItemSlot> inv_slot_place(std::int64_t n) {
    auto in = [](std::int16_t type, std::int64_t slot, std::int64_t sub) {
        return net::ItemSlot{type, static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub), -1, 0, 0};
    };
    if (n >= 0 && n <= net::kSlotCursor) return in(net::kInvPossessions, n, -1);
    const std::int64_t packs = net::kSlotGeneral10 - net::kSlotGeneral1 + 1;
    if (n >= kInvSlotPackItems && n < kInvSlotPackItems + packs * 10)
        return in(net::kInvPossessions, net::kSlotGeneral1 + (n - kInvSlotPackItems) / 10, (n - kInvSlotPackItems) % 10);
    if (n >= kInvSlotBank && n < kInvSlotBank + kBankSlots) return in(net::kInvBank, n - kInvSlotBank, -1);
    if (n >= kInvSlotBankItems && n < kInvSlotBankItems + kBankSlots * 10)
        return in(net::kInvBank, (n - kInvSlotBankItems) / 10, (n - kInvSlotBankItems) % 10);
    if (n >= kInvSlotShared && n < kInvSlotShared + game::kSharedBankSlots) return in(net::kInvSharedBank, n - kInvSlotShared, -1);
    if (n >= kInvSlotSharedItems && n < kInvSlotSharedItems + game::kSharedBankSlots * 10)
        return in(net::kInvSharedBank, (n - kInvSlotSharedItems) / 10, (n - kInvSlotSharedItems) % 10);
    return std::nullopt;
}

// An InvSlot index: a number, or a name (MQ's ItemSlotMap: the worn slots' names, pack1..pack10, cursor, bank1..bank24,
// sharedbank1..2); nullopt for neither.
std::optional<std::int64_t> inv_slot_number(std::string_view index) {
    std::int64_t n = 0;
    if (parse_int(index, n)) return n;
    if (int s = slot_by_name(index); s >= 0) return s;
    auto numbered = [&](std::string_view prefix, std::int64_t first, std::int64_t count) -> std::optional<std::int64_t> {
        if (index.size() <= prefix.size() || !iequals(index.substr(0, prefix.size()), prefix)) return std::nullopt;
        std::int64_t k = 0;
        if (!parse_int(index.substr(prefix.size()), k) || k < 1 || k > count) return std::nullopt;
        return first + k - 1;
    };
    if (auto v = numbered("sharedbank", kInvSlotShared, game::kSharedBankSlots)) return v;
    if (auto v = numbered("bank", kInvSlotBank, kBankSlots)) return v;
    return std::nullopt;
}

void register_e3_members3() {
    // ---- Me: the bank
    // MQ's Bank[n]: bank slot n (1-based) while within the slots the account has; past RoF2's 24, the shared bank's
    // (25 the first). NULL for an empty slot.
    me_member("Bank", [](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!parse_int(index, n) || n < 1) return V::nil();
        const int available = game::bank_slot_count(c.profile() ? c.profile()->expansions : 0, c.inventory());
        if (n - 1 < available) return item_value(ctx, {net::kInvBank, static_cast<std::int16_t>(n - 1), -1, -1, 0, 0});
        if (n - 1 >= kBankSlots && n - 1 - kBankSlots < game::kSharedBankSlots)
            return item_value(ctx, {net::kInvSharedBank, static_cast<std::int16_t>(n - 1 - kBankSlots), -1, -1, 0, 0});
        return V::nil();
    });
    me_member("SharedBank", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!parse_int(index, n) || n < 1 || n > game::kSharedBankSlots) return V::nil();
        return item_value(ctx, {net::kInvSharedBank, static_cast<std::int16_t>(n - 1), -1, -1, 0, 0});
    });
    me_member("PlatinumBank", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.bank_coins().platinum); });
    me_member("GoldBank", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.bank_coins().gold); });
    me_member("SilverBank", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.bank_coins().silver); });
    me_member("CopperBank", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.bank_coins().copper); });
    me_member("PlatinumShared", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.bank_coins().shared_platinum);
    });
    me_member("CashBank", [](const Context&, const GameConnection& c, std::string_view) {
        const auto& b = c.bank_coins();
        return V::integer(std::int64_t{b.platinum} * 1000 + std::int64_t{b.gold} * 100 + std::int64_t{b.silver} * 10 + b.copper);
    });

    // ---- invslot (MQ2InvSlotType): an InvSlot number; its plain value is the number
    Type& inv = const_cast<Type&>(*g.invslot);
    inv.to_value = [](const Context&, const Value& v) { return V::integer(v.i); };
    add(g.invslot, "ID", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.invslot, "Item", [](const Context& c, const Value& v, std::string_view) -> V {
        auto place = inv_slot_place(v.i);
        return place ? item_value(c, *place) : V::nil();
    });
    // Pack: the slot (as an InvSlot) holding the bag this slot is in; 0 for a slot not in a bag. Slot: its place in that
    // bag (0-based).
    add(g.invslot, "Pack", [](const Context&, const Value& v, std::string_view) -> V {
        auto place = inv_slot_place(v.i);
        if (!place || place->sub < 0) return V::object(g.invslot, 0);
        if (place->type == net::kInvBank) return V::object(g.invslot, kInvSlotBank + place->slot);
        if (place->type == net::kInvSharedBank) return V::object(g.invslot, kInvSlotShared + place->slot);
        return V::object(g.invslot, place->slot);
    });
    add(g.invslot, "Slot", [](const Context&, const Value& v, std::string_view) -> V {
        auto place = inv_slot_place(v.i);
        return V::integer(place && place->sub >= 0 ? place->sub : 0);
    });
    add(g.invslot, "Name", [](const Context&, const Value& v, std::string_view) -> V {
        auto place = inv_slot_place(v.i);
        if (!place || place->sub >= 0) return V::nil();
        if (place->type == net::kInvBank) return V::string(std::format("bank{}", place->slot + 1));
        if (place->type == net::kInvSharedBank) return V::string(std::format("sharedbank{}", place->slot + 1));
        if (place->slot >= 0 && place->slot < static_cast<std::int16_t>(std::size(kSlotNames)))
            return V::string(kSlotNames[place->slot]);
        return V::nil();
    });
}

// ---------------------------------------------------------------- Merchant, DoorTarget, Mercenary and the rest

// The open merchant's session, or null.
const net::MerchantSession* open_merchant(const Context& c) {
    if (!c.conn) return nullptr;
    const auto& m = c.conn->merchant();
    return m && m->open ? &*m : nullptr;
}

// The player's mercenary spawn: the group's mercenary member the player owns, else a mercenary spawn whose owner
// is the player.
const game::Spawn* my_merc(const Context& c) {
    if (!c.conn) return nullptr;
    const std::string& me_name = c.conn->character_name();
    for (const auto& m : c.conn->group().slots)
        if (m.merc && !m.name.empty() && iequals(m.owner_name, me_name))
            if (const game::Spawn* s = spawn_named(c, m.name)) return s;
    for (const auto& [id, s] : c.conn->world().spawns)
        if (s.mercenary && !s.is_corpse && s.pet_owner_id == c.conn->world().player_id) return &s;
    return nullptr;
}

// MQ's GetMercenaryStateString: NONE without one (SUSPENDED while one is chosen), else DEAD, ACTIVE or SUSPENDED.
const char* merc_state(const GameConnection& c) {
    const auto& m = c.merc();
    if (!m.has_mercenary) return m.current_index != -1 ? "SUSPENDED" : "NONE";
    if (m.state == game::kMercDead) return "DEAD";
    if (m.state == game::kMercActive) return "ACTIVE";
    return "SUSPENDED";
}

void register_e3_members4() {
    // ---- merchant (MQ2MerchantType): the merchant open; its plain value TRUE while one is. Its other members are the
    // merchant spawn's.
    Type& merchant = const_cast<Type&>(*g.merchant);
    merchant.parent = g.spawn;
    merchant.convert = [](const Context& c, const Value&) {
        const auto* m = open_merchant(c);
        return m ? spawn_value(spawn_of(c, m->npc_id)) : V::nil();
    };
    merchant.to_value = [](const Context& c, const Value&) { return V::boolean(open_merchant(c) != nullptr); };
    add(g.merchant, "Open", [](const Context& c, const Value&, std::string_view) { return V::boolean(open_merchant(c) != nullptr); });
    // MQ: TRUE once the merchant window's list has been filled (PurchasePageHandler::UpdateList), FALSE when it closes.
    // Here: the merchant is open and its stock has come. A merchant with nothing for sale stays FALSE (docs/unknowns.md).
    add(g.merchant, "ItemsReceived", [](const Context& c, const Value&, std::string_view) {
        const auto* m = open_merchant(c);
        return V::boolean(m && !m->items.empty());
    });
    add(g.merchant, "Items", [](const Context& c, const Value&, std::string_view) -> V {
        const auto* m = open_merchant(c);
        return m ? V::integer(static_cast<std::int64_t>(m->items.size())) : V::nil();
    });
    add(g.merchant, "Markup", [](const Context& c, const Value&, std::string_view) -> V {
        const auto* m = open_merchant(c);
        return m ? V::number(m->rate) : V::nil();
    });
    // Item[n]: the nth item of the stock, in the list's order; Item[name], [=name] exact, by name.
    add(g.merchant, "Item", [](const Context& c, const Value&, std::string_view index) -> V {
        const auto* m = open_merchant(c);
        if (!m || index.empty()) return V::nil();
        auto value = [](std::uint32_t slot) {
            return V::object(g.item, pack_slot({net::kInvMerchant, static_cast<std::int16_t>(slot), -1, -1, 0, 0}));
        };
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > static_cast<std::int64_t>(m->items.size())) return V::nil();
            auto it = m->items.begin();
            std::advance(it, n - 1);
            return value(it->first);
        }
        for (const auto& [slot, it] : m->items)
            if (item_name_matches(it, index)) return value(slot);
        return V::nil();
    });

    // ---- switch (MQ2SwitchType): a door of this zone; its plain value the id
    Type& sw = const_cast<Type&>(*g.door);
    auto door_of = [](const Context& c, const Value& v) -> const game::Door* {
        return c.conn && v.i >= 0 && v.i <= 255 ? c.conn->door(static_cast<std::uint8_t>(v.i)) : nullptr;
    };
    sw.to_value = [door_of](const Context& c, const Value& v) { return door_of(c, v) ? V::integer(v.i) : V::nil(); };
    auto dm = [door_of](const char* name, auto fn) {
        add(g.door, name, [door_of, fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::Door* d = door_of(c, v);
            return d ? fn(c, *d, index) : V::nil();
        });
    };
    // MQ's X, Y, Z are the server's (the /loc numbers), as a spawn's.
    dm("ID", [](const Context&, const game::Door& d, std::string_view) { return V::integer(d.id); });
    dm("Name", [](const Context&, const game::Door& d, std::string_view) { return V::string(d.name); });
    dm("X", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.x); });
    dm("Y", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.y); });
    dm("Z", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.z); });
    dm("DefaultX", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.default_x); });
    dm("DefaultY", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.default_y); });
    dm("DefaultZ", [](const Context&, const game::Door& d, std::string_view) { return V::number(d.default_z); });
    dm("Heading", [](const Context&, const game::Door& d, std::string_view) { return heading_value(eq_heading_to_degrees(d.heading)); });
    dm("Open", [](const Context&, const game::Door& d, std::string_view) { return V::boolean(d.state == game::kSwitchOpen); });
    dm("State", [](const Context&, const game::Door& d, std::string_view) { return V::integer(d.state); });
    dm("IsTargeted", [](const Context& c, const game::Door& d, std::string_view) {
        return V::boolean(c.conn->door_target() == d.id);
    });
    // MQ's Distance: on the flat from the player, less half the door's bounding radius. MQ takes the actor's; here the
    // door's scale stands for it, as MQ does for a door without an actor.
    auto door_distance = [](const Context& c, const game::Door& d, bool flat) -> V {
        const game::Spawn* p = me(c);
        if (!p) return V::nil();
        glm::vec3 to = d.world_position() - spawn_position(*p);
        if (flat) to.z = 0;
        return V::number(std::max(0.0f, glm::length(to) - d.scale() / 2.0f));
    };
    dm("Distance", [door_distance](const Context& c, const game::Door& d, std::string_view) { return door_distance(c, d, true); });
    dm("Distance3D", [door_distance](const Context& c, const game::Door& d, std::string_view) { return door_distance(c, d, false); });
    dm("HeadingTo", [](const Context& c, const game::Door& d, std::string_view) -> V {
        const game::Spawn* p = me(c);
        return p ? heading_value(heading_between(spawn_position(*p), d.world_position())) : V::nil();
    });

    // ---- grounditem (MQ's GroundItemType): an OP_GroundSpawn temporary (type 1), by drop id. ${ItemTarget} is
    // /itemtarget's; the ground count is in register_game_tlos.
    Type& gi = const_cast<Type&>(*g.grounditem);
    auto item_of = [](const Context& c, const Value& v) -> const game::GroundObject* {
        return c.conn ? c.conn->ground_object(static_cast<std::uint32_t>(v.i)) : nullptr;
    };
    gi.to_value = [item_of](const Context& c, const Value& v) { return item_of(c, v) ? V::integer(v.i) : V::nil(); };
    auto im = [item_of](const char* name, auto fn) {
        add(g.grounditem, name, [item_of, fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::GroundObject* o = item_of(c, v);
            return o ? fn(c, *o, index) : V::nil();
        });
    };
    im("ID", [](const Context&, const game::GroundObject& o, std::string_view) { return V::integer(o.drop_id); });
    im("Name", [](const Context&, const game::GroundObject& o, std::string_view) { return V::string(o.name); });
    im("X", [](const Context&, const game::GroundObject& o, std::string_view) {
        return V::number(game::world_to_server(o.position).x);
    });
    im("Y", [](const Context&, const game::GroundObject& o, std::string_view) {
        return V::number(game::world_to_server(o.position).y);
    });
    im("Z", [](const Context&, const game::GroundObject& o, std::string_view) {
        return V::number(game::world_to_server(o.position).z);
    });
    im("Heading", [](const Context&, const game::GroundObject& o, std::string_view) {
        return heading_value(eq_heading_to_degrees(o.heading));
    });
    im("IsTargeted", [](const Context& c, const game::GroundObject& o, std::string_view) {
        return V::boolean(c.conn->item_target() == o.drop_id);
    });
    auto item_distance = [](const Context& c, const game::GroundObject& o, bool flat) -> V {
        const game::Spawn* p = me(c);
        if (!p) return V::nil();
        glm::vec3 to = o.position - spawn_position(*p);
        if (flat) to.z = 0;
        return V::number(glm::length(to));
    };
    im("Distance", [item_distance](const Context& c, const game::GroundObject& o, std::string_view) {
        return item_distance(c, o, true);
    });
    im("Distance3D", [item_distance](const Context& c, const game::GroundObject& o, std::string_view) {
        return item_distance(c, o, false);
    });
    im("HeadingTo", [](const Context& c, const game::GroundObject& o, std::string_view) -> V {
        const game::Spawn* p = me(c);
        return p ? heading_value(heading_between(spawn_position(*p), o.position)) : V::nil();
    });

    // ---- mercenary (MQ2MercenaryType): the player's; its plain value its state. Other members are its spawn's.
    Type& merc = const_cast<Type&>(*g.mercenary);
    merc.parent = g.spawn;
    merc.convert = [](const Context& c, const Value&) { return spawn_value(my_merc(c)); };
    merc.to_value = [](const Context& c, const Value&) { return c.conn ? V::string(merc_state(*c.conn)) : V::nil(); };
    add(g.mercenary, "State", [](const Context& c, const Value&, std::string_view) { return V::string(merc_state(*c.conn)); });
    add(g.mercenary, "StateID", [](const Context& c, const Value&, std::string_view) { return V::integer(c.conn->merc().state); });
    add(g.mercenary, "Index", [](const Context& c, const Value&, std::string_view) {
        return V::integer(std::int64_t{c.conn->merc().current_index} + 1);
    });
    // MQ's Name: the spawn's (raw) name, else the state.
    add(g.mercenary, "Name", [](const Context& c, const Value&, std::string_view) {
        const game::Spawn* s = my_merc(c);
        return V::string(s ? s->name : merc_state(*c.conn));
    });

    // ---- Me, EverQuest, Navigation
    me_member("TargetOfTarget", [](const Context& ctx, const GameConnection& c, std::string_view) -> V {
        return c.target_of_target() ? spawn_value(spawn_of(ctx, c.target_of_target())) : V::nil();
    });
    me_member("Instance", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.zone_instance()); });
    // MQ's Ping: the connection's average ping (the stat request round trips, as /netstats shows them).
    add(g.everquest, "Ping", [](const Context& c, const Value&, std::string_view) -> V {
        if (!c.conn) return V::integer(0);
        auto stats = c.conn->in_zone() ? c.conn->zone_session_stats() : c.conn->world_session_stats();
        return V::integer(stats ? stats->ping_average : 0);
    });
    add(g.everquest, "Foreground", [](const Context& c, const Value&, std::string_view) {
        return V::boolean(c.foreground && c.foreground());
    });
    // MQ2Nav's Velocity: the player's speed, units a second (its speed per 50 ms tick x 20), rounded.
    add(g.navigation, "Velocity", [](const Context& c, const Value&, std::string_view) {
        return V::integer(c.conn ? std::lround(glm::length(c.conn->player_velocity()) * 20.0f) : 0);
    });
}


// ---------------------------------------------------------------- spell ranks and effects (MQ2SpellType.cpp)

// MQ's spell rank (SpellMembers::Rank): the record's rank, its 1 / 5 / 10 read as 1 / 2 / 3, or with none the rank
// the name ends in (GetSpellRankByName: " II" .. " XXX", then ".II" / ".III"; 0 for none).
int spell_rank_by_name(std::string_view name) {
    static constexpr std::array<std::string_view, 29> kNumerals{
        "II", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X", "XI", "XII", "XIII", "XIV", "XV", "XVI",
        "XVII", "XVIII", "XIX", "XX", "XXI", "XXII", "XXIII", "XXIV", "XXV", "XXVI", "XXVII", "XXVIII", "XXIX", "XXX"};
    const auto ends_with = [name](std::string_view sep, std::string_view n) {
        return name.size() >= sep.size() + n.size() && iequals(name.substr(name.size() - n.size()), n) &&
               name.substr(name.size() - n.size() - sep.size(), sep.size()) == sep;
    };
    for (std::size_t i = 0; i < kNumerals.size(); ++i)
        if (ends_with(" ", kNumerals[i])) return static_cast<int>(i) + 2;
    if (ends_with(".", "II")) return 2;
    if (ends_with(".", "III")) return 3;
    return 0;
}

int spell_rank(const game::SpellData& s) {
    switch (s.spell_rank) {
    case 1: return 1;
    case 5: return 2;
    case 10: return 3;
    default: break;
    }
    return s.spell_rank != 0 ? s.spell_rank : spell_rank_by_name(s.name);
}

// MQ's TruncateSpellRankName: the name cut three characters before its last '.' ("Name Rk. II" -> "Name").
std::string truncate_spell_rank_name(std::string name) {
    const auto dot = name.rfind('.');
    if (dot != std::string::npos && dot >= 3) name.resize(dot - 3);
    return name;
}

// The combat abilities the Combat Skills window lists (CCombatSkillsSelectWnd::ShouldDisplayThisSkill, as
// app/lua_ui_abilities.cpp's should_display): an ability is left out while another of the player's is a higher rank of
// its spell group.
bool combat_ability_shown(const GameConnection& c, std::int32_t n, const game::SpellData& s) {
    constexpr std::int32_t kCombatAbilities = 300;
    for (std::int32_t k = 0; k < kCombatAbilities; ++k) {
        if (k == n) continue;
        const game::SpellData* o = c.spell_table().get(c.combat_ability(k));
        if (o && o->spell_group == s.spell_group && s.spell_rank < o->spell_rank) return false;
    }
    return true;
}

// MQ's GetHighestLearnedSpellByGroupID: the highest rank of the group in the player's spell book.
const game::SpellData* highest_learned_in_group(const Context& c, std::int32_t group) {
    if (!c.conn) return nullptr;
    const game::SpellData* best = nullptr;
    for (std::uint32_t id : c.conn->spell_state().book) {
        const game::SpellData* s = spell_data(c, id);
        if (s && s->spell_group == group && (!best || best->spell_rank < s->spell_rank)) best = s;
    }
    return best;
}

// MQ's spell effect slot index: Index as a 1-based slot (GetIntFromString(Index, 0) - 1); nullopt for none or below
// the first. A slot past the twelfth reads as empty (EQ_Spell::GetEffect*: 0), as in MQ.
std::optional<std::size_t> effect_slot(std::string_view index) {
    std::int64_t n = 0;
    if (index.empty() || !parse_int(index, n) || n < 1) return std::nullopt;
    return static_cast<std::size_t>(std::min<std::int64_t>(n - 1, 1000));
}
template <typename A> std::int64_t slot_of(const A& array, std::size_t i) { return i < array.size() ? array[i] : 0; }

// MQ's IsSPAEffect over the spell's 12 slots.
bool has_spa(const game::SpellData& s, std::int32_t spa) {
    return std::find(s.effect.begin(), s.effect.end(), spa) != s.effect.end();
}

// MQ's GetTriggerSPA: the first of the trigger effects the spell has, in MQ's order.
constexpr std::int32_t kSpaChanceSpell = 340, kSpaTriggerSpell = 374, kSpaChanceBestInGroup = 469,
                       kSpaTriggerBestInGroup = 470;
std::int32_t trigger_spa(const game::SpellData& s) {
    for (std::int32_t spa : {kSpaTriggerBestInGroup, kSpaChanceBestInGroup, kSpaTriggerSpell, kSpaChanceSpell})
        if (has_spa(s, spa)) return spa;
    return 0;
}

// A buff's time left in ticks as EQ_Affect::Duration reads (-1 permanent).
std::int64_t buff_ticks_left(const Context& c, const game::BuffSlot& b) {
    const std::int64_t ms = buff_ms_left(c, b);
    return ms < 0 ? -1 : ms / 6000;
}

// ---------------------------------------------------------------- FindBuff (mq/buff_search.h)

BuffSearchEnv buff_search_env(const Context& c) {
    BuffSearchEnv env;
    env.spawn_name = [&c](std::uint32_t id) -> std::optional<std::string> {
        const game::Spawn* s = spawn_of(c, id);
        return s ? std::optional(s->name) : std::nullopt;
    };
    return env;
}

// MQ's GetSelfBuff over the player's effect slots in order, empty ones included (a `not` search can match one, as
// in MQ). `caster` gives the caster MQ reads for a slot.
template <typename Caster> V find_self_buff(const Context& c, std::string_view index, Caster caster) {
    if (!c.conn || index.empty()) return V::nil();
    const BuffPredicate match = parse_buff_search(index, buff_search_env(c));
    const auto& buffs = c.conn->spell_state().buffs;
    for (std::size_t i = 0; i < buffs.size() && i < static_cast<std::size_t>(game::kBuffSlots); ++i) {
        const game::BuffSlot& b = buffs[i];
        const std::string caster_name = caster(b);
        if (match({b.spell, spell_data(c, b.spell), caster_name})) return V::object(g.buff, static_cast<std::int64_t>(i));
    }
    return V::nil();
}

void register_find_buff() {
    // Me.FindBuff[search]: the player's first buff the search matches, a buff.
    me_member("FindBuff", [](const Context& ctx, const GameConnection&, std::string_view index) {
        return find_self_buff(ctx, index, [](const game::BuffSlot& b) { return b.caster_name; });
    });
    // Spawn.FindBuff[search] (and Target's): the first of the spawn's known buffs the search matches. MQ gives a
    // cachedbuff, NULL as text when none matches; Hailstone's spawn buffs are buff values (docs/plugins.md).
    spawn_member("FindBuff", [](const Context& ctx, const game::Spawn& s, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        const BuffPredicate match = parse_buff_search(index, buff_search_env(ctx));
        for (const auto& b : spawn_buffs(ctx, s))
            if (match({b.buff->spell, spell_data(ctx, b.buff->spell), b.buff->caster_name})) return b.value;
        return V::nil();
    });
    // Pet.FindBuff[search]: as MQ's PetType, the player's own buffs (GetSelfBuff), with the caster the pet window
    // shows for that spell.
    add(g.pet, "FindBuff", [](const Context& ctx, const Value&, std::string_view index) -> V {
        if (!ctx.conn) return V::nil();
        return find_self_buff(ctx, index, [&ctx](const game::BuffSlot& b) {
            for (const auto& [slot, pb] : ctx.conn->pet_buffs())
                if (!pb.empty() && pb.spell == b.spell) return pb.caster_name;
            return std::string();
        });
    });
}

// ---------------------------------------------------------------- methods that act (MQ's TypeMethods)

// A method that runs a command line (MQ: pEverQuest->InterpretCmd), TRUE when it ran; NULL with nothing to run it.
V run_method(const Context& c, const std::string& line) {
    return c.run_command ? V::boolean(c.run_command(line)) : V::nil();
}

// ---------------------------------------------------------------- buff shortcuts (MQ2TargetType, MQ2CharacterType)

// MQ's class masks (SpellClassMask: bit = class id).
constexpr std::uint32_t class_bit(int cls) { return 1u << cls; }
constexpr int kClr = 2, kPal = 3, kRng = 4, kDru = 6, kShm = 10, kMag = 13, kEnc = 14, kBst = 15;

bool in_cat(const game::SpellData& s, int cat) { return s.category == cat; }
bool in_subcat(const game::SpellData& s, int sub) { return s.subcategory == sub; }
bool for_class(const game::SpellData& s, std::uint32_t mask) { return spell_usable_for_class(s, mask); }

// EQ_Spell::IsDetrimentalSpell: not beneficial, or a beneficial spell used detrimentally (its first effect a hate
// wipe, aggro radius, faction or dispel, or any effect a lull's).
bool detrimental(const game::SpellData& s) {
    if (s.spell_type == 0) return true;
    const int first = s.effect[0];
    return first == game::SPA_NPC_WIPE_HATE_LIST || first == game::SPA_NPC_AGGRO_RADIUS ||
           first == game::SPA_NPC_FACTION || first == game::SPA_DISPEL_MAGIC || s.has_effect(game::SPA_NPC_AGGRO) ||
           s.has_effect(game::SPA_NPC_AGGRO_RADIUS) || s.has_effect(game::SPA_NPC_HELP_RADIUS);
}
// EQ_Spell::IsDoTSpell: SpellAffects 0, 20, 69, 114 or 125.
bool dot_spell(const game::SpellData& s) {
    for (int spa : {0, 20, 69, 114, 125})
        if (s.has_effect(spa)) return true;
    return false;
}

using SpellTest = bool (*)(const game::SpellData&);

struct BuffShortcut {
    const char* name;
    SpellTest target;  // MQ2TargetType's (a target's cached buffs)
    SpellTest self;    // MQ2CharacterType's (the player's buffs); null: the same test
};

// The shortcuts Hailstone did not have before (Slowed, Rooted, Mezzed, ... are by effect, docs/plugins.md).
const BuffShortcut kBuffShortcuts[] = {
    {"Crippled", [](const game::SpellData& s) { return in_subcat(s, game::SPELLCAT_DISEMPOWERING); }, nullptr},
    {"Maloed", [](const game::SpellData& s) {
         return in_subcat(s, game::SPELLCAT_RESIST_DEBUFFS) && for_class(s, class_bit(kShm) | class_bit(kMag));
     }, nullptr},
    {"Tashed", [](const game::SpellData& s) {
         return in_subcat(s, game::SPELLCAT_RESIST_DEBUFFS) && for_class(s, class_bit(kEnc));
     }, nullptr},
    {"Hasted", [](const game::SpellData& s) { return spell_has_spa(s, game::SPA_HASTE, true); }, nullptr},
    {"Beneficial", [](const game::SpellData& s) { return s.spell_type != 0; }, nullptr},
    {"DSed", [](const game::SpellData& s) { return spell_has_spa(s, game::SPA_DAMAGE_SHIELD, true); }, nullptr},
    {"RevDSed", [](const game::SpellData& s) { return spell_has_spa(s, game::SPA_IRONMAIDEN, true); }, nullptr},
    {"Aego", [](const game::SpellData& s) {
         return spell_has_spa(s, game::SPA_AC, true) && in_cat(s, game::SPELLCAT_HP_BUFFS) &&
                (in_subcat(s, game::SPELLCAT_AEGOLISM) || in_subcat(s, game::SPELLCAT_SYMBOL)) && for_class(s, class_bit(kClr));
     }, nullptr},
    {"Skin", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_HP_TYPE_ONE) && for_class(s, class_bit(kDru));
     }, nullptr},
    {"Focus", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_SHIELDING) && for_class(s, class_bit(kShm));
     }, nullptr},
    {"Regen", [](const game::SpellData& s) {
         return spell_has_spa(s, game::SPA_HP, true) && !for_class(s, class_bit(kBst));
     }, nullptr},
    {"Symbol", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_SYMBOL) && for_class(s, class_bit(kClr));
     }, nullptr},
    {"Clarity", [](const game::SpellData& s) {
         return spell_has_spa(s, game::SPA_MANA, true) && for_class(s, class_bit(kEnc));
     }, nullptr},
    {"Pred", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_STATISTIC_BUFFS) && in_subcat(s, game::SPELLCAT_ATTACK) && for_class(s, class_bit(kRng));
     }, nullptr},
    {"Strength", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_HP_TYPE_TWO) && for_class(s, class_bit(kRng));
     }, nullptr},
    {"Brells", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_HP_TYPE_TWO) && for_class(s, class_bit(kPal));
     }, nullptr},
    {"SV", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_REGEN) && in_subcat(s, game::SPELLCAT_MANA) && for_class(s, class_bit(kBst));
     }, nullptr},
    {"SE", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_REGEN) && in_subcat(s, game::SPELLCAT_HEALTH_MANA) && for_class(s, class_bit(kBst));
     }, nullptr},
    {"HybridHP", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_HP_TYPE_ONE) && for_class(s, class_bit(kRng));
     }, nullptr},
    {"Growth", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_HP_BUFFS) && in_subcat(s, game::SPELLCAT_TEMPORARY) && for_class(s, class_bit(kDru));
     }, nullptr},
    // The player's Shining also asks for the melee guard effect (MQ2CharacterType; the target's does not).
    {"Shining", [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_UTILITY_BENEFICIAL) && in_subcat(s, game::SPELLCAT_MELEE_GUARD) && for_class(s, class_bit(kClr));
     }, [](const game::SpellData& s) {
         return in_cat(s, game::SPELLCAT_UTILITY_BENEFICIAL) && in_subcat(s, game::SPELLCAT_MELEE_GUARD) &&
                spell_has_spa(s, game::SPA_MELEE_GUARD, true) && for_class(s, class_bit(kClr));
     }},
    {"Dotted", [](const game::SpellData& s) {
         return spell_has_spa(s, game::SPA_HP, false) && detrimental(s) && dot_spell(s);
     }, nullptr},
};

void register_buff_shortcuts() {
    for (const BuffShortcut& b : kBuffShortcuts) {
        // Target.<name>: the target's first known buff that passes (MQ: a cachedbuff, NULL as text with none).
        const SpellTest on_target = b.target;
        add(g.target, b.name, [on_target](const Context& c, const Value& v, std::string_view) -> V {
            const game::Spawn* s = self_spawn(c, v);
            if (!s) return V::nil();
            for (const auto& sb : spawn_buffs(c, *s))
                if (const game::SpellData* d = spell_data(c, sb.buff->spell); d && on_target(*d)) return sb.value;
            return V::nil();
        });
        // Me.<name>: the player's first buff that passes (GetSelfBuff), a buff; NULL with none.
        const SpellTest on_me = b.self ? b.self : b.target;
        me_member(b.name, [on_me](const Context& ctx, const GameConnection& c, std::string_view) -> V {
            const auto& buffs = c.spell_state().buffs;
            for (std::size_t i = 0; i < buffs.size() && i < static_cast<std::size_t>(game::kBuffSlots); ++i)
                if (const game::SpellData* d = spell_data(ctx, buffs[i].spell); d && on_me(*d))
                    return V::object(g.buff, static_cast<std::int64_t>(i));
            return V::nil();
        });
    }
}

// ---------------------------------------------------------------- state members (MQ2SpawnType, MQ2CharacterType, ...)

void register_state_members() {
    // Positions as text: MQ's LocYXZ and MQLoc (Y, X, Z) and EQLoc (X, Y, Z), the server's coordinates.
    for (const auto& [name, yx] : std::initializer_list<std::pair<const char*, bool>>{{"LocYXZ", true}, {"MQLoc", true},
                                                                                      {"EQLoc", false}}) {
        const bool y_first = yx;
        spawn_member(name, [y_first](const Context&, const game::Spawn& s, std::string_view) {
            const glm::vec3 p = game::world_to_server(spawn_position(s));
            return V::string(y_first ? std::format("{:.2f}, {:.2f}, {:.2f}", p.y, p.x, p.z)
                                     : std::format("{:.2f}, {:.2f}, {:.2f}", p.x, p.y, p.z));
        });
    }
    spawn_member("PlayerState", [](const Context&, const game::Spawn& s, std::string_view) {
        return V::integer(s.player_state);
    });
    // Me.BlockedBuff[n|name] and BlockedPetBuff: the blocked spell list's n-th (a number below 1 is the first), or the
    // first whose name starts with the text (any case); a spell.
    for (const auto& [name, pet] : std::initializer_list<std::pair<const char*, bool>>{{"BlockedBuff", false},
                                                                                      {"BlockedPetBuff", true}}) {
        const bool pets = pet;
        me_member(name, [pets](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
            if (index.empty()) return V::nil();
            const auto& list = c.blocked_buffs(pets);
            std::int64_t n = 0;
            if (parse_int(index, n)) {
                n = std::max<std::int64_t>(n - 1, 0);
                if (n >= static_cast<std::int64_t>(list.size())) return V::nil();
                const std::int32_t id = list[static_cast<std::size_t>(n)];
                return id > 0 ? spell_value(ctx, static_cast<std::uint32_t>(id)) : V::nil();
            }
            for (std::int32_t id : list) {
                const game::SpellData* s = id > 0 ? spell_data(ctx, id) : nullptr;
                if (s && s->name.size() >= index.size() && iequals(std::string_view(s->name).substr(0, index.size()), index))
                    return V::object(g.spell, s->id);
            }
            return V::nil();
        });
    }
    // Me.AbilityTimerTotal[skill]: the skill's whole reuse time, a timestamp (0 for no such ability).
    me_member("AbilityTimerTotal", [](const Context& ctx, const GameConnection&, std::string_view index) -> V {
        auto a = ability(ctx, AbilityKind::Skill, index);
        return V::object(g.timestamp, a ? std::max<std::int64_t>(a->reuse_ms, 0) : 0);
    });
    // The leadership targets (PlayerZoneClient GroupAssistNPC / RaidAssistNPC, the marked NPCs): a spawn, NULL when
    // none or the spawn is gone. The raid's and the marks take a 1-based number.
    me_member("GroupAssistTarget", [](const Context& ctx, const GameConnection& c, std::string_view) -> V {
        return spawn_value(spawn_of(ctx, c.leadership().assist_targets[0]));
    });
    auto numbered = [](const char* name, auto pick) {
        me_member(name, [pick](const Context& ctx, const GameConnection& c, std::string_view index) -> V {
            std::int64_t n = 0;
            if (index.empty() || !parse_int(index, n) || n < 1 || n > 3) return V::nil();
            return spawn_value(spawn_of(ctx, pick(c.leadership(), static_cast<std::size_t>(n - 1))));
        });
    };
    numbered("RaidAssistTarget", [](const GameConnection::Leadership& l, std::size_t i) { return l.assist_targets[i + 1]; });
    numbered("GroupMarkNPC", [](const GameConnection::Leadership& l, std::size_t i) { return l.group_marks[i]; });
    numbered("RaidMarkNPC", [](const GameConnection::Leadership& l, std::size_t i) { return l.raid_marks[i]; });
    // Me.Skill[n|name]: the skill with the player's modifiers (GetAdjustedSkill), 0 for a skill the profile holds at 0
    // or no such skill; a number is 1-based. MQ matches a name against its own szSkills list; here the game's names
    // (eqstr, conn->skill_name), which a stock RoF2 folder gives in the same English.
    me_member("Skill", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        constexpr std::int64_t kSkills = 100;
        if (index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (--n < 0) return V::nil();
        } else {
            for (n = 0; n < kSkills; ++n)
                if (iequals(c.skill_name(static_cast<std::uint32_t>(n)), index)) break;
        }
        if (n >= kSkills) return V::nil();
        const auto skill = static_cast<std::uint32_t>(n);
        return V::integer(c.skill_value(skill) ? c.adjusted_skill_value(skill) : 0);
    });
    // Me.HaveExpansion[n|name]: the character's expansion flags (MQ: PcClient ExpansionFlags; here the profile's
    // mask, EQEmu's m_pp.expansions, the one the client's own leadership and heroic stat checks read; OP_ExpansionInfo's
    // may differ at character select). Expansion n is bit n - 1 (MQ's EQ_EXPANSION, EQEmu's ExpansionBitmask). A
    // number past the RoF2 build's 19, or below 1, or a name not in MQ's list, is FALSE; no index NULL.
    me_member("HaveExpansion", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        // eqlib's szExpansions for MQ's RoF2 build (src/eqlib/src/game/Globals.cpp).
        static constexpr std::array<std::string_view, 19> kExpansions{
            "The Ruins of Kunark", "The Scars of Velious", "The Shadows of Luclin", "The Planes of Power",
            "The Legacy of Ykesha", "Lost Dungeons of Norrath", "Gates of Discord", "Omens of War",
            "Dragons of Norrath", "Depths of Darkhollow", "Prophecy of Ro", "The Serpent's Spine", "The Buried Sea",
            "Secrets of Faydwer", "Seeds of Destruction", "Underfoot", "House of Thule", "Veil of Alaris",
            "Rain of Fear"};
        if (index.empty()) return V::nil();
        const std::uint32_t flags = c.profile() ? c.profile()->expansions : 0;
        std::int64_t n = 0;
        if (!parse_int(index, n)) {
            n = 0;
            for (std::size_t k = 0; k < kExpansions.size(); ++k)
                if (iequals(kExpansions[k], index)) n = static_cast<std::int64_t>(k) + 1;
        }
        if (n < 1 || n > static_cast<std::int64_t>(kExpansions.size())) return V::boolean(false);
        return V::boolean((flags & (1u << (n - 1))) != 0);
    });
    // Me.Haste: CharacterZoneClient::TotalEffect(SPA 11, items, 0, AAs, buffs), as MQ reads it.
    me_member("Haste", [](const Context&, const GameConnection& c, std::string_view) {
        return V::integer(c.total_effect_value(game::SPA_HASTE));
    });
    // xtarget.TargetType: the slot's role name (ExtendedTargetRoleName, __GetXTargetType), "UNKNOWN" past them.
    add(g.xtarget, "TargetType", [](const Context& c, const Value& v, std::string_view) -> V {
        if (!c.conn) return V::nil();
        const auto& slots = c.conn->xtargets().slots;
        if (!(v.f >= 0) || v.f >= static_cast<double>(slots.size())) return V::nil();
        const auto n = static_cast<std::size_t>(v.f);
        const char* name = game::xtarget_type_name(slots[n].type);
        return V::string(name ? name : "UNKNOWN");
    });
}

// ---------------------------------------------------------------- the Skill TLO (MQ2SkillType.cpp)

constexpr std::uint32_t kSkillCount = 100; // NUM_SKILLS

// A skill the skill table has (pSkillMgr->pSkill[n], here one with a name).
bool skill_exists(const Context& c, std::uint32_t skill) {
    return c.conn && skill < kSkillCount && !c.conn->skill_name(skill).empty();
}

void register_skill() {
    Type& t = const_cast<Type&>(*g.skill);
    t.to_value = [](const Context& c, const Value& v) -> V {
        return skill_exists(c, static_cast<std::uint32_t>(v.i)) ? V::string(c.conn->skill_name(static_cast<std::uint32_t>(v.i)))
                                                               : V::nil();
    };
    auto sk = [](const char* name, auto fn) {
        add(g.skill, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const auto skill = static_cast<std::uint32_t>(v.i);
            return skill_exists(c, skill) ? fn(c, skill, index) : V::nil();
        });
    };
    sk("Name", [](const Context& c, std::uint32_t skill, std::string_view) { return V::string(c.conn->skill_name(skill)); });
    // ID: GetSkillIDFromName, the first skill of that name (0-based).
    sk("ID", [](const Context& c, std::uint32_t skill, std::string_view) {
        const std::string name = c.conn->skill_name(skill);
        for (std::uint32_t i = 0; i < kSkillCount; ++i)
            if (iequals(c.conn->skill_name(i), name)) return V::integer(i);
        return V::integer(0);
    });
    sk("ReuseTime", [](const Context&, std::uint32_t skill, std::string_view) {
        return V::integer(game::mechanics::skill_table_entry(skill).reuse_ms);
    });
    sk("AltTimer", [](const Context&, std::uint32_t skill, std::string_view) {
        return V::integer(game::mechanics::skill_table_entry(skill).combat_type);
    });
    sk("Activated", [](const Context&, std::uint32_t skill, std::string_view) {
        return V::boolean(game::mechanics::skill_activated(skill));
    });
    // MinLevel[class]: the class by number, long name or three-letter code; the player's without one.
    sk("MinLevel", [](const Context& c, std::uint32_t skill, std::string_view index) -> V {
        std::int64_t cls = c.conn->rules_class(); // a new class: its stock class's
        if (!index.empty()) {
            std::int64_t n = 0;
            if (parse_int(index, n)) {
                cls = n >= 0 && n <= 255 ? game::rules_class(static_cast<std::uint32_t>(n)) : n;
            } else {
                for (std::uint32_t k = 1; k < 17; ++k)
                    if (iequals(index, game::stock_class_name(k)) || iequals(index, game::stock_class_short_name(k))) {
                        cls = k;
                        break;
                    }
            }
        }
        if (cls < 0 || cls > 255) return V::nil();
        return V::integer(c.conn->skill_min_level(skill, static_cast<std::uint32_t>(cls)));
    });
    sk("SkillCap", [](const Context& c, std::uint32_t skill, std::string_view) -> V {
        if (!c.conn->profile()) return V::nil();
        return V::integer(c.conn->skill_cap_value(skill));
    });
    // Auto: /autoskill's skills, which MQ reads only in clients with auto skills (2017 on): FALSE for RoF2.
    sk("Auto", [](const Context&, std::uint32_t, std::string_view) { return V::boolean(false); });
}

// ---------------------------------------------------------------- CursorAttachment (MQCursorAttachmentType.cpp)

// eqlib's eCursorAttachment values (UI.h) MQ names.
enum class Attach : int {
    None = -1, MemorizeSpell = 1, Item, Money, Social, MenuButton, Ability, Combat, InvSlot, SpellGem, PetCommand,
    SkillID, MeleeAbility, LeadershipAbility, ItemLink, KronoSlot,
};

// A hot button's attachment type (the original's 0x54ee90 turns one into the other). Inventory slot 8 / 5, pet
// command 10 / 8, combat ability 12 / 10, leadership 13 / 11 and item link 14 / 12 are the original's (game/
// hot_button_menu.h, pet_buttons.h, leadership.h, app/lua_ui_abilities.cpp); social, menu button, ability, spell gem,
// skill and Krono slot by their names. The Actions window's attack and combat skill buttons (1, 2) as Combat, the one
// type left: not confirmed (docs/unknowns.md).
Attach attach_type_of_button(std::uint8_t button) {
    switch (static_cast<game::HotButtonType>(button)) {
    case game::HotButtonType::WeaponSlot:
    case game::HotButtonType::CombatSkill: return Attach::Combat;
    case game::HotButtonType::Ability: return Attach::Ability;
    case game::HotButtonType::Social: return Attach::Social;
    case game::HotButtonType::InventorySlot: return Attach::InvSlot;
    case game::HotButtonType::MenuButton: return Attach::MenuButton;
    case game::HotButtonType::SpellGem: return Attach::SpellGem;
    case game::HotButtonType::PetCommand: return Attach::PetCommand;
    case game::HotButtonType::Skill: return Attach::SkillID;
    case game::HotButtonType::CombatAbility: return Attach::MeleeAbility;
    case game::HotButtonType::Leadership: return Attach::LeadershipAbility;
    case game::HotButtonType::ItemLink: return Attach::ItemLink;
    case game::HotButtonType::KronoSlot: return Attach::KronoSlot;
    default: return Attach::None;
    }
}

Attach attach_type(const CursorHold& h) {
    switch (h.kind) {
    case CursorHold::Kind::Item: return Attach::Item;
    case CursorHold::Kind::Money: return Attach::Money;
    case CursorHold::Kind::BookSpell: return Attach::MemorizeSpell;
    case CursorHold::Kind::Button: return attach_type_of_button(h.button_type);
    }
    return Attach::None;
}

// MQ's Type names (the RoF2 build has no keyring, command or combat ability attachments).
const char* attach_type_name(Attach t) {
    switch (t) {
    case Attach::MemorizeSpell: return "MEMORIZE_SPELL";
    case Attach::Item: return "ITEM";
    case Attach::Money: return "MONEY";
    case Attach::Social: return "SOCIAL";
    case Attach::MenuButton: return "MENU_BUTTON";
    case Attach::Ability: return "ABILITY";
    case Attach::Combat: return "COMBAT";
    case Attach::InvSlot: return "INVSLOT";
    case Attach::SpellGem: return "SPELL_GEM";
    case Attach::PetCommand: return "PET_COMMAND";
    case Attach::SkillID: return "SKILL";
    case Attach::MeleeAbility: return "MELEE_ABILITY";
    case Attach::LeadershipAbility: return "LEADERSHIP_ABILITY";
    case Attach::ItemLink: return "ITEM_LINK";
    case Attach::KronoSlot: return "KRONO_SLOT";
    default: return nullptr;
    }
}

game::HotButton button_of(const CursorHold& h) {
    game::HotButton b;
    b.type = static_cast<game::HotButtonType>(h.button_type);
    b.slot = h.button_slot;
    b.item_id = h.button_item_id;
    b.guid = h.button_guid;
    b.label = h.button_text;
    return b;
}

void register_cursor_attachment() {
    // Every member is NULL with nothing on the mouse (MQ reads the attachment's last values there). The plain value
    // is the type's name, as MQ's (no ToString of its own).
    auto ca = [](const char* name, auto fn) {
        add(g.cursor_attachment, name, [fn](const Context& c, const Value&, std::string_view) -> V {
            if (!c.conn || !c.cursor_attachment) return V::nil();
            const auto h = c.cursor_attachment();
            return h ? fn(c, *h) : V::nil();
        });
    };
    ca("Type", [](const Context&, const CursorHold& h) -> V {
        const char* name = attach_type_name(attach_type(h));
        return name ? V::string(name) : V::nil();
    });
    // Index: the book slot of a book spell, a hot button's value (the gem, the inventory slot, the skill ...), -1 for an
    // item link (no slot); for a held item or money MQ's value is not known here: -1.
    ca("Index", [](const Context&, const CursorHold& h) -> V {
        switch (h.kind) {
        case CursorHold::Kind::BookSpell: return V::integer(h.book_slot);
        case CursorHold::Kind::Button:
            return V::integer(static_cast<game::HotButtonType>(h.button_type) == game::HotButtonType::ItemLink ? -1 : h.button_slot);
        default: return V::integer(-1);
        }
    });
    ca("IconID", [](const Context&, const CursorHold&) { return V::integer(-1); }); // MQ: -1 before 2018's clients
    ca("ItemID", [](const Context& c, const CursorHold& h) -> V {
        if (h.kind == CursorHold::Kind::Item) {
            const net::Item* it = c.conn->inventory().cursor();
            return V::integer(it ? static_cast<std::int64_t>(it->id) : 0);
        }
        return V::integer(h.kind == CursorHold::Kind::Button ? h.button_item_id : 0);
    });
    ca("Quantity", [](const Context& c, const CursorHold& h) -> V {
        if (h.kind == CursorHold::Kind::Money) return V::integer(h.coins);
        if (h.kind == CursorHold::Kind::Item) {
            const net::Item* it = c.conn->inventory().cursor();
            return V::integer(it && it->stackable() ? std::max<std::int64_t>(it->stack_count, 1) : 1);
        }
        return V::integer(0);
    });
    ca("ButtonText", [](const Context&, const CursorHold& h) {
        return V::string(h.kind == CursorHold::Kind::Button ? h.button_text : std::string());
    });
    // Item: the held item; an inventory slot's item; an item link's item (by its GUID, else its id, carried).
    ca("Item", [](const Context& c, const CursorHold& h) -> V {
        const Attach t = attach_type(h);
        if (t == Attach::Item) return item_value(c, net::ItemSlot::possessions(net::kSlotCursor));
        if (t == Attach::InvSlot) {
            if (h.button_slot < 0 || h.button_slot > net::kSlotCursor) return V::nil();
            const net::ItemSlot at = net::ItemSlot::possessions(static_cast<std::int16_t>(h.button_slot));
            return c.conn->inventory().at(at) ? item_value(c, at) : V::nil();
        }
        if (t == Attach::ItemLink) {
            auto at = game::hot_button_item_slot(c.conn->inventory(), button_of(h));
            return at ? item_value(c, *at) : V::nil();
        }
        return V::nil();
    });
    // Spell: a spell gem's memorized spell, or the book slot's spell.
    ca("Spell", [](const Context& c, const CursorHold& h) -> V {
        const Attach t = attach_type(h);
        if (t == Attach::SpellGem) {
            const auto& gems = c.conn->spell_state().gems;
            if (h.button_slot < 0 || h.button_slot >= static_cast<std::int32_t>(gems.size())) return V::nil();
            return spell_value(c, gems[static_cast<std::size_t>(h.button_slot)].spell);
        }
        if (t == Attach::MemorizeSpell) {
            const auto& book = c.conn->spell_state().book;
            if (h.book_slot < 0 || h.book_slot >= static_cast<std::int32_t>(book.size())) return V::nil();
            return spell_value(c, book[static_cast<std::size_t>(h.book_slot)]);
        }
        return V::nil();
    });
}

// ---------------------------------------------------------------- item stats (MQ2ItemType.cpp)

void register_item_stats() {
    auto im = [](const char* name, auto fn) {
        add(g.item, name, [fn](const Context& c, const Value& v, std::string_view) -> V {
            const net::Item* it = item_of(c, v);
            return it ? fn(*it) : V::nil();
        });
    };
    // The stats MQ gives only for a common item (ItemDefinition::Type ITEMTYPE_NORMAL, the item class 0): 0 for a
    // container or a book.
    using Field = std::int64_t (*)(const net::Item&);
    struct Stat {
        const char* name;
        Field field;
    };
    static constexpr Stat kCommonStats[] = {
        {"AC", [](const net::Item& i) -> std::int64_t { return i.ac; }},
        {"HP", [](const net::Item& i) -> std::int64_t { return i.hp; }},
        {"Mana", [](const net::Item& i) -> std::int64_t { return i.mana; }},
        {"Endurance", [](const net::Item& i) -> std::int64_t { return i.endurance; }},
        {"STR", [](const net::Item& i) -> std::int64_t { return i.astr; }},
        {"STA", [](const net::Item& i) -> std::int64_t { return i.asta; }},
        {"AGI", [](const net::Item& i) -> std::int64_t { return i.aagi; }},
        {"DEX", [](const net::Item& i) -> std::int64_t { return i.adex; }},
        {"CHA", [](const net::Item& i) -> std::int64_t { return i.acha; }},
        {"INT", [](const net::Item& i) -> std::int64_t { return i.aint; }},
        {"WIS", [](const net::Item& i) -> std::int64_t { return i.awis; }},
        {"svCold", [](const net::Item& i) -> std::int64_t { return i.cr; }},
        {"svFire", [](const net::Item& i) -> std::int64_t { return i.fr; }},
        {"svMagic", [](const net::Item& i) -> std::int64_t { return i.mr; }},
        {"svDisease", [](const net::Item& i) -> std::int64_t { return i.dr; }},
        {"svPoison", [](const net::Item& i) -> std::int64_t { return i.pr; }},
        {"svCorruption", [](const net::Item& i) -> std::int64_t { return i.sv_corruption; }},
        {"HPRegen", [](const net::Item& i) -> std::int64_t { return i.regen; }},
        {"ManaRegen", [](const net::Item& i) -> std::int64_t { return i.mana_regen; }},
        {"EnduranceRegen", [](const net::Item& i) -> std::int64_t { return i.end_regen; }},
        {"Attack", [](const net::Item& i) -> std::int64_t { return i.attack; }},
        {"Haste", [](const net::Item& i) -> std::int64_t { return i.haste; }},
        {"Range", [](const net::Item& i) -> std::int64_t { return i.range; }},
        {"AugType", [](const net::Item& i) -> std::int64_t { return i.aug_type; }},
        {"AugRestrictions", [](const net::Item& i) -> std::int64_t { return i.aug_restrict; }},
        {"Purity", [](const net::Item& i) -> std::int64_t { return i.purity; }},
        {"HeroicSTR", [](const net::Item& i) -> std::int64_t { return i.heroic_str; }},
        {"HeroicINT", [](const net::Item& i) -> std::int64_t { return i.heroic_int; }},
        {"HeroicWIS", [](const net::Item& i) -> std::int64_t { return i.heroic_wis; }},
        {"HeroicAGI", [](const net::Item& i) -> std::int64_t { return i.heroic_agi; }},
        {"HeroicDEX", [](const net::Item& i) -> std::int64_t { return i.heroic_dex; }},
        {"HeroicSTA", [](const net::Item& i) -> std::int64_t { return i.heroic_sta; }},
        {"HeroicCHA", [](const net::Item& i) -> std::int64_t { return i.heroic_cha; }},
        {"HealAmount", [](const net::Item& i) -> std::int64_t { return i.heal_amt; }},
        {"SpellDamage", [](const net::Item& i) -> std::int64_t { return i.spell_dmg; }},
        {"Clairvoyance", [](const net::Item& i) -> std::int64_t { return i.clairvoyance; }},
    };
    for (const Stat& s : kCommonStats) {
        const Field field = s.field;
        im(s.name, [field](const net::Item& it) { return V::integer(it.item_class == 0 ? field(it) : 0); });
    }
    // The ones MQ reads for any item.
    im("Damage", [](const net::Item& it) { return V::integer(it.damage); });
    im("ItemDelay", [](const net::Item& it) { return V::integer(it.delay); });
    im("Size", [](const net::Item& it) { return V::integer(it.size); });
    im("Tribute", [](const net::Item& it) { return V::integer(it.favor); });
    im("Attuneable", [](const net::Item& it) { return V::boolean(it.attuneable != 0); });
    im("Attunable", [](const net::Item& it) { return V::boolean(it.attuneable != 0); }); // MQ's older spelling
    im("Quest", [](const net::Item& it) { return V::boolean(it.quest_item != 0); });
    im("Collectible", [](const net::Item& it) { return V::boolean(it.collectible()); });
    im("NoDestroy", [](const net::Item& it) { return V::boolean(it.no_destroy()); });
}

// ---------------------------------------------------------------- item, itemspell, deity (MQ2ItemType.cpp,
// MQ2ItemSpellType.cpp, MQ2DeityType.cpp)

// MQ's ItemSpellTypes for RoF2 (eqlib Items.h): the item's spell blocks in its order; Mount, Illusion, Familiar and
// Blessing are the click block in this version, and Focus2 is the sixth block (the bard one here).
constexpr int kItemSpellClicky = net::kEffectClick, kItemSpellProc = net::kEffectProc, kItemSpellWorn = net::kEffectWorn,
              kItemSpellFocus = net::kEffectFocus, kItemSpellScroll = net::kEffectScroll, kItemSpellFocus2 = net::kEffectBard;

// An itemspell value: the item's value (its packed place) and the block (`f`).
const net::ItemEffect* item_spell_of(const Context& c, const Value& v) {
    const net::Item* it = item_of(c, v);
    const int kind = static_cast<int>(v.f);
    if (!it || kind < 0 || kind >= net::kEffectCount) return nullptr;
    return &it->effects[static_cast<std::size_t>(kind)];
}

// The bits set in the low `count` bits of a mask: the item's classes, races, deities and worn slots counted as MQ does.
std::int64_t mask_bits(std::uint32_t mask, int count) {
    std::int64_t n = 0;
    for (int bit = 0; bit < count; ++bit)
        if (mask & (1u << bit)) ++n;
    return n;
}

// MQ's item Race: bit 12..15 are Iksar, Vah Shir, Froglok and Drakkin; the others race bit + 1.
std::uint32_t item_race_of_bit(int bit) {
    switch (bit) {
    case 12: return 128;
    case 13: return 130;
    case 14: return 330;
    case 15: return 522;
    default: return static_cast<std::uint32_t>(bit + 1);
    }
}

std::string deity_name(const Context& c, std::uint32_t deity) {
    return c.conn ? c.conn->strings().format(game::deity_eqstr(deity), {}) : std::string();
}

// MQ's item Class[n|name], Race[n|name] and Deity[n|name]: the n-th set bit of the mask (1-based), or the one whose
// name matches; `value` turns the bit into the value, `matches` tests a name.
template <typename Value_, typename Matches>
V nth_bit(std::uint32_t mask, int count, std::string_view index, Value_ value, Matches matches) {
    if (index.empty()) return V::nil();
    std::int64_t n = 0;
    if (parse_int(index, n)) {
        if (n == 0) return V::nil();
        for (int bit = 0; bit < count; ++bit)
            if ((mask & (1u << bit)) && --n == 0) return value(bit);
        return V::nil();
    }
    for (int bit = 0; bit < count; ++bit)
        if ((mask & (1u << bit)) && matches(bit)) return value(bit);
    return V::nil();
}

constexpr int kItemClassBits = 16, kItemRaceBits = 17, kItemDeityBits = 16; // TotalPlayerClasses, NUM_RACES, NUM_DEITIES

void register_item_gaps() {
    // ---- itemspell: one of the item's spell blocks. Its plain value is the spell's name (NULL without one).
    // Each block's fields are the wire's in eqlib's ItemSpellData::SpellData order: spell, required level (the
    // block's second byte), effect type, the caster level, then charges, cast time, recast time (MQ's TimerID),
    // recast type and proc rate, the name and its trailing dword (OverrideDesc).
    Type& is = const_cast<Type&>(*g.itemspell);
    // Hailstone: a member MQ's itemspell lacks is the spell's (Clicky.Name, Clicky.ID), as Clicky answered before.
    is.parent = g.spell;
    is.convert = [](const Context& c, const Value& v) -> V {
        const net::ItemEffect* e = item_spell_of(c, v);
        return e && e->effect > 0 ? spell_value(c, static_cast<std::uint32_t>(e->effect)) : V::nil();
    };
    is.to_value = [](const Context& c, const Value& v) -> V {
        const net::ItemEffect* e = item_spell_of(c, v);
        const game::SpellData* s = e && e->effect != 0 ? spell_data(c, e->effect) : nullptr;
        return s ? V::string(s->name) : V::nil();
    };
    auto ism = [](const char* name, auto fn) {
        add(g.itemspell, name, [fn](const Context& c, const Value& v, std::string_view) -> V {
            const net::ItemEffect* e = item_spell_of(c, v);
            return e ? fn(c, *e) : V::nil();
        });
    };
    ism("SpellID", [](const Context&, const net::ItemEffect& e) { return V::integer(e.effect); });
    ism("RequiredLevel", [](const Context&, const net::ItemEffect& e) { return V::integer(e.level2); });
    ism("EffectType", [](const Context&, const net::ItemEffect& e) { return V::integer(e.type); });
    ism("EffectiveCasterLevel", [](const Context&, const net::ItemEffect& e) { return V::integer(e.level); });
    ism("MaxCharges", [](const Context&, const net::ItemEffect& e) { return V::integer(e.max_charges()); });
    ism("CastTime", [](const Context&, const net::ItemEffect& e) { return V::integer(e.cast_time()); });
    ism("TimerID", [](const Context&, const net::ItemEffect& e) { return V::integer(static_cast<std::int32_t>(e.recast_delay())); });
    ism("RecastType", [](const Context&, const net::ItemEffect& e) { return V::integer(e.recast_type()); });
    ism("ProcRate", [](const Context&, const net::ItemEffect& e) { return V::integer(static_cast<std::int32_t>(e.proc_rate())); });
    ism("OverrideName", [](const Context&, const net::ItemEffect& e) { return V::string(e.name); });
    ism("OtherName", [](const Context&, const net::ItemEffect& e) { return V::string(e.name); });
    ism("OtherID", [](const Context&, const net::ItemEffect& e) { return V::integer(static_cast<std::int32_t>(e.trailer)); });
    ism("Spell", [](const Context& c, const net::ItemEffect& e) { return spell_value(c, static_cast<std::uint32_t>(e.effect)); });

    // ---- item: the spell blocks, always an itemspell as in MQ (its members answer for an empty block too).
    for (const auto& [name, kind] : std::initializer_list<std::pair<const char*, int>>{
             {"Clicky", kItemSpellClicky}, {"Proc", kItemSpellProc}, {"Worn", kItemSpellWorn}, {"Focus", kItemSpellFocus},
             {"Scroll", kItemSpellScroll}, {"Focus2", kItemSpellFocus2}, {"Mount", kItemSpellClicky},
             {"Illusion", kItemSpellClicky}, {"Familiar", kItemSpellClicky}, {"Blessing", kItemSpellClicky}}) {
        const double block = kind;
        add(g.item, name, [block](const Context& c, const Value& v, std::string_view) -> V {
            return item_of(c, v) ? V::object(g.itemspell, v.i, block) : V::nil();
        });
    }

    auto im = [](const char* name, auto fn) {
        add(g.item, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const net::Item* it = item_of(c, v);
            return it ? fn(c, v, *it, index) : V::nil();
        });
    };
    // The ones MQ reads for any item (ItemBase's getters of the definition).
    using Field = std::int64_t (*)(const net::Item&);
    struct Stat {
        const char* name;
        Field field;
    };
    static constexpr Stat kAnyItem[] = {
        {"HeroicSvMagic", [](const net::Item& i) -> std::int64_t { return i.heroic_mr; }},
        {"HeroicSvFire", [](const net::Item& i) -> std::int64_t { return i.heroic_fr; }},
        {"HeroicSvCold", [](const net::Item& i) -> std::int64_t { return i.heroic_cr; }},
        {"HeroicSvDisease", [](const net::Item& i) -> std::int64_t { return i.heroic_dr; }},
        {"HeroicSvPoison", [](const net::Item& i) -> std::int64_t { return i.heroic_pr; }},
        {"HeroicSvCorruption", [](const net::Item& i) -> std::int64_t { return i.heroic_sv_corrup; }},
        {"Accuracy", [](const net::Item& i) -> std::int64_t { return i.accuracy; }},
        {"Avoidance", [](const net::Item& i) -> std::int64_t { return i.avoidance; }},
        {"SpellShield", [](const net::Item& i) -> std::int64_t { return i.spell_shield; }},
        {"DamShield", [](const net::Item& i) -> std::int64_t { return i.damage_shield; }},
        {"Shielding", [](const net::Item& i) -> std::int64_t { return i.shielding; }},
        {"StrikeThrough", [](const net::Item& i) -> std::int64_t { return i.strike_through; }},
        {"StunResist", [](const net::Item& i) -> std::int64_t { return i.stun_resist; }},
        {"CombatEffects", [](const net::Item& i) -> std::int64_t { return i.combat_effects; }},
        {"DoTShielding", [](const net::Item& i) -> std::int64_t { return i.dot_shield; }},
        {"DamageShieldMitigation", [](const net::Item& i) -> std::int64_t { return i.ds_mitigation; }},
        {"SizeCapacity", [](const net::Item& i) -> std::int64_t { return i.bag_size; }},
        {"RequiredLevel", [](const net::Item& i) -> std::int64_t { return i.req_level; }},
        {"RecommendedLevel", [](const net::Item& i) -> std::int64_t { return i.rec_level; }},
        {"SkillModValue", [](const net::Item& i) -> std::int64_t { return i.skill_mod_value; }},
        {"SkillModMax", [](const net::Item& i) -> std::int64_t { return i.skill_mod_max; }},
    };
    for (const Stat& s : kAnyItem) {
        const Field field = s.field;
        im(s.name, [field](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(field(it)); });
    }
    // The augment sockets' types, 0 for anything but a common item.
    for (int n = 0; n < 6; ++n) {
        const auto name = std::format("AugSlot{}", n + 1);
        const auto at = static_cast<std::size_t>(n);
        const_cast<Type*>(g.item)->members[name] = [at](const Context& c, const Value& v, std::string_view) -> V {
            const net::Item* it = item_of(c, v);
            if (!it) return V::nil();
            return V::integer(it->item_class == 0 ? it->aug_sockets[at].type : 0);
        };
    }
    im("Magic", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::boolean(it.item_class == 0 && it.magic != 0);
    });
    im("Expendable", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.expendable_arrow != 0); });
    im("Heirloom", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.heirloom != 0); });
    im("Prestige", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::boolean(it.prestige != 0); });
    // MQ's InstrumentMod: the bard modifier in tenths.
    im("InstrumentMod", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::number(it.bard_value / 10.0); });
    // The model texts (MQ's string IDFile for clients before 2020-04-13, RoF2 among them).
    im("IDFile", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::string(it.id_file); });
    im("IDFile2", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::string(it.id_file2); });
    im("WornSlots", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(mask_bits(it.equip_slots, 32)); });
    im("Classes", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(mask_bits(it.classes, kItemClassBits)); });
    im("Races", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(mask_bits(it.races, kItemRaceBits)); });
    im("Deities", [](const Context&, const Value&, const net::Item& it, std::string_view) { return V::integer(mask_bits(it.deity, kItemDeityBits)); });
    // Class[n|name]: a class (MQ matches its name or three-letter code).
    im("Class", [](const Context&, const Value&, const net::Item& it, std::string_view index) {
        return nth_bit(
            it.classes, kItemClassBits, index, [](int bit) { return V::object(g.cls, bit + 1); },
            [index](int bit) {
                const auto cls = static_cast<std::uint32_t>(bit + 1);
                return iequals(index, game::class_name(cls)) || iequals(index, game::class_short_name(cls));
            });
    });
    im("Race", [](const Context&, const Value&, const net::Item& it, std::string_view index) {
        return nth_bit(
            it.races, kItemRaceBits, index, [](int bit) { return V::object(g.race, item_race_of_bit(bit)); },
            [index](int bit) { return iequals(index, game::race_name(item_race_of_bit(bit))); });
    });
    im("Deity", [](const Context& c, const Value&, const net::Item& it, std::string_view index) {
        return nth_bit(
            it.deity, kItemDeityBits, index, [](int bit) { return V::object(g.deity, bit + 200); },
            [&c, index](int bit) { return iequals(index, deity_name(c, static_cast<std::uint32_t>(bit + 200))); });
    });
    // A bag's first empty place (0-based), -1 when full; the count of its contents named `index` (MQ's
    // MaybeExactCompare); the places it has. MQ reads the item's held items, which for a bag are its places; for
    // anything else Hailstone answers as for an empty bag of no places (docs/unknowns.md).
    im("FirstFreeSlot", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        if (!it.is_bag()) return V::integer(-1);
        for (std::uint32_t i = 0; i < it.bag_slots; ++i)
            if (!it.content(i)) return V::integer(i);
        return V::integer(-1);
    });
    im("SlotsUsedByItem", [](const Context&, const Value&, const net::Item& it, std::string_view index) {
        std::int64_t n = 0;
        if (it.is_bag())
            for (const auto& b : it.contents)
                if (maybe_exact_compare(b.item.name, index)) ++n;
        return V::integer(n);
    });
    im("ContentSize", [](const Context&, const Value&, const net::Item& it, std::string_view) {
        return V::integer(it.is_bag() ? it.bag_slots : 0);
    });
    // The open merchant's prices: what it pays for the item (its value over the merchant's rate) and, for its own
    // stock, the price and the count it has. NULL with no merchant open (and BuyPrice and MerchQuantity for an item
    // not of its stock).
    im("SellPrice", [](const Context& c, const Value&, const net::Item& it, std::string_view) -> V {
        const net::MerchantSession* m = open_merchant(c);
        if (!m || m->rate == 0.0f) return V::nil();
        return V::integer(static_cast<std::int64_t>(static_cast<float>(it.value) * (1.0f / m->rate)));
    });
    im("BuyPrice", [](const Context& c, const Value& v, const net::Item& it, std::string_view) -> V {
        if (!open_merchant(c) || unpack_slot(v.i).type != net::kInvMerchant) return V::nil();
        return V::integer(it.price);
    });
    im("MerchQuantity", [](const Context& c, const Value& v, const net::Item& it, std::string_view) -> V {
        if (!open_merchant(c) || unpack_slot(v.i).type != net::kInvMerchant) return V::nil();
        return V::integer(it.merchant_slot); // EQEmu's merchant count (Item::merchant_slot)
    });

    // ---- deity (MQ2DeityType): a deity id; its plain value is the name.
    Type& deity = const_cast<Type&>(*g.deity);
    deity.to_value = [](const Context& c, const Value& v) { return V::string(deity_name(c, static_cast<std::uint32_t>(v.i))); };
    add(g.deity, "ID", [](const Context&, const Value& v, std::string_view) { return V::integer(v.i); });
    add(g.deity, "Name", [](const Context& c, const Value& v, std::string_view) {
        return V::string(deity_name(c, static_cast<std::uint32_t>(v.i)));
    });
    // GetDeityTeamByID: good, neutral, evil or none.
    add(g.deity, "Team", [](const Context&, const Value& v, std::string_view) {
        switch (v.i) {
        case 204: case 208: case 212: case 210: case 215: return V::string("good");
        case 202: case 205: case 207: case 209: case 213: case 214: case 216: return V::string("neutral");
        case 201: case 203: case 206: case 211: return V::string("evil");
        default: return V::string("none");
        }
    });
    // MQ's Spawn.Deity and Me.Deity are the deity type.
    spawn_member("Deity", [](const Context&, const game::Spawn& s, std::string_view) { return V::object(g.deity, s.deity); });
    me_member("Deity", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::object(g.deity, c.profile()->deity) : V::nil();
    });
}

// ---------------------------------------------------------------- spell (MQ2SpellType.cpp)

void register_spell_gaps() {
    auto sm = [](const char* name, auto fn) {
        add(g.spell, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::SpellData* s = spell_data(c, v.i);
            return s ? fn(c, *s, index) : V::nil();
        });
    };
    // MQ's names for the same reads.
    Type& t = const_cast<Type&>(*g.spell);
    t.members["WillStack"] = t.members.at("StacksWith");
    t.members["NewStacksWith"] = t.members.at("StacksWith");
    t.members["EQSpellDuration"] = t.members.at("Duration");
    t.members["BookIcon"] = t.members.at("SpellIcon");
    sm("DurationValue1", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.duration_cap); });
    // The spell's texts, with MQ's words when the spell has none.
    struct Text {
        const char* name;
        std::string game::SpellData::*field;
        const char* none;
    };
    for (const Text& m : {Text{"CastByMe", &game::SpellData::cast_by_me, " casts Unknown Spell."},
                          Text{"CastByOther", &game::SpellData::cast_by_other, " casts Unknown Spell."},
                          Text{"CastOnYou", &game::SpellData::cast_on_you, "You feel bogus as an unknown spell accosts you."},
                          Text{"CastOnAnother", &game::SpellData::cast_on_other, " is the victim of an unknown spell."},
                          Text{"WearOff", &game::SpellData::wear_off, "An unknown spell is gone."}}) {
        const auto field = m.field;
        const std::string none = m.none;
        sm(m.name, [field, none](const Context&, const game::SpellData& s, std::string_view) {
            return V::string((s.*field).empty() ? none : s.*field);
        });
    }
    sm("RecastTimerID", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.reuse_timer_index); });
    // CalcMinSpellLevel: the lowest class level for it, 1 when none is a player's (above 255's cap, MAX_PC_LEVEL).
    sm("MinCasterLevel", [](const Context&, const game::SpellData& s, std::string_view) {
        int lowest = 255;
        for (std::uint8_t l : s.class_level) lowest = std::min<int>(lowest, l);
        return V::integer(lowest > 254 ? 1 : lowest);
    });
    sm("MaxLevel", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.max[0]); });
    sm("PushBack", [](const Context&, const game::SpellData& s, std::string_view) { return V::number(s.push_back); });
    sm("Location", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.zone_type); });
    sm("TimeOfDay", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.time_of_day); });
    sm("IsSkill", [](const Context&, const game::SpellData& s, std::string_view) { return V::boolean(s.is_skill); });
    sm("Deletable", [](const Context&, const game::SpellData& s, std::string_view) { return V::boolean(s.deletable); });
    sm("CategoryID", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.category); });
    sm("IsSwarmSpell", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::boolean(s.has_effect(game::SPA_PET_SWARM) || s.has_effect(game::SPA_DOPPELGANGER));
    });
    sm("PreventsRegen", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::boolean(!s.beneficial() && !s.bypass_regen_check);
    });
    sm("HastePct", [](const Context& c, const game::SpellData& s, std::string_view) { return V::integer(melee_speed_pct(c, s, true)); });
    // MQ's StacksSpawn[id|name]: not too powerful for that spawn, and stacking with each buff it is known to have.
    sm("StacksSpawn", [](const Context& c, const game::SpellData& s, std::string_view index) -> V {
        if (!c.conn || index.empty()) return V::nil();
        std::int64_t id = 0;
        const game::Spawn* who = parse_int(index, id) && id >= 0 ? spawn_of(c, id) : spawn_named(c, index);
        if (!who) return V::nil();
        if (spell_too_powerful(c, *who, s)) return V::boolean(false);
        for (const auto& b : spawn_buffs(c, *who)) {
            const game::SpellData* d = spell_data(c, b.buff->spell);
            if (d && c.conn->spell_landing_slot(s.id, d->id) == -1) return V::boolean(false);
        }
        return V::boolean(true);
    });
}

// ---------------------------------------------------------------- Me (MQ2CharacterType.cpp)

// A stat of the player's Character after ProcessAllStats; NULL before a profile.
template <typename F> V player_stat(const GameConnection& c, F read) {
    std::optional<std::int64_t> v;
    c.with_player_stats([&](game::mechanics::Character& ch) { v = read(ch); });
    return v ? V::integer(*v) : V::nil();
}

// MQ's GetLanguageIDByName: a language's number (1-based) by name; -1 for none.
int language_id_by_name(std::string_view name) {
    static constexpr std::pair<const char*, int> kNames[] = {
        {"Common", 1}, {"Common Tongue", 1}, {"Barbarian", 2}, {"Erudian", 3}, {"Elvish", 4}, {"Dark Elvish", 5},
        {"Dwarvish", 6}, {"Troll", 7}, {"Ogre", 8}, {"Gnomish", 9}, {"Halfling", 10}, {"Thieves Cant", 11},
        {"Old Erudian", 12}, {"Elder Elvish", 13}, {"Froglok", 14}, {"Goblin", 15}, {"Gnoll", 16},
        {"Combine Tongue", 17}, {"Elder Tier'Dal", 18}, {"Elder Teir'Dal", 18}, {"Lizardman", 19}, {"Orcish", 20},
        {"Faerie", 21}, {"Dragon", 22}, {"Elder Dragon", 23}, {"Dark Speech", 24}, {"Vah Shir", 25}, {"Alaran", 26},
        {"Hadal", 27}};
    for (const auto& [n, id] : kNames)
        if (iequals(name, n)) return id;
    return -1;
}

void register_character_gaps() {
    using game::mechanics::Character;
    // The stats as the stats window has them (CharacterZoneClient's fields after ProcessAllStats).
    using Read = std::int64_t (*)(Character&);
    struct Stat {
        const char* name;
        Read read;
    };
    static constexpr Stat kStats[] = {
        {"STR", [](Character& ch) -> std::int64_t { return ch.stats().stats.str; }},
        {"STA", [](Character& ch) -> std::int64_t { return ch.stats().stats.sta; }},
        {"CHA", [](Character& ch) -> std::int64_t { return ch.stats().stats.cha; }},
        {"DEX", [](Character& ch) -> std::int64_t { return ch.stats().stats.dex; }},
        {"INT", [](Character& ch) -> std::int64_t { return ch.stats().stats.int_; }},
        {"AGI", [](Character& ch) -> std::int64_t { return ch.stats().stats.agi; }},
        {"WIS", [](Character& ch) -> std::int64_t { return ch.stats().stats.wis; }},
        {"svMagic", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_magic; }},
        {"svFire", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_fire; }},
        {"svCold", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_cold; }},
        {"svPoison", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_poison; }},
        {"svDisease", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_disease; }},
        {"svCorruption", [](Character& ch) -> std::int64_t { return ch.stats().stats.sv_corruption; }},
        {"svPrismatic", [](Character& ch) -> std::int64_t {
             const auto& s = ch.stats().stats;
             return (std::int64_t{s.sv_magic} + s.sv_fire + s.sv_cold + s.sv_poison + s.sv_disease) / 5;
         }},
        {"svChromatic", [](Character& ch) -> std::int64_t {
             const auto& s = ch.stats().stats;
             return std::min({s.sv_magic, s.sv_fire, s.sv_cold, s.sv_poison, s.sv_disease});
         }},
        {"HPBonus", [](Character& ch) -> std::int64_t { return ch.stats().hp_bonus; }},
        {"ManaBonus", [](Character& ch) -> std::int64_t { return ch.stats().mana_bonus; }},
        {"EnduranceBonus", [](Character& ch) -> std::int64_t { return ch.stats().endurance_bonus; }},
        // The items' totals before RoF2's mod caps (CharacterZoneClient's *Bonus2 copies), as SpellShieldBonus: the
        // server decides the caps, and may allow more. MQ caps these (GetModCap), as the stats window shows them.
        {"CombatEffectsBonus", [](Character& ch) -> std::int64_t { return ch.stats().combat_effects_uncapped; }},
        {"ShieldingBonus", [](Character& ch) -> std::int64_t { return ch.stats().shielding_uncapped; }},
        {"AvoidanceBonus", [](Character& ch) -> std::int64_t { return ch.stats().avoidance_uncapped; }},
        {"AccuracyBonus", [](Character& ch) -> std::int64_t { return ch.stats().accuracy_uncapped; }},
        {"StunResistBonus", [](Character& ch) -> std::int64_t { return ch.stats().stun_resist_uncapped; }},
        {"StrikeThroughBonus", [](Character& ch) -> std::int64_t { return ch.stats().strike_through_uncapped; }},
        {"DoTShieldBonus", [](Character& ch) -> std::int64_t { return ch.stats().dot_shielding_uncapped; }},
        {"DamageShieldMitigationBonus", [](Character& ch) -> std::int64_t { return ch.stats().ds_mitigation_uncapped; }},
        // MQ's RoF2 build reads 0 here (eqlib's GetDamageShieldBonus is a stub for it); Hailstone gives the total.
        {"DamageShieldBonus", [](Character& ch) -> std::int64_t { return ch.stats().damage_shield_uncapped; }},
        {"HeroicSTRBonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_str; }},
        {"HeroicINTBonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_int; }},
        {"HeroicWISBonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_wis; }},
        {"HeroicAGIBonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_agi; }},
        {"HeroicDEXBonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_dex; }},
        {"HeroicSTABonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_sta; }},
        {"HeroicCHABonus", [](Character& ch) -> std::int64_t { return ch.stats().heroic_cha; }},
        {"HealAmountBonus", [](Character& ch) -> std::int64_t { return ch.stats().heal_amount; }},
        {"ClairvoyanceBonus", [](Character& ch) -> std::int64_t { return ch.stats().clairvoyance; }},
        {"AttackBonus", [](Character& ch) -> std::int64_t { return ch.stats().attack; }},
        {"HPRegenBonus", [](Character& ch) -> std::int64_t { return ch.stats().hp_regen; }},
        {"ManaRegenBonus", [](Character& ch) -> std::int64_t { return ch.stats().mana_regen; }},
        {"EnduranceRegenBonus", [](Character& ch) -> std::int64_t { return ch.stats().endurance_regen; }},
        {"AttackSpeed", [](Character& ch) -> std::int64_t { return ch.stats().attack_speed; }},
        {"CurrentWeight", [](Character& ch) -> std::int64_t { return ch.stats().weight; }},
        // MQ's GetHPRegen / GetManaRegen / GetEnduranceRegen: with items and buffs, not in combat.
        {"HPRegen", [](Character& ch) -> std::int64_t {
             bool bleeding = false;
             return ch.hp_regen(true, &bleeding, false);
         }},
        {"ManaRegen", [](Character& ch) -> std::int64_t { return ch.mana_regen(true, false); }},
        {"EnduranceRegen", [](Character& ch) -> std::int64_t { return ch.endurance_regen(true, false); }},
        {"MaxAirSupply", [](Character& ch) -> std::int64_t { return ch.max_air_supply(); }},
        {"MaxLevel", [](Character& ch) -> std::int64_t { return ch.max_level(); }},
    };
    for (const Stat& s : kStats) {
        const Read read = s.read;
        me_member(s.name, [read](const Context&, const GameConnection& c, std::string_view) { return player_stat(c, read); });
    }
    me_member("AirSupply", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.air_supply()); });
    me_member("PctAirSupply", [](const Context&, const GameConnection& c, std::string_view) -> V {
        V max = player_stat(c, [](Character& ch) -> std::int64_t { return ch.max_air_supply(); });
        if (max.is_nil() || max.i <= 0) return V::nil();
        return V::integer(std::int64_t{c.air_supply()} * 100 / max.i);
    });
    // The profile's base stats (PcProfile BaseSTR ...).
    using ProfileField = std::uint32_t net::PlayerProfile::*;
    for (const auto& [name, field] : std::initializer_list<std::pair<const char*, ProfileField>>{
             {"BaseSTR", &net::PlayerProfile::str}, {"BaseSTA", &net::PlayerProfile::sta}, {"BaseCHA", &net::PlayerProfile::cha},
             {"BaseDEX", &net::PlayerProfile::dex}, {"BaseINT", &net::PlayerProfile::int_}, {"BaseAGI", &net::PlayerProfile::agi},
             {"BaseWIS", &net::PlayerProfile::wis}}) {
        const ProfileField f = field;
        me_member(name, [f](const Context&, const GameConnection& c, std::string_view) {
            return c.profile() ? V::integer((*c.profile()).*f) : V::nil();
        });
    }
    me_member("Drunk", [](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.drunkenness()); });
    // MQ's spell counters: the detrimental buffs' counters left (TotalCounters: all four kinds).
    me_member("TotalCounters", [](const Context& ctx, const GameConnection&, std::string_view) { return V::integer(debuff_counters(ctx, false).total()); });
    me_member("CountersPoison", [](const Context& ctx, const GameConnection&, std::string_view) { return V::integer(debuff_counters(ctx, false).poison); });
    me_member("CountersDisease", [](const Context& ctx, const GameConnection&, std::string_view) { return V::integer(debuff_counters(ctx, false).disease); });
    me_member("CountersCurse", [](const Context& ctx, const GameConnection&, std::string_view) { return V::integer(debuff_counters(ctx, false).curse); });
    me_member("CountersCorruption", [](const Context& ctx, const GameConnection&, std::string_view) {
        return V::integer(debuff_counters(ctx, false).corruption);
    });
    // The money held on the cursor (copper, silver, gold, platinum in the connection's order).
    for (const auto& [name, coin] : std::initializer_list<std::pair<const char*, std::size_t>>{
             {"CursorPlatinum", 3}, {"CursorGold", 2}, {"CursorSilver", 1}, {"CursorCopper", 0}}) {
        const std::size_t at = coin;
        me_member(name, [at](const Context&, const GameConnection& c, std::string_view) { return V::integer(c.cursor_coins()[at]); });
    }
    me_member("InInstance", [](const Context&, const GameConnection& c, std::string_view) { return V::boolean(c.zone_instance() != 0); });
    me_member("Spawn", [](const Context& ctx, const GameConnection&, std::string_view) { return spawn_value(me(ctx)); });
    me_member("SPA", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        std::int64_t spa = 0;
        if (!parse_int(index, spa) || spa < std::numeric_limits<std::int32_t>::min() || spa > std::numeric_limits<std::int32_t>::max())
            return V::nil();
        return V::integer(c.total_effect_value(static_cast<std::int32_t>(spa)));
    });
    me_member("ExpansionFlags", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->expansions) : V::nil();
    });
    me_member("AmIGroupLeader", [](const Context&, const GameConnection& c, std::string_view) {
        return V::boolean(c.group().active && c.group().is_leader(c.character_name()));
    });
    me_member("AggroLock", [](const Context& ctx, const GameConnection& c, std::string_view) {
        return c.aggro().lock_id ? spawn_value(spawn_of(ctx, c.aggro().lock_id)) : V::nil();
    });
    me_member("SecondaryAggroPlayer", [](const Context& ctx, const GameConnection& c, std::string_view) {
        return c.aggro().secondary_id ? spawn_value(spawn_of(ctx, c.aggro().secondary_id)) : V::nil();
    });
    // The bind point (the profile's first bind): its zone and place.
    me_member("ZoneBound", [](const Context&, const GameConnection& c, std::string_view) -> V {
        if (!c.profile() || c.profile()->binds.empty() || c.profile()->binds[0].zone_id == 0) return V::nil();
        return V::object(g.zone, c.profile()->binds[0].zone_id);
    });
    using BindField = float net::Bind::*;
    for (const auto& [name, field] : std::initializer_list<std::pair<const char*, BindField>>{
             {"ZoneBoundX", &net::Bind::x}, {"ZoneBoundY", &net::Bind::y}, {"ZoneBoundZ", &net::Bind::z}}) {
        const BindField f = field;
        me_member(name, [f](const Context&, const GameConnection& c, std::string_view) -> V {
            if (!c.profile() || c.profile()->binds.empty()) return V::nil();
            return V::number(c.profile()->binds[0].*f);
        });
    }
    // Language[n]: the name of language n (1-based); Language[name]: its number. LanguageSkill[n|name]: the
    // player's skill in it. MQ's range is 27 languages (so Hadal's 27 is out of it).
    me_member("Language", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            if (n < 1 || n > 27) return V::nil();
            return V::string(c.strings().format(game::language_eqstr(static_cast<std::uint32_t>(n - 1)), {}));
        }
        const int id = language_id_by_name(index);
        return id < 0 || id >= 27 ? V::nil() : V::integer(id);
    });
    me_member("LanguageSkill", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        if (index.empty() || !c.profile()) return V::nil();
        std::int64_t n = 0;
        if (!parse_int(index, n)) n = language_id_by_name(index);
        --n;
        if (n < 0 || n >= 27 || static_cast<std::size_t>(n) >= c.profile()->languages.size()) return V::nil();
        return V::integer(c.profile()->languages[static_cast<std::size_t>(n)]);
    });
    // The alternate currencies: AltCurrency[n] by the client's number, and MQ's named ones (0 for one the server
    // has not sent).
    auto alt_currency = [](const GameConnection& c, std::uint32_t id) -> std::int64_t {
        auto it = c.alt_currencies().find(id);
        return it == c.alt_currencies().end() ? 0 : it->second.amount;
    };
    me_member("AltCurrency", [alt_currency](const Context&, const GameConnection& c, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!parse_int(index, n) || n < 0 || n > std::numeric_limits<std::uint32_t>::max()) return V::nil();
        return V::integer(alt_currency(c, static_cast<std::uint32_t>(n)));
    });
    static constexpr std::pair<const char*, std::uint32_t> kCurrencies[] = {
        {"Doubloons", 10}, {"Orux", 11}, {"Phosphenes", 12}, {"Phosphites", 13}, {"Faycites", 14}, {"Chronobines", 15},
        {"SilverTokens", 16}, {"GoldTokens", 17}, {"McKenzie", 18}, {"Bayle", 19}, {"Reclamation", 20},
        {"Brellium", 21}, {"Motes", 22}, {"RebellionChits", 23}, {"DiamondCoins", 24}, {"BronzeFiats", 25},
        {"Voucher", 26}, {"VeliumShards", 27}, {"CrystallizedFear", 28}, {"ShadowStones", 29}, {"DreadStones", 30},
        {"MarksOfValor", 31}, {"MedalsOfHeroism", 32}, {"Commemoratives", 33}, {"Fists", 34}, {"Nobles", 35},
        {"EnergyCrystals", 36}, {"PiecesofEight", 37}};
    for (const auto& [name, id] : kCurrencies) {
        const std::uint32_t currency = id;
        me_member(name, [alt_currency, currency](const Context&, const GameConnection& c, std::string_view) {
            return V::integer(alt_currency(c, currency));
        });
    }
    me_member("RadiantCrystals", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->radiant_crystals) : V::nil();
    });
    me_member("EbonCrystals", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->ebon_crystals) : V::nil();
    });
    me_member("LDoNPoints", [](const Context&, const GameConnection& c, std::string_view) {
        return c.profile() ? V::integer(c.profile()->adventure_points_available) : V::nil();
    });
}

void register_action_methods() {
    // MQ's CharacterMethods: the game's own commands.
    for (const auto& [name, line] : std::initializer_list<std::pair<const char*, const char*>>{
             {"Stand", "/stand on"}, {"Sit", "/sit on"}, {"Dismount", "/dismount"}, {"StopCast", "/stopcast"}}) {
        const std::string cmd = line;
        add(g.character, name, [cmd](const Context& c, const Value&, std::string_view) { return run_method(c, cmd); });
    }
    // SpawnMethods::DoTarget (MQ sets pTarget) and DoFace (Face(me, "id N")): /target id N and /face id N here, so
    // the 'target' and 'move' capabilities apply as they do to the commands.
    spawn_member("DoTarget", [](const Context& c, const game::Spawn& s, std::string_view) {
        return run_method(c, "/target id " + std::to_string(s.id));
    });
    spawn_member("DoFace", [](const Context& c, const game::Spawn& s, std::string_view) {
        return run_method(c, "/face id " + std::to_string(s.id));
    });
    // BuffMethods::Remove (RemoveBuffByIndex): the player's own buffs only; a target's or pet's buff is NULL.
    add(g.buff, "Remove", [](const Context& c, const Value& v, std::string_view) -> V {
        if (v.f != 0 || !buff_of(c, v) || !c.act) return V::nil();
        return V::boolean(c.act("remove_buff", v.i));
    });
    // AuraTypeMethods::Remove: the aura window's Remove on this aura.
    add(g.aura, "Remove", [](const Context& c, const Value& v, std::string_view) -> V {
        if (!c.conn || !c.act) return V::nil();
        const auto& auras = c.conn->auras();
        if (v.i < 0 || v.i >= static_cast<std::int64_t>(auras.size())) return V::nil();
        return V::boolean(c.act("remove_aura", auras[static_cast<std::size_t>(v.i)].spawn_id));
    });
}

void register_spell_ranks() {
    auto sm = [](const char* name, auto fn) {
        add(g.spell, name, [fn](const Context& c, const Value& v, std::string_view index) -> V {
            const game::SpellData* s = spell_data(c, v.i);
            return s ? fn(c, *s, index) : V::nil();
        });
    };
    sm("Rank", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(spell_rank(s)); });
    sm("SpellGroup", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.spell_group); });
    sm("SubSpellGroup", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.spell_subgroup); });
    // BaseName: the name without its rank, cut only when the rank is above 1.
    sm("BaseName", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::string(spell_rank(s) > 1 ? truncate_spell_rank_name(s.name) : s.name);
    });
    // RankName: the rank of this spell the player has, a spell. MQ looks in order at the AAs (a name starting with
    // this spell's whose spell shares its group, category and subcategory), the combat abilities the window lists (the
    // same group, a name starting with this one's), and the spell book (this spell, or the same non-zero group and a
    // name starting with this one's); with none, this spell. For the AAs MQ asks each ability's rank at the player's
    // level (GetAAById), which is not decoded: here each AA's rank is the one the AltAbility TLO takes (the player's
    // own, else the table's first; docs/unknowns.md "AltAbility[name]'s rank").
    sm("RankName", [](const Context& c, const game::SpellData& s, std::string_view) -> V {
        if (!c.conn) return V::object(g.spell, s.id);
        const auto starts = [](std::string_view text, std::string_view prefix) {
            return text.size() >= prefix.size() && iequals(text.substr(0, prefix.size()), prefix);
        };
        const auto& aa = c.conn->alt_adv();
        std::set<std::int32_t> seen;
        for (const auto& [id, first] : aa.table) {
            if (!seen.insert(first.group).second) continue;
            const game::AltAbility* a = aa.owned_rank(first.group);
            if (!a) a = &first;
            if (a->spell == -1 || !starts(c.conn->aa_name(*a), s.name)) continue;
            const game::SpellData* f = spell_data(c, a->spell);
            if (f && f->spell_group == s.spell_group && f->category == s.category && f->subcategory == s.subcategory)
                return V::object(g.spell, f->id);
        }
        for (std::int32_t i = 0; i < 300; ++i) {
            const game::SpellData* f = spell_data(c, c.conn->combat_ability(i));
            if (f && f->spell_group == s.spell_group && starts(f->name, s.name) && combat_ability_shown(*c.conn, i, *f))
                return V::object(g.spell, f->id);
        }
        for (std::uint32_t id : c.conn->spell_state().book) {
            const game::SpellData* f = spell_data(c, id);
            if (f && (f->id == s.id || (s.spell_group != 0 && f->spell_group == s.spell_group && starts(f->name, s.name))))
                return V::object(g.spell, f->id);
        }
        return V::object(g.spell, s.id);
    });
    // The effect slots, by 1-based slot: NULL without one.
    sm("NumEffects", [](const Context&, const game::SpellData& s, std::string_view) {
        return V::integer(static_cast<std::int64_t>(s.effect.size()));
    });
    sm("HasSPA", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        std::int64_t spa = 0;
        if (index.empty() || !parse_int(index, spa) || spa < 0) return V::nil(); // MQ: GetIntFromString(Index, -1) < 0
        return V::boolean(spa <= std::numeric_limits<std::int32_t>::max() && has_spa(s, static_cast<std::int32_t>(spa)));
    });
    sm("Attrib", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i ? V::integer(slot_of(s.effect, *i)) : V::nil();
    });
    sm("Base2", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i ? V::integer(slot_of(s.base2, *i)) : V::nil();
    });
    sm("Max", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i ? V::integer(slot_of(s.max, *i)) : V::nil();
    });
    sm("Calc", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i ? V::integer(slot_of(s.formula, *i)) : V::nil();
    });
    // MQ's Extra is the record's third text field, which EQEmu calls teleport_zone (a summoned pet's or a zone's name).
    sm("Extra", [](const Context&, const game::SpellData& s, std::string_view) { return V::string(s.teleport_zone); });
    // The reagents by 1-based slot (4 of each): NULL outside them.
    sm("ReagentID", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i && *i < s.reagent_id.size() ? V::integer(s.reagent_id[*i]) : V::nil();
    });
    sm("ReagentCount", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i && *i < s.reagent_count.size() ? V::integer(s.reagent_count[*i]) : V::nil();
    });
    sm("NoExpendReagentID", [](const Context&, const game::SpellData& s, std::string_view index) -> V {
        auto i = effect_slot(index);
        return i && *i < s.no_expend_reagent.size() ? V::integer(s.no_expend_reagent[*i]) : V::nil();
    });
    sm("AutoCast", [](const Context&, const game::SpellData& s, std::string_view) { return V::integer(s.recourse_link); });
    // Trigger[n]: the spell the n-th effect slot triggers (SPA 469/470: the highest rank of that spell group in the
    // book; 374/340: that spell); with no trigger effect, no slot or a slot out of range, the AutoCast spell.
    sm("Trigger", [](const Context& c, const game::SpellData& s, std::string_view index) -> V {
        const std::int32_t spa = trigger_spa(s);
        const std::int32_t autocast = s.recourse_link;
        if (spa == 0 && autocast == 0) return V::nil();
        std::int64_t n = 0;
        if (!parse_int(index, n)) n = 0;
        const std::int64_t i = n - 1;
        if (spa == 0 || i < 0 || i >= static_cast<std::int64_t>(s.effect.size())) return spell_value(c, static_cast<std::uint32_t>(autocast));
        const std::int32_t base2 = s.base2[static_cast<std::size_t>(i)];
        if (base2 == 0) return V::nil();
        if (spa == kSpaTriggerBestInGroup || spa == kSpaChanceBestInGroup) {
            const game::SpellData* f = highest_learned_in_group(c, base2);
            return f ? V::object(g.spell, f->id) : V::nil();
        }
        return spell_value(c, static_cast<std::uint32_t>(base2));
    });
    // Stacks[ticks] (and NewStacks): it would land on the player (FindAffectSlot), and with a number, only over a buff
    // with fewer ticks left than that (a spell without a duration never).
    for (const char* name : {"Stacks", "NewStacks"}) {
        sm(name, [](const Context& c, const game::SpellData& s, std::string_view index) -> V {
            if (!c.conn) return V::nil();
            const std::int32_t slot = c.conn->spell_landing_slot(s.id);
            const auto& buffs = c.conn->spell_state().buffs;
            if (slot < 0 || static_cast<std::size_t>(slot) >= buffs.size()) return V::boolean(false);
            std::int64_t ticks = 0;
            if (!parse_int(index, ticks)) ticks = 0;
            if (ticks == 0) return V::boolean(true);
            const auto& b = buffs[static_cast<std::size_t>(slot)];
            const std::int64_t left = b.empty() ? 0 : buff_ticks_left(c, b);
            return V::boolean(ticks > 0 && c.conn->spell_duration_ticks(s) >= 1 && left < ticks);
        });
    }
    // StacksPet[ticks]: no pet buff blocks it (WillStackWith), a blocking buff counting only when its duration is
    // permanent or it has more ticks left than the number (with no number, always). TRUE with no pet, as MQ's empty pet window.
    sm("StacksPet", [](const Context& c, const game::SpellData& s, std::string_view index) -> V {
        if (!c.conn) return V::nil();
        std::int64_t ticks = 0;
        if (!parse_int(index, ticks)) ticks = 0;
        for (const auto& [slot, b] : c.conn->pet_buffs()) {
            const game::SpellData* d = b.empty() ? nullptr : spell_data(c, b.spell);
            if (!d || c.conn->spell_landing_slot(s.id, d->id) != -1) continue;
            // (MQ: GetSpellDuration(buff, level) < -1, or the pet window's timer in whole ticks above the number)
            if (ticks == 0 || c.conn->spell_duration_ticks(*d) < -1 || buff_ticks_left(c, b) > ticks) return V::boolean(false);
        }
        return V::boolean(true);
    });
}
} // namespace

// MQ2Nav's destination syntax in an index: "id <#>", "target", "spawn <search>", "loc <y> <x> <z>", "locxyz <x> <y>
// <z>", or a spawn search. World coordinates.
std::optional<glm::vec3> nav_destination(const Context& c, std::string_view index) {
    if (!c.conn) return std::nullopt;
    std::vector<std::string> w;
    for (std::size_t i = 0; i < index.size();) {
        while (i < index.size() && (index[i] == ' ' || index[i] == ',')) ++i;
        std::size_t j = i;
        while (j < index.size() && index[j] != ' ' && index[j] != ',') ++j;
        if (j > i) w.emplace_back(index.substr(i, j - i));
        i = j;
    }
    if (w.empty()) return std::nullopt;
    auto read = [&](std::size_t i) -> std::optional<double> {
        double d = 0;
        if (i >= w.size() || !parse_float(w[i], d)) return std::nullopt;
        return d;
    };
    auto num = [&](std::size_t i) { return read(i) ? in_range<float>(*read(i)) : std::nullopt; };
    const game::Spawn* s = nullptr;
    if (iequals(w[0], "loc") || iequals(w[0], "locyxz") || iequals(w[0], "locxyz")) {
        auto a = num(1), b = num(2), z = num(3);
        if (!a || !b || !z) return std::nullopt;
        return game::server_to_world(iequals(w[0], "locxyz") ? glm::vec3(*a, *b, *z) : glm::vec3(*b, *a, *z));
    }
    if (iequals(w[0], "id")) {
        if (auto id = read(1) ? in_range<std::uint32_t>(*read(1)) : std::nullopt) s = spawn_of(c, *id);
    } else if (iequals(w[0], "target")) {
        s = spawn_of(c, c.conn->world().target_id);
    } else {
        // MQ2Nav's ParseDestination: "spawn <search>" searches the rest, up to its last '|' (where /nav's options
        // start: "spawn pc rekka | dist=10"). Without the keyword the whole index is the search.
        std::string_view search = index;
        if (iequals(w[0], "spawn")) {
            search.remove_prefix(std::min(search.size(), search.find_first_not_of(" ,")));
            search.remove_prefix(w[0].size());
            if (const std::size_t bar = search.rfind('|'); bar != std::string_view::npos)
                search = search.substr(0, bar);
        }
        for (const game::Spawn* f : find_spawns(search, *c.conn, c.can_see))
            if (!is_me(c, *f)) {
                s = f;
                break;
            }
    }
    if (!s) return std::nullopt;
    return spawn_position(*s) - glm::vec3(0.0f, 0.0f, s->heights.avatar_height);
}

// The Navigation TLO (MQ2Nav's members, over the client's navigation: nav/nav_control.h).
void register_navigation() {
    auto status = [](const Context& c) { return c.nav ? std::optional(c.nav->status()) : std::nullopt; };
    add(g.navigation, "Active", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->active);
    });
    add(g.navigation, "Paused", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->paused);
    });
    add(g.navigation, "MeshLoaded", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->mesh_loaded);
    });
    // Hailstone's own: the mesh's build and the walk's goal.
    add(g.navigation, "MeshComplete", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->mesh_complete);
    });
    add(g.navigation, "TilesBuilt", [status](const Context& c, const Value&, std::string_view) -> V {
        auto s = status(c);
        return s ? V::integer(static_cast<std::int64_t>(s->tiles_done)) : V::nil();
    });
    add(g.navigation, "TilesTotal", [status](const Context& c, const Value&, std::string_view) -> V {
        auto s = status(c);
        return s ? V::integer(static_cast<std::int64_t>(s->tiles_total)) : V::nil();
    });
    add(g.navigation, "Destination", [status](const Context& c, const Value&, std::string_view) -> V {
        auto s = status(c);
        return s && s->active ? V::string(s->goal) : V::nil();
    });
    add(g.navigation, "Remaining", [status](const Context& c, const Value&, std::string_view) -> V {
        auto s = status(c);
        return s && s->active ? V::number(s->remaining) : V::nil();
    });
    add(g.navigation, "PathExists", [](const Context& c, const Value&, std::string_view index) {
        auto to = nav_destination(c, index);
        return V::boolean(c.nav && to && c.nav->path_length(*to).has_value());
    });
    add(g.navigation, "PathLength", [](const Context& c, const Value&, std::string_view index) -> V {
        auto to = nav_destination(c, index);
        std::optional<float> len = c.nav && to ? c.nav->path_length(*to) : std::nullopt;
        // MQ2Nav answers -1 when there is no path.
        return V::number(len ? *len : -1.0);
    });
    Type& t = const_cast<Type&>(*g.navigation);
    t.to_value = [status](const Context& c, const Value&) {
        auto s = status(c);
        return V::boolean(s && s->active);
    };
}

// The Stick TLO (MQ2MoveUtils' members, over NavControl::stick): Active, Status ("ON", "PAUSED", "OFF"), Distance,
// StickTarget (the spawn's id), StickTargetName.
void register_stick() {
    auto status = [](const Context& c) { return c.nav ? std::optional(c.nav->status()) : std::nullopt; };
    auto on = [status](const Context& c) {
        auto s = status(c);
        return s && s->stick_spawn != 0 ? s : std::nullopt;
    };
    add(g.stick, "Active", [on](const Context& c, const Value&, std::string_view) { return V::boolean(on(c).has_value()); });
    add(g.stick, "Status", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::string(!s ? "OFF" : s->paused ? "PAUSED" : "ON");
    });
    add(g.stick, "Distance", [on](const Context& c, const Value&, std::string_view) -> V {
        auto s = on(c);
        return s ? V::number(s->stick_distance) : V::nil();
    });
    add(g.stick, "StickTarget", [on](const Context& c, const Value&, std::string_view) -> V {
        auto s = on(c);
        return s ? V::integer(s->stick_spawn) : V::integer(0);
    });
    add(g.stick, "StickTargetName", [on](const Context& c, const Value&, std::string_view) -> V {
        auto s = on(c);
        const game::Spawn* sp = s ? spawn_of(c, s->stick_spawn) : nullptr;
        return sp ? V::string(sp->name) : V::nil();
    });
    // Behind and Stopped (MQ2MoveUtils'): about the stick's spawn while sticking, else the target, as MQ2MoveUtils
    // reads its held spawn or the target. Stopped: within the stick's distance on the flat (without a stick, the
    // target's MaxRangeTo, where MQ2MoveUtils falls back on the melee range). Behind: Stopped, and the player within
    // 45 degrees of the spawn's back by where it stands, the arc /stick behind holds to (MQ2MoveUtils compares the
    // two headings, within 45 of its 512 units: Hailstone's own measure).
    struct Place {
        float away = 0.0f, reach = 0.0f;
        bool behind = false;
    };
    auto place = [status](const Context& c) -> std::optional<Place> {
        auto s = status(c);
        if (!s || !c.conn) return std::nullopt;
        const game::Spawn* me = c.conn->world().player();
        const game::Spawn* sp = spawn_of(c, s->stick_spawn ? s->stick_spawn : c.conn->world().target_id);
        if (!me || !sp || sp == me) return std::nullopt;
        Place p;
        p.reach = s->stick_spawn ? s->stick_distance : std::max(sp->melee_radius, 14.0f);
        const glm::vec2 to_me = glm::vec2(spawn_position(*me) - spawn_position(*sp));
        p.away = glm::length(to_me);
        const float yaw = game::heading_to_yaw(sp->display_valid ? sp->display_heading : sp->heading);
        const glm::vec2 facing(std::cos(yaw), std::sin(yaw));
        p.behind = p.away > 0.01f && glm::dot(to_me / p.away, -facing) >= std::cos(glm::radians(45.0f));
        return p;
    };
    add(g.stick, "Stopped", [place](const Context& c, const Value&, std::string_view) {
        auto p = place(c);
        return V::boolean(p && p->away <= p->reach);
    });
    add(g.stick, "Behind", [place](const Context& c, const Value&, std::string_view) {
        auto p = place(c);
        return V::boolean(p && p->away <= p->reach && p->behind);
    });
    Type& t = const_cast<Type&>(*g.stick);
    t.to_value = [on](const Context& c, const Value&) { return V::string(on(c) ? "ON" : "OFF"); };
}

// The MoveTo TLO (MQ2MoveUtils' members, over the client's /moveto: NavStatus::moveto): Moving, Stopped (the last
// /moveto arrived; cleared by the next one), ArrivalDist, Broken; "ON", "PAUSED" or "OFF" as its text. Broken is
// MQ2MoveUtils' walk ended by aggro or a hit, which Hailstone's never is: always FALSE. UseWalk, ArrivalDistY and
// ArrivalDistX are not here.
void register_moveto();

// The MoveUtils TLO (MQ2MoveUtils' members): Stuck, a /moveto's or /stick's walk that has stalled and not moved on
// since (NavStatus::stuck: the walk found no progress for a second, and is jumping and strafing or asking for a new
// path). MQ2MoveUtils' own test (under a tenth of a unit moved per pulse, its StuckLogic) is not taken: Hailstone's
// walk has its own (nav/path_follower.h), so Stuck turns TRUE later than MQ2MoveUtils' would. Command and its text: the
// command walking, "STICK", "MOVETO" or "NONE" (MQ2MoveUtils' CIRCLE and MAKECAMP are not in Hailstone). Its settings
// and the rest (Summoned, StuckLogic, Verbosity, Aggro, the pause delays, PulseCheck, PulseUnstuck, TryToJump,
// DistStuck, Version, MovePause, GM) are not here.
void register_moveutils() {
    auto status = [](const Context& c) { return c.nav ? std::optional(c.nav->status()) : std::nullopt; };
    auto command = [status](const Context& c) {
        auto s = status(c);
        return std::string(!s ? "NONE" : s->stick_spawn != 0 ? "STICK" : s->moveto ? "MOVETO" : "NONE");
    };
    add(g.moveutils, "Stuck", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->stuck);
    });
    add(g.moveutils, "Command", [command](const Context& c, const Value&, std::string_view) {
        return V::string(command(c));
    });
    Type& t = const_cast<Type&>(*g.moveutils);
    t.to_value = [command](const Context& c, const Value&) { return V::string(command(c)); };
}

// Me.Bandolier[name|#] (MQ's CharacterMembers::Bandolier and MQ2BandolierType): a set by its name, any case, or its
// number (1..20, clamped as MQ clamps it); NULL for a name no set has. A set without a name answers NULL to every
// member, as MQ's GetMember fails on it. Its text is its name. i: the set's index (0..19).
//  - Active: each of its four items (primary, secondary, range, ammo) is the one worn in that slot, an empty one
//    matching an empty slot, as MQ compares the ids;
//  - Index (1..20), Name, Item[1..4] (clamped): a bandolieritem (ID, IconID, Name; its text the name). i: set * 4 +
//    item.
// MQ's Activate method is not here: /bandolier activate <name> (the game's own command) does it.
const game::BandolierSet* bandolier_set(const Context& c, std::int64_t index) {
    if (!c.conn || index < 0 || index >= game::kBandolierSets) return nullptr;
    const auto& sets = c.conn->bandolier();
    if (index >= static_cast<std::int64_t>(sets.size())) return nullptr;
    const game::BandolierSet& s = sets[static_cast<std::size_t>(index)];
    return s.name.empty() ? nullptr : &s;
}

// The AdvPath TLO (MQ2AdvPath's members, over the client's /afollow: NavStatus::afollow_*): its text is TRUE, as
// MQ2AdvPath's. Active: TRUE (the follow is there). State: 1 following, 0 not (MQ2AdvPath's 2 playing and 3 recording
// are paths, not here). Status: 0 off, 1 on, 2 paused. Following, Paused, WaitingWarp; Playing and Recording FALSE.
// Waypoints: the trail's points left; Length: its flat length with the gap to the spawn; Monitor: the spawn followed.
// MQ2AdvPath's path members (Path, CheckPoint, X/Y/Z, Flag1-9 ...) are not here.
void register_advpath() {
    auto status = [](const Context& c) { return c.nav ? std::optional(c.nav->status()) : std::nullopt; };
    auto on = [status](const Context& c) {
        auto s = status(c);
        return s && s->afollow_spawn != 0 ? s : std::nullopt;
    };
    add(g.advpath, "Active", [](const Context&, const Value&, std::string_view) { return V::boolean(true); });
    add(g.advpath, "State", [on](const Context& c, const Value&, std::string_view) {
        return V::integer(on(c) ? 1 : 0);
    });
    add(g.advpath, "Status", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::integer(!s ? 0 : s->paused ? 2 : 1);
    });
    add(g.advpath, "Following", [on](const Context& c, const Value&, std::string_view) {
        return V::boolean(on(c).has_value());
    });
    add(g.advpath, "Paused", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::boolean(s && s->paused);
    });
    add(g.advpath, "WaitingWarp", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::boolean(s && s->afollow_waiting_warp);
    });
    add(g.advpath, "Playing", [](const Context&, const Value&, std::string_view) { return V::boolean(false); });
    add(g.advpath, "Recording", [](const Context&, const Value&, std::string_view) { return V::boolean(false); });
    add(g.advpath, "Waypoints", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::integer(s ? static_cast<std::int64_t>(s->afollow_waypoints) : 0);
    });
    add(g.advpath, "Length", [on](const Context& c, const Value&, std::string_view) {
        auto s = on(c);
        return V::number(s ? s->afollow_length : 0.0);
    });
    add(g.advpath, "Monitor", [on](const Context& c, const Value&, std::string_view) -> V {
        auto s = on(c);
        return s ? spawn_value(spawn_of(c, s->afollow_spawn)) : V::nil();
    });
    Type& t = const_cast<Type&>(*g.advpath);
    t.to_value = [](const Context&, const Value&) { return V::string("TRUE"); };
}

void register_bandolier() {
    me_member("Bandolier", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        std::int64_t n = 0;
        if (parse_int(index, n))
            return V::object(g.bandolier, std::clamp<std::int64_t>(n, 1, game::kBandolierSets) - 1);
        if (index.empty()) return V::nil();
        const int found = c.bandolier_find(std::string(index));
        return found >= 0 ? V::object(g.bandolier, found) : V::nil();
    });
    Type& t = const_cast<Type&>(*g.bandolier);
    t.to_value = [](const Context& c, const Value& v) -> V {
        const game::BandolierSet* s = bandolier_set(c, v.i);
        return s ? V::string(s->name) : V::nil();
    };
    add(g.bandolier, "Active", [](const Context& c, const Value& v, std::string_view) -> V {
        const game::BandolierSet* s = bandolier_set(c, v.i);
        if (!s) return V::nil();
        for (std::size_t k = 0; k < game::kBandolierSlots.size(); ++k) {
            const net::Item* worn = c.conn->inventory().at(net::ItemSlot::possessions(game::kBandolierSlots[k]));
            if (s->items[k].id != (worn ? worn->id : 0u)) return V::boolean(false);
        }
        return V::boolean(true);
    });
    add(g.bandolier, "Index", [](const Context& c, const Value& v, std::string_view) -> V {
        return bandolier_set(c, v.i) ? V::integer(v.i + 1) : V::nil();
    });
    add(g.bandolier, "Name", [](const Context& c, const Value& v, std::string_view) -> V {
        const game::BandolierSet* s = bandolier_set(c, v.i);
        return s ? V::string(s->name) : V::nil();
    });
    add(g.bandolier, "Item", [](const Context& c, const Value& v, std::string_view index) -> V {
        std::int64_t n = 0;
        if (!bandolier_set(c, v.i) || index.empty()) return V::nil();
        if (!parse_int(index, n)) n = 0; // MQ's GetIntFromString(Index, 0)
        n = std::clamp<std::int64_t>(n - 1, 0, static_cast<std::int64_t>(game::kBandolierSlots.size()) - 1);
        return V::object(g.bandolier_item, v.i * 4 + n);
    });
    auto item = [](const Context& c, const Value& v) -> const game::BeltItem* {
        const game::BandolierSet* s = bandolier_set(c, v.i / 4);
        return s ? &s->items[static_cast<std::size_t>(v.i % 4)] : nullptr;
    };
    Type& it = const_cast<Type&>(*g.bandolier_item);
    it.to_value = [item](const Context& c, const Value& v) -> V {
        const game::BeltItem* b = item(c, v);
        return b ? V::string(b->name) : V::nil();
    };
    add(g.bandolier_item, "ID", [item](const Context& c, const Value& v, std::string_view) -> V {
        const game::BeltItem* b = item(c, v);
        return b ? V::integer(b->id) : V::nil();
    });
    add(g.bandolier_item, "IconID", [item](const Context& c, const Value& v, std::string_view) -> V {
        const game::BeltItem* b = item(c, v);
        return b ? V::integer(b->icon) : V::nil();
    });
    add(g.bandolier_item, "Name", [item](const Context& c, const Value& v, std::string_view) -> V {
        const game::BeltItem* b = item(c, v);
        return b ? V::string(b->name) : V::nil();
    });
}

// Me.Aura and its auratype (MQ2CharacterType's Aura, MQ2AuraType): the player's auras as OP_UpdateAura listed
// them, in the order they came. A number is 1-based; a name matches the start of an aura's name, ignoring case
// (MQ's _strnicmp over the index's length); no index is the first aura. NULL while the player has none.
// Remove is in register_action_methods.
const net::AuraUpdate* aura_at(const Context& c, std::int64_t n) {
    if (!c.conn || n < 0 || n >= static_cast<std::int64_t>(c.conn->auras().size())) return nullptr;
    return &c.conn->auras()[static_cast<std::size_t>(n)];
}

void register_auras() {
    me_member("Aura", [](const Context&, const GameConnection& c, std::string_view index) -> V {
        const auto& auras = c.auras();
        if (auras.empty()) return V::nil();
        if (index.empty()) return V::object(g.aura, 0);
        std::int64_t n = 0;
        if (parse_int(index, n))
            return n >= 1 && n <= static_cast<std::int64_t>(auras.size()) ? V::object(g.aura, n - 1) : V::nil();
        for (std::size_t k = 0; k < auras.size(); ++k)
            if (istarts_with(auras[k].name, index)) return V::object(g.aura, static_cast<std::int64_t>(k));
        return V::nil();
    });
    Type& t = const_cast<Type&>(*g.aura);
    t.to_value = [](const Context& c, const Value& v) -> V {
        const net::AuraUpdate* a = aura_at(c, v.i);
        return a ? V::string(a->name) : V::nil();
    };
    add(g.aura, "ID", [](const Context& c, const Value& v, std::string_view) -> V {
        return aura_at(c, v.i) ? V::integer(v.i + 1) : V::nil();
    });
    add(g.aura, "Name", [](const Context& c, const Value& v, std::string_view) -> V {
        const net::AuraUpdate* a = aura_at(c, v.i);
        return a ? V::string(a->name) : V::nil();
    });
    add(g.aura, "SpawnID", [](const Context& c, const Value& v, std::string_view) -> V {
        const net::AuraUpdate* a = aura_at(c, v.i);
        return a ? V::integer(a->spawn_id) : V::nil();
    });
    // Where the index first appears in the name, 1-based and ignoring case; NULL when it does not.
    add(g.aura, "Find", [](const Context& c, const Value& v, std::string_view index) -> V {
        const net::AuraUpdate* a = aura_at(c, v.i);
        if (!a || index.empty() || index.size() > a->name.size()) return V::nil();
        for (std::size_t pos = 0; pos + index.size() <= a->name.size(); ++pos)
            if (iequals(std::string_view(a->name).substr(pos, index.size()), index))
                return V::integer(static_cast<std::int64_t>(pos) + 1);
        return V::nil();
    });
}

void register_moveto() {
    auto status = [](const Context& c) { return c.nav ? std::optional(c.nav->status()) : std::nullopt; };
    add(g.moveto, "Moving", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->moveto);
    });
    add(g.moveto, "Stopped", [status](const Context& c, const Value&, std::string_view) {
        auto s = status(c);
        return V::boolean(s && s->moveto_arrived);
    });
    add(g.moveto, "ArrivalDist", [](const Context& c, const Value&, std::string_view) -> V {
        return c.nav ? V::number(c.nav->moveto_distance()) : V::nil();
    });
    add(g.moveto, "Broken", [](const Context&, const Value&, std::string_view) { return V::boolean(false); });
    Type& t = const_cast<Type&>(*g.moveto);
    t.to_value = [status](const Context& c, const Value&) {
        auto s = status(c);
        return V::string(!s || !s->moveto ? "OFF" : s->paused ? "PAUSED" : "ON");
    };
}

// The Lua TLO (MQ2Lua.cpp's MQ2LuaType and MQ2LuaInfoType). Hailstone's scripts have names but no process ids, and
// a script that ended is let go rather than kept for its return values, so Script[...] finds only a script the host
// still holds, by name; PID, PIDs, StartTime, EndTime and Return are NULL.
static std::optional<LuaScriptInfo> lua_script(const Context& c, std::string_view name) {
    if (!c.lua_scripts || name.empty()) return std::nullopt;
    for (auto& s : c.lua_scripts())
        if (iequals(s.name, name)) return std::move(s);
    return std::nullopt;
}

static void register_lua() {
    Type& lua = const_cast<Type&>(*g.lua);
    lua.to_value = [](const Context&, const Value&) { return V::string("Lua"); };
    add(g.lua, "Dir", [](const Context& c, const Value&, std::string_view index) -> V {
        const std::string& dir = index.empty() || iequals(index, "lua") ? c.lua_dir
                                 : iequals(index, "modules")             ? c.lua_modules_dir
                                                                         : std::string();
        return dir.empty() ? V::nil() : V::string(dir);
    });
    add(g.lua, "Script", [](const Context& c, const Value&, std::string_view index) -> V {
        auto s = lua_script(c, index);
        return s ? V::object(g.luainfo, 0, 0, s->name) : V::nil();
    });
    Type& info = const_cast<Type&>(*g.luainfo);
    info.to_value = [](const Context&, const Value&) { return V::nil(); }; // MQ: the return values, which ended scripts have
    add(g.luainfo, "Name", [](const Context& c, const Value& v, std::string_view) -> V {
        auto s = lua_script(c, v.s);
        return s ? V::string(s->name) : V::nil();
    });
    add(g.luainfo, "Status", [](const Context& c, const Value& v, std::string_view) -> V {
        auto s = lua_script(c, v.s);
        return s ? V::string(s->status) : V::nil();
    });
    add(g.luainfo, "Arguments", [](const Context& c, const Value& v, std::string_view) -> V {
        auto s = lua_script(c, v.s);
        if (!s) return V::nil();
        std::string out;
        for (const auto& a : s->args) out += (out.empty() ? "" : ",") + a;
        return V::string(out);
    });
    add(g.luainfo, "ReturnCount", [](const Context& c, const Value& v, std::string_view) -> V {
        return lua_script(c, v.s) ? V::integer(0) : V::nil();
    });
}

// MQ's DegToRad is 180/pi: Sin[x] takes degrees, Asin gives them.
constexpr double kDegToRad = 57.295779513082320876846364344191;

// MQ's GetVec3FromString: up to three numbers split by commas (or, with no comma, by spaces); a missing one is the
// default's, an empty one gives back the whole default.
static glm::vec3 vec3_from_text(std::string_view s, const glm::vec3& fail) {
    const auto trim_blank = [](std::string_view t) {
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front()))) t.remove_prefix(1);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.remove_suffix(1);
        return t;
    };
    s = trim_blank(s);
    glm::vec3 out = fail;
    const char delim = s.find(',') != std::string_view::npos ? ',' : ' ';
    std::size_t start = 0;
    for (int k = 0; k < 3 && start != std::string_view::npos; ++k) {
        const std::size_t end = s.find(delim, start);
        const std::string_view part = trim_blank(s.substr(start, end == std::string_view::npos ? s.npos : end - start));
        if (part.empty()) return fail;
        out[k] = static_cast<float>(double_from_text(part, fail[k]));
        if (end == std::string_view::npos) break;
        start = s.find_first_not_of(' ', end + 1);
    }
    return out;
}

// MQ's Math, If and Range (MQ2MathType.cpp, MQ2Data.cpp dataIf, MQ2BasicTypes.cpp MQ2RangeType as the
// specification), over mq/calc.h. Math's and Range's members are NULL without an index.
static void register_math(Registry& r) {
    Type& math = r.type("math");
    const Type* math_type = &math;
    math.to_value = [](const Context&, const Value&) { return V::nil(); }; // ${Math} alone is NULL
    // A Calculate result as MQ's float type keeps it (Dest.Float = (float)result).
    const auto calc_member = [&math](const char* name, double (*fn)(double)) {
        math.members[name] = [fn](const Context&, const Value&, std::string_view index) -> V {
            if (index.empty()) return V::nil();
            const auto v = calculate(index);
            return v ? V::number(static_cast<double>(static_cast<float>(fn(*v)))) : V::nil();
        };
    };
    calc_member("Calc", [](double x) { return x; });
    calc_member("Sqrt", [](double x) { return std::sqrt(x); });
    calc_member("Sin", [](double x) { return std::sin(x / kDegToRad); });
    calc_member("Cos", [](double x) { return std::cos(x / kDegToRad); });
    calc_member("Tan", [](double x) { return std::tan(x / kDegToRad); });
    calc_member("Asin", [](double x) { return std::asin(x) * kDegToRad; });
    calc_member("Acos", [](double x) { return std::acos(x) * kDegToRad; });
    calc_member("Atan", [](double x) { return std::atan(x) * kDegToRad; });
    math.members["Abs"] = [](const Context&, const Value&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        const auto v = calculate(index);
        if (!v) return V::nil();
        float f = static_cast<float>(*v);
        if (f < 0) f = -f; // (-0 stays -0, as in MQ)
        return V::number(f);
    };
    // Rand[max] or Rand[min,max]: a whole number from min (0) to max, both included; NULL when min > max.
    math.members["Rand"] = [](const Context&, const Value&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        int lo = 0, hi = 0;
        if (const auto comma = index.find(','); comma != std::string_view::npos) {
            lo = int_from_text(index.substr(0, comma), 0);
            hi = int_from_text(index.substr(comma + 1), 0);
        } else {
            hi = int_from_text(index, 0);
        }
        if (lo > hi) return V::nil();
        thread_local std::mt19937 rng{std::random_device{}()};
        return V::integer(std::uniform_int_distribution<int>(lo, hi)(rng));
    };
    math.members["Not"] = [](const Context&, const Value&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        return V::integer(~int_from_text(index, 0));
    };
    math.members["Hex"] = [](const Context&, const Value&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        return V::string(std::format("0x{:X}", static_cast<std::uint32_t>(int_from_text(index, 0))));
    };
    // Dec[hex]: MQ's sscanf "%x": blanks, a sign, an optional 0x, hex digits; NULL when there are none. Past 32 bits
    // it is held at 0xFFFFFFFF, strtoul's way (docs/unknowns.md: what MSVC's scanf does there is unconfirmed).
    math.members["Dec"] = [](const Context&, const Value&, std::string_view index) -> V {
        const auto hex = [&index](std::size_t at) {
            return at < index.size() && std::isxdigit(static_cast<unsigned char>(index[at])) != 0;
        };
        std::size_t i = 0;
        while (i < index.size() && std::isspace(static_cast<unsigned char>(index[i]))) ++i;
        bool negative = false;
        if (i < index.size() && (index[i] == '-' || index[i] == '+')) negative = index[i++] == '-';
        if (i + 1 < index.size() && index[i] == '0' && (index[i + 1] == 'x' || index[i + 1] == 'X') && hex(i + 2)) i += 2;
        std::uint64_t v = 0;
        bool any = false;
        for (; hex(i); ++i) {
            const int ch = std::tolower(static_cast<unsigned char>(index[i]));
            const auto digit = static_cast<std::uint64_t>(ch <= '9' ? ch - '0' : ch - 'a' + 10);
            v = std::min<std::uint64_t>(v * 16 + digit, 0x1'0000'0000ull);
            any = true;
        }
        if (!any) return V::nil();
        auto u = static_cast<std::uint32_t>(std::min<std::uint64_t>(v, 0xFFFF'FFFFull));
        if (negative) u = 0u - u;
        return V::integer(static_cast<std::int32_t>(u));
    };
    // Clamp[n,min,max]: arguments split by commas or blanks; min wins when min > max.
    math.members["Clamp"] = [](const Context&, const Value&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        const int n = int_from_text(get_arg(index, 1, true), 0);
        const int lo = int_from_text(get_arg(index, 2, true), 0);
        const int hi = int_from_text(get_arg(index, 3, true), 0);
        return V::integer(std::max(lo, std::min(n, hi)));
    };
    // Distance[y,x,z:y,x,z]: 3D, in MQ's Loc order (the server's coordinates); a missing coordinate, or the whole
    // second point, is the player's.
    math.members["Distance"] = [](const Context& c, const Value&, std::string_view index) -> V {
        const game::Spawn* m = me(c);
        if (index.empty() || !m) return V::nil();
        const glm::vec3 sp = game::world_to_server(spawn_position(*m));
        const glm::vec3 player{sp.y, sp.x, sp.z};
        const auto colon = index.find(':');
        const glm::vec3 a = vec3_from_text(index.substr(0, colon), player);
        const glm::vec3 b = colon == std::string_view::npos ? player : vec3_from_text(index.substr(colon + 1), player);
        return V::number(glm::distance(a, b));
    };
    r.add_tlo("Math", [math_type](const Context&, std::string_view) { return V::object(math_type, 0); },
              "Evaluate expressions and calculate distances.");

    // If[condition,whentrue,whenfalse], or with exactly two '~' If[condition~whentrue~whenfalse]: the text of one
    // branch (the false one runs to the end, commas included); NULL when the condition does not calculate.
    r.add_tlo("If", [](const Context&, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        const char sep = std::count(index.begin(), index.end(), '~') == 2 ? '~' : ',';
        const auto first = index.find(sep);
        if (first == std::string_view::npos) return V::nil();
        const auto second = index.find(sep, first + 1);
        if (second == std::string_view::npos) return V::nil();
        const auto cond = calculate(index.substr(0, first));
        if (!cond) return V::nil();
        return V::string(std::string(*cond != 0.0 ? index.substr(first + 1, second - first - 1) : index.substr(second + 1)));
    }, "Choose one of two values using a condition.");

    // Range.Between[a,b:n] (a <= n <= b) and Range.Inside[a,b:n] (a < n < b); FALSE without the ':' or ','.
    Type& range = r.type("range");
    const Type* range_type = &range;
    range.to_value = [](const Context&, const Value&) { return V::nil(); };
    const auto range_member = [&range](const char* name, bool inclusive) {
        range.members[name] = [inclusive](const Context&, const Value&, std::string_view index) -> V {
            if (index.empty()) return V::nil();
            const auto colon = index.find(':');
            if (colon == std::string_view::npos) return V::boolean(false);
            const std::string_view ends = index.substr(0, colon);
            const auto comma = ends.find(',');
            if (comma == std::string_view::npos) return V::boolean(false);
            const std::int64_t n = int64_from_text(index.substr(colon + 1), 0);
            const std::int64_t lo = int64_from_text(ends.substr(0, comma), 0);
            const std::int64_t hi = int64_from_text(ends.substr(comma + 1), 0);
            return V::boolean(inclusive ? (n >= lo && n <= hi) : (n > lo && n < hi));
        };
    };
    range_member("Between", true);
    range_member("Inside", false);
    r.add_tlo("Range", [range_type](const Context&, std::string_view) { return V::object(range_type, 0); },
              "Test whether a number falls within a range.");
}

TloObservation observe_tlo(const Context& c, const Value& v, std::string_view member) {
    if (!v.type || !c.conn) return {};
    if (v.type == g.spawn || v.type->parent == g.spawn) {
        // Roster members refer to a name, and a merchant or corpse to the open window. Looking up their
        // spawn can scan the entire zone. Keep those lookups live, but pin a saved action on that spawn.
        auto id = v.i;
        if (v.type->convert) {
            if (!iequals(member, "DoTarget") && !iequals(member, "DoFace")) return {};
            id = v.type->convert(c, v).i;
        }
        if (const auto* s = spawn_of(c, id)) return {s->incarnation, 0, s->id, 0};
    } else if (v.type == g.buff) {
        const auto* b = buff_of(c, v);
        if (!b) return {};
        const auto* owner = v.f == 0 ? me(c) : v.f == kPetBuffs ? my_pet(c) : spawn_of(c, static_cast<std::int64_t>(v.f));
        return {owner ? owner->incarnation : 0, static_cast<std::uint64_t>(b->received_ms), b->spell, b->caster_id};
    } else if (v.type == g.aura) {
        const auto* a = aura_at(c, v.i);
        if (!a) return {};
        const auto* owner = me(c);
        const auto* actor = spawn_of(c, a->spawn_id);
        return {owner ? owner->incarnation : 0, actor ? actor->incarnation : 0, a->spawn_id, a->icon};
    }
    return {};
}

// Intermediate values for editor completion, independent of whether the item, buff or actor exists.
// List only results that can be followed without inspecting game state or calling the member.
static void register_completion_types(Registry& r) {
    const auto declare = [&](const Type* owner, const Type* result, std::initializer_list<const char*> names) {
        for (const char* name : names)
            if (owner->members.contains(name)) r.type(owner->name).member_types[name] = result;
    };
    for (auto owner : {g.spawn, g.character, g.target, g.pet}) {
        declare(owner, g.buff, {"Buff", "MyBuff", "FindBuff", "Mezzed", "Charmed", "Feared", "Rooted", "Snared",
                                "Slowed", "Silenced", "Poisoned", "Diseased", "Cursed", "Corrupted", "Invulnerable",
                                "Crippled", "Maloed", "Tashed", "Hasted", "Beneficial", "DSed", "RevDSed", "Aego",
                                "Skin", "Focus", "Regen", "Symbol", "Clarity", "Pred", "Strength", "Brells", "SV",
                                "SE", "HybridHP", "Growth", "Shining", "Dotted", "Song"});
        declare(owner, g.timestamp, {"BuffDuration", "MyBuffDuration", "CastTimeLeft", "GemTimer", "AbilityTimer",
                                     "CombatAbilityTimer", "AltAbilityTimer", "AbilityTimerTotal"});
        declare(owner, g.spell, {"Casting", "ActiveDisc", "BlockedBuff", "BlockedPetBuff"});
        declare(owner, g.spawn, {"Master", "Owner", "Mount", "Target", "TargetOfTarget", "Spawn", "GroupAssistTarget",
                                 "RaidAssistTarget", "GroupMarkNPC", "RaidMarkNPC", "AggroLock", "SecondaryAggroPlayer",
                                 "AggroHolder"});
    }
    declare(g.spawn, g.spawn, {"Pet"});
    for (auto owner : {g.spawn, g.character})
        declare(owner, r.int_type(), {"PctHPs", "CurrentHPs", "MaxHPs", "PctMana", "PctEndurance", "Level"});
    declare(g.spawn, r.float_type(), {"X", "Y", "Z", "Distance", "Distance3D"});
    declare(g.character, r.int_type(), {"CurrentMana", "MaxMana", "CurrentEndurance", "MaxEndurance"});
    declare(g.timestamp, r.int_type(), {"TotalSeconds"});
    declare(g.spawn, g.heading, {"Heading", "HeadingTo"});
    declare(g.spawn, g.race, {"Race"});
    declare(g.spawn, g.body, {"Body"});
    declare(g.spawn, g.deity, {"Deity"});
    declare(g.character, g.pet, {"Pet"});
    declare(g.character, g.altability, {"AltAbility"});
    declare(g.character, g.xtarget, {"XTarget"});
    declare(g.character, g.item, {"Inventory", "Bank", "SharedBank"});
    declare(g.character, g.aura, {"Aura"});
    declare(g.character, g.bandolier, {"Bandolier"});
    declare(g.character, g.zone, {"ZoneBound"});
    declare(g.buff, g.timestamp, {"Duration", "Dur"});
    declare(g.spell, g.timestamp, {"CastTime", "RecastTime", "RecoveryTime", "MyCastTime"});
    declare(g.spell, g.ticks, {"Duration", "EQSpellDuration"});
    declare(g.spell, g.spell, {"RankName", "Trigger"});
    declare(g.item, g.itemspell, {"Clicky", "Proc", "Worn", "Focus", "Scroll", "Focus2"});
    declare(g.item, g.timestamp, {"CastTime"});
    declare(g.item, g.ticks, {"Timer"});
    declare(g.item, g.aug, {"AugSlot"});
    declare(g.group, g.member, {"Member", "Leader", "MainTank", "MainAssist", "Puller", "MarkNpc", "MouseOver"});
    declare(g.group, g.spawn, {"Cleric"});
    declare(g.raid, g.raidmember, {"Member", "Leader", "Target", "MainAssist"});
    declare(g.window, g.window, {"Child"});
    declare(g.lua, g.luainfo, {"Script"});
    declare(g.bandolier, g.bandolier_item, {"Item"});
    for (auto owner : {g.spawn, g.character, g.member, g.raidmember, g.item, g.itemspell, g.buff, g.spell, g.aug,
                       g.cls, g.race, g.zone, g.heading, g.altability, g.target, g.pet, g.xtarget, g.aura, g.window,
                       g.lua, g.luainfo, g.invslot, g.merchant, g.corpse, g.cursor_attachment, g.skill, g.plugin,
                       g.deity, g.body, g.bandolier, g.bandolier_item, g.door, g.grounditem}) {
        declare(owner, r.string_type(), {"Name", "CleanName", "DisplayName", "ShortName", "Surname", "Title", "Suffix"});
        declare(owner, r.int_type(), {"ID"});
    }
    for (auto owner : {g.buff, g.item, g.itemspell, g.altability, g.cursor_attachment}) declare(owner, g.spell, {"Spell"});
    for (auto owner : {g.item, g.invslot, g.merchant, g.corpse, g.cursor_attachment}) declare(owner, g.item, {"Item"});
    for (auto owner : {g.spawn, g.character, g.member, g.raidmember}) declare(owner, g.cls, {"Class"});
    for (auto owner : {g.member, g.raidmember}) declare(owner, g.spawn, {"Spawn"});
}

void register_game_tlos(Registry& r) {
    g.spawn = &r.type("spawn");
    g.character = &r.type("character");
    g.cls = &r.type("class");
    g.race = &r.type("race");
    g.heading = &r.type("heading");
    g.spell = &r.type("spell");
    g.buff = &r.type("buff");
    g.timestamp = &r.type("timestamp");
    g.item = &r.type("item");
    g.zone = &r.type("zone");
    g.group = &r.type("group");
    g.member = &r.type("groupmember");
    g.everquest = &r.type("everquest");
    g.macroquest = &r.type("macroquest");
    g.hailstone = &r.type("hailstone");
    g.window = &r.type("window");
    g.plugin = &r.type("plugin");
    g.time = &r.type("time");
    g.gametime = &r.type("gametime");
    g.navigation = &r.type("navigation");
    g.stick = &r.type("stick");
    g.moveto = &r.type("moveto");
    g.moveutils = &r.type("moveutils");
    g.bandolier = &r.type("bandolier");
    g.bandolier_item = &r.type("bandolieritem");
    g.advpath = &r.type("advpath");
    g.debuff = &r.type("debuff");
    g.target = &r.type("target");
    g.xtarget = &r.type("xtarget");
    g.altability = &r.type("altability");
    g.aug = &r.type("augtype");
    g.ticks = &r.type("ticks");
    g.body = &r.type("body");
    g.raid = &r.type("raid");
    g.raidmember = &r.type("raidmember");
    g.corpse = &r.type("corpse");
    g.pet = &r.type("pet");
    g.invslot = &r.type("invslot");
    g.merchant = &r.type("merchant");
    g.door = &r.type("switch");
    g.grounditem = &r.type("grounditem");
    g.mercenary = &r.type("mercenary");
    g.aura = &r.type("auratype");
    g.lua = &r.type("lua");
    g.luainfo = &r.type("luainfo");
    g.skill = &r.type("skill");
    g.cursor_attachment = &r.type("cursorattachment");
    g.itemspell = &r.type("itemspell");
    g.deity = &r.type("deity");
    register_spawn();
    register_character();
    register_abilities();
    register_small_types();
    register_spell();
    register_item();
    register_group();
    register_misc_types();
    register_navigation();
    register_stick();
    register_moveto();
    register_moveutils();
    register_bandolier();
    register_auras();
    register_spell_ranks();
    register_find_buff();
    register_action_methods();
    register_state_members();
    register_item_stats();
    register_skill();
    register_cursor_attachment();
    register_buff_shortcuts();
    register_lua();
    register_advpath();
    register_e3_members();
    register_e3_members2();
    register_e3_members3();
    register_e3_members4();
    // After the E3 sets: these replace some of their members with MQ's types (Clicky, Deity) and alias others.
    register_item_gaps();
    register_spell_gaps();
    register_character_gaps();
    register_completion_types(r);

    // MQ's LineOfSight[y,x,z:y,x,z]: two points in the server's coordinates (MQ's Loc order).
    r.add_tlo("LineOfSight", [](const Context& c, std::string_view index) -> V {
        if (!c.line_of_sight) return V::nil();
        const auto colon = index.find(':');
        if (colon == std::string_view::npos) return V::nil();
        auto point = [](std::string_view text) -> std::optional<glm::vec3> {
            double v[3] = {};
            int n = 0;
            for (std::size_t i = 0; i <= text.size() && n < 3;) {
                std::size_t j = text.find(',', i);
                if (j == std::string_view::npos) j = text.size();
                std::string_view part = text.substr(i, j - i);
                while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
                while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
                // A point past the world (as nav_mesh bounds it), inf or nan has no sight line: nil.
                if (!parse_float(part, v[n]) || !std::isfinite(v[n]) || std::abs(v[n]) >= 1.0e6) return std::nullopt;
                ++n;
                i = j + 1;
            }
            if (n != 3) return std::nullopt;
            // Finite and within float (a cast past it is undefined; the collision grid takes no infinities).
            const auto y = in_range<float>(v[0]), x = in_range<float>(v[1]), z = in_range<float>(v[2]);
            if (!x || !y || !z) return std::nullopt;
            return game::server_to_world(glm::vec3(*x, *y, *z));
        };
        const auto a = point(index.substr(0, colon)), b = point(index.substr(colon + 1));
        if (!a || !b) return V::nil();
        const auto seen = c.line_of_sight({a->x, a->y, a->z}, {b->x, b->y, b->z});
        return seen ? V::boolean(*seen) : V::nil();
    }, "Check line of sight between zone coordinates.");
    r.add_tlo("CursorAttachment", [](const Context&, std::string_view) { return V::object(g.cursor_attachment, 0); },
              "What the mouse carries: an item, money, a spell from the book or a hot button.");
    // Skill[n|name]: a number is 1-based (below 1 the first), a name the game's (any case).
    r.add_tlo("Skill", [](const Context& c, std::string_view index) -> V {
        if (index.empty() || !c.conn) return V::nil();
        std::int64_t n = 0;
        if (parse_int(index, n)) {
            n = std::max<std::int64_t>(n - 1, 0);
            return skill_exists(c, static_cast<std::uint32_t>(std::min<std::int64_t>(n, kSkillCount)))
                       ? V::object(g.skill, n) : V::nil();
        }
        for (std::uint32_t i = 0; i < kSkillCount; ++i)
            if (skill_exists(c, i) && iequals(c.conn->skill_name(i), index)) return V::object(g.skill, i);
        return V::nil();
    }, "A skill: its name, reuse time, minimum level and cap.");
    r.add_tlo("Lua", [](const Context&, std::string_view) { return V::object(g.lua, 1); },
              "The client's Lua scripts: Script[name].Status, Dir[lua|modules].");
    // MQ2Nav registers its TLO under both names (NavigationType.cpp: AddMQ2Data "Navigation" and "Nav").
    for (const char* name : {"Navigation", "Nav"}) {
        r.add_tlo(name, [](const Context& c, std::string_view) -> V {
            return c.nav ? V::object(g.navigation, 0) : V::nil();
        }, "Navigation mesh and active path status.");
    }
    r.add_tlo("Stick", [](const Context& c, std::string_view) -> V { return c.nav ? V::object(g.stick, 0) : V::nil(); },
              "Stick movement and positioning status.");
    r.add_tlo("MoveTo", [](const Context& c, std::string_view) -> V { return c.nav ? V::object(g.moveto, 0) : V::nil(); },
              "MoveTo movement and arrival status.");
    r.add_tlo("MoveUtils", [](const Context& c, std::string_view) -> V {
        return c.nav ? V::object(g.moveutils, 0) : V::nil();
    }, "Stuck detection and the movement command walking.");
    r.add_tlo("AdvPath", [](const Context& c, std::string_view) -> V {
        return c.nav ? V::object(g.advpath, 0) : V::nil();
    }, "Path-following status.");
    r.add_tlo("Me", [](const Context& c, std::string_view) -> V {
        return c.conn && c.conn->world().player() ? V::object(g.character, c.conn->world().player_id) : V::nil();
    }, "Your character and its attributes.");
    r.add_tlo("Target", [](const Context& c, std::string_view) -> V {
        const game::Spawn* s = c.conn ? spawn_of(c, c.conn->world().target_id) : nullptr;
        return s ? V::object(g.target, s->id) : V::nil();
    }, "Your current target.");
    r.add_tlo("Spawn", [](const Context& c, std::string_view index) -> V {
        if (!c.conn) return V::nil();
        std::int64_t id = 0;
        if (parse_int(index, id)) return spawn_value(spawn_of(c, id));
        auto found = find_spawns(index, *c.conn, c.can_see);
        return found.empty() ? V::nil() : spawn_value(found.front());
    }, "Find a spawn by ID or search.");
    r.add_tlo("SpawnCount", [](const Context& c, std::string_view index) -> V {
        if (!c.conn) return V::integer(0);
        return V::integer(static_cast<std::int64_t>(
            find_spawns(index, *c.conn, c.can_see).size()));
    }, "Count matching spawns.");
    r.add_tlo("NearestSpawn", [](const Context& c, std::string_view index) -> V {
        if (!c.conn) return V::nil();
        // "N,search", "N" or "search".
        std::int64_t n = 1;
        std::string_view search = index;
        if (auto comma = index.find(','); comma != std::string_view::npos && parse_int(index.substr(0, comma), n)) {
            search = index.substr(comma + 1);
        } else if (parse_int(index, n)) {
            search = {};
        } else {
            n = 1;
        }
        auto found = find_spawns(search, *c.conn, c.can_see);
        if (n < 1 || n > static_cast<std::int64_t>(found.size())) return V::nil();
        return spawn_value(found[static_cast<std::size_t>(n - 1)]);
    }, "Find the nearest matching spawn.");
    r.add_tlo("Group", [](const Context& c, std::string_view) -> V {
        return c.conn && c.conn->group().active ? V::object(g.group, 0) : V::nil();
    }, "Your group and its members.");
    r.add_tlo("Zone", [](const Context& c, std::string_view) -> V { return c.conn ? V::object(g.zone, c.conn->zone_id()) : V::nil(); },
              "The zone you are in.");
    r.add_tlo("Spell", [](const Context& c, std::string_view index) { return spell_by_index(c, index); },
              "Find a spell by name or ID.");
    r.add_tlo("Cursor", [](const Context& c, std::string_view) {
        return item_value(c, net::ItemSlot::possessions(net::kSlotCursor));
    }, "The item on your cursor.");
    r.add_tlo("FindItem", [](const Context& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        V found;
        each_carried(c, [&](const net::ItemSlot& s, const net::Item& it) {
            if (!item_query_matches(it, index)) return false;
            found = V::object(g.item, pack_slot(s));
            return true;
        });
        return found;
    }, "Find an item in your inventory.");
    r.add_tlo("FindItemCount", [](const Context& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        std::int64_t n = 0;
        each_carried(c, [&](const net::ItemSlot&, const net::Item& it) {
            if (item_query_matches(it, index)) n += it.stack_count ? it.stack_count : 1;
            return false;
        });
        return V::integer(n);
    }, "Count matching items in your inventory.");
    // MQ's FindItemBank and FindItemBankCount: the same over the bank and the shared bank (each_banked).
    r.add_tlo("FindItemBank", [](const Context& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        V found;
        each_banked(c, [&](const net::ItemSlot& s, const net::Item& it) {
            if (!item_query_matches(it, index)) return false;
            found = V::object(g.item, pack_slot(s));
            return true;
        });
        return found;
    }, "Find an item in your bank or shared bank.");
    r.add_tlo("FindItemBankCount", [](const Context& c, std::string_view index) -> V {
        if (index.empty()) return V::nil();
        std::int64_t n = 0;
        each_banked(c, [&](const net::ItemSlot&, const net::Item& it) {
            if (item_query_matches(it, index)) n += it.stack_count ? it.stack_count : 1;
            return false;
        });
        return V::integer(n);
    }, "Count matching items in your bank and shared bank.");
    // MQ's AltAbility: any ability the AA table holds, owned or not (Me.AltAbility: only the player's).
    r.add_tlo("AltAbility", [](const Context& c, std::string_view index) -> V {
        const game::AltAbility* a = any_aa(c, index);
        return a ? V::object(g.altability, a->id) : V::nil();
    }, "Look up an alternate advancement ability.");
    // Window[name], or Window[window/child] (MQ's FindMQ2WindowPath: a path of names down from a window; a stock
    // window's children are found by name anywhere in it, so the last name is the child), as Window[window].Child[child].
    r.add_tlo("Window", [](const Context&, std::string_view index) {
        if (index.empty()) return V::nil();
        if (const auto slash = index.find('/'); slash != std::string_view::npos) {
            const std::string_view window = index.substr(0, slash);
            std::string_view child = index.substr(slash + 1);
            while (!child.empty() && child.back() == '/') child.remove_suffix(1);
            if (const auto last = child.rfind('/'); last != std::string_view::npos) child = child.substr(last + 1);
            if (window.empty()) return V::nil();
            if (child.empty()) return V::object(g.window, 0, 0, std::string(window));
            return V::object(g.window, 1, 0, std::string(window) + kChildMark + std::string(child));
        }
        return V::object(g.window, 0, 0, std::string(index));
    }, "Look up a game window by name, or a child by window/child.");
    r.add_tlo("Plugin", [](const Context&, std::string_view index) {
        return index.empty() ? V::nil() : V::object(g.plugin, 0, 0, std::string(index));
    }, "Check whether a named plugin is loaded.");
    r.add_tlo("Time", [](const Context&, std::string_view) {
        return V::object(g.time, static_cast<std::int64_t>(std::time(nullptr)));
    }, "The local system time.");
    r.add_tlo("GameTime", [](const Context& c, std::string_view) -> V {
        return c.conn && c.conn->time_of_day() ? V::object(g.gametime, 0) : V::nil();
    }, "The current in-game time.");
    r.add_tlo("EverQuest", [](const Context&, std::string_view) { return V::object(g.everquest, 0); },
              "Game state and client window information.");
    r.add_tlo("MacroQuest", [](const Context&, std::string_view) { return V::object(g.macroquest, 0); },
              "MacroQuest-compatible client information.");
    r.add_tlo("Hailstone", [](const Context&, std::string_view) { return V::object(g.hailstone, 0); },
              "Hailstone client information.");
    r.add_tlo("Heading", [](const Context&, std::string_view index) -> V {
        double d = 0;
        return parse_float(index, d) && std::isfinite(d) ? heading_value(std::fmod(std::fmod(d, 360.0) + 360.0, 360.0)) : V::nil();
    }, "Convert a heading and read its direction.");
    r.add_tlo("Int", [](const Context&, std::string_view index) -> V {
        double d = 0;
        const auto n = parse_float(index, d) ? whole_number(d) : std::nullopt;
        return n ? V::integer(*n) : V::nil();
    }, "Convert text to an integer.");
    r.add_tlo("Float", [](const Context&, std::string_view index) -> V {
        double d = 0;
        return parse_float(index, d) ? V::number(d) : V::nil();
    }, "Convert text to a decimal number.");
    r.add_tlo("Bool", [](const Context&, std::string_view index) {
        std::string l = lower(index);
        return V::boolean(!(l.empty() || l == "false" || l == "null" || l == "0"));
    }, "Convert text to a boolean.");
    r.add_tlo("String", [](const Context&, std::string_view index) { return V::string(std::string(index)); },
              "Treat its argument as text.");
    register_math(r);
    r.add_tlo("Select", [](const Context&, std::string_view index) {
        // Select[x,a,b,c]: the 1-based position of x among the rest, 0 when absent.
        auto a = split_index(index);
        for (std::size_t i = 1; i < a.size(); ++i)
            if (iequals(a[0], a[i])) return V::integer(static_cast<std::int64_t>(i));
        return V::integer(0);
    }, "Find a value in a list.");
    // MQ's Raid and Corpse are always there (Raid's members say whether there is a raid, Corpse.Open whether a
    // corpse is open).
    // MQ's InvSlot[n|name]: a slot by MQ's number or name (an unknown name is slot 0, as in MQ).
    r.add_tlo("InvSlot", [](const Context& c, std::string_view index) -> V {
        if (!c.conn || index.empty()) return V::nil();
        return V::object(g.invslot, inv_slot_number(index).value_or(0));
    }, "Look up an inventory slot.");
    // MQ's Merchant (always there: Open says whether one is), DoorTarget (/doortarget's door, NULL for none) and
    // Mercenary (always there: its state says whether there is one).
    r.add_tlo("Merchant", [](const Context& c, std::string_view) -> V { return c.conn ? V::object(g.merchant, 0) : V::nil(); },
              "The open merchant and its stock.");
    r.add_tlo("DoorTarget", [](const Context& c, std::string_view) -> V {
        if (!c.conn) return V::nil();
        auto id = c.conn->door_target();
        return id && c.conn->door(*id) ? V::object(g.door, *id) : V::nil();
    }, "The door you have targeted.");
    r.add_tlo("ItemTarget", [](const Context& c, std::string_view) -> V {
        if (!c.conn) return V::nil();
        auto id = c.conn->item_target();
        return id && c.conn->ground_object(*id) ? V::object(g.grounditem, *id) : V::nil();
    }, "The ground item you have targeted.");
    r.add_tlo("GroundItemCount", [](const Context& c, std::string_view) -> V {
        if (!c.conn) return V::integer(0);
        std::int64_t n = 0;
        for (const game::GroundObject& o : c.conn->ground_objects())
            if (o.type == 1) ++n;
        return V::integer(n);
    }, "The number of ground items (pickups) in the zone.");
    r.add_tlo("Mercenary", [](const Context& c, std::string_view) -> V { return c.conn ? V::object(g.mercenary, 0) : V::nil(); },
              "Your mercenary and its state.");
    r.add_tlo("Raid", [](const Context& c, std::string_view) -> V { return c.conn ? V::object(g.raid, 0) : V::nil(); },
              "Your raid and its members.");
    r.add_tlo("Corpse", [](const Context& c, std::string_view) -> V { return c.conn ? V::object(g.corpse, 0) : V::nil(); },
              "The corpse currently open for looting.");
    r.add_tlo("Pet", [](const Context& c, std::string_view) -> V { return pet_value(my_pet(c)); },
              "Your current pet.");
    // Debuff: the player's counters; Debuff[pet] the pet's, NULL without a pet (as the Pet TLO finds it). Other
    // indexes are NULL.
    r.add_tlo("Debuff", [](const Context& c, std::string_view index) -> V {
        if (!c.conn) return V::nil();
        if (index.empty()) return V::object(g.debuff, 0);
        if (!iequals(index, "pet")) return V::nil();
        // Debuff is an independent lookup. Pet's rule applies to lookups of the Pet root.
        return my_pet(c) ? V::object(g.debuff, 1) : V::nil();
    }, "Detrimental effects on you or your pet.");
}

} // namespace hailstone::mq
