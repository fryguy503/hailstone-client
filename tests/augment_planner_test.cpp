#include <doctest/doctest.h>

#include <algorithm>
#include <format>
#include <utility>

#include "game/augment_planner.h"
#include "game/bank_snapshot.h"

using namespace hailstone;

namespace {

net::Item gear(std::string name) {
    net::Item item;
    item.name = std::move(name);
    item.id = 100;
    item.item_type = 10;
    item.races = item.classes = item.equip_slots = 0xffff'ffffu;
    item.aug_sockets[0] = {7, 1, 0};
    return item;
}

net::Item stone(std::uint32_t id, int ac, int hp = 0, int mana = 0) {
    auto item = gear(std::format("Augment {}", id));
    item.id = id;
    item.item_type = game::kItemTypeAugment;
    item.aug_sockets = {};
    item.aug_type = 1u << 6;
    item.ac = ac;
    item.hp = hp;
    item.mana = mana;
    return item;
}

net::Item bag_with(net::Item item, std::uint32_t index) {
    net::Item bag;
    bag.item_class = 1;
    bag.name = "Satchel";
    bag.bag_slots = 10;
    bag.contents.push_back({index, std::move(item)});
    return bag;
}

} // namespace

TEST_CASE("Augment planner: inventory, bank and shared bank retain the real source, including a last-seen socket") {
    using net::ItemSlot;
    game::Inventory inv;
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotHead), gear("Helm")));
    REQUIRE(inv.put(ItemSlot::possessions(23), bag_with(stone(1, 8), 5)));
    auto banked = gear("Spare ring");
    banked.aug_sockets[1] = {7, 1, 0};
    auto gem = stone(2, 12);
    gem.aug_distiller = 500;
    banked.contents.push_back({1, gem});
    const ItemSlot bank{net::kInvBank, 2, -1, -1, 0, 0};
    REQUIRE(inv.put(bank, bag_with(banked, 3)));
    REQUIRE(inv.put({net::kInvSharedBank, 1, -1, -1, 0, 0}, stone(3, 10)));
    auto seen = game::bank_snapshot_of(inv, 500);
    // Only the chosen bank view is indexed, even when an incoming live update is already present.
    const game::AugmentPlanner live(inv, nullptr, {}), saved(inv, &seen, {});
    inv.clear();
    seen.items.clear();
    REQUIRE(saved.worn_count == 1);
    REQUIRE(saved.sockets.size() == 3);
    REQUIRE(saved.augments.size() == 3);
    REQUIRE(live.augments.size() == 3);
    CHECK(saved.augments[0].location == "General 1 · Satchel · Slot 6");
    CHECK_FALSE(saved.augments[0].stale);
    CHECK(saved.augments[1].location == "Bank 3 (last seen) · Satchel · Slot 4 · Spare ring · Socket 2");
    CHECK(saved.augments[1].distiller == 500);
    CHECK(saved.augments[1].stale);
    CHECK(saved.augments[1].source == 2);
    CHECK(saved.gem(1).slot.sub == 3);
    CHECK(saved.gem(1).slot.aug == 1);
    CHECK(saved.host(2).slot.sub == 3);
    CHECK(saved.host(2).slot.aug == -1);
    CHECK(saved.augments[2].location == "Shared bank 2 (last seen)");
    CHECK_FALSE(live.augments[1].stale);
    CHECK(live.matches(0).size() == 3);
    CHECK(saved.matches(0).size() == 3);
    CHECK(saved.matches(1).size() == 3);
    CHECK(saved.matches(2).size() == 2);
    CHECK(saved.matches(-1).empty());
    CHECK(saved.matches(3).empty());
    auto best = saved.optimize({});
    REQUIRE(best.valid);
    REQUIRE(best.proposed == std::vector<int>{1});
    CHECK(best.distillers == 1);
    CHECK(best.remove == std::vector<int>{1});
    game::AugmentOptions opt;
    opt.removals = 1;
    CHECK(saved.optimize(opt).proposed == std::vector<int>{2});
    opt.bank = false;
    CHECK(saved.optimize(opt).proposed == std::vector<int>{0});
    opt.pins[0] = 1;
    CHECK_FALSE(saved.optimize(opt).valid);
}

