#include "net/sell_items.h"

#include "core/item_id_lines.h"

namespace hailstone::net {

bool SellItems::set(std::uint32_t id, std::string_view name, bool on) {
    // (a mark without a name, the packs' old settings folded in, leaves the name the file has)
    if (on && name.empty() && marked(id)) return false;
    return core::set_item_line(items_, id, name, on);
}

void SellItems::parse(std::string_view text) { items_ = core::parse_item_lines(text); }

std::string SellItems::format() const {
    return core::format_item_lines("Items marked Sell (the merchant's Sell marked sells them): <item id> <name>",
                                   items_);
}

} // namespace hailstone::net
