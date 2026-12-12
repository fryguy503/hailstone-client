#pragma once

// /debug_m2_creature_change: the target (else yourself) drawn as an M2 creature of the archive folder, to try a
// CreatureDisplayInfo row and a scale on a spawn in game before putting them in m2/eq_race_model_overrides.txt
// (docs/m2-models.md "Creature models"). A debugging aid of Hailstone's; nothing is saved, the server is told nothing,
// and the spawn is drawn as its own again when the zone changes.
//
//   /debug_m2_creature_change                             the [race n] block that draws it as it is now drawn
//   /debug_m2_creature_change <creaturedisplay> [scale] [skin1=<file>] [skin2=<file>] [skin3=<file>]
//                                                         draw it as that row, at that scale (1 when not given),
//                                                         with those files for its creature skins in place of the
//                                                         row's (a race block's skin1 to skin3)
//   /debug_m2_creature_change off                         draw it as its own model again
//   /debug_m2_creature_change sounds                      the creature sounds of the row it is drawn as, by EQ kind
//                                                         (what a race block's `sounds = creature` gives it)
//   /debug_m2_creature_change sound <kind> [eq]           play that kind of sound on it now (death, hit1, attack1,
//                                                         idle1, loop ...): its race block's own if it gives one,
//                                                         else its row's creature sound, else EQ's; eq: EQ's own
//
// /debug_m2_creature_grip: how EQ's items sit in the target's (else your own) hands, when it is drawn as an M2
// creature (assets::HandGrip), to try a grip before putting it in the race's block (docs/m2-models.md "Grips"); the
// same as /debug_m2_creature_change in what it saves (nothing) and how long it lasts.
//
//   /debug_m2_creature_grip                                   its grips, as the race's block's lines
//   /debug_m2_creature_grip <right|left|shield|all> <turn> <tilt> <roll> [<x> <y> <z>]
//                                                             that point's grip (all: the three)
//   /debug_m2_creature_grip none                              no grips

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/character.h"

namespace hailstone::app {

struct CreatureChange {
    bool show = false;         // nothing given: print the race's block for its look
    bool off = false;          // put the spawn's own model back
    std::int32_t display = 0;  // a CreatureDisplayInfo row, 1 or more
    float scale = 1.0f;        // above 0
    std::array<std::string, 3> skins; // skin1 to skin3: files; empty: the row's
    float held_scale = 1.0f;          // held=<factor>: above 0
    bool sounds = false;              // sounds: list its look's creature sounds
    std::optional<std::size_t> sound; // sound <kind>: play that kind (assets::race_sound_kind)
    bool sound_eq = false;            // ... eq: EQ's own
};

// The command's arguments, or nullopt with the reason in `error`.
std::optional<CreatureChange> parse_creature_change(std::string_view args, std::string* error = nullptr);
// The lines of a [race n] block in m2/eq_race_model_overrides.txt that draw race `race` as `model` is drawn: its look
// (CharacterModel::look), scale and skins, and its grips. `texture`: the spawn's EQ body texture (0xff: per-slot
// armour), named in a comment for a block that keeps the look to that texture. Empty for a model that is no
// extension's look.
std::vector<std::string> race_block_lines(std::uint32_t race, std::uint8_t texture,
                                          const assets::CharacterModel& model);

struct CreatureGripChange {
    bool show = false;              // nothing given: show the grips
    bool none = false;              // no grips
    std::array<bool, 3> points{};   // the points set (assets::kGripRight, kGripLeft, kGripShield)
    assets::HandGrip grip;
};
// /debug_m2_creature_grip's arguments, or nullopt with the reason in `error`.
std::optional<CreatureGripChange> parse_creature_grip(std::string_view args, std::string* error = nullptr);
// The race block's lines for `grips` ("grip_right = 0 90 0", the offset only when not 0), one a point; "no grips"
// alone for none.
std::vector<std::string> grip_lines(const assets::HandGrips& grips);

} // namespace hailstone::app