TEST_CASE("Augment planner: one loose stack supplies several hosts and pins share its quantity") {
    using net::ItemSlot;
    game::Inventory inv;
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotHead), gear("Helm")));
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotHands), gear("Gloves")));
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotChest), gear("Coat")));
    auto stack = stone(1, 30);
    stack.max_stack = 20;
    stack.stack_count = 2;
    const auto pack = ItemSlot::possessions(net::kSlotGeneral1);
    REQUIRE(inv.put(pack, stack));
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotGeneral1 + 1), stone(2, 10)));
    const game::AugmentPlanner view(inv, nullptr, {});
    REQUIRE(view.augments.size() == 2);
    CHECK(view.matches(0).size() == 2);
    CHECK(view.augments[0].location == "General 1 · Stack of 2");
    CHECK(view.augments[0].quantity == 2);
    CHECK(view.gem(0).stack_count == 1);
    CHECK(inv.at(pack)->stack_count == 2);
    game::AugmentOptions options;
    for (int i = 0; i < 3; ++i) {
        const auto plan = view.optimize(options);
        REQUIRE(plan.valid);
        CHECK_FALSE(plan.approximate);
        CHECK(plan.after[0] == 70);
        CHECK(std::count(plan.proposed.begin(), plan.proposed.end(), 0) == 2);
        for (int p = 0; p < i; ++p) CHECK(plan.proposed[p] == 0);
        options.pins[i] = 0;
    }
    CHECK_FALSE(view.optimize(options).valid);
}

TEST_CASE("Augment planner: a bank stack remains one source and cannot bypass duplicate checks") {
    using net::ItemSlot;
    game::Inventory inv;
    auto helm = gear("Helm");
    helm.aug_sockets[1] = {7, 1, 0};
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotHead), helm));
    REQUIRE(inv.put(ItemSlot::possessions(net::kSlotChest), gear("Coat")));
    auto stack = stone(1, 20);
    stack.stack_count = stack.max_stack = 0xffff'ffffu;
    const ItemSlot at{net::kInvBank, 0, -1, -1, 0, 0};
    REQUIRE(inv.put(at, bag_with(stack, 3)));
    auto saved = game::bank_snapshot_of(inv, 500);
    const game::AugmentPlanner view(inv, &saved, {});
    REQUIRE(view.augments.size() == 1);
    CHECK(view.augments[0].quantity == stack.stack_count);
    CHECK(view.augments[0].stale);
    const auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK_FALSE(plan.approximate);
    CHECK(plan.after[0] == 40);
    CHECK(plan.proposed[2] == 0);
    game::AugmentOptions options;
    options.pins = {{0, 0}, {1, 0}};
    CHECK_FALSE(view.optimize(options).valid);
    options.pins.clear();
    options.bank = false;
    CHECK(view.optimize(options).after[0] == 0);
    stack.stack_count = 0;
    REQUIRE(inv.put(at, stack));
    const game::AugmentPlanner empty(inv, nullptr, {});
    CHECK(empty.augments.empty());
}

TEST_CASE("Augment planner: finder reuses socket, worn-slot, appearance, prestige and class rules") {
    game::Inventory inv;
    auto helm = gear("Helm");
    helm.aug_sockets[1] = {7, 0, 0};
    helm.aug_sockets[2] = {21, 1, 0};
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    auto aug = stone(1, 15);
    aug.equip_slots = 1u << net::kSlotChest;
    REQUIRE(inv.put(net::ItemSlot::possessions(23), aug));
    aug.equip_slots = 1u << net::kSlotHead;
    aug.aug_type = 1u << 20;
    REQUIRE(inv.put(net::ItemSlot::possessions(24), aug));
    auto prestige = stone(2, 20);
    prestige.prestige = 1;
    REQUIRE(inv.put(net::ItemSlot::possessions(25), prestige));
    auto restricted = stone(3, 18);
    restricted.classes = 2;
    REQUIRE(inv.put(net::ItemSlot::possessions(26), restricted));
    REQUIRE(inv.put(net::ItemSlot::possessions(27), stone(4, 10)));
    game::AugmentContext context;
    context.appearance_feature = false;
    context.can_use = [](const net::Item& item) { return (item.classes & 1) != 0; };
    context.can_use_prestige = [](const net::Item& item) { return item.prestige == 0; };
    const game::AugmentPlanner view(inv, nullptr, context);
    REQUIRE(view.sockets.size() == 2);
    const auto matches = view.matches(0);
    REQUIRE(matches.size() == 1);
    CHECK(view.augments[matches[0].augment].id == 4);
    CHECK(view.matches(1).empty());
    CHECK(view.optimize({}).after[0] == 10);
    context.appearance_feature = true;
    const game::AugmentPlanner appearance(inv, nullptr, context);
    CHECK(appearance.matches(1).size() == 1);
    REQUIRE(appearance.optimize({}).proposed.size() == 2);
    CHECK(appearance.optimize({}).proposed[1] == -1);
}

