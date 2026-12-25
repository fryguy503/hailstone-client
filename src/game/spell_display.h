#pragma once

// The spell display window's text (CSpellDisplayWnd::SetSpell @0x75f060, the spell book / gem branch): the title
// "Spell:  <name>", then the duration, level, skill, mana, cast time and timer lines and the spell's description
// ("Spell Effect:  ..."), STML lines ended by <BR>.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "game/spell_slot_colors.h"

namespace hailstone::game {

class EqStrings;
struct SpellData;
class SpellTable;
namespace mechanics { class Character; }

struct SpellDisplayContext {
    const EqStrings* strings = nullptr;
    const mechanics::Character* character = nullptr;
    std::int32_t player_level = 1;
    std::uint8_t player_class = 0;
    // Hailstone: the level the player gets the spell at as the client answers it elsewhere (the spell book;
    // GameConnection::spell_level_needed, a server plugin's answer on a multiclass server). nullopt: the spell's own
    // byte for player_class, as SetSpell reads it.
    std::optional<std::uint8_t> level_needed;
    std::function<std::string(std::uint32_t id, std::uint32_t type)> db_string;
    bool show_spell_descriptions = true; // eqclient.ini Defaults/ShowSpellDescriptions
    bool show_extended_spell_data = false;
    SpellSlotColors slot_colors; // the extra lines' colours (game/spell_slot_colors.h; Options > QoL)
    const SpellTable* spells = nullptr; // names of spells referenced by effect slots
};

struct SpellDisplay {
    std::string title;
    std::string description;
    std::int32_t icon = -1; // A_SpellIcons cell
};

SpellDisplay build_spell_display(const SpellData& spell, const SpellDisplayContext& ctx);

// Hailstone (QoL: Buff Slot Details): the spell's effect slot lines alone, coloured as Spell Info's
// (game/spell_slot_colors.h; values at ctx.player_level), joined by <BR>; empty without any. For a buff or song's
// tooltip.
std::string spell_slot_stml(const SpellData& spell, const SpellDisplayContext& ctx);

// FormatDurationHMS @0x897a40: "%dh %dm %ds", "%dh %dm", "%dh %ds", "%dh", "%dm %ds", "%dm" or "%ds".
std::string format_duration_hms(std::int32_t seconds);

} // namespace hailstone::game
