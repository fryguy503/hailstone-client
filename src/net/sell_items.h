#pragma once

// Hailstone: the items a player marked Sell (the merchant's Sell marked, hs.SellJunk; "junk" in the packs' code), by
// item id: every copy of a marked item is marked. Not in the original client. The client keeps them so both UI packs
// see the same marks, as it keeps the Keep marks (game/kept_items.h); an item is marked Keep or Sell, not both
// (net::GameConnection::set_items_kept and set_items_sell_marked). The marks are the player's alone: nothing goes
// to the server.
//
// Kept per character in sell_items.txt in the character's folder (core/character_files.h), in kept_items.txt's
// format: one item a line, "<id> <name>" (the name only for a person reading the file; it may be missing), lines
// starting with '#' ignored (core/item_id_lines.h).

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace hailstone::net {

class SellItems {
public:
    bool marked(std::uint32_t id) const { return id != 0 && items_.count(id) != 0; }
    // Marks or unmarks `id` (0 is never marked); `name` is what the file shows for it (empty: the name it has stays).
    // True when it changed.
    bool set(std::uint32_t id, std::string_view name, bool on);
    void clear() { items_.clear(); }
    bool empty() const { return items_.empty(); }
    const std::map<std::uint32_t, std::string>& items() const { return items_; }

    void parse(std::string_view text);
    std::string format() const;

private:
    std::map<std::uint32_t, std::string> items_; // id -> name
};

} // namespace hailstone::net
