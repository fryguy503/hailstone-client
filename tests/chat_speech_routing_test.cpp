#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

#include "app/chat_speech_routing.h"
#include "core/byte_io.h"
#include "game/chat_speech.h"
#include "game/item_links.h"
#include "mock_server/harness.h"
#include "net/chat_server.h"
#include "net/group_packets.h"
#include "net/social_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;

namespace {

void receive(test::Rig& rig, std::uint32_t channel, std::string sender, std::string body) {
    net::ChannelMessage message;
    message.sender = std::move(sender);
    message.target = "Gennro";
    message.channel = channel;
    message.language_skill = 100;
    message.message = std::move(body);
    rig.conn.receive_zone_packet_for_test(net::encode(message));
}

std::vector<game::SpeechMessage> drain_speech(test::Rig& rig) {
    std::vector<game::SpeechMessage> messages;
    while (auto line = rig.conn.poll_chat()) {
        if (auto message = app::incoming_chat_speech(*line, rig.conn)) messages.push_back(std::move(*message));
    }
    return messages;
}

} // namespace

TEST_CASE("Chat speech: only incoming structured lines survive filters, echoes and hook replacements") {
    plugin::Hooks hooks;
    hooks.on_chat(plugin::Hooks::kClient, [](plugin::ChatLine& line) {
        if (line.text.find("drop me") != std::string::npos) return plugin::Flow::Drop;
        if (line.text.find("replace me") != std::string::npos) line.text = "Replacement";
        return plugin::Flow::Continue;
    });
    auto options = test::quick_options();
    options.hooks = &hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    rig.chat();
    rig.conn.set_chat_filter(game::kFilterBadWord, 1);
    rig.conn.set_chat_filter(game::kFilterGroup, 0);
    receive(rig, 2, "Friend", "Hidden group message");
    receive(rig, 14, "Lyra", "drop me");
    receive(rig, 14, "Lyra", "replace me");
    rig.conn.set_chat_speech_enabled(true); // enabling bubbles must not make the player's own words audible
    rig.conn.send_command("/say Local echo");
    receive(rig, 7, "gEnNrO", "Server tell echo");
    receive(rig, 20, "Relay", "Friend tells Healers:1, 'Unstructured'");
    receive(rig, 8, "#Lyra001", "An NPC with a friend's display name");
    rig.conn.ui_message("Lyra tells you, 'A system notice'", 0, 257);
    CHECK(drain_speech(rig).empty());

    rig.conn.set_chat_speech_enabled(false);
    rig.conn.set_chat_filter(game::kFilterGroup, 1);
    receive(rig, 14, "Lyra", "Bring " + game::make_item_link(321, "Copper Key", false) + " to René");
    receive(rig, 2, "Bram", "Group up");
    receive(rig, 8, "Cora", "Hello");
    receive(rig, 14, "Kell", "Hold\xff" "fast");
    const auto messages = drain_speech(rig);
    REQUIRE(messages.size() == 4);
    CHECK(messages[0].channel == "Tell");
    CHECK(messages[0].sender == "Lyra");
    CHECK(messages[0].text == "Bring Copper Key to René");
    CHECK_FALSE(messages[0].custom_channel);
    CHECK(messages[1].channel == "Group");
    CHECK(messages[2].channel == "Say");
    CHECK(messages[3].text == "Hold fast");
}

TEST_CASE("Chat speech: an NPC that speaks under its display name is not read aloud") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    rig.chat();
    receive(rig, 8, "Guard Bob", "Hail, traveller"); // Guard_Bob in the mock zone
    CHECK(drain_speech(rig).empty());
}

