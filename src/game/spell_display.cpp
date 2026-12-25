#include "game/spell_display.h"

#include <cstdio>
#include <format>
#include <optional>
#include <vector>

#include "game/dbstr_types.h"
#include "game/eq_strings.h"
#include "game/item_links.h"
#include "game/mechanics/character.h"
#include "game/mechanics/tables.h"
#include "game/spell_description.h"
#include "game/spell_effect_text.h"
#include "game/spell_slot_colors.h"
#include "game/spells.h"

namespace hailstone::game {

namespace {

// Hailstone extension (Spell Slot Details, the QoL tab; the hailstone-qol add-on's line): an instant spell's raw
// damage per mana at `level`: the losses of its HP slots (SPA 0) there, by MacroQuest's CalcValue as the slot lines
// compute them, over its mana. No focus, critical, resist or target count is in it. A spell with a duration (a DoT)
// gets none: its total depends on how many ticks land. nullopt without mana or damage.
std::optional<double> damage_per_mana(const SpellData& spell, int level) {
    if (spell.mana <= 0 || spell.duration_formula != 0 || spell.duration_cap != 0) return std::nullopt;
    const int minlevel = spell_min_level(spell);
    std::int64_t damage = 0;
    for (std::size_t i = 0; i < spell.effect.size(); ++i) {
        if (spell.effect[i] != 0) continue; // SPA 0: current HP
        const std::int64_t v = spell_calc_value(spell.formula[i], spell.base[i], spell.max[i], 0, minlevel, level);
        if (v < 0) damage -= v;
    }
    if (damage <= 0) return std::nullopt;
    return static_cast<double>(damage) / static_cast<double>(spell.mana);
}

// The slot lines' context: values at the reader's level, RoF2 stacking, skill and faction names from the strings.
SpellEffectTextContext effect_text_context(const SpellDisplayContext& ctx) {
    SpellEffectTextContext effects;
    effects.spells = ctx.spells;
    effects.level = ctx.player_level > 0 ? ctx.player_level : effects.level; // values as at the reader's level
    effects.rof2_stacking = true;
    effects.skill_name = [&ctx](std::int32_t skill) {
        if (!ctx.strings || skill < 0) return std::string();
        const auto id = mechanics::skill_name_eqstr(static_cast<std::uint32_t>(skill));
        return id != 0 && ctx.strings->has(id) ? ctx.strings->format(id, {}) : std::string();
    };
    effects.faction_name = [&ctx](std::int32_t faction) {
        return ctx.db_string && faction >= 0 ? ctx.db_string(static_cast<std::uint32_t>(faction), eFactionName)
                                             : std::string();
    };
    return effects;
}

// Hailstone extension (ShowExtendedSpellData, on by default): CSpellDisplayWnd::SetSpell shows only the duration,
// level, skill, mana, cast time, timer index (0x317) and description (0x213b). These lines come after them.
// The labels in teal and slot numbers in gold (game/spell_slot_colors.h).
std::string extended_spell_data(const SpellData& spell, const SpellDisplayContext& ctx) {
    std::string text;
    auto line = [&](std::string_view label, const std::string& value, std::uint32_t color = 0) {
        text += stml_label_line(label, value, color, ctx.slot_colors.label) + "<BR>";
    };
    if (spell.recovery_time > 0) line("Recovery:", std::format("{:.2f} sec", spell.recovery_time / 1000.0));
    if (spell.recast_time > 0)
        line("Recast:", std::format("{:.2f} sec", spell.recast_time / 1000.0), ctx.slot_colors.recast);
    if (spell.range > 0) line("Range:", std::format("{}", spell.range));
    if (spell.ae_range > 0) line("AE Range:", std::format("{}", spell.ae_range));
    // (the hailstone-qol add-on's lines) A detrimental spell's resist type and adjustment, by MacroQuest's names.
    if (spell.spell_type == 0 && spell.resist != 0) {
        line("Resist Type:", escape_stml(spell_resist_type_desc(spell.resist)));
        if (spell.resist_adj != 0) line("Resist Adjust:", std::format("{}", spell.resist_adj));
    }
    if (const auto dpm = damage_per_mana(spell, ctx.player_level > 0 ? ctx.player_level : 1))
        line("Damage per Mana:", std::format("{:.2f}{}", *dpm, spell.ae_range > 0 ? " (per target)" : ""));

    const SpellEffectTextContext effects = effect_text_context(ctx);
    for (const auto& slot : spell_effect_lines(spell, effects)) text += stml_slot_line(escape_stml(slot), ctx.slot_colors) + "<BR>";

    if (!spell.cast_on_you.empty()) line("Cast on you:", escape_stml(spell.cast_on_you), ctx.slot_colors.message);
    if (!spell.cast_on_other.empty()) line("Cast on others:", escape_stml(spell.cast_on_other), ctx.slot_colors.message);
    if (!spell.wear_off.empty()) line("Wears off:", escape_stml(spell.wear_off), ctx.slot_colors.message);
    return text;
}

} // namespace

std::string spell_slot_stml(const SpellData& spell, const SpellDisplayContext& ctx) {
    std::string out;
    for (const auto& slot : spell_effect_lines(spell, effect_text_context(ctx))) {
        if (!out.empty()) out += "<BR>";
        out += stml_slot_line(escape_stml(slot), ctx.slot_colors);
    }
    return out;
}

std::string format_duration_hms(std::int32_t seconds) {
    std::int32_t h = seconds / 3600, m = (seconds % 3600) / 60, s = seconds % 60;
    char b[32];
    if (h < 1) {
        if (m < 1) std::snprintf(b, sizeof b, "%ds", s);
        else if (s > 0) std::snprintf(b, sizeof b, "%dm %ds", m, s);
        else std::snprintf(b, sizeof b, "%dm", m);
    } else if (m > 0 && s > 0) {
        std::snprintf(b, sizeof b, "%dh %dm %ds", h, m, s);
    } else if (m > 0) {
        std::snprintf(b, sizeof b, "%dh %dm", h, m);
    } else if (s > 0) {
        std::snprintf(b, sizeof b, "%dh %ds", h, s);
    } else {
        std::snprintf(b, sizeof b, "%dh", h);
    }
    return b;
}

SpellDisplay build_spell_display(const SpellData& spell, const SpellDisplayContext& ctx) {
    auto str = [&](std::uint32_t id) { return ctx.strings ? ctx.strings->format(id, {}) : std::string(); };
    // Hailstone: each line's label in the label colour (game/spell_slot_colors.h; with Spell Slot Details off too).
    auto fmt = [&](std::uint32_t id, std::vector<std::string> args) {
        std::string line = ctx.strings ? ctx.strings->format(id, args) : std::string();
        return stml_leading_label(line, ctx.slot_colors);
    };
    SpellDisplay d;
    d.title = str(0xc1d) + "  " + spell.name; // "Spell:" + "  " + the name
    std::string& t = d.description;
    // CSpellDisplayWnd_FormatSpellDuration: SpellDuration at the player's level, in 6-second ticks.
    std::int32_t seconds = ctx.character ? ctx.character->spell_duration(spell, static_cast<std::uint8_t>(ctx.player_level)) * 6 : 0;
    if (spell.duration_formula != 0) {
        std::string duration = seconds >= 1 && ctx.strings ? ctx.strings->format(0xc1e, std::vector<std::string>{format_duration_hms(seconds)})
                                                            : str(0xc1f);
        // Hailstone: in the duration colour, as the item window's (game/spell_slot_colors.h).
        if (!duration.empty()) duration = stml_colored(ctx.slot_colors.duration, duration);
        t += duration + "<BR>";
    }
    // EQ_Spell::GetSpellLevelNeeded for the player's class: Level, Skill, Mana.
    const std::uint8_t stock_level =
        ctx.player_class >= 1 && ctx.player_class <= 16 ? spell.class_level[ctx.player_class - 1u] : 255;
    const std::uint8_t level = ctx.level_needed.value_or(stock_level);
    if (level < 0xfe) {
        t += fmt(0x1fa, {std::to_string(level)}) + "<BR>";
        t += fmt(0xc21, {str(mechanics::skill_name_eqstr(spell.skill))}) + "<BR>";
        if (spell.mana > 0) t += fmt(0xbbe, {std::to_string(spell.mana)}) + "<BR>";
    }
    if (ctx.player_class != 8) { // not for bards: "Cast: <s>" (and the adjusted time when anything adjusts it)
        // The cast time CastSpell would use: the hybrids' quick cast and the SPA 127 foci, from the player's
        // character (none known yet: the spell's own). SetSpell @0x75f3c6..0x75f428 adds "(x sec)" when either
        // GetCastingTimeModifier or GetFocusCastingTimeModifier (4th argument 0) is non-zero, even when they cancel
        // out, not when the time differs.
        std::uint32_t ms = ctx.character ? mechanics::cast_time_ms(*ctx.character, spell) : spell.cast_time;
        const bool modified = ctx.character && (ctx.character->casting_time_modifier(spell) != 0 ||
                                                ctx.character->focus_casting_time_modifier(spell, false) != 0);
        char base[32], adj[32];
        std::snprintf(base, sizeof base, "%1.1f", static_cast<double>(spell.cast_time) * 0.001);
        if (!modified) {
            t += fmt(0xc23, {base}) + "<BR>";
        } else {
            std::snprintf(adj, sizeof adj, "(%1.1f sec)", static_cast<double>(static_cast<float>(ms) * 0.001f));
            t += fmt(0xc22, {base, adj}) + "<BR>";
        }
    }
    if (spell.reuse_timer_index > 0) t += fmt(0x317, {std::to_string(spell.reuse_timer_index)}) + "<BR>";
    if (ctx.show_spell_descriptions && spell.description_id != 0 && ctx.db_string) {
        const auto description = ctx.db_string(static_cast<std::uint32_t>(spell.description_id), eSpellDescription);
        std::string text = spell_description_text(spell, description,
                                                  ctx.character, ctx.player_level, ctx.player_class);
        // Hailstone: the label and the description in their colours (game/spell_slot_colors.h).
        if (text.rfind("Unknown", 0) != 0 && ctx.strings)
            t += stml_label_rest(ctx.strings->format(0x213b, std::vector<std::string>{text}), ctx.slot_colors.description,
                                 ctx.slot_colors) + "<BR>";
    }
    if (ctx.show_extended_spell_data) {
        const std::string extended = extended_spell_data(spell, ctx);
        if (!extended.empty()) {
            if (!t.empty()) t += "<BR>";
            t += extended;
        }
    }
    d.icon = spell.spell_icon;
    return d;
}

} // namespace hailstone::game
