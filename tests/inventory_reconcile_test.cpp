#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

#include "mock_server/harness.h"
#include "net/inventory_reconcile_packets.h"
#include "net/trade_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

AppPacket quantities(std::uint16_t opcode, std::array<std::int32_t, 4> values) {
    ByteWriter w;
    for (const auto value : values) w.le(value);
    return {opcode, w.take()};
}

AppPacket slot_adjustment(ItemSlot location, std::int32_t amount) {
    ByteWriter w;
    w.le(location.slot);
    w.le(location.sub);
    w.le(location.aug);
    w.zeros(2);
    w.le(amount);
    return {kOpInventoryQuantity, w.take()};
}

AppPacket identified_removal(std::int32_t item_type, std::int32_t definition) {
    ByteWriter w;
    w.le(item_type);
    w.le(definition);
    return {kOpInventoryRemoval, w.take()};
}

AppPacket named_removal(std::string_view name, ItemSlot at) {
    ByteWriter w;
    w.fixed_string(name, 64);
    write_slot(w, at);
    return {kOpNamedItemRemoval, w.take()};
}

AppPacket balance_request(std::uint16_t opcode, std::string_view name, std::uint32_t type, std::uint32_t amount) {
    ByteWriter w;
    w.fixed_string(name, 64);
    w.le(type);
    w.le(amount);
    return {opcode, w.take()};
}

AppPacket coin_pile(std::uint32_t id) {
    ByteWriter w;
    w.zeros(8);
    w.le<std::uint32_t>(3);
    w.le<std::uint32_t>(4);
    w.le<std::uint32_t>(5);
    w.le<std::uint32_t>(6);
    w.le(id);
    w.zeros(52);
    w.fixed_string("Coin", 32);
    return {kOpObservedCoinPile, w.take()};
}

AppPacket pickup(std::uint32_t pile, std::uint32_t recipient) {
    ByteWriter w;
    w.le(pile);
    w.le(recipient);
    return {kOpCoinPilePickup, w.take()};
}

std::vector<AppPacket> received(const Rig& rig, std::uint16_t opcode) {
    std::vector<AppPacket> packets;
    for (const auto& p : rig.server.zone_log)
        if (p.opcode == opcode) packets.push_back(p);
    return packets;
}

void put_away_cursor_coins(GameConnection& conn) {
    while (const auto held = conn.held_coin())
        REQUIRE(conn.move_coin(kCoinCursor, kCoinInventory, held->first, held->first, held->second));
}

} // namespace

TEST_CASE("inventory reconciliation: ordered changes use owned slots and preserve other inventory") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto first = ItemSlot::possessions(23);
    const auto second = ItemSlot::possessions(24);
    const auto third = ItemSlot::possessions(25);
    const auto count_at = [&](ItemSlot at) {
        const auto* item = conn.inventory().at(at);
        return item ? item->stack_count : 0u;
    };
    auto stack = make_item(1001, "Test stack", first.slot, 5);
    stack.item_type = 14;
    stack.instance_id = 101;
    auto other = make_item(1002, "Other stack", second.slot, 8);
    other.item_type = 14;
    other.instance_id = 102;
    conn.receive_zone_packet_for_test(encode_char_inventory({stack, other}));
    conn.receive_zone_packet_for_test(identified_removal(14, -1));
    CHECK(count_at(first) == 4);
    CHECK(count_at(second) == 8);
    conn.receive_zone_packet_for_test(identified_removal(0, 1002));
    conn.receive_zone_packet_for_test(slot_adjustment(first, 1));
    CHECK(count_at(first) == 3);
    CHECK(count_at(second) == 7);
    conn.receive_zone_packet_for_test(slot_adjustment(first, -1));
    CHECK(count_at(first) == 4);

    const auto fourth = ItemSlot::possessions(26);
    auto batch = encode_char_inventory({make_item(1003, "New stack", third.slot, 2),
                                        make_item(1004, "Non-stackable item", fourth.slot)});
    batch.opcode = kOpInventoryBatch;
    conn.receive_zone_packet_for_test(batch);
    CHECK(count_at(first) == 4);
    CHECK(count_at(third) == 2);
    batch.data.pop_back();
    conn.receive_zone_packet_for_test(batch);
    CHECK(count_at(third) == 2);
    conn.receive_zone_packet_for_test(named_removal("SomeoneElse", second));
    CHECK(count_at(second) == 7);
    conn.receive_zone_packet_for_test(named_removal(conn.character_name(), second));
    CHECK_FALSE(conn.inventory().at(second));
    CHECK(count_at(third) == 2);
    conn.receive_zone_packet_for_test(slot_adjustment(fourth, 1));
    CHECK_FALSE(conn.inventory().at(fourth));
}

