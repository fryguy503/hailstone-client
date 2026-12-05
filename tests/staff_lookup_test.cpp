#include <doctest/doctest.h>

#include <algorithm>
#include <limits>

#include "core/byte_io.h"
#include "game/combat.h"
#include "mock_server/harness.h"
#include "net/staff_action_packets.h"
#include "net/staff_lookup_packets.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

AppPacket lookup_reply(std::string_view target, std::string_view requester, std::uint32_t result,
                       float x = 3.5f) {
    ByteWriter writer;
    writer.fixed_string(target, 64);
    writer.fixed_string(requester, 64);
    writer.le(result);
    writer.le<std::uint32_t>(2);
    writer.f32(x);
    writer.f32(-45.0f);
    writer.f32(120.0f);
    writer.le<std::uint32_t>(0);
    return {0x4a8f, writer.take()};
}

AppPacket corpse_result(std::string_view character, std::uint32_t zone) {
    ByteWriter writer;
    writer.zeros(64);
    writer.fixed_string(character, 64);
    writer.le(zone);
    return {0x357c, writer.take()};
}

} // namespace

TEST_CASE("staff lookup packets pin the wire fields and reject malformed input") {
    auto lookup = encode_staff_player_lookup("Findme", "Gennro");
    REQUIRE(lookup);
    CHECK(lookup->opcode == 0x4a8f);
    REQUIRE(lookup->data.size() == 152);
    ByteReader lookup_bytes(lookup->data);
    CHECK(lookup_bytes.fixed_string(64) == "Findme");
    CHECK(lookup_bytes.fixed_string(64) == "Gennro");
    CHECK(std::ranges::all_of(lookup_bytes.bytes(24), [](auto b) { return b == std::byte{0}; }));
    CHECK_FALSE(encode_staff_player_lookup(std::string(64, 'a'), "Gennro"));

    auto valid = lookup_reply("Findme", "Gennro", 1);
    auto result = decode_staff_lookup_reply(valid);
    REQUIRE(result);
    CHECK(result->found);
    CHECK(result->zone == 2);
    CHECK(result->x == 3.5f);
    CHECK(result->y == -45.0f);
    CHECK(result->z == 120.0f);
    CHECK_FALSE(decode_staff_lookup_reply(lookup_reply("Findme", "Gennro", 7)));
    CHECK_FALSE(decode_staff_lookup_reply(lookup_reply("Findme", "Gennro", 1,
                                                       std::numeric_limits<float>::infinity())));
    valid.data.pop_back();
    CHECK_FALSE(decode_staff_lookup_reply(valid));

    const auto servers = encode_staff_servers(493);
    CHECK(servers.opcode == 0x08c1);
    REQUIRE(servers.data.size() == 4);
    CHECK(ByteReader(servers.data).le<std::uint32_t>() == 493);

    auto corpse = encode_staff_corpse_search("Findme");
    REQUIRE(corpse);
    CHECK(corpse->opcode == 0x357c);
    REQUIRE(corpse->data.size() == 132);
    ByteReader corpse_bytes(corpse->data);
    CHECK(corpse_bytes.fixed_string(64).empty());
    CHECK(corpse_bytes.fixed_string(64) == "Findme");
    CHECK(corpse_bytes.le<std::uint32_t>() == 0);
    CHECK_FALSE(decode_staff_corpse_result(*corpse));
    auto corpse_reply = decode_staff_corpse_result(corpse_result("Findme", 66));
    REQUIRE(corpse_reply);
    CHECK(corpse_reply->character == "Findme");
    CHECK(corpse_reply->zone == 66);

    auto zone_emote = encode_staff_zone_emote("Meeting at the gates.");
    REQUIRE(zone_emote);
    CHECK(zone_emote->opcode == 0x1cfd);
    REQUIRE(zone_emote->data.size() == 512);
    CHECK(ByteReader(zone_emote->data).fixed_string(512) == "Meeting at the gates.");
    CHECK_FALSE(encode_staff_zone_emote(std::string(512, 'b')));
    CHECK_FALSE(encode_staff_zone_emote("line\nbreak"));
    auto world_emote = encode_staff_world_emote("Meeting at the gates.");
    REQUIRE(world_emote);
    CHECK(world_emote->opcode == 0x458e);
    CHECK(world_emote->data == zone_emote->data);
    CHECK_FALSE(staff_world_emote_command("Progress is 25%."));

    for (auto receive : {true, false}) {
        const auto toggle = encode_staff_tell_toggle(receive);
        CHECK(toggle.opcode == 0x2097);
        REQUIRE(toggle.data.size() == 68);
        ByteReader toggle_bytes(toggle.data);
        toggle_bytes.skip(64);
        CHECK(toggle_bytes.le<std::uint32_t>() == (receive ? 1 : 0));
    }
}