TEST_CASE("Chat speech: local NPC names stay silent without hiding players or changing bubbles") {
    test::Rig rig;
    auto& spawns = rig.server.config.zones.at(2).spawns;
    spawns.push_back(test::make_spawn("Scout001", 203, 1, 1, -285, -148, 3.5f));
    spawns.push_back(test::make_spawn("#Scout002", 204, 1, 1, -285, -149, 3.5f));
    spawns.push_back(test::make_spawn("Mira001", 205, 1, 1, -285, -150, 3.5f));
    spawns.push_back(test::make_spawn("Mira", 206, 0, 1, -285, -151, 3.5f));
    REQUIRE(rig.to_zone());
    rig.chat();
    for (bool bubbles : {false, true}) {
        rig.conn.set_chat_speech_enabled(bubbles);
        receive(rig, 8, "Guard Bob", "Hail, traveller");
        receive(rig, 8, "sCoUt", "Who goes there?");
        receive(rig, 3, "Scout", "Intruder!");
        receive(rig, 8, "Mira", "At camp");
        receive(rig, 7, "Scout", "In another zone");
        const auto lines = rig.chat();
        REQUIRE(lines.size() == 5);
        CHECK(lines[0].presentation.body == "Hail, traveller");
        CHECK(lines[0].speech.speaker == (bubbles ? 102u : 0u));
        CHECK(lines[1].speech.speaker == 0);
        CHECK_FALSE(app::incoming_chat_speech(lines[0], rig.conn));
        CHECK_FALSE(app::incoming_chat_speech(lines[1], rig.conn));
        CHECK_FALSE(app::incoming_chat_speech(lines[2], rig.conn));
        CHECK(lines[3].speech.speaker == (bubbles ? 206u : 0u));
        CHECK(app::incoming_chat_speech(lines[3], rig.conn));
        CHECK(app::incoming_chat_speech(lines[4], rig.conn));
    }
}

TEST_CASE("Chat speech: raid focus accepts the current leader and main assists without a visible spawn") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    net::RaidUpdate update;
    update.general.action = net::kRaidCreate;
    update.general.leader_name = "Thorne";
    rig.conn.receive_zone_packet_for_test(net::encode_raid_update(update));
    update.general.action = net::kRaidAddMember;
    update.general.player_name = "Mira";
    rig.conn.receive_zone_packet_for_test(net::encode_raid_update(update));
    const net::DelegateAbility assist{3, 1, 0, 77, "Mira"};
    rig.conn.receive_zone_packet_for_test(net::encode(assist, net::Op::RaidDelegateAbility));
    receive(rig, 15, "THORNE", "Stack up");
    receive(rig, 15, "Mira", "Move now");
    receive(rig, 15, "Bram", "Ready");
    const auto messages = drain_speech(rig);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0].raid_leader);
    CHECK(messages[1].main_assist);
    game::ChatSpeech speech;
    speech.enabled = true;
    CHECK(speech.read(messages[0], {}).has_value());
    CHECK(speech.read(messages[1], {}).has_value());
    CHECK_FALSE(speech.read(messages[2], {}).has_value());
}

TEST_CASE("Chat speech: joined channels and UCS tells use the sender's world and the buddy and ignore lists") {
    auto config = test::MockConfig::standard();
    config.send_chat_server = true;
    test::Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    auto& peer = rig.server.ucs;
    auto buddy = net::encode_ucs_strings(0x06, {"lyra"});
    buddy.data.insert(buddy.data.begin(), std::byte{1});
    peer.send_reliable(buddy);
    auto ignored = net::encode_ucs_strings(0x15, {"SOE.EQ.mock.Pest"});
    ignored.data.insert(ignored.data.begin(), std::byte{0});
    peer.send_reliable(ignored);
    ByteWriter login;
    login.le<std::uint8_t>(1);
    login.le<std::uint32_t>(1);
    login.le<std::uint32_t>(0);
    login.fixed_string("SOE.EQ.mock.Gennro", 20);
    peer.send_reliable({0x01, login.take()});
    peer.send_reliable(net::encode_ucs_strings(0x02, {"Healers,Raid"}));
    REQUIRE(rig.until([&] { return rig.conn.chat_channels().size() == 2; }));
    rig.chat();
    receive(rig, 14, "Pest", "Ignored even when the channel bypasses ignore for display");
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Healers", "mock.Pest", "Cure"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Healers", "mock.Gennro", "Cure"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Healers", "other.Lyra", "Namesake"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Unjoined", "mock.Lyra", "Unjoined"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Healers", "mock.Mira", "Cure at 70&PCT;"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"Raid", "mock.Mira", "Not a raid instruction"}));
    peer.send_reliable(net::encode_ucs_strings(0x03, {"$Gennro", "SOE.EQ.mock.Lyra", "Ready"}));
    REQUIRE(rig.until([&] { return rig.conn.social().last_tell_from == "[Lyra"; }));
    const auto messages = drain_speech(rig);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0].channel == "Healers");
    CHECK(messages[0].text == "Cure at 70%");
    CHECK(messages[0].custom_channel);
    CHECK(messages[1].channel == "Raid");
    CHECK(messages[1].custom_channel);
    CHECK(messages[2].channel == "Tell");
    CHECK_FALSE(messages[2].custom_channel);
    CHECK(messages[2].friend_sender);
}