TEST_CASE("inventory reconciliation: the named reset clears only carried slots, then acknowledges") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto held = ItemSlot::possessions(kSlotCursor);
    const auto carried = ItemSlot::possessions(kSlotGeneral1);
    const ItemSlot banked{kInvBank, 0};
    auto bank_item = make_item(1002, "Bank test", 0);
    bank_item.slot = banked;
    const std::vector slots{make_item(1000, "Cursor test", held.slot),
                            make_item(1001, "Pack test", carried.slot), bank_item};
    conn.receive_zone_packet_for_test(encode_char_inventory(slots));
    ByteWriter wrong;
    wrong.fixed_string("SomeoneElse", 64);
    conn.receive_zone_packet_for_test({kOpInventoryReset, wrong.take()});
    CHECK(conn.inventory().at(carried));
    ByteWriter name;
    name.fixed_string(conn.character_name(), 64);
    const AppPacket reset{kOpInventoryReset, name.take()};
    conn.receive_zone_packet_for_test(reset);
    CHECK_FALSE(conn.inventory().at(carried));
    CHECK(conn.inventory().at(held));
    CHECK(conn.inventory().at(banked));

    auto batch = encode_char_inventory({slots[1]});
    batch.opcode = kOpInventoryBatch;
    conn.receive_zone_packet_for_test(batch);
    CHECK(conn.inventory().at(carried));
    conn.receive_zone_packet_for_test(reset);
    CHECK_FALSE(conn.inventory().at(carried));
    REQUIRE(rig.until([&] { return received(rig, kOpInventoryResetAck).size() == 2; }));
    for (const auto& ack : received(rig, kOpInventoryResetAck)) CHECK(ack.data.empty());

    conn.receive_zone_packet_for_test(encode_char_inventory(slots));
    conn.receive_zone_packet_for_test(reset);
    CHECK_FALSE(conn.inventory().at(carried));
    CHECK(conn.inventory().at(banked));
}

TEST_CASE("coin reconciliation: deltas never wrap and coin piles credit the local cursor once") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto local = rig.server.config.own_spawn_id;
    const auto starting_cursor = conn.cursor_coins();
    REQUIRE(conn.held_coin());
    conn.receive_zone_packet_for_test(coin_pile(9));
    conn.receive_zone_packet_for_test(pickup(9, local));
    CHECK(conn.cursor_coins() == starting_cursor);
    put_away_cursor_coins(conn);
    conn.receive_zone_packet_for_test(pickup(9, local));
    CHECK_FALSE(conn.held_coin());

    conn.receive_zone_packet_for_test(encode_money_update({10, 20, 30, 40}));
    conn.receive_zone_packet_for_test(quantities(kOpCoinBalanceDelta, {-2, 4, -31, 2}));
    CHECK(conn.coins().platinum == 8);
    CHECK(conn.coins().gold == 24);
    CHECK(conn.coins().silver == 0);
    CHECK(conn.coins().copper == 42);
    conn.receive_zone_packet_for_test(quantities(kOpCoinGain, {1, 0, 0, 3}));
    CHECK(conn.coins().platinum == 9);
    CHECK(conn.coins().copper == 45);
    const auto sounds = conn.take_sound_cues();
    CHECK(std::ranges::any_of(sounds, [](const SoundCue& cue) { return cue.kind == SoundCue::Kind::Wave && cue.spell == 0x8a; }));

    conn.receive_zone_packet_for_test(coin_pile(10));
    conn.receive_zone_packet_for_test(pickup(10, local + 1));
    conn.receive_zone_packet_for_test(pickup(10, local));
    CHECK_FALSE(conn.held_coin());
    conn.receive_zone_packet_for_test(coin_pile(11));
    conn.receive_zone_packet_for_test(pickup(11, local));
    REQUIRE(conn.held_coin());
    CHECK(conn.held_coin()->first == kCoinPlatinum);
    CHECK(conn.held_coin()->second == 3);
    CHECK(conn.coins().platinum == 9);
    REQUIRE(conn.move_coin(kCoinCursor, kCoinInventory, kCoinPlatinum, kCoinPlatinum, 3));
    conn.receive_zone_packet_for_test(pickup(11, local));
    CHECK_FALSE(conn.held_coin());
    CHECK(conn.coins().platinum == 12);
}

