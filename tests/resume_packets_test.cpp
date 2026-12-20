// Zone resume, change CR1 (net/resume_packets.h; Hailstorm's client-resume.md sections 4 and 5): OP_HailstoneResume
// and OP_HailstoneResumeRequest decode and encode as the server's own code does (its shared fixtures), capability bit 3
// is asked for, and the connection holds an offer only while world granted the bit to a hello that asked for it. A
// stock world (no handshake), a world without the bit, and a hello without it all leave 0x1443 to the stock path.
#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "core/byte_io.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/handshake_packets.h"
#include "net/opcodes.h"
#include "net/resume_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

// Hailstorm's tests/fixtures/hailstone_resume.txt (slice C5-1), which its tests/hailstone_resume_test.h encodes and
// decodes with the server's code. The move target uses a documentation address here. The values:
//   token: key 7, session 0x1122334455667788, character 4242, account 77, zone 202, instance 0, entity 1234,
//          generation 3, issued 1765584000, expires 1765584120, caps 0xf, protocol 1, issuer 9 (signed: opaque here)
//   offer: silence 2000 ms, window 90 s, refresh 30 s; owner 192.0.2.10:7000, backup zonehost-2:7025
//   move: move 5, flags 1 (hot patch), deadline 30 s; owner 192.0.2.5:7050
//   accepted: flags 9 (failover, same host), player 1234, resync 17
//   refused_target: reason 3 (not owner), retry 500 ms, owner zonehost-1:7000; refused: reason 2 (expired)
//   resync_begin: resync 17, scope 0x7f, reason 3, 250 spawns; resync_end: resync 17, 251 sent, id hash of 1, 2, 3
//   hello: flags 2 (silence), attempt 1, move 0, (1.5, -2.25, 3, 128), target 99; fence: move 5; resync request: 2
const std::map<std::string, std::string>& fixtures() {
    static const std::map<std::string, std::string> fx = {
        {"token",
         "48535254010700008877665544332211921000004d000000ca0000000000d2040300000080ac3c69f8ac3c690f000000"
         "0100000009000000000000000000000084386dafcb829a39479fe8ead21d0f6d6fbd628899e173dec6c126e5f6f1a68b"},
        {"offer",
         "485352530100010000000000d0075a001e00020048535254010700008877665544332211921000004d000000ca000000"
         "0000d2040300000080ac3c69f8ac3c690f0000000100000009000000000000000000000084386dafcb829a39479fe8ea"
         "d21d0f6d6fbd628899e173dec6c126e5f6f1a68b010a581b3139322e302e322e3130020a711b7a6f6e65686f73"
         "742d32"},
        {"move",
         "485352530100020005000000010000001e00010048535254010700008877665544332211921000004d000000ca000000"
         "0000d2040300000080ac3c69f8ac3c690f0000000100000009000000000000000000000084386dafcb829a39479fe8ea"
         "d21d0f6d6fbd628899e173dec6c126e5f6f1a68b01098a1b3139322e302e322e35"},
        {"accepted", "485352530100030009000000d20400001100000000000000"},
        {"refused_target", "48535253010004000300f40101000000010a581b7a6f6e65686f73742d31"},
        {"refused", "48535253010004000200000000000000"},
        {"resync_begin", "4853525301000500110000007f00000003000000fa000000"},
        {"resync_end", "485352530100060011000000fb000000b5714679"},
        {"hello",
         "48535251010001000200000001000000000000000000c03f000010c00000404000000043630000004853525401070000"
         "8877665544332211921000004d000000ca0000000000d2040300000080ac3c69f8ac3c690f0000000100000009000000"
         "000000000000000084386dafcb829a39479fe8ead21d0f6d6fbd628899e173dec6c126e5f6f1a68b"},
        {"fence", "485352510100020005000000"},
        {"resync_request", "485352510100030002000000"},
    };
    return fx;
}

std::vector<std::byte> unhex(std::string_view hex) {
    std::vector<std::byte> out;
    const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(static_cast<std::byte>(nibble(hex[i]) * 16 + nibble(hex[i + 1])));
    return out;
}

AppPacket fixture(const std::string& name, std::uint16_t opcode = kOpHailstoneResume) {
    return AppPacket(opcode, unhex(fixtures().at(name)));
}

ResumeToken fixture_token() {
    const auto b = unhex(fixtures().at("token"));
    ResumeToken t{};
    REQUIRE(b.size() == t.size());
    std::copy(b.begin(), b.end(), t.begin());
    return t;
}

