#pragma once

// The item marks files' shared format (kept_items.txt, game/kept_items.h; sell_items.txt, net/sell_items.h): one
// item a line, "<id>[ <name>]" (the name only for a person reading the file); a line without a number first, or with
// id 0, is skipped, and so is a line starting with '#'.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace hailstone::core {

std::map<std::uint32_t, std::string> parse_item_lines(std::string_view text);
// `header` is written first, as a comment line; a line break in a name is written as a space.
std::string format_item_lines(std::string_view header, const std::map<std::uint32_t, std::string>& items);
// Marks or unmarks `id` in `items` (0 is never marked); true when it changed.
bool set_item_line(std::map<std::uint32_t, std::string>& items, std::uint32_t id, std::string_view name, bool on);

} // namespace hailstone::core
