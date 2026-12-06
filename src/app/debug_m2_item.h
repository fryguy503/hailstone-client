#pragma once

// /debug_m2_item_change: an item model number drawn as an M2 look, to try one in game before putting it in
// m2/eq_item_model_overrides.txt (docs/m2-models.md "Item models"). Every spawn holding IT<n> in a hand is drawn
// holding the look instead. A debugging aid of Hailstone's: nothing is saved, the server is told nothing, and the
// items are drawn as their own again when the zone changes.
//
//   /debug_m2_item_change <n | primary | secondary> <itemdbc row | M2 name> [<key>=<value> ...]
//                         IT<n> (or what the target, else you, holds in that hand) drawn as Item.dbc row's look, or
//                         as that M2; more keys as a [model n] block's (scale=1.2 turn=90 offset=0 0 1 kind=blade ...)
//   /debug_m2_item_change <n | primary | secondary> off      that one drawn as its own again
//   /debug_m2_item_change off                                every one

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone::app {

struct ItemChange {
    enum class Which : std::uint8_t { Number, Primary, Secondary, All };
    Which which = Which::Number;
    std::uint32_t number = 0; // Which::Number's IT number, 1 or more
    bool off = false;         // drawn as its own again
    // The look as a [model n] block's keys, one "key = value" a line: itemdbc or m2model first, then the rest given.
    std::string keys;
};

// The command's arguments, or nullopt with the reason in `error` (usage when nothing is given).
std::optional<ItemChange> parse_item_change(std::string_view args, std::string* error = nullptr);

} // namespace hailstone::app