TEST_CASE("Augment planner: moving from worn gear counts both removals and recomputes scaled stats") {
    game::Inventory inv;
    auto helm = gear("Helm"), coat = gear("Coat");
    helm.purity = 50;
    helm.aug_sockets[0].unknown = 1;
    auto red = stone(1, 40, 200, 100), blue = stone(2, 5, 25, 10);
    red.aug_distiller = blue.aug_distiller = 500;
    helm.contents.push_back({0, red});
    coat.contents.push_back({0, blue});
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotChest), coat));
    const game::AugmentPlanner view(inv, nullptr, {});
    const auto matches = view.matches(1);
    REQUIRE(matches.size() == 1);
    CHECK(matches[0].distillers == 2);
    CHECK(matches[0].change == game::AugmentStats{15, 75, 40});
    auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK(plan.before == game::AugmentStats{25, 125, 60});
    CHECK(plan.after == game::AugmentStats{42, 212, 105});
    CHECK(plan.distillers == 2);
    CHECK(plan.remove == std::vector<int>{0, 1});
    game::AugmentOptions options;
    options.removals = 1;
    CHECK(view.optimize(options).after == plan.before);
    options.pins[1] = 0;
    CHECK_FALSE(view.optimize(options).valid);
    options.removals = 0;
    options.pins[0] = 0;
    CHECK_FALSE(view.optimize(options).valid);
    CHECK(inv.at(net::ItemSlot::possessions(net::kSlotHead))->content(0)->id == 1);
}

TEST_CASE("Augment planner: ammo can donate an augment but contributes no worn stats") {
    game::Inventory inv;
    auto ammo = gear("Ammo");
    ammo.contents.push_back({0, stone(1, 40, 75, 90)});
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotPowerSource), gear("Power source")));
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotAmmo), ammo));
    const game::AugmentPlanner view(inv, nullptr, {});
    REQUIRE(view.sockets.size() == 2);
    REQUIRE(view.worn_count == 1);
    CHECK(view.sockets[0].worn);
    CHECK_FALSE(view.sockets[1].worn);
    const auto matches = view.matches(0);
    REQUIRE(matches.size() == 1);
    CHECK(matches[0].change == game::AugmentStats{40, 75, 90});
    const auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK(plan.before == game::AugmentStats{});
    CHECK(plan.after == game::AugmentStats{40, 75, 90});
    CHECK(plan.proposed == std::vector<int>{0});
    CHECK(plan.remove == std::vector<int>{0});
}

TEST_CASE("Augment planner: a restricted runner-up can beat a greedy first choice across the set") {
    game::Inventory inv;
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), gear("Helm")));
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotChest), gear("Coat")));
    auto head_only = stone(2, 42, 20, 50);
    head_only.equip_slots = 1u << net::kSlotHead;
    REQUIRE(inv.put(net::ItemSlot::possessions(23), stone(1, 45, 100, 150)));
    REQUIRE(inv.put(net::ItemSlot::possessions(24), head_only));
    REQUIRE(inv.put(net::ItemSlot::possessions(25), stone(3, 32, 275, 5)));
    REQUIRE(inv.put(net::ItemSlot::possessions(26), stone(4, 10, 30, 300)));
    const game::AugmentPlanner view(inv, nullptr, {});
    auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK_FALSE(plan.approximate);
    CHECK(plan.proposed == std::vector<int>{1, 0});
    CHECK(plan.after[0] == 87);
    game::AugmentOptions opt;
    opt.goal = 1;
    CHECK(view.optimize(opt).after[1] == 375);
    opt.goal = 2;
    CHECK(view.optimize(opt).after[2] == 450);
    opt.goal = 0;
    opt.pins[0] = 0;
    CHECK(view.optimize(opt).after[0] == 77);
    opt.pins[1] = -1;
    CHECK(view.optimize(opt).after[0] == 45);
    opt.pins[1] = 1;
    CHECK_FALSE(view.optimize(opt).valid);
    opt.pins[1] = 4;
    CHECK_FALSE(view.optimize(opt).valid);
}

