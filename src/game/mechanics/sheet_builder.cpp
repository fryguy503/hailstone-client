#include "game/mechanics/sheet_builder.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <type_traits>

#include "game/distance.h"
#include "game/eq_names.h"
#include "game/inventory.h"
#include "game/spells.h"
#include "game/world_state.h"
#include "net/tribute_packets.h"
#include "net/zone_packets.h"

namespace hailstone::game::mechanics {

TrophyEffectSlots active_trophy_effect_slots(const net::TrophyTributeState& trophy, std::uint32_t guild_id) {
    const auto slots = [](const auto& benefits) {
        std::uint16_t mask = 0;
        for (std::size_t i = 0; i < benefits.size(); ++i)
            if (benefits[i].present()) mask |= static_cast<std::uint16_t>(1u << i);
        return mask;
    };
    TrophyEffectSlots result;
    if (trophy.personal_known && trophy.personal.active) result.personal = slots(trophy.personal.benefits);
    if (guild_id && guild_id != net::kTributeNone && trophy.guild_known && trophy.guild.guild_id == guild_id &&
        trophy.guild.active && trophy.guild_opted_in.value_or(true)) result.guild = slots(trophy.guild.benefits);
    return result;
}

SpellLookup spell_lookup(const SpellTable& table) {
    return [&table](std::int32_t id) -> const SpellData* {
        return id > 0 ? table.get(static_cast<std::uint32_t>(id)) : nullptr;
    };
}

SpellLookup spell_lookup(std::shared_ptr<const SpellTable> table) {
    return [table = std::move(table)](std::int32_t id) -> const SpellData* {
        return table && id > 0 ? table->get(static_cast<std::uint32_t>(id)) : nullptr;
    };
}

CharacterSheet build_sheet(const net::PlayerProfile& p, const Inventory& inventory, const SpellState& spells,
                           const LiveState& live, const net::NewZone* zone, const WorldState* world) {
    CharacterSheet s;
    build_sheet_into(s, p, inventory, spells, live, {}, zone, world); // the caller sets the abilities
    return s;
}

void build_sheet_into(CharacterSheet& s, const net::PlayerProfile& p, const Inventory& inventory,
                      const SpellState& spells, const LiveState& live, const SheetAbilitiesInto& fill_abilities,
                      const net::NewZone* zone, const WorldState* world) {
    {
        // Everything back to its default, but the containers keep their storage.
        auto possessions = std::move(s.possessions);
        auto buffs = std::move(s.buffs);
        auto abilities = std::move(s.abilities);
        s = CharacterSheet{};
        s.possessions = std::move(possessions);
        s.buffs = std::move(buffs);
        s.abilities = std::move(abilities);
    }
    if (fill_abilities) fill_abilities(s.abilities);
    else s.abilities.clear();
    s.race = p.race;
    // A new class (17-19, game/eq_names.h register_extra_class): the rules see the stock class it is like.
    s.class_id = static_cast<std::uint8_t>(rules_class(p.class_));
    s.shown_class = p.class_;
    s.class_mask = live.class_mask;
    s.focus_classes = live.focus_classes;
    s.skill_rules = live.skill_rules;
    s.vitals = live.vitals;
    s.leadership_active = (p.expansions & 0x40) != 0;
    s.leadership_hp_bonus = live.leadership.hp;
    s.leadership_mana_bonus = live.leadership.mana;
    s.leadership_hp_regen_bonus = live.leadership.hp_regen;
    s.leadership_offense_bonus = live.leadership.offense;
    s.level = live.level > 0 ? live.level : p.level;
    // PcBase_GetHighestLevel: the profile carries no separate value in EQEmu's RoF2 encoder; the current level.
    s.highest_level = s.level;
    s.deity = p.deity;
    s.heritage = static_cast<std::uint8_t>(p.drakkin_heritage);
    s.expansions = p.expansions;
    s.spawn_type = SpawnType::PC;
    s.has_spawn = true;
    s.spawn_hp = static_cast<std::int32_t>(live.hp);
    s.spawn_max_hp = static_cast<std::int32_t>(live.max_hp);
    // Profile +0x3394 BaseHP: the server's current HP as it came (SetSpawnHP @0x4bd0e0 stores OP_HPUpdate's value
    // for the local player; the zone-in profile's cur_hp before that). Left 0, Cur_HP read 0 and CalculateWeight's
    // low-health slowdown halved AGI (and Max_Endurance with it).
    s.stored_hp = static_cast<std::int32_t>(live.hp);

    s.base_str = static_cast<std::int32_t>(p.str);
    s.base_sta = static_cast<std::int32_t>(p.sta);
    s.base_cha = static_cast<std::int32_t>(p.cha);
    s.base_dex = static_cast<std::int32_t>(p.dex);
    s.base_int = static_cast<std::int32_t>(p.int_);
    s.base_agi = static_cast<std::int32_t>(p.agi);
    s.base_wis = static_cast<std::int32_t>(p.wis);
    s.base_save_magic = p.base_save_magic;
    s.base_save_fire = p.base_save_fire;
    s.base_save_cold = p.base_save_cold;
    s.base_save_disease = p.base_save_disease;
    s.base_save_poison = p.base_save_poison;
    s.base_save_physical = p.base_save_physical;
    s.base_save_corruption = p.base_save_corruption;
    s.own_base_hp = p.base_hp_total;
    s.own_base_endurance = p.base_endurance_total;
    s.own_base_mana = p.base_mana_total;
    s.own_hp_regen = p.profile_344c[2];
    s.mana_regen_sitting = p.profile_344c[3];
    s.mana_regen_standing = p.profile_344c[4];
    s.own_endurance_regen = p.base_endurance_regen;
    s.base_ac = p.profile_3464[0];
    s.fist_damage = p.profile_3464[2]; // PlayerProfileData +0x4fec / +0x4ff0 (ApplyBaseProfileData); EQEmu sends 0
    s.fist_delay = p.profile_3464[3];
    // Innate ability 10 (+0x3258; Troll and Iksar regeneration) of the 25 innate slots at +0x3230.
    s.innate_3258 = p.innate_skills.size() > 10 ? static_cast<std::int32_t>(p.innate_skills[10]) : 0xff;
    for (std::size_t i = 0; i < s.skills.size() && i < p.skills.size(); ++i)
        s.skills[i] = static_cast<std::int32_t>(p.skills[i]);
    s.mana = static_cast<std::int32_t>(live.mana);
    s.endurance = static_cast<std::int32_t>(live.endurance);
    s.food = static_cast<std::int32_t>(live.hunger);
    s.drink = static_cast<std::int32_t>(live.thirst);
    s.drunkenness = live.drunkenness.value_or(static_cast<std::int32_t>(p.intoxication));
    s.owner_status = live.owner_status;

    for (int slot = 0; slot < kPossessionSlots; ++slot) {
        auto& kept = s.possessions[static_cast<std::size_t>(slot)];
        if (const net::Item* item = inventory.at(net::ItemSlot::possessions(static_cast<std::int16_t>(slot)))) {
            if (kept) *kept = *item; // copy-assigned: its strings and bag contents reuse what they hold
            else kept.emplace(*item);
        } else {
            kept.reset();
        }
    }

    // EQEmu's RoF2 translator addresses personal tribute as type 6, slots 0..4 and guild tribute as type 8,
    // slots 0..1. Use those received items, including their normal stats and effects, rather than synthesizing
    // bonuses from the tribute catalog. The connection retires their slots on received tribute state changes.
    for (std::int16_t slot = 0; slot < net::kTributeSlots; ++slot)
        if (const net::Item* item = inventory.at({net::kInvTribute, slot, -1, -1}))
            s.extra_items[static_cast<std::size_t>(slot)] = *item;
    for (std::int16_t slot = 0; slot < net::kGuildTributeSlots; ++slot)
        if (const net::Item* item = inventory.at({net::kInvGuildTribute, slot, -1, -1}))
            s.extra_items[15 + static_cast<std::size_t>(slot)] = *item;
    // A trophy effect requires both the active selection and its corresponding item.
    const auto copy_trophy_items = [&](std::int16_t type, std::int16_t count, std::size_t offset, std::uint16_t slots) {
        for (std::int16_t slot = 0; slot < count; ++slot) {
            if ((slots & (1u << slot)) == 0) continue;
            if (const net::Item* item = inventory.at({type, slot, -1, -1}))
                s.extra_items[offset + static_cast<std::size_t>(slot)] = *item;
        }
    };
    copy_trophy_items(net::kInvTrophyTribute, net::kPersonalTrophySlots, 5, live.trophy_effects.personal);
    copy_trophy_items(net::kInvGuildTrophyTribute, net::kGuildTrophySlots, 17, live.trophy_effects.guild);

    s.buffs.assign(kPlayerBuffSlots, SheetBuff{});
    for (std::size_t i = 0; i < s.buffs.size() && i < spells.buffs.size(); ++i) {
        const BuffSlot& b = spells.buffs[i];
        if (b.empty()) continue;
        SheetBuff& out = s.buffs[i];
        out.type = b.effect_type ? b.effect_type : 2;
        // The caster level of buffs that arrived without one (OP_BuffCreate) is not known; the player's own
        // level stands in for it.
        out.level = b.level ? b.level : static_cast<std::uint8_t>(std::clamp(s.level, 0, 255));
        out.modifier = b.modifier;
        out.spell_id = static_cast<std::int32_t>(b.spell);
        // Ticks left: the server's count less the 6 s ticks since it arrived. A permanent buff keeps its negative
        // count rather than drifting below it, and nothing counts down while the buff timers are on hold (SPA 436)
        // or the zone suspends buffs (OP_NewZone +876): the server does not tick them then. The buff tick decides
        // per spell (buff_countdown_held) and sets received_ms, so between ticks the count as it stands is right.
        out.duration = spells.buff_timers_on_hold || spells.zone_suspends_buffs
                           ? b.tics
                           : buff_tics_left(b.tics, b.received_ms, live.now_ms);
        out.caster_id = b.caster_id;
        out.caster_is_self = b.caster_id != 0 && b.caster_id == live.player_id;
        if (world) {
            auto it = world->spawns.find(b.caster_id);
            out.caster_is_pc = out.caster_is_self || (it != world->spawns.end() && !it->second.is_npc);
            // CacheBuffSlotEffects' GetSpawnByID(BuffCasterIDs[slot]) and CDisplay::PlayerDistance(caster, me, 0).
            if (const Spawn* me = world->player(); me && it != world->spawns.end())
                out.caster_distance = player_distance(&it->second.position, &me->position, 0.0f);
        } else {
            out.caster_is_pc = out.caster_is_self;
        }
    }

    s.sitting = live.sitting;
    s.spawn_sitting = live.sitting;
    s.has_owner = true;
    s.owner_expansions = s.expansions;
    s.owner_food = s.food;
    s.owner_drink = s.drink;
    s.sitting_ms = live.sitting_ms;
    s.fast_regen_resting = live.fast_regen_resting;
    s.buff_timers_on_hold = spells.buff_timers_on_hold;
    s.zone_suspends_buffs = spells.zone_suspends_buffs;
    s.attacking = live.attacking;
    s.running = live.running;
    s.berserk = live.berserk;
    if (zone) {
        s.fast_regen_hp_divisor = static_cast<std::int32_t>(zone->fast_regen_hp);
        s.fast_regen_mana_divisor = static_cast<std::int32_t>(zone->fast_regen_mana);
        s.fast_regen_endurance_divisor = static_cast<std::int32_t>(zone->fast_regen_endurance);
        s.zone_id = zone->zone_id;
        // EQWorldData_IsBazaarZone / IsBarterZone: zone flags 0x10000000 / 0x2000000 of the original's zone table:
        // bazaar (151) has both, barter (346) the second.
        s.bazaar_zone = zone->zone_id == 151;
        s.barter_zone = zone->zone_id == 151 || zone->zone_id == 346;
    }
    // The server's PvP rule set (global 0xdcee70, OP_LogServer +4): CacheBuffSlotEffects scales a player's
    // negative SPA 46..50 / 370 by 1.5 under any rule set.
    s.pvp_ruleset = live.pvp_rules != 0;
    if (live.regen_divisors) {
        const auto& [hp, mana, endurance] = *live.regen_divisors;
        s.fast_regen_hp_divisor = hp;
        s.fast_regen_mana_divisor = mana;
        s.fast_regen_endurance_divisor = endurance;
    }
}

namespace {
// FNV-1a over the values' bytes, in order.
class Fingerprint {
public:
    template <class T> void add(const T& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        unsigned char bytes[sizeof(T)];
        std::memcpy(bytes, &v, sizeof(T));
        for (unsigned char b : bytes) h_ = (h_ ^ b) * 0x100000001b3ull;
    }
    template <class T> void add_optional(const std::optional<T>& v) {
        add(v.has_value());
        if (v) add(*v);
    }
    std::uint64_t value() const { return h_; }

private:
    std::uint64_t h_ = 0xcbf29ce484222325ull;
};
} // namespace

std::uint64_t sheet_inputs_fingerprint(const net::PlayerProfile& p, const Inventory& inventory, const SpellState& spells,
                                       const LiveState& live, std::uint64_t abilities, const net::NewZone* zone,
                                       const WorldState* world, const SpellLookup& spells_by_id) {
    Fingerprint f;
    f.add(abilities);
    f.add(inventory.revision()); // the possessions and the tribute items (puts, takes, swaps, loads)
    // The profile's fields the sheet takes.
    f.add(p.race);
    f.add(p.class_);
    f.add(rules_class(p.class_)); // a new class registered, or taken back, after the profile came
    f.add(p.level);
    f.add(p.deity);
    f.add(p.drakkin_heritage);
    f.add(p.expansions);
    f.add(p.intoxication);
    for (std::uint32_t v : {p.str, p.sta, p.cha, p.dex, p.int_, p.agi, p.wis}) f.add(v);
    for (std::int32_t v : {p.base_save_magic, p.base_save_fire, p.base_save_cold, p.base_save_disease,
                           p.base_save_poison, p.base_save_physical, p.base_save_corruption, p.base_hp_total,
                           p.base_endurance_total, p.base_mana_total, p.base_endurance_regen})
        f.add(v);
    f.add(p.profile_344c);
    f.add(p.profile_3464);
    f.add(p.innate_skills.size() > 10 ? p.innate_skills[10] : 0xffu);
    f.add(p.skills.size());
    for (std::uint32_t v : p.skills) f.add(v);
    // The live state (its buff clock in the buffs' ticks left below; sitting_ms by the minute).
    f.add(live.leadership.hp);
    f.add(live.leadership.mana);
    f.add(live.leadership.hp_regen);
    f.add(live.leadership.offense);
    f.add(live.trophy_effects.personal);
    f.add(live.trophy_effects.guild);
    f.add(live.level);
    f.add(live.class_mask);
    f.add(live.focus_classes);
    f.add(live.skill_rules);
    f.add_optional(live.vitals.max_hp);
    f.add_optional(live.vitals.cur_hp);
    f.add_optional(live.vitals.max_mana);
    f.add_optional(live.vitals.cur_mana);
    f.add_optional(live.vitals.max_endurance);
    f.add_optional(live.vitals.cur_endurance);
    f.add(live.hp);
    f.add(live.max_hp);
    f.add(live.mana);
    f.add(live.endurance);
    f.add(live.hunger);
    f.add(live.thirst);
    f.add(live.sitting);
    f.add(live.sitting_ms > 60000 ? live.sitting_ms / 60000 : 0u);
    f.add(live.fast_regen_resting);
    f.add(live.attacking);
    f.add(live.running);
    f.add(live.berserk);
    f.add(live.regen_divisors.has_value());
    if (live.regen_divisors) f.add(*live.regen_divisors);
    f.add_optional(live.drunkenness);
    f.add(live.owner_status);
    f.add(live.player_id);
    f.add(live.pvp_rules);
    // The buffs, as the sheet takes them.
    f.add(spells.buff_timers_on_hold);
    f.add(spells.zone_suspends_buffs);
    const Spawn* me = world ? world->player() : nullptr;
    for (std::size_t i = 0; i < static_cast<std::size_t>(kPlayerBuffSlots) && i < spells.buffs.size(); ++i) {
        const BuffSlot& b = spells.buffs[i];
        f.add(b.empty());
        if (b.empty()) continue;
        f.add(b.spell);
        f.add(b.effect_type);
        f.add(b.level);
        f.add(b.modifier);
        f.add(b.caster_id);
        f.add(spells.buff_timers_on_hold || spells.zone_suspends_buffs ? b.tics
                                                                       : buff_tics_left(b.tics, b.received_ms, live.now_ms));
        if (!world) continue;
        auto it = world->spawns.find(b.caster_id);
        f.add(it != world->spawns.end());
        if (it == world->spawns.end()) continue;
        f.add(it->second.is_npc);
        const SpellData* sp = spells_by_id ? spells_by_id(static_cast<std::int32_t>(b.spell)) : nullptr;
        if (me && sp && (sp->distance_mod_start_x != 0.0f || sp->distance_mod_end_x != 0.0f))
            f.add(player_distance(&it->second.position, &me->position, 0.0f));
    }
    if (zone) {
        f.add(zone->zone_id);
        f.add(zone->fast_regen_hp);
        f.add(zone->fast_regen_mana);
        f.add(zone->fast_regen_endurance);
    } else {
        f.add(std::uint32_t{0xffffffffu});
    }
    return f.value();
}

} // namespace hailstone::game::mechanics
