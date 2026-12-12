// CContainerWnd::HandleCombine @0x65f7b0's last step against the mock EQEmu (net/game_connection_progress.cpp): a
// combine is sent at once, but a transformation mold (container types 0x37 / 0x38) asks first (ConfirmationDialog
// 0x86); ConfirmationDialog_HandleResponse's 0x86 sends the kept request on a yes and drops the pending one on a no.

#include <doctest/doctest.h>

#include <cstddef>
#include <string>

#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/door_packets.h"
#include "net/social_packets.h"
#include "net/trade_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

Item bag_with_one(std::uint32_t id, std::uint8_t type, std::int16_t slot) {
    Item bag = make_item(id, "Bag " + std::to_string(type), slot);
    bag.item_class = 1;
    bag.bag_type = type;
    bag.bag_slots = 10;
    BagItem in;
    in.index = 0;
    in.item = make_item(id + 1, "Component", slot);
    in.item.slot = ItemSlot::possessions(slot, 0);
    bag.contents.push_back(in);
    return bag;
}

std::size_t combines(const MockEqServer& server) { return MockEqServer::count(server.zone_log, Op::TradeSkillCombine); }

} // namespace

TEST_CASE("mock server: a transformation mold's combine asks first; yes sends, no takes the request back") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    for (int t = 0; t < 4; ++t) // the mock's profile holds coin on the cursor (12024 refuses a combine)
        if (auto n = conn.cursor_coins()[static_cast<std::size_t>(t)]) conn.move_coin(kCoinCursor, kCoinInventory, t, t, n);

    server.item_packet(kItemPacketCharInventory, bag_with_one(17000, 0x37, 24));
    server.item_packet(kItemPacketCharInventory, bag_with_one(17100, 0x38, 25));
    server.item_packet(kItemPacketCharInventory, bag_with_one(17200, 0x0a, 26)); // a toolbox: no question
    REQUIRE(rig.until([&] { return conn.inventory().at(ItemSlot::possessions(26)) != nullptr; }));
    REQUIRE(conn.inventory().at(ItemSlot::possessions(24))->contents.size() == 1);

    // 0x37: the question (6328), nothing sent, the request pending; a no sends nothing and frees it.
    CHECK(conn.combine_container(24));
    REQUIRE(conn.confirmation().has_value());
    CHECK(conn.confirmation()->id == kConfirmMoldCombine);
    CHECK(conn.combine_pending());
    CHECK_FALSE(conn.combine_container(25)); // pending: refused
    conn.answer_confirmation(false);
    CHECK_FALSE(conn.combine_pending());
    rig.run_for(std::chrono::milliseconds(50));
    CHECK(combines(server) == 0);

    // 0x38 (6339): a yes sends the kept OP_TradeSkillCombine for its slot.
    CHECK(conn.combine_container(25));
    REQUIRE(conn.confirmation().has_value());
    CHECK(conn.confirmation()->id == kConfirmMoldCombine);
    conn.answer_confirmation(true);
    CHECK(conn.combine_pending());
    REQUIRE(rig.until([&] { return combines(server) == 1; }));
    for (const auto& p : server.zone_log)
        if (from_wire(p.opcode) == Op::TradeSkillCombine) {
            REQUIRE(p.data.size() == kTradeSkillCombineSize);
            CHECK(std::to_integer<int>(p.data[0]) == 0);  // possessions
            CHECK(std::to_integer<int>(p.data[4]) == 25); // the mold's slot
        }

    // The server's answer ends the request; an ordinary container combines without a question.
    server.zone.send_reliable(AppPacket(to_wire(Op::TradeSkillCombine)));
    REQUIRE(rig.until([&] { return !conn.combine_pending(); }));
    CHECK(conn.combine_container(26));
    CHECK_FALSE(conn.confirmation().has_value());
    REQUIRE(rig.until([&] { return combines(server) == 2; }));
}

TEST_CASE("mock server: mold questions recheck the contents and only queued combines wait for an answer") {
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    for (int t = 0; t < 4; ++t)
        if (auto n = c.cursor_coins()[static_cast<std::size_t>(t)]) c.move_coin(kCoinCursor, kCoinInventory, t, t, n);
    auto& inv = GameConnectionTestAccess::inventory(c);
    const auto bag = ItemSlot::possessions(25);
    const auto part = ItemSlot::possessions(25, 0);
    const auto cursor = ItemSlot::possessions(kSlotCursor);
    REQUIRE(inv.put(bag, bag_with_one(17000, 0x38, 25)));
    REQUIRE(inv.put(ItemSlot::possessions(26), bag_with_one(17100, 10, 26)));
    REQUIRE(c.combine_container(25));
    REQUIRE(c.confirmation());
    CHECK(c.combine_pending());
    c.receive_zone_packet_for_test(AppPacket(to_wire(Op::TradeSkillCombine))); // no request was sent yet
    CHECK(c.combine_pending());
    SUBCASE("a different mold") {
        REQUIRE(inv.put(bag, bag_with_one(18000, 0x38, 25)));
    }
    SUBCASE("a different ingredient") {
        REQUIRE(inv.put(part, make_item(18001, "Other", 25)));
    }
    SUBCASE("identical ingredient moved out and back") {
        REQUIRE(inv.swap(part, cursor));
        REQUIRE(inv.swap(part, cursor));
    }
    SUBCASE("ingredient changed in place") {
        ++inv.at(part)->charges;
    }
    SUBCASE("cursor filled") {
        REQUIRE(inv.put(cursor, make_item(19000, "Held", kSlotCursor)));
    }
    SUBCASE("contents changed during the outgoing hook") {
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
                        to_wire(Op::TradeSkillCombine), [&](AppPacket&) {
                            inv.put(part, make_item(18001, "Other", 25));
                            return plugin::Flow::Continue;
                        });
    }
    SUBCASE("canceled mold") {
        bool first = true;
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
                        to_wire(Op::TradeSkillCombine), [first](AppPacket&) mutable {
                            if (!first) return plugin::Flow::Continue;
                            first = false;
                            return plugin::Flow::Drop;
                        });
    }
    c.answer_confirmation(true);
    CHECK_FALSE(c.combine_pending());
    inv.take(cursor);

    int attempts = 0;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
                    to_wire(Op::TradeSkillCombine), [&](AppPacket&) {
                        return ++attempts == 1 ? plugin::Flow::Drop : plugin::Flow::Continue;
                    });
    CHECK_FALSE(c.combine_container(26));
    CHECK_FALSE(c.combine_pending());
    REQUIRE(c.combine_container(26));
    CHECK(c.combine_pending());
    CHECK(attempts == 2);
    c.send_zone_packet(encode_random_request(1, 2));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RandomReq) == 1; }));
    REQUIRE(combines(rig.server) == 1);
    TradeSkillCombine expected;
    expected.container_slot = ItemSlot::possessions(26);
    for (const auto& packet : rig.server.zone_log)
        if (from_wire(packet.opcode) == Op::TradeSkillCombine) CHECK(packet.data == encode(expected).data);
}
