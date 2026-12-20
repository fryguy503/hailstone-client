// OP_HailstoneSelectMessage 0x1446 (net/select_message_packets.h; Hailstorm's hailstone-native.md section 7, slices
// W5-4n and W5-4nc): the decoder, and the connection's use of it with capability bit 4 (kCapSelectMessage): the
// refused second login's sentence goes to the character select in place of the generic line of the OP_ZoneUnavail
// that follows it. Without the bit (a stock server, a world that does not offer it, a hello that did not ask) the
// opcode is not read and OP_ZoneUnavail acts as before.
#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/handshake_packets.h"
#include "net/opcodes.h"
#include "net/packet_io.h"
#include "net/select_message_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

constexpr std::string_view kSentence = "This character is still logged in elsewhere. Try again in a few seconds.";
constexpr std::string_view kGeneric = "That zone is not available (qeynos2).";

AppPacket message_bytes(std::uint32_t magic, std::uint16_t format, std::uint16_t reason, std::uint16_t flags,
                        std::string_view text, std::size_t declared, std::size_t extra = 0) {
    ByteWriter w;
    w.le(magic);
    w.le(format);
    w.le(reason);
    w.le(flags);
    w.le(static_cast<std::uint16_t>(declared));
    w.fixed_string(text, text.size());
    for (std::size_t i = 0; i < extra; ++i) w.le<std::uint8_t>(0xab);
    return AppPacket(kOpHailstoneSelectMessage, w.take());
}

AppPacket message_bytes(std::string_view text, std::uint16_t flags = kSelectMessageReplacesNext) {
    return message_bytes(kSelectMessageMagic, 1, kSelectReasonStillOnline, flags, text, text.size());
}

std::string shown(std::string_view text) {
    const auto v = decode_select_message(message_bytes(text));
    REQUIRE(v);
    return v->text;
}

// A world whose handshake offers `caps` (none: a stock world), answering every OP_EnterWorld with the refusal's
// message and OP_ZoneUnavail, as Hailstorm's world does for a character whose lease is held elsewhere.
test::MockConfig refusing_world(std::optional<std::uint32_t> caps = kCapSelectMessage) {
    auto config = test::MockConfig::standard();
    if (caps) config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = *caps};
    config.zone_unavailable = true;
    config.select_message =
        SelectMessage{.reason = kSelectReasonStillOnline, .flags = kSelectMessageReplacesNext, .text = std::string(kSentence)};
    return config;
}

AppPacket zone_unavail() {
    ByteWriter u;
    u.fixed_string("qeynos2", 24); // the 16-byte name and 4 x i16 of 0
    return make_packet(Op::ZoneUnavail, std::move(u));
}

} // namespace

TEST_CASE("select message packets: the wire, as Hailstorm's hs::select_message::Encode writes it") {
    const auto packet = encode(SelectMessage{.reason = 1, .flags = 1, .text = std::string(kSentence)});
    CHECK(packet.opcode == 0x1446);
    REQUIRE(packet.data.size() == kSelectMessageHeaderSize + kSentence.size());
    // 'HSSM', format 1, reason 1 (still online), flags 1 (replaces the next OP_ZoneUnavail), 72 bytes of text.
    const std::byte header[] = {std::byte{0x48}, std::byte{0x53}, std::byte{0x53}, std::byte{0x4d},
                                std::byte{0x01}, std::byte{0x00}, std::byte{0x01}, std::byte{0x00},
                                std::byte{0x01}, std::byte{0x00}, std::byte{72},   std::byte{0x00}};
    for (std::size_t i = 0; i < sizeof header; ++i) CHECK(packet.data[i] == header[i]);
    CHECK(kSentence.size() == 72);

    const auto v = decode_select_message(packet);
    REQUIRE(v);
    CHECK(v->format == 1);
    CHECK(v->reason == kSelectReasonStillOnline);
    CHECK(v->flags == kSelectMessageReplacesNext);
    CHECK(v->text == kSentence);
    CHECK(select_message_text(*v) == kSentence);
}

