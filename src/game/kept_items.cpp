#include "game/kept_items.h"

#include "core/item_id_lines.h"

#include "net/item_packets.h"

namespace hailstone::game {

bool KeptItems::holds_kept(const net::Item& item) const {
    if (kept(item.id)) return true;
    for (const auto& c : item.contents)
        if (holds_kept(c.item)) return true;
    return false;
}

bool KeptItems::set(std::uint32_t id, std::string_view name, bool on) {
    return core::set_item_line(items_, id, name, on);
}

void KeptItems::parse(std::string_view text) { items_ = core::parse_item_lines(text); }

std::string KeptItems::format() const {
    return core::format_item_lines("Items marked Keep in the Advanced Inventory window: <item id> <name>", items_);
}

} // namespace hailstone::game
