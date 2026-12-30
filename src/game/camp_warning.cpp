#include "game/camp_warning.h"

#include <format>

#include "game/augments.h"
#include "game/bank_snapshot.h"
#include "game/inventory.h"

namespace hailstone::game {

namespace {

// Keep the path on the call stack. Only an item marked Temporary needs a location string.
struct ItemPath {
    const net::Item& item;
    int index;
    const ItemPath* parent = nullptr;
    bool stale = false;

    std::string location() const {
        if (!parent) {
            if (item.slot.type == net::kInvPossessions) return net::possessions_slot_name(index);
            const char* bank = item.slot.type == net::kInvSharedBank ? "Shared bank" : "Bank";
            return std::format("{} {}{}", bank, index + 1, stale ? " (last seen)" : "");
        }
        const auto& host = parent->item;
        return std::format("{} · {} · {} {}", parent->location(), host.name, host.is_bag() ? "Slot" : "Socket", index + 1);
    }

    void collect(std::vector<TemporaryItem>& rows) const {
        // The item display rolls up the flags of all children, including augments. List the actual child here.
        if (item.no_rent == 0)
            rows.push_back({item.name, location(), item.stackable() ? item.stack_count : 1, item_icon(item)});
        for (const auto& child : item.contents)
            ItemPath{child.item, static_cast<int>(child.index), this}.collect(rows);
    }
};

} // namespace

std::vector<TemporaryItem> temporary_items(const Inventory& inventory, const BankSnapshot* last_seen) {
    std::vector<TemporaryItem> rows;
    // Walk the slots the server sent, including any bank slots beyond RoF2's window size.
    for (const auto& [key, item] : inventory.items()) {
        const auto [type, slot] = key;
        if (type == net::kInvPossessions) {
            if (slot < net::kSlotCharm || slot > net::kSlotCursor) continue;
        } else if (type != net::kInvBank && type != net::kInvSharedBank) continue;
        ItemPath{item, slot}.collect(rows);
    }
    if (last_seen)
        for (const auto& item : last_seen->items) ItemPath{item, item.slot.slot, nullptr, true}.collect(rows);
    return rows;
}

} // namespace hailstone::game
