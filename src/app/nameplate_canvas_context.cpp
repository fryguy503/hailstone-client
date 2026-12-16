#include "app/nameplate_canvas_context.h"

#include <cmath>
#include "game/spa_ids.h"
#include "game/world_state.h"
#include "net/game_connection.h"

namespace hailstone::app {
namespace {
void observe_concealment(game::CanvasContext& context, const game::SpellData& spell) {
    for (const auto effect : spell.effect) {
        switch (effect) {
        case game::SPA_INVISIBILITY:
        case game::SPA_IMPROVED_INVIS:
            context.invisible = true;
            break;
        case game::SPA_INVIS_VS_UNDEAD:
        case game::SPA_IMPROVED_INVIS_UNDEAD:
            context.invisible_undead = true;
            break;
        case game::SPA_INVIS_VS_ANIMALS:
        case game::SPA_IMPROVED_INVIS_ANIMALS:
            context.concealed = true;
            break;
        }
    }
}
} // namespace

void fill_nameplate_canvas_candidate(game::NameplateCanvasCandidate& candidate,
                                    const net::GameConnection& connection, const game::Spawn& spawn,
                                    std::string_view caption, double distance, std::int64_t frame_ms) {
    auto& out = candidate.spawn;
    out.id = spawn.id; out.name = spawn.name; out.incarnation = spawn.incarnation;
    out.level = spawn.level; out.class_id = spawn.class_id; out.race = spawn.race;
    out.owner = spawn.pet_owner_id; out.guild = spawn.guild_id; out.rider = spawn.rider_id;
    out.body_type = spawn.body_type; out.heading = spawn.heading;
    out.x = spawn.position.x; out.y = spawn.position.y; out.z = spawn.position.z;
    out.npc = spawn.is_npc; out.corpse = spawn.is_corpse; out.mercenary = spawn.mercenary; out.gm = spawn.gm;
    auto& context = candidate.context;
    context.name = caption;
    context.secondary_caption.clear();
    context.self = spawn.id == connection.world().player_id;
    context.target = spawn.id == connection.world().target_id;
    context.in_group = context.in_raid = false;
    if (connection.group().active || connection.raid().active) {
        const std::string name = game::display_name(spawn.name);
        context.in_group = connection.group().active && connection.group().has_member(name);
        context.in_raid = connection.raid().active && connection.raid().is_member(name);
    }
    context.distance = distance;
    const auto percent = [](double value) -> std::optional<double> {
        if (!std::isfinite(value) || value < 0 || value > 100) return std::nullopt;
        return value;
    };
    context.hp_percent = percent(spawn.hp_percent);
    context.mana_percent.reset();
    context.endurance_percent.reset();
    if (context.self) {
        const auto hp = connection.own_hp();
        if (hp.max > 0) context.hp_percent = percent(100.0 * static_cast<double>(hp.cur) / static_cast<double>(hp.max));
        const auto& player = connection.player_status();
        if (player.max_mana > 0) context.mana_percent = percent(100.0 * static_cast<double>(player.mana) / player.max_mana);
        if (player.max_endurance > 0) context.endurance_percent = percent(100.0 * static_cast<double>(player.endurance) / player.max_endurance);
    } else {
        if (auto it = connection.group().mana_percent.find(spawn.id); it != connection.group().mana_percent.end())
            context.mana_percent = percent(it->second);
        if (auto it = connection.group().endurance_percent.find(spawn.id); it != connection.group().endurance_percent.end())
            context.endurance_percent = percent(it->second);
    }
    const auto& leadership = connection.leadership();
    context.group_mark = context.raid_mark = 0;
    for (std::size_t i = 0; i < leadership.group_marks.size(); ++i) {
        if (leadership.group_marks[i] == spawn.id) context.group_mark = static_cast<std::uint32_t>(i + 1);
        if (leadership.raid_marks[i] == spawn.id) context.raid_mark = static_cast<std::uint32_t>(i + 1);
    }
    context.aggro_percent.reset();
    if (connection.aggro().meter_id() == spawn.id && connection.aggro().received[net::kAggroPlayer])
        context.aggro_percent = percent(connection.aggro().pct[net::kAggroPlayer]);
    const auto& spells = connection.spell_state();
    const auto now = frame_ms >= 0 ? frame_ms : net::GameConnection::now_ms();
    context.concealed = context.invisible = context.invisible_undead = false;
    if (!spawn.is_corpse) {
        // The received HideMode may reflect Hide as well as ordinary invisibility. Only a known
        // spell effect can identify the type from the stock protocol.
        context.concealed = spawn.invis_rank > 0;
        const auto& table = connection.spell_table();
        if (context.self) {
            for (const auto& buff : spells.buffs) {
                if (buff.empty()) continue;
                if (const auto* spell = table.get(buff.spell)) observe_concealment(context, *spell);
            }
            if (!context.concealed && !context.invisible && !context.invisible_undead)
                context.concealed = connection.invisible();
        } else if (context.target && spells.target_buffs_entity == spawn.id) {
            for (const auto& [slot, buff] : spells.target_buffs) {
                if (buff.empty()) continue;
                const auto* spell = table.get(buff.spell);
                if (spell && (game::buff_is_permanent(buff.tics, spell) ||
                              game::buff_ms_left(buff, spell, false, spells.zone_suspends_buffs, now) > 0))
                    observe_concealment(context, *spell);
            }
        }
        context.concealed = context.concealed || context.invisible || context.invisible_undead;
    }
    std::uint32_t spell = game::kNoSpell, duration = 0;
    std::int64_t started = 0;
    if (context.self && spells.casting.casting()) {
        spell = spells.casting.spell;
        duration = spells.casting.cast_time;
        started = spells.casting.eta_ms - duration;
    } else if (const auto it = spells.others.find(spawn.id); it != spells.others.end()) {
        spell = it->second.spell;
        duration = it->second.cast_time;
        started = it->second.started_ms;
    }
    if (spell != game::kNoSpell && duration > 0 && now >= started && now - started < duration) {
        auto& cast = context.casting ? *context.casting : context.casting.emplace();
        cast.spell_id = spell;
        cast.duration_ms = static_cast<double>(duration);
        cast.elapsed_ms = static_cast<double>(now - started);
        if (const auto* data = connection.spell_table().get(spell)) cast.name = data->name;
        else cast.name.clear();
    } else context.casting.reset();
}
} // namespace hailstone::app