ResumePacket offer(std::string owner = "192.0.2.10", std::uint16_t silence_ms = 2000) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Offer);
    v.silence_ms = silence_ms;
    v.window_s = 90;
    v.refresh_s = 30;
    v.token = fixture_token();
    v.targets = {{kResumeRoleOwner, 7000, std::move(owner)}};
    return v;
}

// A world that offers bit 3 (or `caps`). Not the content feed, whose transfer the mock world does not answer.
test::MockConfig resume_world(std::uint32_t caps = kCapLiveTables | kCapResume) {
    auto config = test::MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps};
    return config;
}

} // namespace

TEST_CASE("resume packets: bit 3 is asked for in the hello") {
    CHECK(kCapResume == 8u);
    CHECK((kClientCaps & kCapResume) != 0);
    CHECK(ClientHello{}.caps == kClientCaps);
    CHECK(kOpHailstoneResume == 0x1443);
    CHECK(kOpHailstoneResumeRequest == 0x1445);
}

TEST_CASE("resume packets: the server's fixtures decode, and encode back to the same bytes") {
    const auto token = fixture_token();

    auto v = decode_resume(fixture("offer"));
    REQUIRE(v);
    CHECK(v->known);
    CHECK(v->kind == 1);
    CHECK(v->flags == 0);
    CHECK(v->silence_ms == 2000);
    CHECK(v->window_s == 90);
    CHECK(v->refresh_s == 30);
    CHECK(v->token == token);
    REQUIRE(v->targets.size() == 2);
    CHECK(v->targets[0] == ResumeTarget{kResumeRoleOwner, 7000, "192.0.2.10"});
    CHECK(v->targets[1] == ResumeTarget{kResumeRoleBackup, 7025, "zonehost-2"});
    CHECK(encode(*v).data == fixture("offer").data);
    CHECK(fixture("offer").data.size() <= kResumeOfferMaxSize);

    v = decode_resume(fixture("move"));
    REQUIRE(v);
    CHECK(v->kind == 2);
    CHECK(v->move_id == 5);
    CHECK(v->flags == 1);
    CHECK(v->deadline_s == 30);
    CHECK(v->token == token);
    REQUIRE(v->targets.size() == 1);
    CHECK(v->targets[0] == ResumeTarget{kResumeRoleOwner, 7050, "192.0.2.5"});
    CHECK(encode(*v).data == fixture("move").data);

    v = decode_resume(fixture("accepted"));
    REQUIRE(v);
    CHECK(v->kind == 3);
    CHECK(v->flags == 9);
    CHECK(v->player_id == 1234);
    CHECK(v->resync_id == 17);
    CHECK(fixture("accepted").data.size() == kResumeAcceptedSize);
    CHECK(encode(*v).data == fixture("accepted").data);

    v = decode_resume(fixture("refused_target"));
    REQUIRE(v);
    CHECK(v->kind == 4);
    CHECK(v->reason == 3);
    CHECK(v->retry_ms == 500);
    REQUIRE(v->targets.size() == 1);
    CHECK(v->targets[0] == ResumeTarget{kResumeRoleOwner, 7000, "zonehost-1"});
    CHECK(encode(*v).data == fixture("refused_target").data);
    v = decode_resume(fixture("refused"));
    REQUIRE(v);
    CHECK(v->reason == 2);
    CHECK(v->retry_ms == 0);
    CHECK(v->targets.empty());
    CHECK(encode(*v).data == fixture("refused").data);

    v = decode_resume(fixture("resync_begin"));
    REQUIRE(v);
    CHECK(v->kind == 5);
    CHECK(v->resync_id == 17);
    CHECK(v->scope == 0x7f);
    CHECK(v->resync_reason == 3);
    CHECK(v->spawn_count == 250);
    CHECK(fixture("resync_begin").data.size() == kResumeResyncBeginSize);
    CHECK(encode(*v).data == fixture("resync_begin").data);
    v = decode_resume(fixture("resync_end"));
    REQUIRE(v);
    CHECK(v->kind == 6);
    CHECK(v->spawns_sent == 251);
    CHECK(fixture("resync_end").data.size() == kResumeResyncEndSize);
    CHECK(encode(*v).data == fixture("resync_end").data);

    auto q = decode_resume_request(fixture("hello", kOpHailstoneResumeRequest));
    REQUIRE(q);
    CHECK(q->kind == 1);
    CHECK(q->flags == kResumeHelloSilence);
    CHECK(q->attempt == 1);
    CHECK(q->move_id == 0);
    CHECK(q->x == 1.5f);
    CHECK(q->y == -2.25f);
    CHECK(q->z == 3.0f);
    CHECK(q->heading == 128.0f);
    CHECK(q->target_id == 99);
    CHECK(q->token == token);
    CHECK(fixture("hello").data.size() == kResumeHelloSize);
    CHECK(encode(*q).data == fixture("hello").data);

    q = decode_resume_request(fixture("fence", kOpHailstoneResumeRequest));
    REQUIRE(q);
    CHECK(q->kind == 2);
    CHECK(q->move_id == 5);
    CHECK(encode(*q).data == fixture("fence").data);
    q = decode_resume_request(fixture("resync_request", kOpHailstoneResumeRequest));
    REQUIRE(q);
    CHECK(q->kind == 3);
    CHECK(q->reason == 2);
    CHECK(fixture("resync_request").data.size() == kResumeFenceSize);
    CHECK(encode(*q).data == fixture("resync_request").data);
}

