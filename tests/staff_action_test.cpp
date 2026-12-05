#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <limits>

#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/staff_action_packets.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

AppPacket staff_zone_reply(std::string_view who, std::uint32_t zone, std::uint32_t result) {
    ByteWriter w;
    w.fixed_string(who, 64);
    w.le(zone);
    w.f32(40.5f);
    w.f32(-20.25f);
    w.f32(9.0f);
    w.f32(128.0f);
    w.le(result);
    return {0x62ac, w.take()};
}

AppPacket staff_travel_reply(Op op, std::string_view who, std::string_view staff, std::uint32_t zone) {
    ByteWriter w;
    w.fixed_string(who, 64);
    w.fixed_string(staff, 64);
    w.le<std::uint32_t>(0);
    w.le(zone);
    w.f32(20.0f);
    w.f32(40.0f);
    w.f32(9.0f);
    w.le<std::uint32_t>(0);
    return {to_wire(op), w.take()};
}

void set_staff(test::Rig& rig, bool enabled) {
    const auto me = static_cast<std::uint16_t>(rig.conn.world().player_id);
    rig.conn.receive_zone_packet_for_test(encode(SpawnAppearance{me, 20, enabled ? 1u : 0u}));
}

} // namespace

TEST_CASE("staff action codecs use bounded identities and exact packet layouts") {
    const auto kick = encode_staff_kick("Player", "Guide");
    REQUIRE(kick.data.size() == 129);
    const auto notice = decode_staff_kick(kick);
    REQUIRE(notice);
    CHECK(notice->target == "Player");
    CHECK(notice->staff == "Guide");

    auto invalid = kick;
    std::fill_n(invalid.data.begin(), 64, std::byte{'A'});
    CHECK_FALSE(decode_staff_kick(invalid));
    invalid.data.resize(128);
    CHECK_FALSE(decode_staff_kick(invalid));

    const auto approval = encode_staff_approval("Guide", true);
    REQUIRE(approval.data.size() == 68);
    ByteReader approval_bytes(approval.data);
    CHECK(approval_bytes.fixed_string(64) == "Guide");
    CHECK(approval_bytes.le<std::uint32_t>() == 1);

    auto reply = staff_zone_reply("Guide", 2, 1);
    REQUIRE(decode_staff_zone_reply(reply));
    auto nan = staff_travel_reply(Op::GMSummon, "Player", "Guide", 2);
    ByteWriter bad;
    bad.f32(std::numeric_limits<float>::quiet_NaN());
    const auto bad_bytes = bad.take();
    std::ranges::copy(bad_bytes, nan.data.begin() + 136);
    CHECK_FALSE(decode_staff_travel(nan));
    reply.data.resize(87);
    CHECK_FALSE(decode_staff_zone_reply(reply));
}

