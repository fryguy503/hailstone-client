#pragma once

// /debug_m2_spell_change and /debug_m2_spell_play: an EQ spell's M2 look tried and played in game, before it is put in
// m2/eqspell_overrides.txt (docs/m2-models.md "Spell effects"). A debugging aid of Hailstone's: nothing is saved, the
// server is told nothing, and a tried block lasts until the zone changes.
//
//   /debug_m2_spell_change                         the spells last cast near you: id, name, effect number
//   /debug_m2_spell_change <spell>                 what each stage of the spell plays now, and why
//   /debug_m2_spell_change <spell> <key>=<value> ...
//                                                  a [spell n] block's keys (spell_visual=1007 cast_attach0_pitch=90
//                                                  landing_offset=0 0 1 ...), tried in place of the file's block
//   /debug_m2_spell_change <spell> off             the file's block again; off alone: every tried block
//   /debug_m2_spell_change effect <n> ...          the same for an [effect n] block
//   /debug_m2_spell_play <spell> [casting|landing] plays the stages now, you the caster and your target (else you)
//                                                  struck; neither named: the cast, then the landing after its time

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone::app {

struct SpellChange {
    enum class Action : std::uint8_t { Recent, Describe, Try, Off, AllOff };
    Action action = Action::Recent;
    bool effect = false;      // an [effect n] block, not a [spell n] one
    std::uint32_t number = 0; // the spell's id or the effect's number, 1 or more
    std::string keys;         // Try: the block's keys, one "key = value" a line
};

// The command's arguments, or nullopt with the reason in `error`.
std::optional<SpellChange> parse_spell_change(std::string_view args, std::string* error = nullptr);

struct SpellPlay {
    std::uint32_t spell = 0;
    bool casting = true, landing = true;
};

// /debug_m2_spell_play's arguments, or nullopt with the reason in `error` (usage when nothing is given).
std::optional<SpellPlay> parse_spell_play(std::string_view args, std::string* error = nullptr);

} // namespace hailstone::app