TEST_CASE("select message packets: the reading rules") {
    // A later format keeps the header and appends after the text: read the 12 bytes and the text, ignore the rest;
    // unknown flag bits and reasons are kept and the text still shown.
    const auto later = decode_select_message(message_bytes(kSelectMessageMagic, 2, 77, 0x8001, "Go away.", 8, 6));
    REQUIRE(later);
    CHECK(later->format == 2);
    CHECK(later->reason == 77);
    CHECK((later->flags & kSelectMessageReplacesNext) != 0);
    CHECK(select_message_text(*later) == "Go away.");
    // An empty text: the client's own line for the reason.
    const auto empty = decode_select_message(message_bytes(""));
    REQUIRE(empty);
    CHECK(empty->text.empty());
    CHECK(select_message_text(*empty) == kSentence);
    CHECK(select_message_text(SelectMessage{}) == "The server did not let this character enter the world.");

    CHECK_FALSE(decode_select_message(AppPacket(kOpHailstoneSelectMessage)));
    auto header_only = message_bytes("");
    header_only.data.pop_back(); // 11 bytes
    CHECK_FALSE(decode_select_message(header_only));
    auto past_end = message_bytes(kSentence);
    past_end.data.pop_back(); // the text length runs one byte past the packet
    CHECK_FALSE(decode_select_message(past_end));
    CHECK_FALSE(decode_select_message(message_bytes(0x53535348, 1, 1, 1, "x", 1))); // HSSS, the session's magic
    CHECK_FALSE(decode_select_message(message_bytes(kSelectMessageMagic, 0, 1, 1, "x", 1))); // format 0
    auto other = encode(SelectMessage{.text = "x"});
    other.opcode = 0x1443;
    CHECK_FALSE(decode_select_message(other));
}

TEST_CASE("select message packets: the text is made safe to show") {
    CHECK(shown("Caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80") == "Caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80");
    CHECK(shown(std::string_view("a\0b", 3)) == "a b");
    CHECK(shown("line\nbreak\ttab\x7f") == "line break tab ");
    CHECK(shown("\xc0\xaf") == "??");          // overlong '/'
    CHECK(shown("\xe0\x80\xaf") == "???");     // overlong '/'
    CHECK(shown("\xed\xa0\x80") == "???");     // a surrogate
    CHECK(shown("\xf4\x90\x80\x80") == "????"); // past U+10FFFF
    CHECK(shown("ok\xe2\x82") == "ok??");      // cut short
    CHECK(shown("\x80\xff") == "??");
    // 480 bytes is the longest shown; a longer text is cut there, never inside a character.
    CHECK(shown(std::string(kSelectMessageTextMax, 'a')).size() == kSelectMessageTextMax);
    CHECK(shown(std::string(kSelectMessageTextMax + 20, 'a')).size() == kSelectMessageTextMax);
    const std::string cut = std::string(kSelectMessageTextMax - 1, 'a') + "\xc3\xa9";
    CHECK(shown(cut) == std::string(kSelectMessageTextMax - 1, 'a'));
}

TEST_CASE("select message packets: the client's hello asks for capability bit 4") {
    CHECK(kCapSelectMessage == 16u);
    CHECK((kClientCaps & kCapSelectMessage) != 0);
    CHECK(ClientHello{}.caps == kClientCaps);
    CHECK((kCapSelectMessage & (kCapContentFeed | kCapPolicy | kCapLiveTables | kCapResume)) == 0);
}

TEST_CASE("select message connection: with bit 4 the server's sentence is shown and the generic line is not") {
    test::Rig rig(refusing_world());
    REQUIRE(rig.to_character_select());
    CHECK(rig.conn.select_message_granted());

    rig.conn.enter_world(test::MockCharacter{}.name);
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    rig.run_for(std::chrono::milliseconds(100));
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kSentence);
    CHECK(rig.server.zone_entries == 0);
    CHECK(rig.server.zone.sessions() == 0);

    // The next try starts clean: a plain OP_ZoneUnavail (no message before it) shows the generic line as before.
    rig.server.config.select_message.reset();
    rig.conn.enter_world(test::MockCharacter{}.name);
    CHECK(rig.conn.error().empty());
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    CHECK(rig.conn.error() == kGeneric);
}