TEST_CASE("Augment planner: simultaneous placements must obey duplicate and combined restrictions") {
    game::Inventory inv;
    auto helm = gear("Helm");
    helm.aug_sockets[1] = {7, 1, 0};
    auto first = stone(1, 50);
    first.races = 1;
    auto other = stone(2, 45);
    other.races = 2;
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    REQUIRE(inv.put(net::ItemSlot::possessions(23), first));
    REQUIRE(inv.put(net::ItemSlot::possessions(24), first));
    REQUIRE(inv.put(net::ItemSlot::possessions(25), other));
    REQUIRE(inv.put(net::ItemSlot::possessions(26), stone(3, 10)));
    const game::AugmentPlanner view(inv, nullptr, {});
    auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK(plan.after[0] == 60);
    game::AugmentOptions opt;
    opt.pins = {{0, 0}, {1, 1}};
    CHECK_FALSE(view.optimize(opt).valid);
    opt.pins[1] = 2;
    CHECK_FALSE(view.optimize(opt).valid);
}

TEST_CASE("Augment planner: no empty sockets, removals forbidden or no equipment") {
    CHECK(game::AugmentPlanner{}.optimize({}).proposed.empty());
    game::Inventory inv;
    auto helm = gear("Helm");
    helm.contents.push_back({0, stone(1, 10)});
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    REQUIRE(inv.put(net::ItemSlot::possessions(23), stone(2, 20)));
    const game::AugmentPlanner view(inv, nullptr, {});
    game::AugmentOptions opt;
    opt.removals = 2;
    CHECK(view.optimize(opt).after[0] == 10);
    opt.removals = 1;
    CHECK(view.optimize(opt).after[0] == 20);
}

TEST_CASE("Augment planner: scaled neighbors and moves between sockets on one host use whole-item differences") {
    game::Inventory inv;
    auto helm = gear("Helm");
    helm.purity = 50;
    helm.aug_sockets[0].unknown = 1;
    helm.aug_sockets[1] = {7, 1, 0};
    auto anchor = stone(1, 40);
    anchor.aug_distiller = 500;
    helm.contents.push_back({0, anchor});
    auto extra = stone(2, 10);
    extra.purity = 50;
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    REQUIRE(inv.put(net::ItemSlot::possessions(23), extra));
    const game::AugmentPlanner view(inv, nullptr, {});
    const auto found = view.matches(1);
    REQUIRE(found.size() == 2);
    CHECK(found[0].change[0] == 20); // same augment without the 50% socket
    CHECK(found[0].distillers == 1);
    CHECK(found[1].change[0] == 30); // +10 directly, +20 on the other socket
    auto plan = view.optimize({});
    CHECK(plan.valid);
    CHECK(plan.approximate);
    CHECK(plan.after[0] == 50);
    CHECK(plan.before[0] == 20);
    game::AugmentOptions opt;
    opt.removals = 1;
    const auto keep = view.optimize(opt);
    CHECK(keep.after[0] == 50);
    CHECK(keep.distillers == 0);
    CHECK_FALSE(keep.approximate);
}

TEST_CASE("Augment planner: many duplicate copies cannot displace a feasible set with an illegal proposal") {
    game::Inventory inv;
    auto helm = gear("Helm");
    for (auto& socket : helm.aug_sockets) socket = {7, 1, 0};
    REQUIRE(inv.put(net::ItemSlot::possessions(net::kSlotHead), helm));
    for (std::int16_t i = 0; i < 30; ++i) {
        const net::ItemSlot at{net::kInvBank, i, -1, -1, 0, 0};
        REQUIRE(inv.put(at, i < 25 ? stone(1, 100) : stone(static_cast<unsigned>(i), 10)));
    }
    const game::AugmentPlanner view(inv, nullptr, {});
    const auto plan = view.optimize({});
    REQUIRE(plan.valid);
    CHECK(plan.after[0] == 150);
    CHECK(plan.remove.empty());
}
