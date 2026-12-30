#include <doctest/doctest.h>

#include "game/bank_snapshot.h"
#include "game/camp_warning.h"
#include "game/inventory.h"

using namespace hailstone;
using net::ItemSlot;

namespace {

net::Item temporary(std::uint32_t id, const char* name, std::uint32_t icon) {
    net::Item item;
    item.id = id;
    item.name = name;
    item.icon = icon;
    item.no_rent = 0;
    return item;
}

} // namespace

TEST_CASE("Camp warning: equipment, loose items, bag stacks and cursor use inventory names and icons") {
    game::Inventory inventory;
    auto blade = temporary(1, "Blade", 580);
    blade.ornament_icon = 772;
    blade.charges = 7;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotPrimary), blade));

    auto pack = temporary(2, "Backpack", 539);
    pack.item_class = 1;
    pack.bag_slots = 8;
    pack.no_rent = 255;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotGeneral1), pack));
    auto bread = temporary(3, "Bread", 1021);
    bread.max_stack = 20;
    bread.stack_count = 12;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotGeneral1, 2), bread));
    bread.stack_count = 4;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotGeneral10), bread));
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotCursor), temporary(4, "Milk", 717)));

    const std::vector<game::TemporaryItem> expected = {
        {"Blade", "Primary", 1, 772},
        {"Bread", "General 1 · Backpack · Slot 3", 12, 1021},
        {"Bread", "General 10", 4, 1021},
        {"Milk", "Cursor", 1, 717},
    };
    CHECK(game::temporary_items(inventory) == expected);
}

TEST_CASE("Camp warning: a temporary bag and its contents are checked independently") {
    game::Inventory inventory;
    auto pack = temporary(1, "Pouch", 539);
    pack.item_class = 1;
    pack.bag_slots = 4;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotCursor), pack));
    auto kept = temporary(2, "Summoned Stone", 700);
    kept.summoned = 1;
    kept.no_rent = 1;
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotCursor, 0), kept));
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotCursor, 3), temporary(3, "Fang", 1047)));
    const std::vector<game::TemporaryItem> expected = {
        {"Pouch", "Cursor", 1, 539},
        {"Fang", "Cursor · Pouch · Slot 4", 1, 1047},
    };
    CHECK(game::temporary_items(inventory) == expected);
}

TEST_CASE("Camp warning: temporary augments identify their socket in equipped and bagged items") {
    game::Inventory inventory;
    auto blade = temporary(1, "Blade", 580);
    blade.no_rent = 1;
    blade.aug_sockets[1] = {2, 1, 0};
    blade.contents.push_back({1, temporary(2, "Shard", 700)});
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotPrimary), blade));

    auto pack = temporary(3, "Pack", 539);
    pack.no_rent = 1;
    pack.item_class = 1;
    pack.bag_slots = 4;
    blade.aug_sockets[1].visible = 0;
    pack.contents.push_back({2, blade});
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotGeneral1), pack));
    const std::vector<game::TemporaryItem> expected = {
        {"Shard", "Primary · Blade · Socket 2", 1, 700},
        {"Shard", "General 1 · Pack · Slot 3 · Blade · Socket 2", 1, 700},
    };
    CHECK(game::temporary_items(inventory) == expected);
}

TEST_CASE("Camp warning: bank and shared bank include loose items and the contents of permanent bags") {
    game::Inventory inventory;
    auto pack = temporary(1, "Satchel", 539);
    pack.item_class = 1;
    pack.bag_slots = 4;
    pack.no_rent = 255;
    auto stack = temporary(2, "Bread", 1021);
    stack.max_stack = 20;
    stack.stack_count = 6;
    for (auto type : {net::kInvBank, net::kInvSharedBank}) {
        REQUIRE(inventory.put({type, 0}, temporary(3, "Fang", 1047)));
        REQUIRE(inventory.put({type, 1}, pack));
        REQUIRE(inventory.put({type, 1, 3}, stack));
    }
    REQUIRE(inventory.put({net::kInvBank, 24}, temporary(4, "Milk", 717)));
    const std::vector<game::TemporaryItem> expected = {
        {"Fang", "Bank 1", 1, 1047},
        {"Bread", "Bank 2 · Satchel · Slot 4", 6, 1021},
        {"Milk", "Bank 25", 1, 717},
        {"Fang", "Shared bank 1", 1, 1047},
        {"Bread", "Shared bank 2 · Satchel · Slot 4", 6, 1021},
    };
    CHECK(game::temporary_items(inventory) == expected);
}

TEST_CASE("Camp warning: a lazy-loaded bank marks only the snapshot rows as last seen") {
    game::Inventory inventory;
    auto pack = temporary(1, "Pouch", 539);
    pack.item_class = 1;
    pack.bag_slots = 4;
    pack.no_rent = 1;
    REQUIRE(inventory.put({net::kInvBank, 5}, temporary(2, "Milk", 717)));
    REQUIRE(inventory.put({net::kInvSharedBank, 0}, pack));
    REQUIRE(inventory.put({net::kInvSharedBank, 0, 2}, temporary(3, "Fang", 1047)));
    const auto snapshot = game::bank_snapshot_of(inventory, 1);
    inventory.clear();
    REQUIRE(inventory.put(ItemSlot::possessions(net::kSlotCursor), temporary(4, "Blade", 580)));
    const std::vector<game::TemporaryItem> expected = {
        {"Blade", "Cursor", 1, 580},
        {"Milk", "Bank 6 (last seen)", 1, 717},
        {"Fang", "Shared bank 1 (last seen) · Pouch · Slot 3", 1, 1047},
    };
    CHECK(game::temporary_items(inventory, &snapshot) == expected);
    CHECK(game::temporary_items(inventory).size() == 1);
}

TEST_CASE("Camp warning: other inventories such as trade and corpse slots are excluded") {
    game::Inventory inventory;
    CHECK(game::temporary_items(inventory).empty());
    const auto item = temporary(1, "Fang", 1047);
    for (auto type : {net::kInvTrade, net::kInvCorpse, net::kInvLimbo, net::kInvWorld, net::kInvTribute})
        REQUIRE(inventory.put({type, 0}, item));
    CHECK(game::temporary_items(inventory).empty());
}
