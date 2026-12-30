// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#include "app/nameplate_manager_observation.h"

#include <algorithm>

#include "app/lua_ui.h"
#include "app/nameplate_manager_render.h"
#include "app/nameplate_manager_settings.h"
#include "core/ascii_case.h"
#include "game/combat.h"
#include "game/server_ext.h"
#include "net/game_connection.h"

namespace hailstone::app::nameplates {
namespace {

bool listed(std::string_view name, std::string_view words)
{
    constexpr std::string_view whitespace = " \t\r\n";
    while (!words.empty()) {
        const auto comma = words.find(',');
        auto piece = words.substr(0, comma);
        const auto first = piece.find_first_not_of(whitespace);
        if (first != piece.npos) {
            piece = piece.substr(first, piece.find_last_not_of(whitespace) - first + 1);
            if (std::search(name.begin(), name.end(), piece.begin(), piece.end(), [](char a, char b) {
                return ascii_lower(a) == ascii_lower(b);
            }) != name.end()) return true;
        }
        if (comma == words.npos) break;
        words.remove_prefix(comma + 1);
    }
    return false;
}

void observe_auras(PlateObservations& reading, const net::GameConnection& conn, const Settings& settings,
                   const game::NameplateCanvasCandidate& actor)
{
    if (!settings.boolean("show_auras")) return;
    const auto& state = conn.spell_state();
    const bool self = actor.context.self && actor.spawn.id == conn.world().player_id;
    const bool target = actor.context.target && actor.spawn.id == conn.world().target_id &&
                        actor.spawn.id == state.target_buffs_entity;
    if (!self && !target) return;

    const auto mode = settings.text("aura_mode");
    const auto names = settings.text("aura_names");
    const auto limit = static_cast<std::size_t>(settings.number("max_auras"));
    const auto stop = std::min(limit, reading.auras.size());
    const auto now = net::GameConnection::now_ms();
    const auto& spells = conn.spell_table();
    const auto add = [&](const game::BuffSlot& buff) {
        const auto* spell = buff.empty() ? nullptr : spells.get(buff.spell);
        if (!spell || spell->name.empty()) return;
        const bool detrimental = !spell->beneficial();
        if ((mode == "detrimental" && !detrimental) ||
            (mode == "whitelist" && !listed(spell->name, names))) return;
        std::optional<std::uint64_t> seconds;
        if (!game::buff_is_permanent(buff.tics, spell)) {
            const auto remaining = game::buff_ms_left(buff, spell, self && state.buff_timers_on_hold,
                                                      state.zone_suspends_buffs, now);
            if (!remaining) return;
            seconds = (remaining + 999) / 1000;
        }
        std::optional<std::uint32_t> icon;
        if (spell->spell_icon >= 0 && spell->spell_icon <= 65535)
            icon = static_cast<std::uint32_t>(spell->spell_icon);
        reading.auras[reading.aura_count++] = {
            "circle", spell->name, detrimental ? 0xf38696u : 0x83dca2u, icon, false, seconds
        };
    };
    // Self effects come from the character's own slots. Other actors only use the live target-inspection set.
    if (self) {
        for (const auto& buff : state.buffs) {
            if (reading.aura_count == stop) break;
            add(buff);
        }
    } else {
        for (const auto& entry : state.target_buffs) {
            if (reading.aura_count == stop) break;
            add(entry.second);
        }
    }
}

} // namespace

FadeInput observe_fade(const UiHost& host, const net::GameConnection& conn)
{
    FadeInput input;
    const auto& layout = host.nameplate_settings.settings();
    if (layout.boolean("fade_off")) return input;
    // Old profiles with fading enabled already have their own settings.
    const auto& source = layout.boolean("idle_fade") ? layout : host.global_idle_fade();
    if (!source.boolean("idle_fade")) return input;
    input.settings = &source;
    input.auto_attack = conn.auto_attack() || conn.auto_fire();
    input.target = conn.target() && conn.world().spawns.contains(conn.target());
    input.pet = conn.pets().focused && conn.world().spawns.contains(conn.pets().focused);
    return input;
}

PlateObservations observe(const net::GameConnection& conn, bool target_through_walls, const Settings& settings,
                         const game::NameplateCanvasCandidate& actor)
{
    PlateObservations reading;
    const auto& world = conn.world();
    reading.has_target = world.target_id != 0;
    reading.target_through_walls = target_through_walls && actor.context.target;
    if (actor.spawn.corpse) return reading;
    const auto current = world.spawns.find(actor.spawn.id);
    if (current == world.spawns.end() || current->second.incarnation != actor.spawn.incarnation) return reading;
    const auto& spawn = current->second;

    if (actor.context.self && actor.spawn.id == world.player_id) {
        const auto hp = conn.own_hp();
        if (hp.max > 0) {
            reading.current_hp = static_cast<double>(hp.cur);
            reading.max_hp = static_cast<double>(hp.max);
        }
    } else if ((settings.boolean("con_name_color") ||
                (actor.spawn.npc && settings.text("color_mode") == "consider")) &&
               actor.spawn.level > 0 && conn.player_status().level > 0) {
        const auto player_level = conn.player_status().level;
        const auto con = spawn.npc_name ? game::standard_con(spawn.level, player_level)
                                        : game::con_level(spawn, player_level, conn.pvp_rules());
        if (con != game::Con::None) reading.con_color = game::con_rgb(con);
    }
    if (!actor.context.self)
        reading.con_label = game::plate_con_label(spawn, conn.player_status().level, conn.pvp_rules());
    observe_auras(reading, conn, settings, actor);
    // Detection is about the viewer. Neither the NPC's own invisibility nor its target buffs establish it.
    if (spawn.is_npc && !spawn.is_corpse && !spawn.mercenary && spawn.id != world.player_id &&
        spawn.id && spawn.incarnation &&
        (settings.boolean("server_indicators_awareness") || settings.boolean("server_indicators_status")))
        reading.server_status = conn.server_ext().nameplate_status(conn, spawn.id, spawn.incarnation);
    return reading;
}

} // namespace hailstone::app::nameplates