TEST_CASE("resume packets: short, foreign and malformed packets") {
    // Every shorter offer is refused, never read past its end; bytes a later format appends are ignored.
    const auto p = fixture("offer");
    for (std::size_t n = 0; n < p.data.size(); ++n) {
        AppPacket cut(p.opcode, std::vector<std::byte>(p.data.begin(), p.data.begin() + static_cast<std::ptrdiff_t>(n)));
        CHECK_FALSE(decode_resume(cut));
    }
    auto longer = p;
    longer.data.resize(longer.data.size() + 9);
    CHECK(decode_resume(longer));
    const auto acc = fixture("accepted");
    for (std::size_t n = 0; n < acc.data.size(); ++n) {
        AppPacket cut(acc.opcode, std::vector<std::byte>(acc.data.begin(), acc.data.begin() + static_cast<std::ptrdiff_t>(n)));
        CHECK_FALSE(decode_resume(cut));
    }

    // Another opcode (0x1444 is stock OP_GuildRemove), or another magic, is not ours.
    auto other = p;
    other.opcode = 0x1444;
    CHECK_FALSE(decode_resume(other));
    auto magic = p;
    magic.data[0] = std::byte{0};
    CHECK_FALSE(decode_resume(magic));
    // An unknown kind or format decodes as not known, and nothing past the header is read.
    auto kind9 = acc;
    kind9.data[6] = std::byte{9};
    auto v = decode_resume(kind9);
    REQUIRE(v);
    CHECK_FALSE(v->known);
    auto format2 = AppPacket(kOpHailstoneResume, std::vector<std::byte>(acc.data.begin(), acc.data.begin() + 8));
    format2.data[4] = std::byte{2};
    v = decode_resume(format2);
    REQUIRE(v);
    CHECK_FALSE(v->known);

    // A target's host is 1-63 bytes: an empty one, or one past 63, makes the packet bad.
    ResumePacket o = offer(std::string(63, 'h'));
    auto ok = encode(o);
    REQUIRE(decode_resume(ok));
    CHECK(decode_resume(ok)->targets[0].host.size() == 63);
    auto empty_host = encode(offer("x"));
    empty_host.data[116 + 1] = std::byte{0}; // host_len of the first target
    CHECK_FALSE(decode_resume(empty_host));
    auto long_host = ok;
    long_host.data[116 + 1] = std::byte{64};
    long_host.data.push_back(std::byte{'h'});
    CHECK_FALSE(decode_resume(long_host));
    // A NUL anywhere in the host makes the packet bad too: no empty or cut-short host is held.
    auto nul_first = ok;
    nul_first.data[116 + 4] = std::byte{0};
    CHECK_FALSE(decode_resume(nul_first));
    auto nul_inside = ok;
    nul_inside.data[116 + 4 + 12] = std::byte{0};
    CHECK_FALSE(decode_resume(nul_inside));
    auto nul_last = ok;
    nul_last.data[116 + 4 + 62] = std::byte{0};
    CHECK_FALSE(decode_resume(nul_last));
    // The encoder cuts a longer host to 63.
    CHECK(decode_resume(encode(offer(std::string(80, 'h'))))->targets[0].host.size() == 63);

    // The largest refused is 83 bytes.
    ResumePacket ref;
    ref.kind = static_cast<std::uint16_t>(ResumeKind::Refused);
    ref.reason = 3;
    ref.targets = {{kResumeRoleOwner, 7000, std::string(63, 'h')}};
    CHECK(encode(ref).data.size() == kResumeRefusedMaxSize);

    // The hello is exactly 136 bytes; a fence or a resync request at least 12.
    auto hello = fixture("hello", kOpHailstoneResumeRequest);
    auto hello_long = hello;
    hello_long.data.push_back(std::byte{0});
    CHECK_FALSE(decode_resume_request(hello_long));
    hello.data.pop_back();
    CHECK_FALSE(decode_resume_request(hello));
    auto fence = fixture("fence", kOpHailstoneResumeRequest);
    fence.data.pop_back();
    CHECK_FALSE(decode_resume_request(fence));
    auto kind4 = fixture("fence", kOpHailstoneResumeRequest);
    kind4.data[6] = std::byte{4};
    CHECK_FALSE(decode_resume_request(kind4));
    CHECK_FALSE(decode_resume_request(fixture("fence"))); // OP_HailstoneResume's opcode
    CHECK_FALSE(decode_resume(fixture("fence", kOpHailstoneResumeRequest)));
}