TEST_CASE("select message connection: the message stands in for this entry's OP_ZoneUnavail only") {
    auto config = refusing_world();
    config.zone_unavailable = false; // the steps below hand the world's packets to the client themselves
    test::Rig rig(std::move(config));
    REQUIRE(rig.to_character_select());
    REQUIRE(rig.conn.select_message_granted());

    // With the flag the client waits for OP_ZoneUnavail, which moves to character select with the message's text,
    // whatever came in between.
    rig.conn.enter_world(test::MockCharacter{}.name);
    rig.conn.receive_world_packet_for_test(message_bytes(kSentence));
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    ByteWriter motd;
    detail::write_cstring(motd, "hello");
    rig.conn.receive_world_packet_for_test(make_packet(Op::MOTD, std::move(motd)));
    rig.conn.receive_world_packet_for_test(zone_unavail());
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kSentence);

    // The message was this entry's: the next entry's OP_ZoneUnavail, with no message before it, is generic.
    rig.conn.enter_world(test::MockCharacter{}.name);
    CHECK(rig.conn.error().empty());
    rig.conn.receive_world_packet_for_test(zone_unavail());
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kGeneric);

    // Without the flag the message is the answer: back to character select at once, and a later OP_ZoneUnavail of
    // another entry is its own.
    rig.conn.enter_world(test::MockCharacter{}.name);
    rig.conn.receive_world_packet_for_test(message_bytes("Not now.", 0));
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == "Not now.");
    // At character select a message is shown as it comes, and counted so the screen shows it over an older line.
    auto serial = rig.conn.select_message_serial();
    rig.conn.receive_world_packet_for_test(message_bytes("Still not now.", 0));
    CHECK(rig.conn.error() == "Still not now.");
    CHECK(rig.conn.select_message_serial() == serial + 1);

    // The entry ended before world's answer: a flagged message at character select also stands in for the
    // OP_ZoneUnavail behind it, which does not put the generic line over it.
    serial = rig.conn.select_message_serial();
    rig.conn.receive_world_packet_for_test(message_bytes(kSentence));
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kSentence);
    rig.conn.receive_world_packet_for_test(zone_unavail());
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kSentence);
    CHECK(rig.conn.select_message_serial() > serial);
    // Used once: a later OP_ZoneUnavail there is generic again.
    rig.conn.receive_world_packet_for_test(zone_unavail());
    CHECK(rig.conn.error() == kGeneric);

    // A malformed message is ignored: the OP_ZoneUnavail behind it acts as before.
    rig.conn.enter_world(test::MockCharacter{}.name);
    auto bad = message_bytes(kSentence);
    bad.data.pop_back();
    rig.conn.receive_world_packet_for_test(bad);
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    rig.conn.receive_world_packet_for_test(zone_unavail());
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(rig.conn.error() == kGeneric);
}

TEST_CASE("select message connection: in the game a message changes nothing") {
    auto config = refusing_world();
    config.zone_unavailable = false;
    test::Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.select_message_granted());
    rig.conn.receive_world_packet_for_test(message_bytes(kSentence));
    rig.conn.receive_world_packet_for_test(message_bytes(kSentence, 0));
    CHECK(rig.conn.state() == ConnectionState::InZone);
    CHECK(rig.conn.error().empty());
}

TEST_CASE("select message connection: without bit 4 the message is not read and OP_ZoneUnavail is stock") {
    // A stock world (no handshake; it would never send 0x1446, sent here anyway to show it unread), a Hailstorm world
    // that does not offer bit 4, and one that offers it to a hello a hook took it out of.
    for (const int variant : {0, 1, 2}) {
        CAPTURE(variant);
        plugin::Hooks hooks;
        hooks.on_packet(hooks.new_owner("test nocap"), plugin::Stream::World, plugin::Direction::Out,
                        to_wire(Op::SendLoginInfo), [](AppPacket& p) {
                            constexpr std::size_t kCapsAt = kClientHelloOffset + 8;
                            REQUIRE(p.data.size() >= kClientHelloOffset + kClientHelloSize);
                            p.data[kCapsAt] &= ~std::byte{static_cast<unsigned char>(kCapSelectMessage)};
                            return plugin::Flow::Continue;
                        });
        auto options = test::quick_options();
        if (variant == 2) options.hooks = &hooks;
        test::Rig rig(variant == 0   ? refusing_world(std::nullopt)
                      : variant == 1 ? refusing_world(kCapLiveTables)
                                     : refusing_world(),
                      options);
        REQUIRE(rig.to_character_select());
        CHECK(rig.conn.server_hello().has_value() == (variant != 0));
        CHECK((rig.conn.hello_caps() & kCapSelectMessage) == (variant == 2 ? 0u : kCapSelectMessage));
        CHECK_FALSE(rig.conn.select_message_granted());

        rig.conn.enter_world(test::MockCharacter{}.name);
        REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
        rig.run_for(std::chrono::milliseconds(100));
        CHECK(rig.conn.error() == kGeneric);
        // A message without the flag, which would be an answer with the bit, leaves the entry waiting.
        rig.server.config.zone_unavailable = false;
        rig.conn.enter_world(test::MockCharacter{}.name);
        rig.conn.receive_world_packet_for_test(message_bytes(kSentence, 0));
        CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
        CHECK(rig.conn.error().empty());
    }
}
