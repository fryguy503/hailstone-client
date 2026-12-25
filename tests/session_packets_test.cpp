// OP_HailstoneSession 0x1442 (net/session_packets.h; Hailstorm's change C1): the decoder, and the connection's use of
// it with capability bit 1 (kCapPolicy): the status it pushes holds without the 60 s lapse and OP_HailstoneSettingsRequest
// is never sent; without the bit (a stock server) the opcode is ignored and the settings are asked for as before.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/handshake_packets.h"
#include "net/server_management_packets.h"
#include "net/session_packets.h"
#include "net/settings_packets.h"
#include "plugin/hooks.h"
#include "scratch_dir.h"
#include "server_files_fixture.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

AppPacket session_bytes(std::uint32_t magic, std::uint16_t format, std::uint32_t flags, std::uint16_t status,
                        std::size_t extra = 0) {
    ByteWriter w;
    w.le(magic);
    w.le(format);
    w.le<std::uint16_t>(0);
    w.le(flags);
    w.le(status);
    w.le<std::uint16_t>(0);
    for (std::size_t i = 0; i < extra; ++i) w.le<std::uint8_t>(0xab);
    return AppPacket(kOpHailstoneSession, w.take());
}

AppPacket management_reply(ServerManagementAction action, std::uint32_t id, std::uint32_t revision, std::string_view text) {
    ByteWriter w;
    w.fixed_string("HSAM", 4);
    w.le<std::uint16_t>(1);
    w.le(static_cast<std::uint16_t>(action));
    w.le(id);
    w.le(static_cast<std::uint16_t>(ServerManagementStatus::Ok));
    w.le(revision);
    w.le(static_cast<std::uint16_t>(text.size()));
    w.fixed_string(text, text.size());
    return AppPacket(kOpServerManagementReply, w.take());
}

int count(const std::vector<AppPacket>& log, std::uint16_t opcode) {
    return static_cast<int>(std::count_if(log.begin(), log.end(), [&](const AppPacket& p) { return p.opcode == opcode; }));
}

// A world that offered the server policy alone (no content feed, so its policy is the hailstone.cfg it lists: the
// fallback of a client whose feed holds nothing of the server's).
test::MockConfig policy_world(std::uint32_t caps = kCapPolicy) {
    auto config = test::MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps};
    return config;
}

// A GM-gated add-on command, and a hailstone.cfg that gates it at status 200.
struct GmCommand {
    plugin::Hooks hooks;
    int runs = 0;
    GmCommand() {
        REQUIRE(hooks.add_command(hooks.new_guest("test addon"), "/exampleaddon", [this](std::string_view) { ++runs; }));
    }
    static void serve(test::FakeServerFiles& files) {
        files.files["hailstone.cfg"] = "[commands]\ngm = /exampleaddon:200\nblocked_message = GM status required.\n";
    }
};

} // namespace

TEST_CASE("session packets: OP_HailstoneSession decodes its 16 bytes and nothing malformed") {
    const auto packet = encode(HailstoneSession{kServerManagementOffered | kServerGroupVitals, 255});
    CHECK(packet.opcode == 0x1442);
    REQUIRE(packet.data.size() == kHailstoneSessionSize);
    // The wire: 'HSSS', format 1, 0, flags with the status bit, the status, 0.
    ByteReader r(packet.data);
    CHECK(r.le<std::uint32_t>() == 0x53535348);
    CHECK(r.le<std::uint16_t>() == 1);
    CHECK(r.le<std::uint16_t>() == 0);
    CHECK(r.le<std::uint32_t>() == (kServerManagementOffered | kServerAccountStatus | kServerGroupVitals));
    CHECK(r.le<std::uint16_t>() == 255);
    CHECK(r.le<std::uint16_t>() == 0);

    const auto v = decode_hailstone_session(packet);
    REQUIRE(v);
    CHECK(v->flags == (kServerManagementOffered | kServerAccountStatus | kServerGroupVitals));
    CHECK(v->account_status == 255);

    // Bytes a later server appends are ignored.
    const auto longer = decode_hailstone_session(session_bytes(kHailstoneSessionMagic, 1, kServerAccountStatus, 80, 12));
    REQUIRE(longer);
    CHECK(longer->account_status == 80);
    // Without the status bit the field is not a status, whatever it holds.
    const auto unranked = decode_hailstone_session(session_bytes(kHailstoneSessionMagic, 1, kServerGroupVitals, 250));
    REQUIRE(unranked);
    CHECK_FALSE(unranked->account_status);
    CHECK(unranked->flags == kServerGroupVitals);
    // Status 0 is a status; 32767 the highest.
    CHECK(decode_hailstone_session(encode(HailstoneSession{0, 0}))->account_status == 0);
    CHECK(decode_hailstone_session(encode(HailstoneSession{0, 32767}))->account_status == 32767);

    auto short_one = packet;
    short_one.data.pop_back();
    CHECK_FALSE(decode_hailstone_session(short_one));
    CHECK_FALSE(decode_hailstone_session(AppPacket(kOpHailstoneSession)));
    CHECK_FALSE(decode_hailstone_session(session_bytes(0x50534d4e, 1, kServerAccountStatus, 1)));
    CHECK_FALSE(decode_hailstone_session(session_bytes(kHailstoneSessionMagic, 0, kServerAccountStatus, 1)));
    CHECK_FALSE(decode_hailstone_session(session_bytes(kHailstoneSessionMagic, 2, kServerAccountStatus, 1)));
    CHECK_FALSE(decode_hailstone_session(session_bytes(kHailstoneSessionMagic, 1, kServerAccountStatus, 32768)));
    auto other = packet;
    other.opcode = kOpHailstoneSettings;
    CHECK_FALSE(decode_hailstone_session(other));
}

