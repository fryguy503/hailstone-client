// The colours of the lines the client makes itself from stock RoF2 packets stay the original's: Hailstone's extended
// colours 355..408 (game/chat_windows.h) are only ever a server's.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/byte_io.h"
#include "mock_server/harness.h"
#include "net/social_packets.h"
#include "net/spell_packets.h"

using namespace hailstone;

namespace {

net::AppPacket zone_notice(std::uint16_t opcode, const std::string& text,
                           std::optional<std::uint32_t> actor = std::nullopt) {
    ByteWriter body;
    if (actor) body.le(*actor);
    body.fixed_string(text, text.size() + 1);
    return {opcode, body.take()};
}

void check_zone_chat(net::GameConnection& connection, std::string_view text, std::uint32_t color) {
    auto line = connection.poll_chat();
    REQUIRE(line);
    CHECK(line->text == text);
    CHECK(line->color == color);
}

} // namespace

TEST_CASE("Zone chat notices retain their localization, lines, and colors") {
    test::Rig rig;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app)
        << "6324 NOT FOUND %1\n1395 PARTY EXPERIENCE\n12359 MOTD %1\n1451 %1 TO PARTY %2\n60001 %1\n";
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    rig.chat();

    rig.conn.receive_zone_packet_for_test(zone_notice(net::kOpPlayerNotFound, "Elsie"));
    check_zone_chat(rig.conn, "NOT FOUND Elsie", 13);
    for (auto amount : {-1, 0, 5}) {
        ByteWriter body;
        body.le<std::uint32_t>(42);
        body.le<std::int32_t>(amount);
        rig.conn.receive_zone_packet_for_test({net::kOpPartyExperienceNotice, body.take()});
        if (amount > 0) check_zone_chat(rig.conn, "PARTY EXPERIENCE", 15);
        else CHECK_FALSE(rig.conn.poll_chat());
    }
    rig.conn.receive_zone_packet_for_test(zone_notice(net::kOpZoneMotd, "Read the rules"));
    check_zone_chat(rig.conn, "MOTD Read the rules", 15);
    rig.conn.receive_zone_packet_for_test(zone_notice(net::kOpChatText325, "First notice"));
    check_zone_chat(rig.conn, "First notice", 0x145);
    rig.conn.receive_zone_packet_for_test(zone_notice(net::kOpTextNotification, "Second notice"));
    check_zone_chat(rig.conn, "Second notice", 0x145);

    ByteWriter body;
    body.le<std::uint32_t>(42);
    body.le<std::uint32_t>(60001);
    const std::string text = "It@s working\r\nSecond line\nThird line";
    body.fixed_string(text, text.size() + 1);
    rig.conn.receive_zone_packet_for_test({net::kOpMultilineChat, body.take()});
    check_zone_chat(rig.conn, "It's working", 0x107);
    check_zone_chat(rig.conn, "Second line", 0x107);
    check_zone_chat(rig.conn, "Third line", 0x107);

    for (auto opcode : {net::kOpPlayerNotFound, net::kOpPartyExperienceNotice, net::kOpZoneMotd,
                        net::kOpChatText325, net::kOpTextNotification, net::kOpMultilineChat,
                        net::kOpPartyChatText, net::kOpActorSpellText})
        rig.conn.receive_zone_packet_for_test({opcode, {std::byte{0x58}}});
    CHECK_FALSE(rig.conn.poll_chat());
}