TEST_CASE("mock server: staff lookup is restricted and replies match the pending request") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    const auto gm_flag = [&](bool enabled) {
        conn.receive_zone_packet_for_test(encode(SpawnAppearance{static_cast<std::uint16_t>(server.config.own_spawn_id),
                                                                  20, enabled ? 1u : 0u}));
    };
    auto count = [&](Op op) { return test::MockEqServer::count(server.zone_log, op); };
    rig.chat();
    conn.send_command("/gmfind Findme");
    conn.send_command("/servers");
    conn.send_command("/searchcorpse Findme");
    conn.send_command("/emotezone Meeting at the gates.");
    conn.send_command("/emoteworld Meeting at the gates.");
    conn.send_command("/emoteworldpacket Meeting at the gates.");
    conn.send_command("/toggletell off");
    conn.send_command("/say staff test marker");
    REQUIRE(rig.until([&] { return count(Op::ChannelMessage) != 0; }));
    for (auto op : {Op::GMFind, Op::GMServers, Op::GMSearchCorpse, Op::GMEmoteZone, Op::GMEmoteWorld, Op::GMToggle})
        CHECK(count(op) == 0);
    CHECK(count(Op::ChannelMessage) == 1);

    gm_flag(true);
    REQUIRE(conn.player_is_gm());
    rig.chat();
    conn.send_command("/gmfind Findme");
    conn.send_command("/gmfind Another");
    conn.send_command("/servers");
    conn.send_command("/searchcorpse Findme");
    conn.send_command("/emotezone Meeting at the gates.");
    conn.send_command("/emoteworld Meeting at the gates.");
    conn.send_command("/toggletell off");
    REQUIRE(rig.until([&] { return count(Op::GMToggle) == 1; }));
    for (auto op : {Op::GMFind, Op::GMServers, Op::GMSearchCorpse, Op::GMEmoteZone}) CHECK(count(op) == 1);
    CHECK(count(Op::GMEmoteWorld) == 0);
    const auto world = std::ranges::find_if(server.zone_log, [](const AppPacket& packet) {
        if (packet.opcode != to_wire(Op::ChannelMessage)) return false;
        auto msg = decode_channel_message(packet);
        return msg && msg->message == "#emote world 0 Meeting at the gates.";
    });
    REQUIRE(world != server.zone_log.end());
    auto request = decode_channel_message(*world);
    REQUIRE(request);
    CHECK(request->channel == 8);
    conn.send_command("/emoteworldpacket Meeting at the gates.");
    REQUIRE(rig.until([&] { return count(Op::GMEmoteWorld) == 1; }));
    CHECK(count(Op::ChannelMessage) == 2);

    rig.chat();
    conn.receive_zone_packet_for_test(lookup_reply("Findme", "Otherstaff", 1));
    conn.receive_zone_packet_for_test(lookup_reply("Another", "Gennro", 1));
    conn.receive_zone_packet_for_test(corpse_result("Another", 12));
    CHECK(rig.chat().empty());
    conn.receive_zone_packet_for_test(corpse_result("Findme", 66));
    CHECK(test::has_line(rig.chat(), "A corpse for Findme was found in zone 66."));
    conn.receive_zone_packet_for_test(lookup_reply("findme", "gennro", 1));
    CHECK(test::has_line(rig.chat(), "Found findme in zone 2 at (3.50, -45.00, 120.00)."));
    conn.receive_zone_packet_for_test(lookup_reply("Findme", "Gennro", 1));
    CHECK(rig.chat().empty());

    conn.send_command("/find Guard_Bob");
    REQUIRE(rig.until([&] { return count(Op::FindPersonRequest) == 1; }));
    CHECK(count(Op::GMFind) == 1);

    conn.set_target(102);
    conn.send_command("/gmfind");
    REQUIRE(rig.until([&] { return count(Op::GMFind) == 2; }));
    auto selected = std::ranges::find_if(server.zone_log.rbegin(), server.zone_log.rend(), [](const AppPacket& p) {
        return p.opcode == to_wire(Op::GMFind);
    });
    REQUIRE(selected != server.zone_log.rend());
    CHECK(ByteReader(selected->data).fixed_string(64) == "Guard_Bob");
    conn.receive_zone_packet_for_test(lookup_reply("Guard_Bob", "Gennro", 0));
    CHECK(test::has_line(rig.chat(), "Guard_Bob could not be found."));

    conn.send_command("/gmfind Findme");
    REQUIRE(rig.until([&] { return count(Op::GMFind) == 3; }));
    gm_flag(false);
    CHECK_FALSE(conn.player_is_gm());
    conn.receive_zone_packet_for_test(lookup_reply("Findme", "Gennro", 1));
    CHECK(rig.chat().empty());
    gm_flag(true);
    conn.receive_zone_packet_for_test(lookup_reply("Findme", "Gennro", 1));
    CHECK(rig.chat().empty());
}