TEST_CASE("session packets: the client's hello offers capability bit 1") {
    CHECK((kClientCaps & kCapPolicy) != 0);
    CHECK(kCapPolicy == 2u);
}

TEST_CASE("session packets: with bit 1 the pushed status holds past 60 s and the settings are never asked for") {
    test::ScratchDir cache("session_policy");
    test::ManualClock clock;
    GmCommand gm;
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    options.session.clock = clock.source();
    options.hooks = &gm.hooks;
    test::FakeServerFiles files;
    GmCommand::serve(files);
    test::Rig rig(policy_world(), options);
    test::serve_files(rig, files);

    // World pushes the status right after the handshake.
    REQUIRE(rig.to_character_select());
    REQUIRE(rig.conn.server_policy());
    rig.server.world.send_reliable(encode(HailstoneSession{0, 250}));
    REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 250; }));

    rig.conn.enter_world(test::MockCharacter{}.name);
    REQUIRE(rig.until_state(ConnectionState::InZone));
    REQUIRE(rig.until([&] { return rig.conn.player_status().max_hp != 0; }));
    // The status from world is still held through the zone-in (the zone sends its own too).
    CHECK(rig.conn.command_account_status() == 250);
    // No feed: the hailstone.cfg among the server's files is the policy.
    REQUIRE(rig.conn.server_rules());
    CHECK_FALSE(rig.conn.server_policy_fed());
    CHECK_FALSE(rig.conn.server_rules()->commands.gm.empty());

    rig.server.zone.send_reliable(encode(HailstoneSession{kServerManagementOffered, 250}));
    REQUIRE(rig.until([&] { return rig.conn.server_management_available(); }));
    (void)rig.chat();
    rig.conn.send_command("/exampleaddon");
    CHECK(gm.runs == 1);

    // Two minutes of the session's clock with the GM rules active: nothing lapses and nothing is asked.
    clock.hold();
    for (int i = 0; i < 12; ++i) {
        clock.advance(std::chrono::seconds(10));
        rig.run_for(std::chrono::milliseconds(5));
    }
    CHECK(rig.conn.command_account_status() == 250);
    rig.conn.send_command("/exampleaddon");
    CHECK(gm.runs == 2);
    CHECK(count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 0);
    CHECK(count(rig.server.world_log, kOpHailstoneSettingsRequest) == 0);

    // The next push replaces it: a lowered status gates the command at once, and the window's offer goes.
    rig.server.zone.send_reliable(encode(HailstoneSession{0, 100}));
    REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 100; }));
    CHECK_FALSE(rig.conn.server_management_available());
    rig.conn.send_command("/exampleaddon");
    CHECK(gm.runs == 2);
    CHECK(test::has_line(rig.chat(), "GM status required."));
    // A bad one changes nothing.
    rig.server.zone.send_reliable(session_bytes(kHailstoneSessionMagic, 1, kServerAccountStatus, 40000));
    rig.server.zone.send_reliable(encode(HailstoneSession{0, 101}));
    REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 101; }));
}