TEST_CASE("resume connection: with bit 3 granted the zone's offers are held, the newest kept") {
    // The session clock held: the offers arm the resume engine (CR3), and this test is not about its silence (the
    // offers name addresses no test may send to).
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(resume_world(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    REQUIRE(rig.server.login_infos.size() >= 1);
    REQUIRE(rig.server.login_infos[0].hello);
    CHECK((rig.server.login_infos[0].hello->caps & kCapResume) != 0);
    CHECK((rig.conn.hello_caps() & kCapResume) != 0);
    CHECK(rig.conn.resume_granted());
    CHECK_FALSE(rig.conn.resume_offer());
    CHECK(rig.conn.resume_offers() == 0);

    rig.server.zone.send_reliable(fixture("offer"));
    REQUIRE(rig.until([&] { return rig.conn.resume_offer().has_value(); }));
    CHECK(rig.conn.resume_offer()->token == fixture_token());
    REQUIRE(rig.conn.resume_offer()->targets.size() == 2);
    CHECK(rig.conn.resume_offer()->targets[0].host == "192.0.2.10");
    CHECK(rig.conn.resume_offers() == 1);
    CHECK(rig.conn.resume_offer_at() != std::chrono::steady_clock::time_point{});

    // A later offer replaces it.
    rig.server.zone.send_reliable(encode(offer("192.0.2.20", 3000)));
    REQUIRE(rig.until([&] { return rig.conn.resume_offers() == 2; }));
    CHECK(rig.conn.resume_offer()->silence_ms == 3000);
    CHECK(rig.conn.resume_offer()->targets[0].host == "192.0.2.20");

    // The other kinds, an unknown kind, an offer without a target and a bad packet leave it as it is; the connection
    // plays on. (A move starts a resume, CR4: tests/resume_engine_test.cpp.)
    auto no_target = offer();
    no_target.targets.clear();
    auto kind9 = fixture("accepted");
    kind9.data[6] = std::byte{9};
    auto cut = fixture("offer");
    cut.data.resize(100);
    for (const auto& p : {fixture("accepted"), fixture("refused_target"), fixture("resync_begin"),
                          fixture("resync_end"), kind9, encode(no_target), cut})
        rig.server.zone.send_reliable(p);
    rig.server.zone.send_reliable(encode(offer("192.0.2.30")));
    REQUIRE(rig.until([&] { return rig.conn.resume_offers() == 3; }));
    CHECK(rig.conn.resume_offer()->targets[0].host == "192.0.2.30");
    CHECK(rig.conn.state() == ConnectionState::InZone);
    // Nothing is sent back: the resume engine (CR3) acts only on a silence, a lost session or a move.
    for (const auto& p : rig.server.zone_log) CHECK(p.opcode != kOpHailstoneResumeRequest);
    CHECK_FALSE(rig.conn.resuming());

    // A zone change ends the zone-in's offer; the new zone-in is granted again by the world's next handshake.
    rig.server.request_zone_change(2, 10, 20, 30);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::Zoning; }));
    CHECK_FALSE(rig.conn.resume_offer());
    CHECK(rig.conn.resume_offers() == 0);
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK(rig.conn.resume_granted());
    CHECK_FALSE(rig.conn.resume_offer());
    rig.server.zone.send_reliable(encode(offer()));
    REQUIRE(rig.until([&] { return rig.conn.resume_offer().has_value(); }));

    // The connection's end clears it all.
    rig.conn.disconnect();
    CHECK_FALSE(rig.conn.resume_granted());
    CHECK_FALSE(rig.conn.resume_offer());
    CHECK(rig.conn.hello_caps() == 0);
}