TEST_CASE("Zone actor chat uses the group, player spell, NPC spell, and bard filters") {
    test::Rig rig;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "1451 %1 TO PARTY %2\n";
    rig.conn.reload_game_files();
    auto friend_spawn = test::make_spawn("Friend", 103, 0, 1, -285, -148, 3.5f);
    auto outsider = test::make_spawn("Outsider", 104, 0, 1, -285, -148, 3.5f);
    auto bard = test::make_spawn("Bard", 105, 0, 1, -285, -148, 3.5f);
    bard.class_ = 8;
    auto& spawns = rig.server.config.zones.at(2).spawns;
    spawns.insert(spawns.end(), {friend_spawn, outsider, bard});
    REQUIRE(rig.to_zone());
    rig.chat();

    net::GroupUpdateB group;
    group.group_id = 1;
    group.leader = "Gennro";
    group.members = {{.slot = 0, .name = "Gennro", .owner_name = {}},
                     {.slot = 1, .name = "Friend", .owner_name = {}},
                     {.slot = 2, .name = "Bard", .owner_name = {}}};
    rig.conn.receive_zone_packet_for_test(net::encode(group));
    rig.chat();

    auto send = [&](std::uint16_t op, std::uint32_t actor, std::string line) {
        rig.conn.receive_zone_packet_for_test(zone_notice(op, line, actor));
    };
    send(net::kOpPartyChatText, 103, "Hello");
    auto line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->kind == net::ChatEvent::Kind::Group);
    CHECK(line->peer == "Friend");
    CHECK(line->text == "Friend TO PARTY Hello");
    CHECK(line->color == 0x102);
    rig.conn.set_chat_filter(game::kFilterGroup, 0);
    send(net::kOpPartyChatText, 103, "Hidden group line");
    CHECK_FALSE(rig.conn.poll_chat());

    rig.conn.set_chat_filter(game::kFilterPcSpells, 2);
    send(net::kOpActorSpellText, 103, "Grouped spell");
    check_zone_chat(rig.conn, "Grouped spell", 0x108);
    send(net::kOpActorSpellText, 104, "Hidden outsider spell");
    CHECK_FALSE(rig.conn.poll_chat());
    send(net::kOpActorSpellText, 7, "Own spell");
    check_zone_chat(rig.conn, "Own spell", 0x108);

    rig.conn.set_chat_filter(game::kFilterNpcSpells, 1);
    send(net::kOpActorSpellText, 101, "Hidden NPC spell");
    CHECK_FALSE(rig.conn.poll_chat());
    rig.conn.set_chat_filter(game::kFilterNpcSpells, 0);
    send(net::kOpActorSpellText, 101, "NPC spell");
    check_zone_chat(rig.conn, "NPC spell", 0x108);

    rig.conn.set_chat_filter(game::kFilterBardSongs, 3);
    send(net::kOpActorSpellText, 105, "Hidden bard song");
    CHECK_FALSE(rig.conn.poll_chat());
    rig.conn.set_chat_filter(game::kFilterBardSongs, 2);
    send(net::kOpActorSpellText, 105, "Group bard song");
    check_zone_chat(rig.conn, "Group bard song", 0x108);
    send(net::kOpActorSpellText, 99999, "Unknown caster");
    CHECK_FALSE(rig.conn.poll_chat());
}

TEST_CASE("Zone chat keeps trusted speaker metadata separate from the original line") {
    test::Rig rig;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "1410 %1 says%2, '%3'\n";
    rig.conn.reload_game_files();
    auto friend_spawn = test::make_spawn("Mira", 103, 0, 1, -285, -148, 3.5f);
    friend_spawn.class_ = 2;
    friend_spawn.level = 65;
    rig.server.config.zones.at(2).spawns.push_back(friend_spawn);
    REQUIRE(rig.to_zone());
    rig.chat();

    net::ChannelMessage say;
    say.sender = "Mira";
    say.channel = 8;
    say.language_skill = 100;
    say.message = "gEnNrO, bring a map.";
    rig.conn.receive_zone_packet_for_test(net::encode(say));
    auto line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->text == "Mira says, 'gEnNrO, bring a map.'");
    CHECK(line->peer == "Mira");
    CHECK(line->presentation.channel == 8);
    CHECK(line->presentation.body == say.message);
    CHECK(line->presentation.speaker == "Mira");
    CHECK(line->presentation.class_id == 2);
    CHECK(line->presentation.level == 65);
    CHECK(line->presentation.mention == "Gennro");

    say.sender = "Fenwick";
    say.message = "Gennroforge is over there.";
    rig.conn.receive_zone_packet_for_test(net::encode(say));
    line = rig.conn.poll_chat();
    REQUIRE(line);
    CHECK(line->presentation.speaker == "Fenwick");
    CHECK(line->presentation.class_id == 0);
    CHECK(line->presentation.level == 0);
    CHECK(line->presentation.mention.empty());
}