TEST_CASE("session packets: a stock server's OP_HailstoneSession is ignored and the status lapses as before") {
    test::ScratchDir cache("session_stock");
    test::ManualClock clock;
    GmCommand gm;
    auto options = test::quick_options();
    options.server_access_dir = cache.path();
    options.session.clock = clock.source();
    options.hooks = &gm.hooks;
    test::FakeServerFiles files;
    GmCommand::serve(files);
    // A stock world (no handshake), and a world whose handshake lacks bit 1 (bit 2 alone, which needs no feed answer):
    // the same.
    for (const bool hello : {false, true}) {
        CAPTURE(hello);
        test::Rig rig(hello ? policy_world(kCapLiveTables) : test::MockConfig::standard(), options);
        test::serve_files(rig, files);
        REQUIRE(rig.to_zone());
        CHECK_FALSE(rig.conn.server_policy());
        // One at the zone-in; without a handshake one more before it, while the login waits for the file list.
        const int asked = hello ? 1 : 2;
        REQUIRE(rig.until([&] { return count(rig.server.zone_log, kOpHailstoneSettingsRequest) == asked; }));
        rig.server.zone.send_reliable(encode(HailstoneSession{kServerManagementOffered, 250}));
        rig.server.world.send_reliable(encode(HailstoneSession{0, 250}));
        rig.run_for(std::chrono::milliseconds(100));
        CHECK_FALSE(rig.conn.command_account_status());
        CHECK_FALSE(rig.conn.server_management_available());

        rig.server.zone.send_reliable(encode(HailstoneSettings{0, 250}));
        REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 250; }));
        clock.hold();
        clock.advance(std::chrono::seconds(31));
        REQUIRE(rig.until([&] { return count(rig.server.zone_log, kOpHailstoneSettingsRequest) == asked + 1; }));
        clock.advance(std::chrono::seconds(30));
        REQUIRE(rig.until([&] { return !rig.conn.command_account_status(); }));
        (void)rig.chat();
        rig.conn.send_command("/exampleaddon");
        CHECK(gm.runs == 0);
        rig.conn.disconnect();
        clock = test::ManualClock{};
        options.session.clock = clock.source();
    }
}

TEST_CASE("session packets: with bit 1 a Server Management window paused for a zone change waits for the zone's push") {
    // The 0x143a/0x143b window as against a server running hailstone.lua, but the offer comes in OP_HailstoneSession
    // and no settings request is sent at the zone-in: the draft must still survive until the new zone's push.
    test::Rig rig(policy_world(), test::quick_options());
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.server_policy());
    rig.server.zone.send_reliable(encode(HailstoneSession{kServerManagementOffered, 200}));
    REQUIRE(rig.until([&] { return rig.conn.server_management_available(); }));
    REQUIRE(rig.conn.open_server_management());
    REQUIRE(rig.until([&] { return count(rig.server.zone_log, kOpServerManagementRequest) == 1; }));
    const std::string cfg = "[commands]\nblock=/nav\n";
    rig.server.zone.send_reliable(management_reply(ServerManagementAction::Open, 1, 42, cfg));
    REQUIRE(rig.until([&] { return rig.conn.server_management_snapshot().has_value(); }));

    rig.server.request_zone_change(1, 0.0f, 0.0f, 5.0f);
    REQUIRE(rig.until([&] { return rig.conn.server_management_paused(); }));
    REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && rig.conn.state() == ConnectionState::InZone; }));
    rig.run_for(std::chrono::milliseconds(100));
    // In the new zone, before its push: still paused, the draft kept.
    CHECK(rig.conn.server_management_paused());
    REQUIRE(rig.conn.server_management_snapshot());
    CHECK(rig.conn.server_management_snapshot()->revision == 42);
    CHECK(count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 0);

    // The zone's push offers the window again: the draft reopens and a fresh snapshot is asked for.
    rig.server.zone.send_reliable(encode(HailstoneSession{kServerManagementOffered, 200}));
    REQUIRE(rig.until([&] { return rig.conn.server_management_available(); }));
    CHECK_FALSE(rig.conn.server_management_paused());
    CHECK(rig.conn.server_management_reloading());
    REQUIRE(rig.until([&] { return count(rig.server.zone_log, kOpServerManagementRequest) == 2; }));
    rig.server.zone.send_reliable(management_reply(ServerManagementAction::Open, 2, 43, cfg));
    REQUIRE(rig.until([&] { return rig.conn.server_management_reloaded(); }));
    CHECK(rig.conn.server_management_snapshot()->revision == 43);
}
