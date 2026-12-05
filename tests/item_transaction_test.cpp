#include <doctest/doctest.h>

#include <algorithm>
#include <initializer_list>

#include "mock_server/harness.h"
#include "net/item_transaction_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

AppPacket words(std::uint16_t opcode, std::initializer_list<std::uint32_t> values) {
    ByteWriter writer;
    for (auto value : values) writer.le(value);
    return {opcode, writer.take()};
}

const AppPacket* last_request(const Rig& rig, std::uint16_t opcode) {
    const auto& log = rig.server.zone_log;
    const auto found = std::find_if(log.rbegin(), log.rend(), [opcode](const auto& p) { return p.opcode == opcode; });
    return found == log.rend() ? nullptr : &*found;
}

} // namespace

TEST_CASE("commerce transactions use server balances for crystal conversion") {
    auto config = MockConfig::standard();
    config.characters.front().crystals = {3000, 3500, 20, 27};
    Rig rig(std::move(config));
    CHECK_FALSE(rig.conn.create_crystals(CrystalKind::Radiant, 1));
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    REQUIRE(conn.crystals());
    CHECK(conn.crystals()->radiant == 3000);
    CHECK(conn.crystals()->radiant_career == 3500);
    CHECK(conn.crystals()->ebon == 20);
    CHECK(conn.crystals()->ebon_career == 27);
    CHECK(conn.crystal_create_limit(CrystalKind::Radiant) == 1000);
    CHECK_FALSE(conn.create_crystals(CrystalKind::Ebon, 21));
    REQUIRE(conn.create_crystals(CrystalKind::Ebon, 18));
    CHECK(conn.crystals()->ebon == 20);
    CHECK_FALSE(conn.reclaim_crystals());
    REQUIRE(rig.until([&] { return last_request(rig, to_wire(Op::CrystalCreate)); }));
    const auto* create = last_request(rig, to_wire(Op::CrystalCreate));
    CHECK(create->data == words(to_wire(Op::CrystalCreate), {5, 18}).data);
    conn.receive_zone_packet_for_test(words(to_wire(Op::CrystalCountUpdate), {3000, 3500, 2, 27}));
    CHECK(conn.crystal_create_limit(CrystalKind::Ebon) == 2);
    REQUIRE(conn.reclaim_crystals());
    REQUIRE(rig.until([&] { return last_request(rig, to_wire(Op::CrystalReclaim)); }));
    CHECK(last_request(rig, to_wire(Op::CrystalReclaim))->data.empty());
    CHECK(conn.crystals()->ebon == 2);
}

TEST_CASE("commerce transactions apply banker change to purse and bank independently") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto opcode = to_wire(Op::BankerChange);
    auto reply = words(opcode, {6, 2, 3, 4, 8, 6, 4, 2});
    const auto purse_before = conn.coins().platinum;
    conn.receive_zone_packet_for_test(reply);
    CHECK(conn.coins().platinum == purse_before);
    CHECK_FALSE(conn.exchange_bank_coins());
    auto banker = *conn.world().player();
    banker.id = 7420;
    banker.class_id = 40;
    banker.is_npc = true;
    conn.world_for_test().spawns[banker.id] = banker;
    conn.open_bank(banker.id);
    REQUIRE(conn.exchange_bank_coins());
    CHECK_FALSE(conn.exchange_bank_coins());
    REQUIRE(rig.until([&] { return last_request(rig, opcode); }));
    CHECK(last_request(rig, opcode)->data == words(opcode, {0}).data);
    auto malformed = reply;
    malformed.data.pop_back();
    conn.receive_zone_packet_for_test(malformed);
    CHECK(conn.coins().platinum == purse_before);
    CHECK_FALSE(conn.can_exchange_bank_coins());
    conn.receive_zone_packet_for_test(reply);
    CHECK(conn.coins().platinum == 6);
    CHECK(conn.coins().copper == 4);
    CHECK(conn.bank_coins().platinum == 8);
    CHECK(conn.bank_coins().copper == 2);
    CHECK(conn.can_exchange_bank_coins());
}

TEST_CASE("commerce item packets address an instance, preserve the definition and reset only item recasts") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto source = make_item(800, "Test power source", kSlotPowerSource);
    source.power = 40;
    source.instance_id = 91;
    source.parcel_item_id = 12;
    auto copy = source;
    copy.slot = ItemSlot::possessions(23);
    copy.parcel_item_id = 13;
    auto bag = make_item(801, "Test bag", 24);
    bag.item_class = 1;
    conn.receive_zone_packet_for_test(encode_char_inventory({source, copy, bag}));
    conn.receive_zone_packet_for_test(words(kOpItemPower, {91, 12, 900}));
    const auto* active = conn.inventory().at(source.slot);
    REQUIRE(active);
    CHECK(active->power == 40);
    CHECK(active->current_power == 40);
    CHECK_FALSE(conn.inventory().at(copy.slot)->current_power);
    conn.receive_zone_packet_for_test(words(kOpItemPower, {91, 12, 23}));
    CHECK(active->current_power == 23);
    conn.receive_zone_packet_for_test(words(kOpPowerSourceDrain, {4}));
    CHECK(conn.power_source_drain(*active) == 4);
    CHECK_FALSE(conn.power_source_drain(copy));
    conn.receive_zone_packet_for_test(words(kOpItemScriptIndex, {0, 0, 0, 0, 91, 12, 3}));
    CHECK(active->instance_script_index == 3);
    CHECK(conn.inventory().at(copy.slot)->instance_script_index == 0);
    conn.notify_container_opened(bag.slot);
    REQUIRE(rig.until([&] { return last_request(rig, kOpContainerOpened); }));
    CHECK(last_request(rig, kOpContainerOpened)->data == encode_container_opened(bag.slot).data);
    conn.set_item_recast_timer(nullptr, 120, 5, true);
    REQUIRE(conn.item_recast_type_timer(5) > 0);
    conn.receive_zone_packet_for_test(words(kOpResetItemRecastTimers, {0}));
    CHECK(conn.item_recast_type_timer(5) > 0);
    conn.receive_zone_packet_for_test(AppPacket(kOpResetItemRecastTimers));
    CHECK(conn.item_recast_type_timer(5) == 0);
    CHECK(active->current_power == 23);
    conn.receive_zone_packet_for_test(encode_item_packet(false, {kItemPacketTrade, source}));
    active = conn.inventory().at(source.slot);
    REQUIRE(active);
    CHECK(active->current_power == 23);
    CHECK(active->instance_script_index == 3);
    CHECK(conn.power_source_drain(*active) == 4);
    copy.slot = source.slot;
    conn.receive_zone_packet_for_test(encode_item_packet(false, {kItemPacketTrade, copy}));
    CHECK_FALSE(conn.power_source_drain(*conn.inventory().at(source.slot)));
}