TEST_CASE("mock server: staff NPC name colour keeps player identity and clears on replacement") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    constexpr std::uint16_t id = 201;
    const auto& spawns = rig.conn.world().spawns;
    rig.server.add_spawn(test::make_spawn("Player", id, 0, 1, 20.0f, 40.0f, 9.0f));
    REQUIRE(rig.until([&] { return spawns.contains(id); }));
    auto set_colour = [&](bool npc_colour) {
        rig.server.zone.send_reliable(encode(SpawnAppearance{id, 31, npc_colour ? 1u : 0u}));
        return rig.until([&] { return spawns.at(id).npc_name == npc_colour; });
    };
    CHECK_FALSE(spawns.at(id).npc_name);
    REQUIRE(set_colour(true));
    CHECK_FALSE(spawns.at(id).is_npc);
    const auto colour = game::npc_name_colour(spawns.at(id), 50, 4, true);
    REQUIRE(colour);
    CHECK(*colour == game::con_rgb(game::standard_con(spawns.at(id).level, 50)));
    REQUIRE(set_colour(false));
    CHECK_FALSE(game::npc_name_colour(spawns.at(id), 50, 4, true));
    REQUIRE(set_colour(true));

    rig.server.remove_spawn(id);
    REQUIRE(rig.until([&] { return !spawns.contains(id); }));
    rig.server.add_spawn(test::make_spawn("Replacement", id, 0, 1, 20.0f, 40.0f, 9.0f));
    REQUIRE(rig.until([&] { return spawns.contains(id); }));
    CHECK_FALSE(spawns.at(id).npc_name);
}

TEST_CASE("mock server: only the addressed NPC combat mode changes local attack rules") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    const auto own = static_cast<std::uint16_t>(rig.conn.world().player_id);
    auto lower = test::make_spawn("Lower", 201, 0, 1, 20.0f, 40.0f, 9.0f);
    lower.level = 25;
    auto higher = test::make_spawn("Higher", 202, 0, 1, 20.0f, 40.0f, 9.0f);
    higher.level = 45;
    rig.server.add_spawn(lower);
    rig.server.add_spawn(higher);
    REQUIRE(rig.until([&] { return rig.conn.world().spawns.contains(higher.spawn_id); }));
    CHECK_FALSE(rig.conn.allowed_to_attack(lower.spawn_id, -1));
    CHECK_FALSE(rig.conn.allowed_to_attack(higher.spawn_id, -1));

    rig.server.zone.send_reliable(encode_staff_become_npc({lower.spawn_id, 35}));
    rig.server.zone.send_reliable(encode_staff_become_npc({own, 256}));
    rig.server.hp_update(static_cast<std::int16_t>(own), 4320, 5000);
    REQUIRE(rig.until([&] { return rig.conn.player_status().hp == 4320; }));
    REQUIRE(rig.conn.world().player());
    CHECK_FALSE(rig.conn.world().player()->npc_combat_level_cap);
    CHECK_FALSE(rig.conn.allowed_to_attack(lower.spawn_id, -1));

    rig.server.zone.send_reliable(encode_staff_become_npc({own, 35}));
    REQUIRE(rig.until([&] { return rig.conn.world().player()->npc_combat_level_cap == 35; }));
    CHECK_FALSE(rig.conn.world().player()->is_npc);
    CHECK_FALSE(rig.conn.world().player()->npc_name);
    CHECK(rig.conn.allowed_to_attack(lower.spawn_id, -1));
    CHECK_FALSE(rig.conn.allowed_to_attack(higher.spawn_id, -1));

    rig.server.add_spawn(test::make_spawn("Gennro", own, 0, 1, 20.0f, 40.0f, 9.0f));
    REQUIRE(rig.until([&] { return !rig.conn.world().player()->npc_combat_level_cap; }));
    CHECK_FALSE(rig.conn.allowed_to_attack(lower.spawn_id, -1));
}