TEST_CASE("coin reconciliation: debit replies report the actual amount from each named balance") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_away_cursor_coins(conn);
    REQUIRE(conn.activate_bank(rig.server.config.own_spawn_id));
    const auto starting_bank = conn.bank_coins().platinum;
    const auto starting_shared_bank = conn.bank_coins().shared_platinum;
    conn.receive_zone_packet_for_test(encode_money_update({30, 20, 10, 40}));
    REQUIRE(conn.move_coin(kCoinInventory, kCoinCursor, kCoinPlatinum, kCoinPlatinum, 9));
    REQUIRE(conn.move_coin(kCoinCursor, kCoinBank, kCoinPlatinum, kCoinPlatinum, 9));
    REQUIRE(conn.move_coin(kCoinInventory, kCoinCursor, kCoinPlatinum, kCoinPlatinum, 6));
    REQUIRE(conn.move_coin(kCoinCursor, kCoinSharedBank, kCoinPlatinum, kCoinPlatinum, 6));
    conn.receive_zone_packet_for_test(quantities(to_wire(Op::CrystalCountUpdate), {5, 500, 4, 400}));
    const auto& own = conn.character_name();
    conn.receive_zone_packet_for_test(balance_request(kOpPurseDebit, "SomeoneElse", 1, 2));
    conn.receive_zone_packet_for_test(balance_request(kOpPurseDebit, own, 0, 2));
    CHECK(conn.coins().platinum == 15);
    conn.receive_zone_packet_for_test(balance_request(kOpPurseDebit, own, 1, 3));
    conn.receive_zone_packet_for_test(balance_request(kOpPurseDebit, own, 1, 3));
    conn.receive_zone_packet_for_test(balance_request(kOpBankDebit, own, 1, starting_bank + 12));
    conn.receive_zone_packet_for_test(balance_request(kOpSharedBankDebit, own, 0, 4));
    conn.receive_zone_packet_for_test(balance_request(kOpCrystalDebit, own, 1, 12));
    CHECK(conn.coins().platinum == 9);
    CHECK(conn.bank_coins().platinum == 0);
    CHECK(conn.bank_coins().shared_platinum == starting_shared_bank + 2);
    REQUIRE(conn.crystals());
    CHECK(conn.crystals()->radiant == 5);
    CHECK(conn.crystals()->ebon == 0);
    CHECK(conn.crystals()->ebon_career == 400);

    REQUIRE(rig.until([&] { return received(rig, 0x1888).size() == 1; }));
    REQUIRE(received(rig, 0x3cba).size() == 2);
    const auto check_reply = [&](std::uint16_t response, std::uint32_t type, std::uint32_t actual) {
        const auto replies = received(rig, response);
        REQUIRE_FALSE(replies.empty());
        for (const auto& reply : replies) {
            REQUIRE(reply.data.size() == 72);
            ByteReader r(reply.data);
            CHECK(r.fixed_string(64) == own);
            CHECK(r.le<std::uint32_t>() == type);
            CHECK(r.le<std::uint32_t>() == actual);
        }
    };
    check_reply(0x3cba, 1, 3);
    check_reply(0x5067, 1, starting_bank + 9);
    check_reply(0x4e25, 0, 4);
    check_reply(0x1888, 1, 4);
}