TEST_CASE("mock server: staff action commands require the server GM flag and use the selected entity") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    auto count = [&](Op op) { return test::MockEqServer::count(server.zone_log, op); };
    constexpr std::array privileged{
        "/kick Player", "/hideme on", "/becomenpc 50", "/delcorpse", "/summon Player",
        "/zone qeynos2", "/goto Player", "/zonesafe 1", "/approval on"};
    constexpr std::array opcode{
        Op::GMKick, Op::GMHideMe, Op::GMBecomeNPC, Op::GMDelCorpse, Op::GMSummon,
        Op::GMZoneRequest, Op::GMGoto, Op::GMZoneRequest2, Op::GMApproval};
    for (auto command : privileged) conn.send_command(command);
    conn.send_command("/testbuffme");
    REQUIRE(rig.until([&] { return count(Op::TestBuff) == 1; }));
    for (auto op : opcode) CHECK(count(op) == 0);

    set_staff(rig, true);
    REQUIRE(conn.player_is_gm());
    auto& world = conn.world_for_test();
    world.target_id = world.player_id;
    conn.send_command("/becomenpc 50");
    auto& corpse = world.spawns[3434];
    corpse.id = 3434;
    corpse.name = "Player's_corpse0";
    corpse.is_corpse = true;
    world.target_id = corpse.id;
    conn.send_command("/delcorpse");
    for (auto command : privileged) {
        if (std::string_view(command).starts_with("/becomenpc") || std::string_view(command) == "/delcorpse") continue;
        conn.send_command(command);
    }
    conn.send_command("/approval on");
    REQUIRE(rig.until([&] { return count(Op::GMApproval) == 1; }));
    CHECK(count(Op::GMZoneRequest2) == 0);
    conn.receive_zone_packet_for_test(staff_zone_reply("Gennro", 2, 0));
    conn.send_command("/zonesafe 1");
    REQUIRE(rig.until([&] { return count(Op::GMZoneRequest2) == 1; }));
    for (auto op : opcode) CHECK(count(op) == 1);

    auto packet = [&](Op op) -> const AppPacket& {
        const auto found = std::ranges::find(server.zone_log, to_wire(op), &AppPacket::opcode);
        REQUIRE(found != server.zone_log.end());
        return *found;
    };
    const auto mode = decode_staff_become_npc(packet(Op::GMBecomeNPC));
    REQUIRE(mode);
    CHECK(mode->spawn == world.player_id);
    CHECK(mode->max_level == 50);
    CHECK(ByteReader(packet(Op::GMDelCorpse).data).fixed_string(64) == "Player's_corpse0");
    ByteReader hide(packet(Op::GMHideMe).data);
    hide.skip(4);
    CHECK(hide.le<std::uint32_t>() == 0);
    CHECK(ByteReader(packet(Op::GMZoneRequest2).data).le<std::uint32_t>() == 1);
    const auto zone_query = decode_staff_zone_reply(packet(Op::GMZoneRequest));
    REQUIRE(zone_query);
    CHECK(zone_query->zone == 2);

    conn.send_command("/summon");
    REQUIRE(rig.until([&] { return count(Op::GMSummon) == 2; }));
    const auto summoning = std::ranges::find_if(server.zone_log, [](const AppPacket& p) {
        return p.opcode == to_wire(Op::GMSummon) && ByteReader(p.data).fixed_string(64) == "Player's_corpse0";
    });
    CHECK(summoning != server.zone_log.end());
}

TEST_CASE("mock server: staff travel requires addressed replies and kicks end only their target session") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    std::vector<game::TeleportBArgs> moves;
    conn.set_teleport_handler([&](const game::TeleportBArgs& move) { moves.push_back(move); });
    set_staff(rig, true);

    conn.receive_zone_packet_for_test(staff_zone_reply("Gennro", 4, 1));
    CHECK(moves.empty());
    conn.send_command("/zone 4");
    conn.receive_zone_packet_for_test(staff_zone_reply("Other", 4, 1));
    conn.receive_zone_packet_for_test(staff_zone_reply("Gennro", 5, 1));
    CHECK(moves.empty());
    conn.receive_zone_packet_for_test(staff_zone_reply("gennro", 4, 1));
    REQUIRE(moves.size() == 1);
    CHECK(moves.back().zone == 4);
    CHECK(moves.back().x == -20.25f);
    CHECK(moves.back().y == 40.5f);
    CHECK(moves.back().heading == 128.0f);

    conn.send_command("/zone 5");
    conn.receive_zone_packet_for_test(staff_zone_reply("Gennro", 5, 0));
    CHECK(moves.size() == 1);
    conn.send_command("/goto Player");
    conn.receive_zone_packet_for_test(staff_travel_reply(Op::GMGoto, "Other", "Gennro", 8));
    CHECK(moves.size() == 1);
    conn.receive_zone_packet_for_test(staff_travel_reply(Op::GMGoto, "Player", "Gennro", 8));
    REQUIRE(moves.size() == 2);
    CHECK(moves.back().zone == 8);
    CHECK(moves.back().reason == 5);
    set_staff(rig, false);

    conn.receive_zone_packet_for_test(staff_travel_reply(Op::GMSummon, "Other", "Guide", 1));
    CHECK(moves.size() == 2);
    conn.receive_zone_packet_for_test(staff_travel_reply(Op::GMSummon, "Gennro", "Guide", 1));
    REQUIRE(moves.size() == 3);
    CHECK(moves.back().x == 20.0f);
    CHECK(moves.back().y == 40.0f);
    CHECK(moves.back().reason == 3);

    conn.receive_zone_packet_for_test(encode_staff_kick("Other", "Guide"));
    CHECK(conn.in_zone());
    conn.receive_zone_packet_for_test(encode_staff_kick("gennro", "Guide"));
    CHECK(conn.state() == ConnectionState::Disconnected);
    CHECK_FALSE(conn.error().empty());
}
