#pragma once

// Hailstone (the QoL tab): the colours of the extra lines in the Spell Info window, the spell
// books and the item window, as STML. One colour, one meaning, soft enough for long lists on a black background:
// teal labels ("Slot 1:", "Range:"), gold numbers in a slot, a green duration and pale yellow landing and wear-off
// messages. Values beside a label stay white. The original has no such colours. The original's own lines ("Effect:",
// "Spell Effect:", the duration) are coloured with Spell Slot Details off too; the extra lines come with the switch.

#include <cstdint>
#include <string>
#include <string_view>

namespace hailstone::game {

// The default colours, as 0xAARRGGBB: `ff` (opaque; STML ignores the alpha), then the web colour's six hex digits.
// The player can change each one in Options > QoL (qol_color_label, _number, _duration, _message; game/qol_options.h).
//
//   Constant             Value         Web hex   Colour       Used for
//   kSlotLabelColor      0xff6fc8c8    #6FC8C8   soft teal    labels ("Slot 1:", "Range:", "Effect:", "Bane:")
//   kSlotNumberColor     0xffe6c86e    #E6C86E   gold         the numbers in an effect slot line
//   kSlotDurationColor   0xff8fd18f    #8FD18F   soft green   the duration
//   kSlotMessageColor    0xffede3a6    #EDE3A6   pale yellow  "Cast on you", "Cast on others", "Wears off"
//   kSlotDescColor       0xffe8d9b5    #E8D9B5   soft wheat   the text after "Spell Effect:" (the description)
//   kSlotRecastColor     0xffb8e07a    #B8E07A   light lime   a recast time ("5m 0s"), the recast type, Spell Info's Recast
//   kSlotEffectColor     0xff8aa3ff    #8AA3FF   periwinkle   the text after "Effect:" and "Focus Effect:"
//   kSlotTextColor       0xffbfe6dc    #BFE6DC   pale aqua    the words of an effect slot line (its numbers stay gold)
//
// To pick another colour:
//   1. Open any colour picker (a browser search for "color picker", GIMP, Krita, or the swatch VS Code shows beside
//      a #RRGGBB in a CSS file) and copy its six hex digits, e.g. #7FD4E0.
//   2. Put 0xff in front: 0xff7fd4e0.
//   3. On the black window background, keep to light, slightly muted tones (each of R, G and B about 70..F0, not pure
//      FF/00 mixes such as #00FF00, which glare). Check it in a contrast checker (e.g. WebAIM's) against #000000 and
//      aim for 7:1 or better; all four above pass.
//   4. To try it, set it in Options > QoL. To change a default here, also update the same hex in the "Spell Slot
//      Details: teal labels..." case in tests/item_display_test.cpp and the list in docs/mechanics.md.
inline constexpr std::uint32_t kSlotLabelColor = 0xff6fc8c8;   // soft teal
inline constexpr std::uint32_t kSlotNumberColor = 0xffe6c86e;  // gold
inline constexpr std::uint32_t kSlotDurationColor = 0xff8fd18f; // soft green
inline constexpr std::uint32_t kSlotMessageColor = 0xffede3a6;  // pale yellow
inline constexpr std::uint32_t kSlotDescColor = 0xffe8d9b5;     // soft wheat
inline constexpr std::uint32_t kSlotRecastColor = 0xffb8e07a;   // light lime
inline constexpr std::uint32_t kSlotEffectColor = 0xff8aa3ff;   // periwinkle (the item window's spell names)
inline constexpr std::uint32_t kSlotTextColor = 0xffbfe6dc;     // pale aqua

// The colours in use: the defaults above, or the player's (Options > QoL).
struct SpellSlotColors {
    std::uint32_t label = kSlotLabelColor;
    std::uint32_t number = kSlotNumberColor;
    std::uint32_t duration = kSlotDurationColor;
    std::uint32_t message = kSlotMessageColor;
    std::uint32_t description = kSlotDescColor;
    std::uint32_t recast = kSlotRecastColor;
    std::uint32_t effect = kSlotEffectColor;
    std::uint32_t slot_text = kSlotTextColor;
    bool operator==(const SpellSlotColors&) const = default;
};

// `stml` (already escaped) in <C "#RRGGBB">...</C>.
std::string stml_colored(std::uint32_t argb, std::string_view stml);

// An escaped effect slot line ("Slot 1: Increase Fire Resist by 20"): the "Slot N:" label in the label colour, the
// rest in the slot text colour with each number in it (a sign, digits, a decimal part, a trailing %) in the number
// colour, nested. Numbers inside a word ("L65"), an entity or a tag stay.
std::string stml_slot_line(std::string_view stml, const SpellSlotColors& colors = {});

// A line that opens with a label ("Effect: ...", "Recast Time: ...", "Bane: ..."): the label, up to and with its
// colon, in the label colour. Only a short label of letters, digits, spaces, '/' and '-' counts; otherwise the line
// as it is.
std::string stml_leading_label(std::string_view stml, const SpellSlotColors& colors = {});

// The same, with the rest of the line (after the label) in `rest_color`; a line without a label all in it. The rest
// may hold its own colour tags (STML nests them).
std::string stml_label_rest(std::string_view stml, std::uint32_t rest_color, const SpellSlotColors& colors = {});

// "<label> <value>": the label (ending in its colon) in `label_color`, the value (escaped) in `value_color`, or
// plain when that is 0.
std::string stml_label_line(std::string_view label, std::string_view value, std::uint32_t value_color = 0,
                            std::uint32_t label_color = kSlotLabelColor);

} // namespace hailstone::game
