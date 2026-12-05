#include <doctest/doctest.h>

#include <algorithm>
#include <string>

#include "app/chat_bubble_feed.h"
#include "app/chat_bubbles_settings.h"
#include "core/byte_io.h"
#include "game/item_links.h"
#include "mock_server/harness.h"
#include "net/social_packets.h"

using namespace hailstone;

TEST_CASE("Chat bubbles: NPC opt-in is limited to Say and leaves pets separate") {
    using Channel = app::ChatBubbleChannel;
    app::ChatBubbleOptions options;
    options.enabled = true;
    game::Spawn player;
    player.id = 7;
    game::Spawn npc;
    npc.id = 11;
    npc.is_npc = true;
    game::Spawn pet;
    pet.id = 12;
    pet.is_npc = true;
    pet.pet_owner_id = player.id;
    auto visible = [&](Channel channel, const game::Spawn& speaker) {
        return app::chat_bubble_speaker_selected(options, channel, speaker, player.id);
    };
    CHECK(visible(Channel::Say, player));
    CHECK_FALSE(visible(Channel::Say, npc));
    options.npcs = true;
    CHECK(visible(Channel::Say, npc));
    CHECK_FALSE(visible(Channel::Emote, npc));
    CHECK_FALSE(visible(Channel::Shout, npc));
    CHECK_FALSE(visible(Channel::Say, pet));
    options.pets = true;
    CHECK(visible(Channel::Say, pet));
    npc.is_corpse = true;
    CHECK_FALSE(visible(Channel::Say, npc));
}

TEST_CASE("Chat bubbles: network speech is opt in and tied to a known spawn incarnation") {
    test::Rig rig;
    rig.server.config.zones.at(2).spawns.push_back(test::make_spawn("Mira", 203, 0, 1, -285, -148, 3.5f));
    rig.server.config.zones.at(2).spawns.push_back(test::make_spawn("Guard_Rue000", 204, 1, 1, -285, -151, 3.5f));
    REQUIRE(rig.to_zone());
    rig.chat();
    net::ChannelMessage say;
    say.sender = "Mira";
    say.channel = 8;
    say.language_skill = 100;
    say.message = "Wait by the gate.";
    auto send_say = [&] {
        rig.conn.receive_zone_packet_for_test(net::encode(say));
        auto line = rig.conn.poll_chat();
        REQUIRE(line);
        return *line;
    };
    const auto standard_line = send_say();
    CHECK(standard_line.speech.speaker == 0);
    rig.conn.set_chat_speech_enabled(true);
    const auto enabled_line = send_say();
    CHECK(enabled_line.speech.speaker == 203);
    CHECK(enabled_line.speech.incarnation == rig.conn.world().spawns.at(203).incarnation);
    CHECK(enabled_line.speech.channel == net::ChatEvent::Kind::Say);
    CHECK(enabled_line.presentation.body == say.message);
    CHECK(enabled_line.text == standard_line.text);
    say.sender = "Offstage";
    CHECK(send_say().speech.speaker == 0);

    ByteWriter npc;
    npc.le<std::uint8_t>(1);
    npc.le<std::uint8_t>(0);
    npc.le<std::uint8_t>(0);
    npc.le<std::uint32_t>(0x100);
    npc.le<std::uint32_t>(rig.conn.world().player_id);
    npc.fixed_string("Guard Rue", 10);
    for (int axis = 0; axis != 3; ++axis) npc.le<std::uint32_t>(0);
    npc.fixed_string("Welcome, traveler.", 19);
    rig.conn.receive_zone_packet_for_test({net::to_wire(net::Op::SpecialMesg), npc.take()});
    auto line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->kind == net::ChatEvent::Kind::System);
    CHECK(line->speech.speaker == 204);
    CHECK(line->speech.channel == net::ChatEvent::Kind::Say);
    CHECK(line->speech.body == "Welcome, traveler.");

    rig.conn.receive_zone_packet_for_test(net::encode(net::Emote{0, "Mira waves."}));
    line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->speech.speaker == 203);
    CHECK(line->speech.channel == net::ChatEvent::Kind::Emote);
    CHECK(line->speech.body == "waves.");

    rig.conn.send_command("/say This is my echo.");
    line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->speech.speaker == rig.conn.world().player_id);
    CHECK(line->speech.body == "This is my echo.");
}

TEST_CASE("Chat bubbles: live feed bounds messages, strips link markup and expires on time") {
    app::ChatBubbleFeed feed;
    using Channel = app::ChatBubbleChannel;
    auto count = [&] { return std::count_if(feed.messages().begin(), feed.messages().end(), [](auto& m) { return m.sequence != 0; }); };
    auto has = [&](std::string_view text) {
        return std::any_of(feed.messages().begin(), feed.messages().end(), [&](auto& m) { return m.sequence && m.text == text; });
    };
    feed.receive(7, 55, Channel::Say, "Mira", "  \t ", 65, 2, 100, false);
    CHECK(feed.empty());
    feed.receive(7, 55, Channel::Say, "Mira", " Bring\n" + game::make_item_link(100, "Copper Key", true) + "  ", 65, 2, 100, false);
    REQUIRE(count() == 1);
    CHECK(has("Bring Copper Key"));
    feed.receive(7, 55, Channel::Say, "Mira", "Latest", 65, 2, 101, false);
    CHECK(count() == 1);
    CHECK_FALSE(has("Bring Copper Key"));
    feed.receive(7, 55, Channel::Say, "Mira", "Older of two", 65, 2, 102, true);
    feed.receive(7, 55, Channel::Say, "Mira", "Newest", 65, 2, 103, true);
    CHECK(count() == 2);
    CHECK_FALSE(has("Latest"));
    feed.expire(1102, 1000);
    CHECK(count() == 1);
    CHECK(has("Newest"));
    feed.receive(7, 56, Channel::Say, "A different spawn", "New incarnation", 0, 0, 1102, true);
    CHECK(count() == 1);
    CHECK_FALSE(has("Newest"));
    for (std::uint32_t i = 100; i < 100 + app::ChatBubbleFeed::capacity + 4; ++i)
        feed.receive(i, i, Channel::Group, "Local player", "Hello", 50, 1, i + 2000, false);
    CHECK(count() == app::ChatBubbleFeed::capacity);
    CHECK_FALSE(has("New incarnation"));
    feed.clear();
    CHECK(feed.empty());
}
