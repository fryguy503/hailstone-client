#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hailstone::game {

struct BankSnapshot;
class Inventory;

struct TemporaryItem {
    std::string name;
    std::string location;
    std::uint32_t quantity = 1;
    std::uint32_t icon = 0;

    bool operator==(const TemporaryItem&) const = default;
};

// Each temporary stack or socketed augment has its own row. Pass the last-seen bank only while
// the server has not sent this zone's bank. A live but empty bank needs no fallback.
std::vector<TemporaryItem> temporary_items(const Inventory& inventory, const BankSnapshot* last_seen = nullptr);

} // namespace hailstone::game