TEST_CASE("resume connection: without bit 3 granted an OP_HailstoneResume is not read") {
    // A stock world (no handshake), and a Hailstorm world that does not offer the bit (World:HailstoneResume off).
    for (const bool hello : {false, true}) {
        CAPTURE(hello);
        test::Rig rig(hello ? resume_world(kCapLiveTables) : test::MockConfig::standard());
        REQUIRE(rig.to_zone());
        // The hello asks for it either way; a stock world ignores the hello.
        CHECK((rig.conn.hello_caps() & kCapResume) != 0);
        CHECK(rig.conn.server_hello().has_value() == hello);
        CHECK_FALSE(rig.conn.resume_granted());
        rig.server.zone.send_reliable(fixture("offer"));
        rig.server.zone.send_reliable(fixture("move"));
        rig.conn.receive_zone_packet_for_test(fixture("offer"));
        rig.run_for(std::chrono::milliseconds(100));
        CHECK_FALSE(rig.conn.resume_offer());
        CHECK(rig.conn.resume_offers() == 0);
        CHECK(rig.conn.state() == ConnectionState::InZone);
        for (const auto& p : rig.server.zone_log) CHECK(p.opcode != kOpHailstoneResumeRequest);
    }
}

TEST_CASE("resume connection: a world offering bit 3 to a hello that did not ask for it grants nothing") {
    // A packet hook takes bit 3 out of the hello as it leaves (as playprobe's --nocap resume does): the world's
    // handshake still lists the bit (it lists what it offers), but only what both sides named counts.
    plugin::Hooks hooks;
    hooks.on_packet(hooks.new_owner("test nocap"), plugin::Stream::World, plugin::Direction::Out,
                    to_wire(Op::SendLoginInfo), [](AppPacket& p) {
                        constexpr std::size_t kCapsAt = kClientHelloOffset + 8;
                        REQUIRE(p.data.size() >= kClientHelloOffset + kClientHelloSize);
                        p.data[kCapsAt] &= ~std::byte{static_cast<unsigned char>(kCapResume)};
                        return plugin::Flow::Continue;
                    });
    auto options = test::quick_options();
    options.hooks = &hooks;
    test::Rig rig(resume_world(), options);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.server.login_infos[0].hello);
    CHECK((rig.server.login_infos[0].hello->caps & kCapResume) == 0);
    CHECK((rig.conn.hello_caps() & kCapResume) == 0);
    CHECK((rig.conn.hello_caps() & kCapLiveTables) != 0);
    REQUIRE(rig.conn.server_hello());
    CHECK((rig.conn.server_hello()->caps & kCapResume) != 0);
    CHECK_FALSE(rig.conn.resume_granted());
    rig.server.zone.send_reliable(fixture("offer"));
    rig.run_for(std::chrono::milliseconds(100));
    CHECK_FALSE(rig.conn.resume_offer());
}

TEST_CASE("resume connection: a zone change through a world without the bit ends the grant") {
    test::Rig rig(resume_world());
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.resume_granted());
    rig.server.zone.send_reliable(fixture("offer"));
    REQUIRE(rig.until([&] { return rig.conn.resume_offer().has_value(); }));
    // World restarted with World:HailstoneResume off: its next handshake (at the zone change) lacks the bit.
    rig.server.config.hailstone_hello->caps &= ~kCapResume;
    rig.server.request_zone_change(2, 10, 20, 30);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::Zoning; }));
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK_FALSE(rig.conn.resume_granted());
    CHECK_FALSE(rig.conn.resume_offer());
    rig.server.zone.send_reliable(fixture("offer"));
    rig.run_for(std::chrono::milliseconds(100));
    CHECK_FALSE(rig.conn.resume_offer());
    // And a stock world at the next one (no handshake at all): the same.
    rig.server.config.hailstone_hello.reset();
    rig.server.request_zone_change(1, 10, 20, 30);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::Zoning; }));
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK_FALSE(rig.conn.server_hello());
    CHECK_FALSE(rig.conn.resume_granted());
}
