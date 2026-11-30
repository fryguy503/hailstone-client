#include "game/spell_display.h"

#include <cstdio>
#include <format>
#include <vector>

#include "game/dbstr_types.h"
#include "game/eq_strings.h"
#include "game/item_links.h"
#include "game/mechanics/character.h"
#include "game/mechanics/tables.h"
#include "game/spell_description.h"
#include "game/spell_effect_text.h"
#include "game/spells.h"

namespace hailstone::game {

namespace {

// Hailstone extension (ShowExtendedSpellData, on by default): CSpellDisplayWnd::SetSpell shows only the duration,
// level, skill, mana, cast time, timer index (0x317) and description (0x213b). These lines come after them.
std::string extended_spell_data(const SpellData& spell, const SpellDisplayContext& ctx) {
    std::string text;
    if (spell.recovery_time > 0) text += std::format("Recovery: {:.2f} sec<BR>", spell.recovery_time / 1000.0);
    if (spell.recast_time > 0) text += std::format("Recast: {:.2f} sec<BR>", spell.recast_time / 1000.0);
    if (spell.range > 0) text += std::format("Range: {}<BR>", spell.range);
    if (spell.ae_range > 0) text += std::format("AE Range: {}<BR>", spell.ae_range);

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
    for (const auto& line : spell_effect_lines(spell, effects)) text += escape_stml(line) + "<BR>";

    if (!spell.cast_on_you.empty()) text += "Cast on you: " + escape_stml(spell.cast_on_you) + "<BR>";
    if (!spell.cast_on_other.empty()) text += "Cast on others: " + escape_stml(spell.cast_on_other) + "<BR>";
    if (!spell.wear_off.empty()) text += "Wears off: " + escape_stml(spell.wear_off) + "<BR>";
    return text;
}

} // namespace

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
    auto fmt = [&](std::uint32_t id, std::vector<std::string> args) {
        return ctx.strings ? ctx.strings->format(id, args) : std::string();
    };
    SpellDisplay d;
    d.title = str(0xc1d) + "  " + spell.name; // "Spell:" + "  " + the name
    std::string& t = d.description;
    // CSpellDisplayWnd_FormatSpellDuration: SpellDuration at the player's level, in 6-second ticks.
    std::int32_t seconds = ctx.character ? ctx.character->spell_duration(spell, static_cast<std::uint8_t>(ctx.player_level)) * 6 : 0;
    if (spell.duration_formula != 0) {
        if (seconds >= 1) t += fmt(0xc1e, {format_duration_hms(seconds)}) + "<BR>";
        else t += str(0xc1f) + "<BR>";
    }
    // EQ_Spell::GetSpellLevelNeeded for the player's class: Level, Skill, Mana.
    std::uint8_t level = ctx.player_class >= 1 && ctx.player_class <= 16 ? spell.class_level[ctx.player_class - 1u] : 255;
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
        if (text.rfind("Unknown", 0) != 0) t += fmt(0x213b, {text}) + "<BR>";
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