TEST_CASE("Chat colours: environmental hits, considers, randoms and deaths keep the original's colours") {
    test::Rig rig;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app)
        << "12187 YOU\n12118 FALL %1\n12130 DROWN %1\n12133 THORNS\n12134 THORNS %1\n"
        << "1086 RANDOM %1\n1087 ROLL %1 %2 %3\n12113 SLAIN %1\n12239 CON %1 %2 %3\n";
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    rig.chat();

    net::CombatDamage hit;
    hit.target = 7; hit.type = 0xfc; hit.damage = 30;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.target = 101; hit.type = 0xfb;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.target = 7; hit.source = 101; hit.type = 0xf9; hit.damage = -10;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.target = 101; hit.source = 7;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.source = 102;
    rig.server.zone.send_reliable(net::encode(hit));
    rig.server.zone.send_reliable(net::encode(net::Consider{7, 101, 5, 6, 0}));
    rig.server.zone.send_reliable(net::encode(net::RandomReply{1, 100, 20, "Gennro"}));
    rig.server.zone.send_reliable(net::encode(net::RandomReply{1, 100, 20, "Somebody"}));
    net::Death death;
    death.spawn_id = 101; death.killer_id = 7;
    rig.server.zone.send_reliable(net::encode(death));
    rig.server.add_spawn(test::make_spawn("Another", 103, 0, 1, -285, -148, 3.5f));
    death.spawn_id = 103;
    rig.server.zone.send_reliable(net::encode(death));
    rig.server.chat("Marker", 8, "stock-colour-marker");

    std::vector<net::ChatEvent> lines;
    REQUIRE(rig.until([&] {
        auto batch = rig.chat();
        for (auto& line : batch) lines.push_back(std::move(line));
        return std::any_of(lines.begin(), lines.end(), [](const auto& line) {
            return line.text.find("stock-colour-marker") != std::string::npos;
        });
    }));
    auto count = [&](std::uint32_t color) {
        return std::count_if(lines.begin(), lines.end(), [&](const auto& line) { return line.color == color; });
    };
    for (const auto& line : lines) {
        CAPTURE(line.text);
        CHECK(line.color < 355);
    }
    // ReportSuccessfulHit's environmental colours (game/combat.cpp environment_hit): 0x10a on us, 0x149 another's
    // 0xf3..0xfa, 0x117 another's fall, drowning or lava.
    CHECK(count(0x10a) == 2);
    CHECK(count(0x149) == 2);
    CHECK(count(0x117) == 1);
    CHECK(count(0x11f) == 4); // every roll's two lines, ours or another's
    CHECK(count(0x116) == 2); // others' deaths, an NPC's too
    // BuildConsiderMessage's line: the con colour as RGB, no user colour.
    auto con = std::find_if(lines.begin(), lines.end(), [](const auto& line) { return line.text.starts_with("CON"); });
    REQUIRE(con != lines.end());
    CHECK(con->color == 0);
    CHECK(con->rgb != 0);
}

TEST_CASE("Chat colours: spell landings, bard songs and interruptions keep the original's colours") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    rig.chat();
    auto spells = std::make_shared<game::SpellTable>();
    auto record = [](std::uint32_t id, std::uint8_t skill) {
        std::vector<std::string> fields(237, "0");
        fields[0] = std::to_string(id);
        fields[1] = "Fixture spell";
        fields[4] = "CAST SELF";
        fields[5] = " CAST OTHER";
        fields[6] = "LANDED SELF";
        fields[7] = " LANDED OTHER";
        fields[83] = "1";
        fields[100] = std::to_string(skill);
        std::string text;
        for (const auto& field : fields) {
            if (!text.empty()) text += '^';
            text += field;
        }
        return text + '\n';
    };
    REQUIRE(spells->parse(record(10, 41) + record(11, 24)) == 2);
    rig.conn.set_spell_table_for_test(spells);
    auto bard = test::make_spawn("Bard", 103, 0, 1, -285, -148, 3.5f);
    bard.class_ = 8;
    rig.server.add_spawn(bard);
    rig.server.zone.send_reliable(net::encode(net::BeginCast{10, 103, 200}));
    net::CombatDamage hit;
    hit.target = 7; hit.source = 103; hit.type = 231; hit.spell_id = 10;
    rig.server.zone.send_reliable(net::encode(hit));
    rig.server.zone.send_reliable(net::encode(net::InterruptCast{103, 123, {}}));
    rig.server.zone.send_reliable(net::encode(net::InterruptCast{7, 123, {}}));
    rig.server.zone.send_reliable(net::encode(net::InterruptCast{0, 123, {}}));
    hit.spell_id = 11; hit.damage = 20;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.damage = -20;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.target = 101; hit.source = 7;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.source = 103;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.damage = 20; hit.source = 7;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.source = 103;
    rig.server.zone.send_reliable(net::encode(hit));
    hit.target = 7; hit.damage = 0;
    rig.server.zone.send_reliable(net::encode(hit));
    rig.server.chat("Marker", 8, "stock-spell-marker");
    std::vector<net::ChatEvent> lines;
    REQUIRE(rig.until([&] {
        auto batch = rig.chat();
        for (auto& line : batch) lines.push_back(std::move(line));
        return std::any_of(lines.begin(), lines.end(), [](const auto& line) {
            return line.text.find("stock-spell-marker") != std::string::npos;
        });
    }));
    auto count = [&](std::uint32_t color) {
        return std::count_if(lines.begin(), lines.end(), [&](const auto& line) { return line.color == color; });
    };
    for (const auto& line : lines) {
        CAPTURE(line.text);
        CHECK(line.color < 355);
    }
    CHECK(count(289) == 3); // every interruption, ours or another's: Spell Failures
    // The bard's cast line and the eight landings: no colour of their own (the spell channel's)
    CHECK(std::count_if(lines.begin(), lines.end(), [](const auto& line) {
              return line.color == 0 && (line.text.find("CAST") != std::string::npos ||
                                         line.text.find("LANDED") != std::string::npos);
          }) == 9);
}
