// Offline integration tests: a real GameConnection (world and zone sessions, the SOE layer under them) against the
// in-process mock EQEmu in tests/mock_server/. The scripts follow docs/protocol/rof2-packets.md section 1 and
// docs/protocol/session.md; where the client does something those documents do not settle, the test says so and
// docs/unknowns.md has the row.

#include <doctest/doctest.h>
#include <algorithm>
#include <chrono>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>

#include "seed_defaults.h"
#include "app/actions_ui.h"
#include "app/character_select.h"
#include "app/fast_camp_option.h"
#include "app/spawn_interaction.h"
#include "assets/character.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "game/coords.h"
#include "game/item_links.h"
#include "game/mechanics/sheet_builder.h"
#include "game/mounts.h"
#include "game/position_tracker.h"
#include "game/spawn_animation.h"
#include "game/spells.h"
#include "game/zoning.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/ability_packets.h"
#include "net/chat_server.h"
#include "net/directed_motion_packets.h"
#include "net/door_packets.h"
#include "net/group_packets.h"
#include "net/movement_packets.h"
#include "net/packet_io.h"
#include "net/player_packets.h"
#include "net/social_packets.h"
#include "net/precipitation_request.h"
#include "net/spell_packets.h"
#include "net/tribute_packets.h"
#include "platform/udp_socket.h"
#include "plugin/hooks.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

// True when `want` occurs in `log` in this order (other packets may sit between).
bool in_order(const std::vector<AppPacket>& log, std::initializer_list<Op> want) {
    auto it = want.begin();
    for (const auto& p : log)
        if (it != want.end() && from_wire(p.opcode) == *it) ++it;
    return it == want.end();
}

bool near(float a, float b, float eps = 0.2f) { return std::fabs(a - b) <= eps; }

AppPacket game_popup(bool buttons = true, std::uint32_t duration = 30000) {
    ByteWriter w;
    for (std::string_view text : {"Fixture popup", "Fixture question", "Accept", "Decline"}) {
        w.le(static_cast<std::uint32_t>(text.size() + 1));
        detail::write_cstring(w, text);
    }
    w.le<std::uint8_t>(buttons ? 1 : 0); w.le<std::uint8_t>(0);
    w.le(duration); w.le<std::uint32_t>(901); w.le<std::uint32_t>(902); w.le<std::uint32_t>(903);
    return make_packet(Op::OnLevelMessage, std::move(w));
}

} // namespace

// ---------------------------------------------------------------- world and zone-in

TEST_CASE("mock server: alternate player and target vitals coexist with standard totals") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto send = [&](std::uint16_t opcode, const auto&... values) {
        ByteWriter w;
        (w.le(values), ...);
        conn.receive_zone_packet_for_test(AppPacket(opcode, w.take()));
    };
    const auto own = conn.world().player_id;
    const auto me = static_cast<std::uint16_t>(own);
    const auto mob = std::ranges::find_if(conn.world().spawns, [&](const auto& entry) { return entry.first != own; });
    REQUIRE(mob != conn.world().spawns.end());
    const auto other = static_cast<std::uint16_t>(mob->first);
    send(0x14b8, me, 700, 1000);
    send(0x0f83, own, 610);
    send(0x7314, me, std::int8_t{55});
    CHECK(conn.player_status().hp == 610);
    CHECK(conn.player_status().max_hp == 1000);
    send(0x0698, me, 37, 300);
    send(0x31af, 0x12345678u, 38u);
    send(0x5f5e, me, std::int8_t{66});
    CHECK(conn.player_status().mana == 38);
    CHECK(conn.player_status().max_mana == 300);
    send(0x7eb5, me, 16, 999);
    send(0x133e, 0xaac144d0u, 9u);
    send(0x4a78, me, std::int8_t{77});
    CHECK(conn.player_status().endurance == 9);
    CHECK(conn.player_status().max_endurance == 999);

    send(0x14b8, other, 99, 300);
    CHECK(mob->second.hp_percent == 33);
    send(0x0f83, mob->first, 177);
    CHECK(mob->second.hp_percent == 59);
    send(0x7314, other, std::int8_t{12});
    CHECK(mob->second.hp_percent == 12);
    send(0x0698, other, 45, 150);
    CHECK(conn.group().mana_percent.at(other) == 30);
    send(0x5f5e, other, std::int8_t{20});
    CHECK(conn.group().mana_percent.at(other) == 20);
    send(0x7eb5, other, 200, 400);
    CHECK(conn.group().endurance_percent.at(other) == 50);
    send(0x4a78, other, std::int8_t{0});
    CHECK(conn.group().endurance_percent.at(other) == 0);
    send(0x14b8, other, 99, 0);
    CHECK_FALSE(mob->second.hp_known);
    send(0x133e, 4u);
    CHECK(conn.player_status().endurance == 9);

    conn.receive_zone_packet_for_test(AppPacket(0x551d));
    CHECK(conn.player_status().berserk);
    CHECK(conn.live_state().berserk);
    conn.receive_zone_packet_for_test(AppPacket(0x6dbc));
    CHECK_FALSE(conn.player_status().berserk);
    send(0x465b, 2, 7, 19);
    send(0x465b, 2, -1, 19);
    REQUIRE(conn.live_state().regen_divisors);
    CHECK(*conn.live_state().regen_divisors == std::array<std::int32_t, 3>{2, 7, 19});
    REQUIRE(conn.profile());
    const auto sheet = game::mechanics::build_sheet(*conn.profile(), conn.inventory(), conn.spell_state(),
                                                     conn.live_state());
    CHECK(sheet.fast_regen_hp_divisor == 2);
    CHECK(sheet.fast_regen_mana_divisor == 7);
    CHECK(sheet.fast_regen_endurance_divisor == 19);
}

TEST_CASE("mock server: sacrifice confirmation targets the player and replies once per choice") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto me = conn.world().player_id;
    auto offer = [&](std::uint32_t target) {
        ByteWriter w;
        w.le(123u);
        w.le(target);
        w.le(0u);
        return AppPacket(0x1821, w.take());
    };
    conn.receive_zone_packet_for_test(offer(me + 1));
    CHECK_FALSE(conn.confirmation());
    for (bool yes : {false, true}) {
        const auto count = MockEqServer::count(rig.server.zone_log, Op::Sacrifice);
        conn.receive_zone_packet_for_test(offer(me));
        conn.receive_zone_packet_for_test(offer(me));
        REQUIRE(conn.confirmation());
        CHECK(conn.confirmation()->id == kConfirmSacrifice);
        CHECK(conn.confirmation()->text.find("experience") != std::string::npos);
        conn.answer_confirmation(yes);
        CHECK_FALSE(conn.confirmation());
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::Sacrifice) == count + 1; }));
        const auto reply = std::ranges::find_if(rig.server.zone_log.rbegin(), rig.server.zone_log.rend(),
                                               [](const AppPacket& p) { return p.opcode == 0x1821; });
        REQUIRE(reply != rig.server.zone_log.rend());
        ByteReader body(reply->data);
        CHECK(body.le<std::uint32_t>() == 0);
        CHECK(body.le<std::uint32_t>() == me);
        CHECK(body.le<std::uint32_t>() == static_cast<std::uint32_t>(yes));
        CHECK(body.remaining() == 0);
    }
    conn.receive_zone_packet_for_test(offer(me));
    REQUIRE(conn.confirmation());
    conn.disconnect();
    CHECK_FALSE(conn.confirmation());
}

TEST_CASE("mock server: trap direction, lock and trap notices, skill reuse and feign result route to game state") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.chat();
    auto& conn = rig.conn;
    REQUIRE(conn.world().player());
    const auto position = conn.world().player()->position;
    ByteWriter direction;
    direction.f32(position.x);
    direction.f32(position.y + 50.f);
    conn.receive_zone_packet_for_test(AppPacket(0x04d6, direction.take()));
    const auto correction = conn.take_server_motion_correction();
    REQUIRE(correction);
    REQUIRE(correction->heading);
    CHECK((near(*correction->heading, 128.0f) || near(*correction->heading, 384.0f)));
    CHECK(conn.world().player()->position == position);
    for (auto id : {17u, 35u}) {
        ByteWriter notice;
        notice.le(id);
        conn.receive_zone_packet_for_test(AppPacket(0x02c6, notice.take()));
    }
    ByteWriter cooldown;
    cooldown.le(30u);
    cooldown.le(3u);
    conn.receive_zone_packet_for_test(AppPacket(0x728a, cooldown.take()));
    bool reuse_received = false;
    while (const auto p = conn.poll_ability_packet()) {
        if (p->opcode != 0x728a) continue;
        const auto reuse = decode_skill_reuse_update(*p);
        REQUIRE(reuse);
        CHECK(reuse->skill == 30);
        CHECK(reuse->seconds == 3);
        reuse_received = true;
    }
    CHECK(reuse_received);

    conn.set_auto_attack(true);
    ByteWriter feign;
    feign.le(conn.world().player_id);
    feign.le(0u);
    feign.zeros(4);
    conn.receive_zone_packet_for_test(AppPacket(0x52fa, feign.take()));
    CHECK_FALSE(conn.auto_attack());
    CHECK_FALSE(conn.player_status().dead);
    CHECK(MockEqServer::count(rig.server.zone_log, Op::FeignDeath) == 0);
    const auto messages = rig.chat();
    CHECK(std::ranges::count_if(messages, [](const ChatEvent& line) { return line.color == 0x10e; }) == 4);
}

TEST_CASE("mock server: binary spell definitions and replacement books refresh the spell state") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto table = std::make_shared<game::SpellTable>();
    const std::string empty_columns(235, '^');
    REQUIRE(table->parse("123^Previous Name" + empty_columns + "\n124^Kept Gem" + empty_columns + "\n") == 2);
    const auto old_crc = table->spell_crc(123);
    conn.set_spell_table_for_test(table);

    auto definitions = [](std::uint32_t embedded_id) {
        ByteWriter w;
        w.le(99u);
        w.le(1u);
        w.le(123u);
        w.f32(175.0f);
        w.zeros(0x28 - 4);
        w.le(340);
        w.zeros(0x174 - 0x2c);
        w.le(embedded_id);
        w.zeros(0x1d4 - 0x178);
        w.le(47);
        w.le(2);
        w.le(5);
        w.zeros(0x247 - 0x1e0);
        w.le(std::uint8_t{7});
        w.zeros(0x27a - 0x248);
        w.fixed_string("Changed Spell", 64);
        w.zeros(1261 - 0x2ba);
        return AppPacket(0x4fe6, w.take());
    };
    conn.receive_zone_packet_for_test(definitions(124));
    CHECK(conn.spell_table().find_by_name("Previous Name"));
    conn.receive_zone_packet_for_test(definitions(123));
    CHECK_FALSE(conn.spell_table().find_by_name("Previous Name"));
    const auto* spell = conn.spell_table().find_by_name("changed spell");
    REQUIRE(spell);
    CHECK(spell->id == 123);
    CHECK(spell->range == 175.0f);
    CHECK(spell->mana == 340);
    CHECK(spell->level_needed(1) == 7);
    CHECK(conn.spell_table().by_group_and_rank(47, 2, 5, false) == spell);
    CHECK(conn.spell_table().spell_crc(123) != old_crc);

    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 123, kMemMemorize, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 124, kMemMemorize, 0}));
    REQUIRE(conn.spell_state().gems[0].spell == 123);
    REQUIRE(conn.spell_state().gems[1].spell == 124);
    auto book = [](std::uint32_t mode) {
        ByteWriter w;
        w.le(0u);
        w.le(123u);
        w.le(mode);
        for (int i = 0; i < 720; ++i) w.le(i == 719 ? 124u : game::kNoSpell);
        return AppPacket(0x4101, w.take());
    };
    conn.receive_zone_packet_for_test(book(3));
    CHECK(conn.spell_state().gems[0].spell == game::kNoSpell);
    CHECK(conn.spell_state().gems[1].spell == 124);
    CHECK(conn.spell_state().book[719] == 124);
    REQUIRE(conn.profile());
    CHECK(conn.profile()->spell_book[719] == 124);
    conn.receive_zone_packet_for_test(book(0));
    CHECK(conn.spell_state().gems[1].spell == game::kNoSpell);
    conn.disconnect();
    CHECK(conn.spell_table().find_by_name("Previous Name"));
    CHECK_FALSE(conn.spell_table().find_by_name("Changed Spell"));
}

TEST_CASE("mock server: identity prompts, character preview and matching character replies") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_character_select());
    ByteWriter creation;
    creation.le<std::uint32_t>(4);
    creation.fixed_string("Help", 4);
    for (int i = 1; i < 16; ++i) creation.le<std::uint32_t>(0);
    server.world.send_reliable(AppPacket(0x03d9, creation.take()));
    REQUIRE(rig.until([&] { return conn.service_endpoint_text()[0] == "Help"; }));
    CHECK(conn.service_endpoint_text()[15].empty());
    server.world.send_reliable(AppPacket(0x03d9, std::vector<std::byte>(11)));

    auto gender = [](std::uint32_t id, std::string_view name, std::uint8_t value) {
        ByteWriter w;
        w.le(id);
        w.fixed_string(name, 64);
        w.le(value);
        return AppPacket(0x2807, w.take());
    };
    const auto roster_serial = conn.characters_serial();
    server.world.send_reliable(gender(0, "Gennro", 1));
    REQUIRE(rig.until([&] { return conn.characters_serial() != roster_serial; }));
    CHECK(conn.characters()[0].gender == 1);
    CHECK(conn.service_endpoint_text()[0] == "Help");
    conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::InZone));
    REQUIRE(conn.profile());
    const auto own = conn.world().player_id;
    server.zone.send_reliable(gender(own, "", 1));
    REQUIRE(rig.until([&] { return conn.profile()->gender == 1; }));
    REQUIRE(conn.world().player());
    CHECK(conn.world().player()->gender == 1);

    auto title = [](std::string_view name) {
        ByteWriter w;
        w.fixed_string(name, 64);
        w.zeros(64);
        w.fixed_string("Skilled", 68);
        w.le<std::uint32_t>(1);
        return AppPacket(0x207d, w.take());
    };
    server.zone.send_reliable(title("Different"));
    server.zone.send_reliable(gender(own, "Different", 0));
    server.zone.send_reliable(encode_character_time({"Different", "Asker", 0, 0}));
    server.zone.send_reliable(encode_character_time({"Gennro", "Asker", 0, 0}));
    auto replies = [&](std::uint16_t opcode) {
        return std::ranges::count_if(server.zone_log, [=](const AppPacket& p) { return p.opcode == opcode; });
    };
    REQUIRE(rig.until([&] { return replies(0x0522) == 1; }));
    CHECK(conn.profile()->character_title.empty());
    CHECK(conn.profile()->gender == 1);
    server.zone.send_reliable(title("Gennro"));
    REQUIRE(rig.until([&] { return conn.profile()->character_title == "Skilled"; }));
    const auto time_packet = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return p.opcode == 0x0522; });
    auto time = decode_character_time(*time_packet);
    REQUIRE(time);
    CHECK(time->target == "Asker");
    CHECK(time->requester == "Gennro");
    CHECK(time->birthday == conn.profile()->birthday);
    CHECK(time->minutes == conn.profile()->time_played_min);

    for (const auto [opcode, approve] :
         {std::pair<std::uint16_t, bool>{0x69e6, true}, {0x4013, false}}) {
        ByteWriter w;
        w.fixed_string("Before", 64);
        w.fixed_string("Handle", 32);
        w.fixed_string("After", 64);
        w.le<std::uint32_t>(1);
        w.le<std::uint32_t>(1);
        w.zeros(68);
        auto data = w.take();
        server.zone.send_reliable(AppPacket(opcode, data));
        REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
        CHECK(conn.confirmation()->text.find("After") != std::string::npos);
        conn.answer_confirmation(approve);
        REQUIRE(rig.until([&] { return replies(opcode) == 1; }));
        data[232] = approve ? std::byte{1} : std::byte{0};
        const auto it = std::ranges::find_if(server.zone_log, [=](const AppPacket& p) { return p.opcode == opcode; });
        CHECK(it->data == data);
    }

    ByteWriter ranks;
    ranks.le<std::uint32_t>(2);
    for (const auto [threshold, label] : {std::pair{10u, "Trained"}, {20u, "Advanced"}}) {
        ranks.le<std::uint32_t>(5);
        ranks.le(threshold);
        const std::string_view text(label);
        ranks.fixed_string(text, text.size() + 1);
    }
    server.zone.send_reliable(AppPacket(0x100e, ranks.take()));
    server.zone.send_reliable(AppPacket(0x40b1));
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->id == kConfirmCharacterFallback);
    CHECK(conn.confirmation()->timeout_ms == 6000);
    CHECK(conn.confirmation()->ok_only);
    CHECK(conn.skill_rank_text(5, 9).empty());
    CHECK(conn.skill_rank_text(5, 19) == "Trained");
    CHECK(conn.skill_rank_text(5, 20) == "Advanced");
    conn.disconnect();
    CHECK_FALSE(conn.confirmation());
    CHECK(conn.skill_rank_text(5, 20).empty());
}

TEST_CASE("mock server: race change options, reminder and authoritative results") {
    ScratchDir directory("race_change");
    auto connection_options = quick_options();
    connection_options.profile_id = "race-fixture";
    connection_options.servers_dir = directory.path();
    Rig rig(MockConfig::standard(), connection_options);
    auto& conn = rig.conn;
    auto& server = rig.server;
    const auto preferences = character_files(connection_options.profile_id, server.ticket().server_name, "Gennro",
                                             directory.path()).options_ini();
    IniFile ini;
    ini.set_int("Preferences", "DisableRaceChangeReminder", 1);
    REQUIRE(ini.save(preferences));
    REQUIRE(rig.to_zone());
    auto sent = [&](std::uint16_t opcode) {
        return std::ranges::count_if(server.zone_log, [=](const AppPacket& p) { return p.opcode == opcode; });
    };
    REQUIRE(rig.until([&] { return sent(0x754e) == 1; }));
    CHECK(std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return p.opcode == 0x754e; })->data.empty());

    REQUIRE(conn.profile());
    const auto before = conn.profile()->race;
    auto entitled = *conn.profile();
    entitled.expansions = 0x40;
    conn.set_profile_for_test(entitled);
    REQUIRE(conn.race_change().reminder_disabled);
    server.zone.send_reliable(AppPacket(0x19e9));
    ByteWriter options;
    options.le<std::uint8_t>(0);
    options.le<std::uint32_t>(1);
    options.zeros(60);
    options.le<std::uint32_t>(3);
    for (auto cls : {static_cast<std::uint32_t>(conn.profile()->class_), 99u}) {
        for (auto word : {0x40u, 128u, cls, 396u, 0u, 24u}) options.le(word);
    }
    for (auto word : {0x80u, 130u, static_cast<std::uint32_t>(conn.profile()->class_), 396u, 0u, 24u}) options.le(word);
    auto data = options.take();
    server.zone.send_reliable(AppPacket(0x4f2b, data));
    REQUIRE(rig.until([&] { return conn.race_change().received; }));
    CHECK_FALSE(conn.race_change().open);
    REQUIRE(conn.race_change().choices.size() == 3);
    CHECK(conn.race_change_option_available(0));
    CHECK_FALSE(conn.race_change_option_available(1));
    CHECK_FALSE(conn.race_change_option_available(2));

    server.zone.send_reliable(AppPacket(0x2105));
    REQUIRE(rig.until([&] { return conn.race_change().open; }));
    CHECK_FALSE(conn.race_change().reminder_disabled);
    REQUIRE(ini.load(preferences));
    CHECK(ini.get_int("Preferences", "DisableRaceChangeReminder", -1) == 0);
    conn.ask_disable_race_reminder();
    REQUIRE(conn.confirmation());
    conn.answer_confirmation(true);
    CHECK(conn.race_change().reminder_disabled);
    CHECK_FALSE(conn.race_change().open);
    conn.send_command("/racechange");
    CHECK(conn.race_change().open);
    CHECK_FALSE(conn.select_race_change_option(2));
    CHECK_FALSE(conn.select_race_change_option(4));
    REQUIRE(conn.select_race_change_option(0));
    conn.request_race_change_confirmation();
    REQUIRE(conn.confirmation());
    conn.answer_confirmation(false);
    CHECK_FALSE(conn.race_change().pending);
    CHECK(sent(0x6995) == 0);
    conn.request_race_change_confirmation();
    REQUIRE(conn.confirmation());
    auto unavailable = entitled;
    unavailable.expansions = 0;
    conn.set_profile_for_test(unavailable);
    conn.answer_confirmation(true);
    CHECK_FALSE(conn.race_change().pending);
    conn.set_profile_for_test(entitled);
    conn.request_race_change_confirmation();
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return sent(0x6995) == 1; }));
    CHECK(conn.race_change().pending);
    CHECK(conn.profile()->race == before);
    const auto request = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return p.opcode == 0x6995; });
    ByteReader r(request->data);
    CHECK(r.le<std::uint32_t>() == 128);
    CHECK(r.le<std::uint32_t>() == 396);
    CHECK(r.le<std::uint32_t>() == 24);
    CHECK(r.le<std::uint32_t>() == 0);

    ByteWriter refusal;
    refusal.le<std::uint32_t>(0xffffffffu);
    server.zone.send_reliable(AppPacket(0x6995, refusal.take()));
    REQUIRE(rig.until([&] { return !conn.race_change().pending; }));
    CHECK(conn.race_change().open);
    CHECK(conn.profile()->race == before);
    conn.request_race_change_confirmation();
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return sent(0x6995) == 2; }));
    server.zone.send_reliable(AppPacket(0x6995, std::vector<std::byte>(3)));
    ByteWriter applied;
    for (auto word : {128u, 396u, 24u, 3u}) applied.le(word);
    server.zone.send_reliable(AppPacket(0x6995, applied.take()));
    REQUIRE(rig.until([&] { return conn.profile()->race == 128; }));
    CHECK(conn.profile()->deity == 396);
    // Handle_RaceChangeResult @0x4ba750: the heritage (+12) and SetBindZoneID(0, 202).
    CHECK(conn.profile()->drakkin_heritage == 3);
    REQUIRE_FALSE(conn.profile()->binds.empty());
    CHECK(conn.profile()->binds[0].zone_id == 202);
    CHECK(conn.world().player()->appearance.drakkin_heritage == 3);
    REQUIRE(conn.world().player());
    CHECK(conn.world().player()->race == 128);
    CHECK(conn.characters()[0].race == 128);
    CHECK_FALSE(conn.race_change().open);
}

namespace {

void check_full_zone_in(Rig& rig) {
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    CHECK(conn.error().empty());

    // World: OP_SendLoginInfo first, with the ticket's account id as text and the key; then the three checksum
    // packets and the character-create table request once the list is in (docs/protocol/rof2-packets.md, World).
    REQUIRE(server.login_infos.size() == 1);
    CHECK(server.login_infos[0].account_id == "77");
    CHECK(server.login_infos[0].session_key == "ABCDEFGHIJ");
    CHECK_FALSE(server.login_infos[0].zoning);
    REQUIRE_FALSE(server.world_log.empty());
    CHECK(from_wire(server.world_log[0].opcode) == Op::SendLoginInfo);
    CHECK(server.world_log[0].data.size() == kLoginInfoSize);
    for (Op crc : {Op::World_Client_CRC1, Op::World_Client_CRC2, Op::World_Client_CRC3})
        CHECK(MockEqServer::count(server.world_log, crc) >= 1);
    CHECK(in_order(server.world_log, {Op::SendLoginInfo, Op::World_Client_CRC1, Op::EnterWorld}));
    REQUIRE(conn.characters().size() == 1);
    CHECK(conn.characters()[0].name == "Gennro");
    CHECK(conn.characters()[0].level == 50);
    CHECK(conn.characters()[0].zone == 2);

    // Zone: OP_ZoneEntry (76 bytes, the character's name), then the client's own requests in the documented order.
    REQUIRE_FALSE(server.zone_log.empty());
    CHECK(from_wire(server.zone_log[0].opcode) == Op::ZoneEntry);
    CHECK(server.zone_log[0].data.size() == kZoneEntryRequestSize);
    auto entry = decode_zone_entry_request(server.zone_log[0]);
    REQUIRE(entry);
    CHECK(entry->name == "Gennro");
    CHECK(in_order(server.zone_log, {Op::ZoneEntry, Op::ReqClientSpawn, Op::SendExpZonein, Op::WorldObjectsSent,
                                     Op::ClientReady}));
    CHECK(MockEqServer::count(server.zone_log, Op::ReqClientSpawn) == 1);
    CHECK(MockEqServer::count(server.zone_log, Op::SendExpZonein) == 1);
    CHECK(MockEqServer::count(server.zone_log, Op::WorldObjectsSent) == 1);
    CHECK(MockEqServer::count(server.zone_log, Op::ClientReady) == 1);
    CHECK(server.zone_entries == 1);

    // Own character: the profile, own spawn and HP.
    REQUIRE(conn.profile());
    CHECK(conn.profile()->name == "Gennro");
    CHECK(conn.profile()->zone_id == 2);
    CHECK(conn.profile()->cur_hp == 4321);
    CHECK(conn.profile()->trailing_bytes == 0);
    CHECK(conn.world().player_id == 7);
    CHECK(conn.player_status().level == 50);
    // OP_HPUpdate after OP_ClientReady carries the maxima the profile lacks.
    CHECK(rig.until([&] { return conn.player_status().max_hp == 5000; }));
    CHECK(conn.player_status().hp == 4321);

    // Spawns: our own and the zone's two, at their server coordinates swapped into world x/y (game/coords.h).
    const auto& spawns = conn.world().spawns;
    CHECK(spawns.size() == 3);
    REQUIRE(spawns.count(7));
    REQUIRE(spawns.count(101));
    REQUIRE(spawns.count(102));
    CHECK(spawns.at(101).name == "a_rat001");
    CHECK(spawns.at(101).is_npc);
    CHECK(spawns.at(101).race == 54);
    CHECK(near(spawns.at(101).position.x, -140.0f));
    CHECK(near(spawns.at(101).position.y, -300.0f));
    CHECK(near(spawns.at(101).position.z, 3.0f));
    CHECK(spawns.at(102).name == "Guard_Bob");
    CHECK_FALSE(spawns.at(7).is_npc);
    CHECK(near(spawns.at(7).position.x, -148.0f));
    CHECK(near(spawns.at(7).position.y, -285.0f));

    // Zone data: OP_NewZone, OP_TimeOfDay, zone points, and the zone to load.
    REQUIRE(conn.zone_info());
    CHECK(conn.zone_info()->zone_short_name == "qeynos2");
    CHECK(conn.zone_info()->zone_long_name == "North Qeynos");
    CHECK(conn.zone_id() == 2);
    CHECK(conn.world().zone_short_name == "qeynos2");
    CHECK(conn.take_zone_to_load() == std::optional<std::string>("qeynos2"));
    CHECK_FALSE(conn.take_zone_to_load().has_value());
    REQUIRE(conn.time_of_day());
    CHECK(conn.time_of_day()->hour == 12);
    REQUIRE(conn.zone_points().size() == 1);
    CHECK(conn.zone_points()[0].zone_id == 1);

    // Inventory from OP_CharInventory.
    const auto* sword = conn.inventory().at(ItemSlot::possessions(13));
    REQUIRE(sword);
    CHECK(sword->name == "Short Sword");
    CHECK(sword->id == 1001);
    const auto* rations = conn.inventory().at(ItemSlot::possessions(23));
    REQUIRE(rations);
    CHECK(rations->stack_count == 5);
    // Food and drink from the profile, before any OP_Stamina.
    CHECK(conn.spell_state().hunger == 5999);
    CHECK(conn.spell_state().thirst == 6000);

    // docs/protocol/rof2-packets.md (World): the checksums, then OP_WorldClientReady once (DoCharacterSelection);
    // OP_WorldComplete after OP_ZoneServerInfo, and the zone is connected after world dropped the link.
    CHECK(MockEqServer::count(server.world_log, Op::WorldClientReady) == 1);
    CHECK(in_order(server.world_log, {Op::World_Client_CRC3, Op::WorldClientReady, Op::EnterWorld, Op::WorldComplete}));
    // The membership world sent (EQEmu: gold, 25 entries of which the original keeps 22) and its feature table.
    REQUIRE(conn.membership());
    CHECK(conn.membership()->level == 2);
    CHECK(conn.membership()->races == 0x1ffffu);
    CHECK(conn.membership()->entries.size() == kMembershipEntryCap);
    REQUIRE(conn.membership_details());
    CHECK(conn.membership_details()->settings.size() == 66);
    CHECK(conn.membership_details()->classes.size() == 1);
    // The tribute lists are asked for on the first zone-in: personal, then guild (not in a guild here), then the
    // client spawn (ProcessGame, then DoMainLoop).
    CHECK(MockEqServer::count(server.zone_log, Op::SendTributes) == 1);
    CHECK(MockEqServer::count(server.zone_log, Op::RequestGuildTributes) == 1);
    CHECK(in_order(server.zone_log, {Op::UpdateAA, Op::SendTributes, Op::RequestGuildTributes, Op::ReqClientSpawn}));

    // The MOTD and the zone message reached the chat window.
    auto lines = rig.chat();
    CHECK(has_line(lines, "Welcome to the mock server."));
    CHECK(has_line(lines, "You have entered North Qeynos."));
}

} // namespace

TEST_CASE("mock server: world auth, character select and zone-in, with the original's session timers") {
    // The only test that keeps the default SessionOptions: 150 ms multi-buffer hold, 20 ms service pass.
    Rig rig(MockConfig::standard(), ConnectionOptions{});
    check_full_zone_in(rig);
}

TEST_CASE("mock server: delete dispatch checks the confirmed character and roster again") {
    auto config = MockConfig::standard();
    config.characters.push_back(config.characters.front());
    config.characters.back().name = "Beryl";
    Rig rig(std::move(config));
    REQUIRE(rig.to_character_select());
    auto& conn = rig.conn;
    REQUIRE(conn.characters().size() == 2);
    ui::CharacterSelectView v;
    v.server_name = "World One";
    v.roster = conn.characters_serial();
    v.characters.resize(2);
    v.characters[0].name = "Gennro";
    v.characters[1].name = "Beryl";
    v.selected = 0;
    v.confirmed = v.choice();
    v.selected = 1;
    CHECK_FALSE(app::delete_confirmed_character(conn, v));
    v.selected = 0;
    std::swap(v.characters[0], v.characters[1]);
    CHECK_FALSE(app::delete_confirmed_character(conn, v));
    std::swap(v.characters[0], v.characters[1]);
    v.server_name = "World Two";
    CHECK_FALSE(app::delete_confirmed_character(conn, v));
    v.server_name = "World One";
    rig.server.world.send_reliable(encode(conn.characters()));
    REQUIRE(rig.until([&] { return conn.characters_serial() != v.roster; }));
    v.roster = conn.characters_serial();
    CHECK_FALSE(app::delete_confirmed_character(conn, v));
    CHECK(MockEqServer::count(rig.server.world_log, Op::DeleteCharacter) == 0);
    v.confirmed = v.choice();
    REQUIRE(app::delete_confirmed_character(conn, v));
    REQUIRE(rig.until([&] { return conn.characters().size() == 1; }));
    CHECK(conn.characters().front().name == "Beryl");
    CHECK(MockEqServer::count(rig.server.world_log, Op::DeleteCharacter) == 1);
}

TEST_CASE("mock server: the advertised character limit gates creation until the roster shrinks") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_character_select());
    REQUIRE(conn.characters().size() == 1);
    CHECK(conn.has_character_slot());

    std::vector<std::byte> limit(12);
    limit[0] = std::byte{1};
    server.world.send_reliable(AppPacket(0x5475, std::move(limit)));
    REQUIRE(rig.until([&] { return !conn.has_character_slot(); }));

    conn.create_character("Newname", {});
    CHECK(conn.state() == ConnectionState::CharacterSelect);
    CHECK(conn.error() == "This account has reached its character limit.");

    server.world.send_reliable(AppPacket(0x5475, {std::byte{2}, std::byte{0}, std::byte{0}}));
    const auto serial = conn.characters_serial();
    server.world.send_reliable(encode(conn.characters()));
    REQUIRE(rig.until([&] { return conn.characters_serial() != serial; }));
    CHECK_FALSE(conn.has_character_slot());

    conn.delete_character("Gennro");
    REQUIRE(rig.until([&] { return conn.characters().empty(); }));
    REQUIRE(conn.has_character_slot());
    CHECK(MockEqServer::count(server.world_log, Op::ApproveName) == 0);
    conn.create_character("Newname", {});
    REQUIRE(rig.until([&] { return MockEqServer::count(server.world_log, Op::ApproveName) == 1; }));
}

TEST_CASE("mock server: extended spell capability is ready before ZoneEntry only for compatible data and an opt-in") {
    struct Extension final : game::ServerExtension {
        std::uint32_t limit = 90000;
        bool identified = false;
        std::uint32_t spell_id_limit(const GameConnection&) const override { return identified ? limit : 0; }
    };
    auto extension = std::make_shared<Extension>();
    plugin::Hooks hooks;
    const auto owner = hooks.new_owner("spell capability test");
    auto options = quick_options();
    options.hooks = &hooks;
    options.plugins = extension;
    Rig rig(MockConfig::standard(), std::move(options));
    hooks.on_packet(owner, plugin::Stream::World, plugin::Direction::In, to_wire(Op::LogServer), [&](AppPacket&) {
        extension->identified = true;
        return plugin::Flow::Continue;
    });
    std::uint32_t outgoing_limit = 0;
    bool outgoing_ready = false;
    hooks.on_packet(owner, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::ZoneEntry), [&](AppPacket&) {
        outgoing_limit = rig.conn.spell_id_limit();
        outgoing_ready = rig.conn.spell_data_ready();
        return plugin::Flow::Continue;
    });

    const auto path = rig.dir.path() / "spells_us.txt";
    std::string fields = "^Fixture Proc";
    for (int column = 2; column < 237; ++column) fields += "^0";
    auto write_spell_file = [&](std::uint32_t id, bool duplicate) {
        std::ofstream file(path, std::ios::binary);
        file << id << fields << '\n';
        if (duplicate) file << id << fields << '\n';
        file.close();
        rig.game.rescan();
        rig.conn.reload_game_files();
    };
    std::uint32_t id = 70000;
    bool expect_ready = false;
    bool duplicate = false;
    std::filesystem::create_directory(rig.dir.path() / "Resources");
    std::ofstream(rig.dir.path() / "Resources/SpellRequirementAssociations.txt") << "test associations\n";
    SUBCASE("selected with compatible data") { expect_ready = true; }
    SUBCASE("selected with duplicate records") { duplicate = true; }
    SUBCASE("selected with a limit below a loaded ID") { extension->limit = 60000; }
    SUBCASE("selected with stock-only data") { id = 1234; }
    SUBCASE("no extension requests a limit") { extension->limit = 0; }
    write_spell_file(id, duplicate);
    REQUIRE(rig.conn.spell_table().get(id));
    CHECK(rig.conn.spell_id_limit() == game::kRof2StockMaxSpellId);
    CHECK_FALSE(rig.conn.spell_data_ready());

    REQUIRE(rig.to_zone());
    CHECK(outgoing_limit == (expect_ready ? extension->limit : game::kRof2StockMaxSpellId));
    CHECK(outgoing_ready == expect_ready);
    REQUIRE_FALSE(rig.server.zone_log.empty());
    ZoneEntryRequest stock_entry;
    stock_entry.name = "Gennro";
    stock_entry.spell_crc = rig.conn.spell_table().file_crc();
    stock_entry.spell_assoc_crc = rig.conn.spell_table().assoc_file_crc();
    CHECK(from_wire(rig.server.zone_log.front().opcode) == Op::ZoneEntry);
    CHECK(rig.server.zone_log.front().data == encode(stock_entry).data);

    if (expect_ready) {
        write_spell_file(70000, true);
        CHECK(rig.conn.spell_id_limit() == extension->limit);
        CHECK_FALSE(rig.conn.spell_data_ready());
        write_spell_file(70000, false);
        CHECK(rig.conn.spell_data_ready());
    } else {
        // A later file can replace local spell data but cannot change an existing stream's capability.
        write_spell_file(70000, false);
        CHECK(rig.conn.spell_id_limit() == game::kRof2StockMaxSpellId);
        CHECK_FALSE(rig.conn.spell_data_ready());
    }
    rig.conn.disconnect();
    CHECK(rig.conn.spell_id_limit() == game::kRof2StockMaxSpellId);
    CHECK_FALSE(rig.conn.spell_data_ready());
    CHECK(rig.conn.spell_table().get(70000));
}

TEST_CASE("mock server: a zone address outside EnterWorld is ignored; the next enter world still zones in") {
    Rig rig;
    REQUIRE(rig.to_character_select());
    rig.chat();
    rig.server.world.send_reliable(encode(ZoneServerInfo{"127.0.0.1", rig.server.zone.port()}));
    ByteWriter marker; // reliable delivery is in order: once this line shows, the address has been handled
    detail::write_cstring(marker, "marker");
    rig.server.world.send_reliable(make_packet(Op::MOTD, std::move(marker)));
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& l : rig.chat()) lines.push_back(std::move(l));
        return has_line(lines, "marker");
    }));
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(MockEqServer::count(rig.server.world_log, Op::WorldComplete) == 0);
    CHECK(rig.server.zone_log.empty());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::InZone));
}

TEST_CASE("mock server: a session key too long for OP_SendLoginInfo fails the world login, nothing sent") {
    Rig rig;
    auto ticket = rig.server.ticket();
    ticket.session_key = std::string(61, 'K'); // "77\0" + 61 + "\0" is 65 bytes: one too many
    rig.conn.start(ticket);
    REQUIRE(rig.until_state(net::ConnectionState::Disconnected));
    CHECK(rig.conn.error().find("session key is too long") != std::string::npos);
    rig.run_for(50ms);
    CHECK(rig.server.login_infos.empty());
}

TEST_CASE("mock server: an alternate world authentication notice ends the attempted login") {
    plugin::Hooks hooks;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(Op::SendCharInfo),
                    [](AppPacket&) { return plugin::Flow::Drop; });
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    std::uint16_t opcode = 0;
    std::string error;
    SUBCASE("character still in world") {
        opcode = kOpCharacterStillInZone;
        error = "still in the world";
    }
    SUBCASE("invalid world login") {
        opcode = kOpWorldInvalidLogin;
        error = "rejected your login";
    }
    rig.conn.start(rig.server.ticket());
    REQUIRE(rig.until([&] { return !rig.server.login_infos.empty(); }));
    REQUIRE(rig.conn.state() == ConnectionState::WorldAuth);
    rig.server.world.send_reliable(AppPacket(opcode));
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(rig.conn.error().find(error) != std::string::npos);
    CHECK(rig.server.zone_entries == 0);
}

TEST_CASE("mock server: alternate zone admission notices leave character selection usable") {
    plugin::Hooks hooks;
    bool hold_address = true;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(Op::ZoneServerInfo),
                    [&](AppPacket&) { return hold_address ? plugin::Flow::Drop : plugin::Flow::Continue; });
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1; }));
    AppPacket notice;
    std::string error;
    SUBCASE("level too high") {
        notice = AppPacket(kOpEntryLevelTooHigh);
        error = "level";
    }
    SUBCASE("character inaccessible") {
        notice = AppPacket(kOpEntryCharacterInaccessible);
        error = "inaccessible";
    }
    SUBCASE("race unavailable after an interim notice") {
        ByteWriter status;
        status.le<std::uint32_t>(1);
        rig.server.world.send_reliable(AppPacket(kOpEntryRaceUnavailable, status.take()));
        REQUIRE(rig.until([&] { return rig.conn.status() == "Waiting for the selected zone"; }));
        CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
        notice = AppPacket(kOpEntryRaceUnavailable, std::vector<std::byte>(4));
        error = "expansion";
    }
    rig.server.world.send_reliable(notice);
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    CHECK(rig.conn.error().find(error) != std::string::npos);
    CHECK(rig.server.zone_entries == 0);
    hold_address = false;
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::InZone));
}

TEST_CASE("mock server: a pending world zone assignment replays EnterWorld after the matching response") {
    plugin::Hooks hooks;
    bool hold_address = true;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(Op::ZoneServerInfo),
                    [&](AppPacket&) { return hold_address ? plugin::Flow::Drop : plugin::Flow::Continue; });
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro", true);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1; }));
    ByteWriter assignment;
    assignment.le<std::uint16_t>(2);
    assignment.le<std::uint16_t>(7);
    rig.server.world.send_reliable(AppPacket(kOpPendingZoneAssignment, assignment.take()));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::ZoneChange) == 1; }));
    const auto& sent = rig.server.world_log.back();
    REQUIRE(is_op(sent, Op::ZoneChange));
    auto change = decode_zone_change(sent);
    REQUIRE(change);
    CHECK(change->zone_id == 2);
    CHECK(change->instance_id == 7);
    CHECK(change->zone_reason == 0xffffffffu);
    change->instance_id = 8;
    change->success = 1;
    rig.server.world.send_reliable(encode(*change));
    rig.run_for(20ms);
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1);
    change->instance_id = 7;
    hold_address = false;
    rig.server.world.send_reliable(encode(*change));
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 2);
    for (const auto& p : rig.server.world_log) {
        if (!is_op(p, Op::EnterWorld)) continue;
        auto entry = decode_enter_world(p);
        REQUIRE(entry);
        CHECK(entry->name == "Gennro");
        CHECK(entry->return_home == 0x101);
    }
}

TEST_CASE("mock server: quitting character selection notifies World before closing") {
    Rig rig;
    REQUIRE(rig.to_character_select());
    std::thread quit([&] { rig.conn.quit_character_select(); });
    const bool received = test::pump([&] { rig.server.poll(); }, [&] {
        return rig.server.world.client_disconnected() && std::ranges::any_of(rig.server.world_log, [](const AppPacket& p) {
            return p.opcode == kOpQuitCharacterSelect && p.data.empty();
        });
    });
    quit.join();
    CHECK(received);
    CHECK(rig.conn.state() == ConnectionState::Disconnected);
}

TEST_CASE("mock server: the same zone-in with the zone stream compressed and XORed") {
    // EQEmu may compress the zone stream (Network:CompressZoneStream); the profile alone is ~25 KB, so this also
    // reassembles dozens of compressed fragments.
    MockConfig config = MockConfig::standard();
    config.zone_params.passes = {soe::EncodePass::Compression, soe::EncodePass::Xor};
    Rig rig(std::move(config));
    check_full_zone_in(rig);
}

TEST_CASE("mock server: an alternate zone transfer uses the normal zone-change path") {
    Rig rig;
    REQUIRE(rig.to_zone());
    std::uint16_t zone = 0, instance = 0;
    bool same_zone = false;
    SUBCASE("refused move to another zone") {
        zone = 1;
        instance = 7;
        rig.server.zone_change_answers = {-2};
    }
    SUBCASE("accepted move to the current zone") {
        same_zone = true;
        zone = rig.conn.zone_id();
        instance = rig.conn.zone_instance();
        rig.server.zone_def(zone).start_heading = 192.0f;
        rig.server.zone.send_reliable(AppPacket(kOpAccountSessionKick));
        REQUIRE(rig.until([&] { return rig.conn.confirmation() && rig.conn.confirmation()->id == kConfirmAccountSessionKick; }));
    }
    ByteWriter transfer;
    transfer.le(zone);
    transfer.le(instance);
    transfer.zeros(4);
    transfer.f32(11.0f);
    transfer.f32(22.0f);
    transfer.f32(33.0f);
    transfer.f32(44.0f);
    transfer.le<std::uint32_t>(9);
    AppPacket request(kOpZoneTransfer, transfer.take());
    auto truncated = request;
    truncated.data.pop_back();
    rig.server.zone.send_reliable(truncated);
    rig.server.zone.send_reliable(request);
    rig.server.zone.send_reliable(request);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::ZoneChange) == 1; }));
    const auto sent = std::ranges::find_if(rig.server.zone_log, [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(sent != rig.server.zone_log.end());
    auto change = decode_zone_change(*sent);
    REQUIRE(change);
    CHECK(change->char_name == "Gennro");
    CHECK(change->zone_id == zone);
    CHECK(change->instance_id == instance);
    CHECK(change->unknown068 == 0xffffffffu);
    CHECK(change->unknown072 == 0xffffffffu);
    CHECK(change->y == 11.0f);
    CHECK(change->x == 22.0f);
    CHECK(change->z == 33.0f);
    CHECK(change->zone_reason == 9);
    if (same_zone) {
        rig.conn.answer_confirmation(true);
        REQUIRE(rig.until([&] {
            return rig.server.zone_entries == 2 && rig.conn.state() == ConnectionState::InZone;
        }));
        CHECK(rig.server.own_delete_spawns == 1);
        CHECK(rig.conn.zone_id() == zone);
        CHECK(rig.conn.zone_instance() == instance);
        CHECK(near(rig.conn.player_heading(), 192.0f));
        CHECK_FALSE(rig.conn.confirmation());
        CHECK_FALSE(std::ranges::any_of(rig.server.zone_log, [](const AppPacket& p) { return p.opcode == kOpAccountSessionKick; }));
    } else {
        REQUIRE(rig.until([&] { return !rig.conn.zone_change_pending(); }));
    }
    CHECK(rig.conn.state() == ConnectionState::InZone);
    CHECK(MockEqServer::count(rig.server.zone_log, Op::ZoneChange) == 1);
}

TEST_CASE("mock server: zone session notices preserve or end the current zone as appropriate") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.server.zone.send_reliable(AppPacket(kOpZonePlayerRejected));
    rig.server.zone.send_reliable(AppPacket(kOpZoneAddPlayerRejected));
    rig.run_for(25ms);
    CHECK(rig.conn.state() == ConnectionState::InZone);
    std::uint16_t notice = 0;
    SUBCASE("zone disconnect") { notice = kOpZoneDisconnect; }
    SUBCASE("server logout") { notice = kOpLogoutPlayer; }
    rig.server.zone.send_reliable(AppPacket(notice));
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    REQUIRE(rig.conn.camped_out());
    CHECK(*rig.conn.camped_out() == 0);
    CHECK_FALSE(rig.conn.link_death());
    REQUIRE(rig.to_character_select());
    REQUIRE(rig.conn.characters().size() == 1);
    CHECK(rig.conn.characters().front().name == "Gennro");
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::InZone));
}

TEST_CASE("mock server: a same-account session kick requires consent on the current zone link") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.server.zone.send_reliable(AppPacket(kOpAccountSessionKick, {std::byte{0}}));
    rig.run_for(25ms);
    CHECK_FALSE(rig.conn.confirmation());
    rig.server.zone.send_reliable(AppPacket(kOpAccountSessionKick));
    rig.server.zone.send_reliable(AppPacket(kOpAccountSessionKick));
    REQUIRE(rig.until([&] { return rig.conn.confirmation() && rig.conn.confirmation()->id == kConfirmAccountSessionKick; }));
    bool allow = false;
    SUBCASE("yes") { allow = true; rig.conn.answer_confirmation(true); }
    SUBCASE("no") { rig.conn.answer_confirmation(false); }
    SUBCASE("timeout refuses") { clock.advance(30s); }
    REQUIRE(rig.until([&] {
        return std::ranges::any_of(rig.server.zone_log, [](const AppPacket& p) { return p.opcode == kOpAccountSessionKick; });
    }));
    CHECK_FALSE(rig.conn.confirmation());
    CHECK(rig.conn.state() == ConnectionState::InZone);
    std::size_t replies = 0;
    for (const auto& p : rig.server.zone_log) {
        if (p.opcode != kOpAccountSessionKick) continue;
        ++replies;
        REQUIRE(p.data.size() == 72);
        ByteReader reader(p.data);
        CHECK(reader.le<std::uint32_t>() == (allow ? 0u : 1u));
        CHECK(std::ranges::all_of(reader.bytes(68), [](std::byte b) { return b == std::byte{0}; }));
    }
    CHECK(replies == 1);
}

TEST_CASE("mock server: player idle status changes once at fifteen minutes and on renewed input") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.session.idle_timeout = 0ms;
    options.session.reliable_timeout_ms = 1800000;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.conn.note_user_activity();
    auto status = [&] {
        std::vector<std::byte> flags;
        for (const auto& p : rig.server.zone_log) {
            if (p.opcode != kOpPlayerIdleStatus) continue;
            REQUIRE(p.data.size() == 8);
            CHECK(std::ranges::all_of(std::span(p.data).subspan(1), [](std::byte b) { return b == std::byte{0}; }));
            flags.push_back(p.data[0]);
        }
        return flags;
    };
    clock.advance(15min);
    rig.run_for(25ms);
    CHECK(status().empty());
    clock.advance(1ms);
    REQUIRE(rig.until([&] { return status().size() == 1; }));
    CHECK(status().front() == std::byte{'I'});
    rig.conn.note_user_activity();
    REQUIRE(rig.until([&] { return status().size() == 2; }));
    CHECK(status().back() == std::byte{'A'});
}

TEST_CASE("world packet: staff petition records use fixed bounded fields") {
    ByteWriter record;
    record.le<std::uint32_t>(11);
    record.le<std::uint32_t>(2);
    record.le<std::int32_t>(-1);
    record.le<std::uint32_t>(0x10203040);
    record.fixed_string("account", 32);
    record.fixed_string("Guide", 64);
    record.le<std::uint32_t>(3);
    record.fixed_string("Player", 64);
    record.zeros(4);
    AppPacket p(kOpPetitionQueueUpdate, record.take());
    auto update = decode_petition_queue_update(p);
    REQUIRE(update);
    CHECK(update->number == 11);
    CHECK(update->priority == 2);
    CHECK(update->status == -1);
    CHECK(update->sent_at == 0x10203040);
    CHECK(update->account == "account");
    CHECK(update->assigned_to == "Guide");
    CHECK(update->queue_total == 3);
    CHECK(update->character == "Player");
    p.data.pop_back();
    CHECK_FALSE(decode_petition_queue_update(p));
}

// ---------------------------------------------------------------- gameplay traffic

TEST_CASE("mock server: chat, spawns, HP, items and position updates in zone") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat(); // the zone-in lines

    // ---- chat from the server: the channel picks the event kind and the eqstr template (1410 say, 1420 shout).
    server.chat("Guard_Bob", 8, "Halt!");
    server.chat("Gennro", 8, "my own line");  // the server's copy of our own line is dropped (msg_new_text)
    server.chat("Guard_Bob", 3, "Intruder!"); // shout; reliable delivery is in order, so once it shows, the rest has run
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& e : rig.chat()) lines.push_back(std::move(e));
        return lines.size() >= 2;
    }));
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].kind == ChatEvent::Kind::Say);
    CHECK(lines[0].text == "SAY Guard Bob: Halt!"); // display_name: underscores become spaces
    CHECK(lines[1].kind == ChatEvent::Kind::Shout);
    CHECK(lines[1].text == "SHOUT Guard Bob: Intruder!");
    // Each line keeps the original's colour index (what the chat windows' filters route by): 256 say, 262 shout.
    CHECK(lines[0].color == 256);
    CHECK(lines[1].color == 262);
    // A tell names its sender (the tell windows' tab).
    server.chat("Guard_Bob", 7, "psst", "Gennro");
    lines.clear();
    REQUIRE(rig.until([&] {
        for (auto& e : rig.chat()) lines.push_back(std::move(e));
        return !lines.empty();
    }));
    CHECK(lines[0].kind == ChatEvent::Kind::Tell);
    CHECK(lines[0].color == 257);
    CHECK(lines[0].peer == "Guard Bob");

    // ---- chat from the client: OP_ChannelMessage on the say channel (8).
    conn.say("Hail, Guard_Bob");
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ChannelMessage) == 1; }));
    auto sent = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                             [](const AppPacket& p) { return from_wire(p.opcode) == Op::ChannelMessage; });
    auto said = decode_channel_message(*sent);
    REQUIRE(said);
    CHECK(said->sender == "Gennro");
    CHECK(said->channel == 8);
    CHECK(said->message == "Hail, Guard_Bob");

    // ---- spawns come and go
    server.add_spawn(make_spawn("a_bat001", 103, 1, 36, -100.0f, -50.0f, 5.0f, 128.0f));
    REQUIRE(rig.until([&] { return conn.world().spawns.count(103) == 1; }));
    CHECK(conn.world().spawns.at(103).name == "a_bat001");
    CHECK(conn.world().spawns.at(103).race == 36);
    CHECK(near(conn.world().spawns.at(103).position.x, -50.0f)); // world x is the server's y
    CHECK(near(conn.world().spawns.at(103).position.y, -100.0f));
    CHECK(conn.world().spawns.size() == 4);

    server.remove_spawn(101);
    REQUIRE(rig.until([&] { return conn.world().spawns.count(101) == 0; }));
    CHECK(conn.world().spawns.size() == 3);

    // OP_ClientUpdate from the server (unreliable, 24 bytes, packed): the spawn snaps to it.
    Motion m;
    m.x = -120.0f;
    m.y = -60.0f;
    m.z = 6.5f;
    m.heading = 64.0f;
    m.delta_x = 1.0f;
    server.move_spawn(103, m);
    REQUIRE(rig.until([&] { return near(conn.world().spawns.at(103).position.x, -60.0f); }));
    CHECK(near(conn.world().spawns.at(103).position.y, -120.0f));
    CHECK(near(conn.world().spawns.at(103).position.z, 6.5f));
    CHECK(near(conn.world().spawns.at(103).heading, 64.0f, 1.0f));
    // An update for a spawn we do not know is ignored.
    server.move_spawn(999, m);

    // ---- HP: our own (the points window) and another spawn's percentage
    server.hp_update(static_cast<std::int16_t>(conn.world().player_id), 3000, 5000);
    server.hp_update(102, 50, 100);
    REQUIRE(rig.until([&] { return conn.player_status().hp == 3000; }));
    CHECK(conn.player_status().max_hp == 5000);
    REQUIRE(rig.until([&] { return conn.world().spawns.at(102).hp_percent == 50; }));
    server.hp_update(102, 30000000, 40000000); // a raid boss: * 100 is past 2^31
    REQUIRE(rig.until([&] { return conn.world().spawns.at(102).hp_percent == 75; }));
    server.hp_update(102, 1, 40000000); // alive: at least 1% (SetSpawnHP)
    REQUIRE(rig.until([&] { return conn.world().spawns.at(102).hp_percent == 1; }));
    server.hp_update(102, 0, 40000000);
    REQUIRE(rig.until([&] { return conn.world().spawns.at(102).hp_percent == 0; }));

    // ---- items: OP_ItemPacket puts an item in its slot, OP_DeleteItem with a negative count takes from a stack
    server.item_packet(kItemPacketCharInventory, make_item(1003, "Silk Mask", 2));
    REQUIRE(rig.until([&] { return conn.inventory().at(ItemSlot::possessions(2)) != nullptr; }));
    CHECK(conn.inventory().at(ItemSlot::possessions(2))->name == "Silk Mask");
    MoveItem take;
    take.from = ItemSlot::possessions(23);
    take.count = static_cast<std::uint32_t>(-3);
    server.zone.send_reliable(encode_delete_item(take));
    REQUIRE(rig.until([&] { return conn.inventory().at(ItemSlot::possessions(23))->stack_count == 2; }));
    take.count = static_cast<std::uint32_t>(-2);
    server.zone.send_reliable(encode_delete_item(take));
    REQUIRE(rig.until([&] { return conn.inventory().at(ItemSlot::possessions(23)) == nullptr; }));
    CHECK(conn.inventory().at(ItemSlot::possessions(13)) != nullptr);

    // ---- the player's position goes out as OP_ClientUpdate, and the server's copy of it can be echoed back
    server.echo_client_updates_as = 102;
    conn.set_player_motion(glm::vec3(-90.0f, -270.0f, 4.0f), 100.0f, glm::vec3(0.0f), false);
    REQUIRE(rig.until([&] { return !server.client_updates.empty(); }));
    const auto& u = server.client_updates.front();
    CHECK(u.spawn_id == 7);
    CHECK(u.motion.x == -270.0f); // world (x, y) -> server (y, x) (game/coords.h)
    CHECK(u.motion.y == -90.0f);
    CHECK(u.motion.z == 4.0f);
    CHECK(u.motion.heading == 100.0f);
    CHECK(u.motion.animation == 0);
    REQUIRE(rig.until([&] { return near(conn.world().spawns.at(102).position.x, -90.0f); }));
    CHECK(near(conn.world().spawns.at(102).position.y, -270.0f));
    CHECK(conn.error().empty());
    CHECK(conn.state() == ConnectionState::InZone);
}

TEST_CASE("mock server: short remote player movements animate until their drawn position settles") {
    Rig rig;
    REQUIRE(rig.to_zone());
    const Spawn remote = make_spawn("Vivren", 103, 0, 1, 10.0f, 20.0f, 3.5f);
    rig.server.add_spawn(remote);
    REQUIRE(rig.until([&] { return rig.conn.world().spawns.contains(remote.spawn_id); }));
    const auto& spawn = rig.conn.world().spawns.at(remote.spawn_id);
    constexpr float frame_seconds = 1.0f / 60.0f;
    rig.conn.smooth(frame_seconds);
    REQUIRE(spawn.display_valid);

    assets::AnimationClip clip;
    clip.frame_count = 2;
    game::SpawnAnimState classic, new_style;
    const auto animation = [&](game::SpawnAnimState& state, bool use_new_style) {
        game::SpawnAnimInput input;
        const auto motion = spawn.animation_motion();
        input.velocity = motion.velocity;
        input.speed_run = motion.speed_run;
        input.walk_speed = spawn.walk_speed;
        input.run_speed = spawn.run_speed;
        input.race = spawn.race;
        input.new_style = use_new_style;
        input.now_ms = 1000;
        return game::choose_spawn_animation(
            state, input,
            [&](std::string_view code) -> const assets::AnimationClip* {
                if (code == "P01" || code == "L01" || code == "L02" ||
                    code == "STND_BA_1" || code == "WALK_BA_1" || code == "NRUN_BA_1") {
                    return &clip;
                }
                return nullptr;
            },
            false, [] { return 50; });
    };
    const auto check_idle = [&] {
        CHECK(animation(classic, false).clip == "P01");
        CHECK(animation(new_style, true).clip == "STND_BA_1");
    };
    const auto check_gait = [&] {
        const auto classic_clip = animation(classic, false).clip;
        const auto new_style_clip = animation(new_style, true).clip;
        CAPTURE(classic_clip);
        CAPTURE(new_style_clip);
        CHECK((classic_clip == "L01" || classic_clip == "L02"));
        CHECK((new_style_clip == "WALK_BA_1" || new_style_clip == "NRUN_BA_1"));
    };
    const auto receive = [&](const Motion& motion) {
        const auto update_time = spawn.update_time;
        rig.server.move_spawn(remote.spawn_id, motion);
        REQUIRE(rig.until([&] { return spawn.update_time > update_time; }));
        REQUIRE(spawn.position.x == motion.y);
        rig.conn.smooth(frame_seconds);
    };
    const auto settle = [&] {
        for (int frame = 0; frame < 30; ++frame) rig.conn.smooth(frame_seconds);
        check_idle();
    };
    check_idle();

    // A complete tap fits between movement reports. The only packet has a changed coordinate and zero motion.
    Motion stopped = remote.motion;
    stopped.y += 2.0f;
    receive(stopped);
    CHECK(spawn.position.x == stopped.y);
    CHECK(spawn.velocity == glm::vec3(0.0f));
    CHECK(spawn.speed_run == 0.0f);
    CHECK(spawn.display_position.x > remote.motion.y);
    CHECK(spawn.display_position.x < spawn.position.x);
    check_gait();
    CHECK(spawn.animation_motion(false).velocity == glm::vec3(0.0f));
    settle();

    // If a moving packet arrives first, the stop still leaves the drawn pose catching up.
    Motion moving = stopped;
    moving.y += 3.0f;
    moving.delta_y = 0.75f;
    moving.animation = 40;
    receive(moving);
    CHECK(animation(classic, false).clip == "L02");
    CHECK(animation(new_style, true).clip == "NRUN_BA_1");
    stopped.y = moving.y + 1.0f;
    receive(stopped);
    CHECK(spawn.velocity == glm::vec3(0.0f));
    CHECK(spawn.display_position.x < spawn.position.x);
    check_gait();
    settle();

    // A large correction can still ease toward its endpoint. A duplicate must not turn the tail into a gait.
    stopped.y += 20.0f;
    receive(stopped);
    CHECK(spawn.display_position.x < spawn.position.x);
    check_idle();
    for (int frame = 0; frame < 10; ++frame) rig.conn.smooth(frame_seconds);
    receive(stopped);
    CHECK(spawn.display_position.x < spawn.position.x);
    check_idle();

    // A teleport snaps the drawn position without playing a gait.
    stopped.y += 100.0f;
    receive(stopped);
    CHECK(spawn.display_position == spawn.position);
    check_idle();

    // Diagonal jitter of one packet increment per axis remains idle even at a high frame rate.
    stopped.y += 0.125f;
    stopped.x += 0.125f;
    const auto before_jitter = spawn.update_time;
    rig.server.move_spawn(remote.spawn_id, stopped);
    REQUIRE(rig.until([&] { return spawn.update_time > before_jitter; }));
    rig.conn.smooth(1.0f / 240.0f);
    check_idle();

    // The player faces positive X. A short correction behind them calls for a backward step.
    stopped.y -= 2.0f;
    receive(stopped);
    const auto classic_back = animation(classic, false);
    CHECK(classic_back.clip == "L01");
    CHECK(classic_back.reverse);
    const auto new_style_back = animation(new_style, true);
    CHECK(new_style_back.clip == "WALK_BA_1");
    CHECK(new_style_back.reverse);
}

TEST_CASE("mock server: a correction does not start a gait for NPCs, seated players, or riders") {
    Rig rig;
    REQUIRE(rig.to_zone());
    const Spawn npc = make_spawn("Guard", 103, 1, 1, 10.0f, 20.0f, 3.5f);
    Spawn seated = make_spawn("Vivren", 104, 0, 1, 10.0f, 30.0f, 3.5f);
    seated.stand_state = game::kStandStateSitting;
    const Spawn rider = make_spawn("Delvan", 105, 0, 1, 10.0f, 40.0f, 3.5f);
    constexpr std::uint32_t horse_race = 216;
    const Spawn mount = make_spawn(game::mount_name_for(rider.name), 106, 1, horse_race, 10.0f, 40.0f, 3.5f);
    const Spawn* subjects[] = {&npc, &seated, &rider};
    rig.server.add_spawn(mount);
    for (const auto* fixture : subjects) {
        rig.server.add_spawn(*fixture);
        REQUIRE(rig.until([&] { return rig.conn.world().spawns.contains(fixture->spawn_id); }));
    }
    constexpr float frame_seconds = 1.0f / 60.0f;
    rig.conn.smooth(frame_seconds, {}, [](const game::Spawn&) { return game::WorldState::ActorModel{}; });
    const auto& spawns = rig.conn.world().spawns;
    REQUIRE(spawns.at(npc.spawn_id).is_npc);
    REQUIRE(spawns.at(seated.spawn_id).stand_state == game::kStandStateSitting);
    REQUIRE(spawns.at(rider.spawn_id).mount_id == mount.spawn_id);
    for (const auto* fixture : subjects) {
        const auto& spawn = spawns.at(fixture->spawn_id);
        Motion correction = fixture->motion;
        correction.y += 2.0f;
        rig.server.move_spawn(fixture->spawn_id, correction);
        REQUIRE(rig.until([&] { return spawn.position.x == correction.y; }));
        rig.conn.smooth(frame_seconds);
        CHECK(spawn.display_position.x < spawn.position.x);
        CHECK(spawn.animation_motion().velocity == glm::vec3(0.0f));
        CHECK(spawn.animation_motion().speed_run == 0.0f);
    }
}

TEST_CASE("mock server: typed chat and socials expand variables and preserve literal percents") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "12295 say\n"
                                                               << "12346 YOU TELL THE GROUP: %1\n";
    conn.reload_game_files();
    REQUIRE(rig.to_zone());

    Spawn target = make_spawn("Vivren", 103, 0, 6, -281.0f, -148.0f, 3.5f);
    target.gender = 1;
    Spawn pet = make_spawn("Fluffy", 104, 1, 36, -280.0f, -148.0f, 3.5f);
    pet.gender = 2;
    pet.is_pet = true;
    pet.pet_owner_id = conn.world().player_id;
    const Spawn other = make_spawn("Delvan", 105, 0, 2, -282.0f, -148.0f, 3.5f);
    server.add_spawn(target);
    server.add_spawn(pet);
    server.add_spawn(other);
    GroupUpdateB group;
    group.group_id = 7;
    group.leader = "Gennro";
    group.members.resize(2);
    group.members[0].name = group.leader;
    group.members[1].slot = 1;
    group.members[1].name = target.name;
    server.zone.send_reliable(encode(group));
    REQUIRE(rig.until([&] { return conn.group().active && conn.world().spawns.contains(other.spawn_id); }));
    REQUIRE(conn.pets().focused == pet.spawn_id);
    rig.chat();

    int messages = MockEqServer::count(server.zone_log, Op::ChannelMessage);
    const auto check_sent = [&](std::uint32_t channel, const std::string& expected, std::string_view recipient = {}) {
        REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ChannelMessage) == messages + 1; }));
        ++messages;
        const auto packet = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                                         [](const AppPacket& p) { return is_op(p, Op::ChannelMessage); });
        REQUIRE(packet != server.zone_log.rend());
        const auto sent = decode_channel_message(*packet);
        REQUIRE(sent);
        CHECK(sent->channel == channel);
        CHECK(sent->target == recipient);
        CHECK(sent->message == expected);
    };

    const std::string link = game::make_item_link(1003, "Pendant %T", false);
    const std::string wire_link = game::make_item_link(1003, "Pendant &PCT;T", false);
    conn.set_target(target.spawn_id);
    conn.send_command("/gsay %t | %M | %S | %o | %P | %r " + link);
    const std::string group_body = "Vivren | Fluffy | she | her | her | Dark Elf ";
    check_sent(2, group_body + wire_link);
    CHECK(has_line(rig.chat(), "YOU TELL THE GROUP: " + group_body + link));

    Config config;
    app::ActionsUi actions(config, rig.dir.path() / "hailstone.ini");
    actions.hot_buttons().social(0).lines[0] = "/g CH >>> %T <<< | %s | %O | %p | %R | %m";
    actions.press_social(0);
    conn.set_target(other.spawn_id);
    conn.set_game_steps(std::vector<std::int64_t>{101});
    actions.update(conn, nullptr, {});
    conn.set_game_steps(std::nullopt);
    const std::string social = "CH >>> Delvan <<< | he | him | his | Barbarian | Fluffy";
    check_sent(2, social);
    CHECK(has_line(rig.chat(), "YOU TELL THE GROUP: " + social));

    conn.send_command("%T is a %R");
    check_sent(8, "Delvan is a Barbarian");
    conn.send_command("/say %T");
    check_sent(8, "Delvan");
    conn.send_command("/tell Vivren %S brought %m at 75% health");
    const std::string tell_wire = "he brought Fluffy at 75&PCT; health";
    check_sent(7, tell_wire, "Vivren");
    conn.send_command("/emote has 93% health and waves to %T");
    check_sent(22, "has 93&PCT; health and waves to Delvan.");
    CHECK(has_line(rig.chat(), "Gennro has 93% health and waves to Delvan."));
    const std::string emote_prefix(509, 'a');
    conn.send_command("/emote " + emote_prefix + "%");
    check_sent(22, emote_prefix);
    CHECK(has_line(rig.chat(), "Gennro " + emote_prefix + "%"));
    conn.send_command("/1 %t has a pet named %m at 95% health");
    check_sent(20, ";1 Delvan has a pet named Fluffy at 95&PCT; health");
    conn.send_command("/chat #general I'm at 95% health");
    check_sent(20, "[#general I'm at 95&PCT; health");
    conn.send_command(";1 I'm at 95% health");
    check_sent(20, "[1 I'm at 95&PCT; health");
    conn.send_command("/join general:part%part");
    check_sent(20, "[join general:part%part");

    // Decode the percent entity on receipt without interpreting it as a variable for the recipient's target.
    server.chat("Gennro", 14, tell_wire, "Vivren");
    server.chat("Vivren", 2, "Use &PCT;T at 80% health " + wire_link);
    server.chat("Vivren", 20, "Vivren tells general:1, 'At 90&PCT;'");
    server.zone.send_reliable(encode(Emote{0, "Vivren smiles at &PCT;T."}));
    std::vector<ChatEvent> received;
    REQUIRE(rig.until([&] {
        for (auto& event : rig.chat()) received.push_back(std::move(event));
        return received.size() >= 4;
    }));
    CHECK(has_line(received, "TOLD Vivren: he brought Fluffy at 75% health"));
    CHECK(has_line(received, "GROUP Vivren: Use %T at 80% health " + link));
    CHECK(has_line(received, "Vivren tells general:1, 'At 90%'"));
    CHECK(has_line(received, "Vivren smiles at %T."));

    conn.set_target(pet.spawn_id);
    conn.send_command("/say %T has race %R");
    check_sent(8, "Fluffy has race NPC", "Fluffy");
    conn.send_command("/point say points at %T and waves to %O");
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::Emote) == 1; }));
    const auto emote = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                    [](const AppPacket& p) { return is_op(p, Op::Emote); });
    REQUIRE(emote != server.zone_log.end());
    const auto pointed = decode_emote(*emote);
    REQUIRE(pointed);
    CHECK(pointed->text == " points at Fluffy and waves to it.");
    conn.send_command("/point say " + emote_prefix + "%");
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::Emote) == 2; }));
    const auto long_emote = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                                         [](const AppPacket& p) { return is_op(p, Op::Emote); });
    REQUIRE(long_emote != server.zone_log.rend());
    const auto long_pointed = decode_emote(*long_emote);
    REQUIRE(long_pointed);
    CHECK(long_pointed->text == " " + emote_prefix);

    conn.set_target(target.spawn_id);
    conn.send_command("/assist %t");
    conn.send_command("/shield %T");
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::Assist) == 1 &&
                                  MockEqServer::count(server.zone_log, Op::Shielding) == 1; }));
    const auto assist = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                     [](const AppPacket& p) { return is_op(p, Op::Assist); });
    REQUIRE(assist != server.zone_log.end());
    CHECK(decode_assist(*assist) == target.spawn_id);
    const auto shield = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                     [](const AppPacket& p) { return is_op(p, Op::Shielding); });
    REQUIRE(shield != server.zone_log.end());
    CHECK(shield->data == encode_shielding(target.spawn_id).data);
}

// ---------------------------------------------------------------- OP_ClientUpdate cadence

TEST_CASE("mock server: movement reports the current position at most every 280 ms") {
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.step();
    auto& updates = rig.server.client_updates;
    const auto initial_count = updates.size();
    rig.conn.set_speed_run(0.7f); // the controls' SpeedRun: the animation field carries it x 40
    const glm::vec3 velocity(0.5f, 0.0f, 0.0f);
    rig.conn.set_player_motion({-90.0f, -270.0f, 4.0f}, 100.0f, velocity, true);
    clock.advance(280ms);
    REQUIRE(rig.until([&] { return updates.size() == initial_count + 1; }));
    const auto first = updates.back();
    CHECK(first.motion.y == -90.0f);

    rig.conn.set_player_motion({-80.0f, -270.0f, 4.0f}, 100.0f, velocity, true);
    clock.advance(279ms);
    rig.step();
    CHECK(updates.size() == initial_count + 1);
    rig.conn.set_player_motion({-70.0f, -270.0f, 4.0f}, 100.0f, velocity, true);
    clock.advance(1ms);
    REQUIRE(rig.until([&] { return updates.size() == initial_count + 2; }));
    const auto& second = updates.back();
    CHECK(second.spawn_id == 7);
    CHECK(static_cast<std::uint16_t>(second.sequence - first.sequence) == 1);
    CHECK(second.motion.x == -270.0f);
    CHECK(second.motion.y == -70.0f);
    CHECK(second.motion.z == 4.0f);
    CHECK(second.motion.animation == 28);
}

TEST_CASE("mock server: stationary position reports let the zone set AFK") {
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.step();
    auto& updates = rig.server.client_updates;
    const auto initial_count = updates.size();
    const auto player_id = static_cast<std::uint16_t>(rig.conn.world().player_id);
    TributeSettings tribute;
    tribute.active = true;
    rig.server.zone.send_reliable(encode(tribute));
    REQUIRE(rig.until([&] { return rig.conn.tribute().settings.active; }));
    // A player can stand still from the moment they enter the zone.
    clock.advance(1300ms);
    REQUIRE(rig.until([&] { return updates.size() == initial_count + 1; }));

    for (std::size_t expected : {initial_count + 2, initial_count + 3}) {
        const auto previous = updates.back();
        clock.advance(1299ms);
        rig.step();
        CHECK(updates.size() == expected - 1);
        clock.advance(1ms);
        REQUIRE(rig.until([&] { return updates.size() == expected; }));
        const auto& update = updates.back();
        CHECK(update.spawn_id == player_id);
        CHECK(static_cast<std::uint16_t>(update.sequence - previous.sequence) == 1);
        CHECK(update.motion.x == previous.motion.x);
        CHECK(update.motion.y == previous.motion.y);
        CHECK(update.motion.z == previous.motion.z);
        CHECK(update.motion.heading == previous.motion.heading);
        CHECK(update.motion.delta_x == 0.0f);
        CHECK(update.motion.delta_y == 0.0f);
        CHECK(update.motion.delta_z == 0.0f);
    }

    constexpr std::uint16_t afk_appearance = 24;
    CHECK_FALSE(rig.conn.world().spawns.at(player_id).afk);
    CHECK(rig.conn.tribute().settings.active);
    CHECK(std::none_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const AppPacket& packet) {
        if (!is_op(packet, Op::SpawnAppearance)) return false;
        const auto appearance = decode_spawn_appearance(packet);
        return appearance && appearance->type == afk_appearance;
    }));
    tribute.active = false;
    rig.server.zone.send_reliable(encode(tribute));
    rig.server.zone.send_reliable(encode(SpawnAppearance{player_id, afk_appearance, 1}));
    REQUIRE(rig.until([&] {
        return rig.conn.world().spawns.at(player_id).afk && !rig.conn.tribute().settings.active;
    }));
}

TEST_CASE("mock server: the update that says the player stopped skips the multi-buffer's hold") {
    // The same deliberate change: the zone's 150 ms hold would keep the stop from the server for that long too.
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms; // the zone's, as the original's
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.step();
    auto& updates = rig.server.client_updates;
    glm::vec3 p(-90.0f, -270.0f, 4.0f);
    auto run = [&](float speed_run) {
        rig.conn.set_speed_run(speed_run);
        p.x += 1.0f;
        rig.conn.set_player_motion(p, 100.0f, glm::vec3(speed_run, 0.0f, 0.0f), true);
    };
    // A running update waits out the hold (the clock is held: it goes once the clock passes it).
    run(1.0f);
    clock.advance(1300ms);
    rig.run_for(50ms);
    clock.advance(200ms);
    REQUIRE(rig.until([&] { return !updates.empty() && updates.back().motion.animation == 40; }));
    const std::size_t sent = updates.size();
    // The stop: on the wire with the clock still held.
    run(0.0f);
    REQUIRE(rig.until([&] { return updates.size() == sent + 1; }));
    CHECK(updates.back().motion.animation == 0);
}

TEST_CASE("mock server: OP_WorldComplete skips the multi-buffer's hold") {
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms; // the world's, as the original's
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::ZoneConnecting));
    // On the wire with the clock held, so with none of the hold waited out.
    clock.hold();
    CHECK(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::WorldComplete) == 1; }, 2s));
}

TEST_CASE("mock server: a zone change's messages skip the hold on both links, in the same order") {
    // From the click on the zone line to the first spawn in the new zone every message the server waits for goes at
    // once (GameConnection::hand_over): the position report and the request, the spawn's delete that makes the zone
    // close, the world login and OP_EnterWorld while zoning, and the zone-in's own steps up to OP_ClientReady. Same
    // packets, same order; the release only takes the 150 ms hold off each hop, so all of it fits inside one hold's
    // time: 150 passes of the clock, 1 ms each.
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms; // world and zone, as the original's
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    rig.server.world_log.clear();
    const int entries = rig.server.zone_entries;
    const std::size_t zone_from = rig.server.zone_log.size();
    clock.hold();
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    int passes = 0;
    auto first_spawn = [&] {
        return rig.server.zone_entries == entries + 1 && MockEqServer::count(rig.server.zone_log, Op::ClientReady) == 2;
    };
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!first_spawn() && std::chrono::steady_clock::now() < deadline) {
        clock.advance(1ms);
        rig.step();
        ++passes;
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(first_spawn());
    CHECK(passes < 150); // every hop together, inside one hold
    CHECK(rig.conn.state() == ConnectionState::InZone);

    // The zone that was left: the position, the request, then the spawn's delete that closes its link. Then world:
    // the zoning login, OP_EnterWorld, and OP_WorldComplete in answer to the address. Then the new zone's zone-in.
    const std::vector<AppPacket> tail(rig.server.zone_log.begin() + static_cast<std::ptrdiff_t>(zone_from),
                                      rig.server.zone_log.end());
    REQUIRE(in_order(tail, {Op::ClientUpdate, Op::ZoneChange, Op::DeleteSpawn}));
    const auto& world = rig.server.world_log;
    REQUIRE(world.size() >= 3);
    CHECK(from_wire(world[0].opcode) == Op::SendLoginInfo);
    CHECK(from_wire(world[1].opcode) == Op::EnterWorld);
    CHECK(from_wire(world[2].opcode) == Op::WorldComplete);
    REQUIRE(in_order(tail, {Op::ZoneEntry, Op::ReqClientSpawn, Op::WorldObjectsSent, Op::ClientReady}));
    // And once each: no message is doubled by the release.
    CHECK(MockEqServer::count(tail, Op::ZoneEntry) == 1);
    CHECK(MockEqServer::count(tail, Op::ReqClientSpawn) == 1);
    CHECK(MockEqServer::count(tail, Op::ClientReady) == 1);
    CHECK(MockEqServer::count(tail, Op::DeleteSpawn) == 1);
}

TEST_CASE("mock server: a login's world messages skip the hold too") {
    // The world answers OP_EnterWorld with the zone's address only once it has it, so at a login it goes at once as
    // in a zone change; the zone-in's own steps follow (GameConnection::hand_over).
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_character_select());
    // Character select's messages are still unacknowledged in the reliable channel's window, which is what the world's
    // last reads fill first. Wait for the last of them (three checksums, OP_WorldClientReady, this), then a pass for
    // their acks, so the login below is the only thing pending (a real player's seconds at character select do as much).
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::CharacterCreateRequest) == 1; }));
    rig.step();
    rig.server.world_log.clear();
    clock.hold();
    rig.conn.enter_world("Gennro");
    // The session's clock is held: an entry that waited out the hold would never leave at all.
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (rig.conn.state() != ConnectionState::ZoneConnecting && std::chrono::steady_clock::now() < deadline) {
        rig.step();
        std::this_thread::sleep_for(1ms);
    }
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1);
    CHECK(rig.conn.state() == ConnectionState::ZoneConnecting); // world answered with the zone's address
}

TEST_CASE("mock server: the zone's 'not ready' answer makes the client's second request skip the hold too") {
    // The retry is the same message the server waits for: it goes at once, not after the hold. The session's clock is
    // held, so a retry left in the multi-buffer would never leave at all.
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    rig.server.zone_change_answers = {-1, 1}; // not ready, then yes
    clock.hold();
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    const auto deadline = std::chrono::steady_clock::now() + 5s; // the retry's 500 ms are the connection's own clock
    while (rig.server.zone_entries == 1 && std::chrono::steady_clock::now() < deadline) {
        rig.step();
        std::this_thread::sleep_for(1ms);
    }
    CHECK(MockEqServer::count(rig.server.zone_log, Op::ZoneChange) == 2);
    CHECK(rig.server.zone_entries == 2); // the second answer was taken: the change went through
}

TEST_CASE("mock server: an ordinary zone packet in play still waits out the hold") {
    // Only the zone change's and the login's messages are handed over; the rest of play keeps the original's hold, so
    // a fast player's clicks do not cost a datagram each.
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    options.session.hold_time = 150ms;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.conn.set_target(rig.conn.world().player_id); // OP_TargetMouse, a small reliable message of ordinary play
    rig.run_for(50ms);
    rig.step();
    CHECK(MockEqServer::count(rig.server.zone_log, Op::TargetMouse) == 0);
    clock.advance(150ms);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::TargetMouse) == 1; }));
}

TEST_CASE("mock server: the update that says the player stopped goes out at once, not at the next 280 ms slot") {
    // A deliberate change (GameConnection::set_send_stop_at_once): other clients step the player on at its last
    // SpeedRun until an update says it stopped, so held for the interval they saw it run past where it stopped.
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.step();
    auto& updates = rig.server.client_updates;
    glm::vec3 p(-90.0f, -270.0f, 4.0f);
    auto run = [&](float speed_run) {
        rig.conn.set_speed_run(speed_run);
        p.x += 1.0f;
        rig.conn.set_player_motion(p, 100.0f, glm::vec3(speed_run, 0.0f, 0.0f), true);
    };
    run(1.0f);
    clock.advance(1300ms);
    REQUIRE(rig.until([&] { return !updates.empty() && updates.back().motion.animation == 40; }));
    std::size_t sent = updates.size();
    // 50 ms on, it stops: sent now.
    clock.advance(50ms);
    run(0.0f);
    REQUIRE(rig.until([&] { return updates.size() == sent + 1; }));
    CHECK(updates.back().motion.animation == 0);
    // Still gliding to a stop (no SpeedRun, the position still changing): the interval again.
    clock.advance(50ms);
    run(0.0f);
    rig.run_for(50ms);
    CHECK(updates.size() == sent + 1);
    // Switched off: the stop waits for the interval, as the original's.
    rig.conn.set_send_stop_at_once(false);
    clock.advance(300ms);
    run(1.0f);
    REQUIRE(rig.until([&] { return updates.size() == sent + 2; }));
    CHECK(updates.back().motion.animation == 40);
    clock.advance(50ms);
    run(0.0f);
    rig.run_for(50ms);
    CHECK(updates.size() == sent + 2);
    clock.advance(230ms);
    REQUIRE(rig.until([&] { return updates.size() == sent + 3; }));
    CHECK(updates.back().motion.animation == 0);
}

TEST_CASE("mock server: zoning while running, the stop is not sent at once in the new zone") {
    // The zone line's report says the player runs; the new zone has had no update, so standing there is not a stop
    // to send ahead of the first update's interval (GameConnection::set_send_stop_at_once).
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& updates = rig.server.client_updates;
    glm::vec3 p(-90.0f, -270.0f, 4.0f);
    rig.conn.set_speed_run(1.0f);
    rig.conn.set_player_motion(p, 100.0f, glm::vec3(1.0f, 0.0f, 0.0f), true);
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && rig.conn.state() == ConnectionState::InZone; }));
    REQUIRE_FALSE(updates.empty());
    CHECK(updates.back().motion.animation == 40); // the zone line's report, running
    clock.hold();
    rig.step();
    const std::size_t sent = updates.size();
    rig.conn.set_speed_run(0.0f);
    p.x += 1.0f;
    rig.conn.set_player_motion(p, 100.0f, glm::vec3(0.0f), false);
    rig.run_for(50ms);
    CHECK(updates.size() == sent);
    clock.advance(300ms);
    REQUIRE(rig.until([&] { return updates.size() == sent + 1; }));
    CHECK(updates.back().motion.animation == 0);
}

TEST_CASE("mock server: a slow walk at a high frame rate still sends OP_ClientUpdate") {
    // Each frame moves the player less than 0.01 (sneaking at hundreds of frames a second); the steps add up, and the
    // change is measured from the place last sent, not from the frame before.
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& updates = rig.server.client_updates;
    glm::vec3 p(-90.0f, -270.0f, 4.0f);
    rig.conn.set_player_motion(p, 100.0f, glm::vec3(0.0f), true);
    REQUIRE(rig.until([&] { return updates.size() == 1; }));
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < 400ms) {
        p.x += 0.004f;
        rig.conn.set_player_motion(p, 100.0f, glm::vec3(0.004f, 0.0f, 0.0f), true);
        rig.step();
        std::this_thread::sleep_for(2ms);
    }
    REQUIRE(rig.until([&] { return updates.size() >= 2; }));
    CHECK(updates.back().motion.y > -90.0f + 0.01f);
}

TEST_CASE("GameConnection: a burst of chat preserves order and reports overflow once") {
    Rig rig;
    auto& conn = rig.conn;
    SUBCASE("a burst past the old 500 line limit") {
        for (int i = 0; i < 501; ++i) conn.ui_message(std::to_string(i));
        const auto lines = rig.chat();
        REQUIRE(lines.size() == 501);
        for (int i = 0; i < 501; ++i) CHECK(lines[static_cast<std::size_t>(i)].text == std::to_string(i));
    }
    SUBCASE("message count limit") {
        for (int i = 0; i < 4098; ++i) conn.ui_message(std::to_string(i));
        const auto lines = rig.chat();
        REQUIRE(lines.size() == 4097);
        CHECK(lines.front().text == "Chat was busy. Skipped 2 messages.");
        CHECK(lines.front().unfiltered);
        CHECK(lines[1].text == "2");
        CHECK(lines.back().text == "4097");
    }
    SUBCASE("byte limit and a new burst after draining") {
        const std::string large(2u << 20, 'x');
        conn.ui_message(large);
        conn.ui_message(large);
        const auto lines = rig.chat();
        REQUIRE(lines.size() == 2);
        CHECK(lines.front().text == "Chat was busy. Skipped 1 message.");
        CHECK(lines.back().text.size() == large.size());
        conn.ui_message(large);
        const auto next = rig.chat();
        REQUIRE(next.size() == 1);
        CHECK(next.front().text.size() == large.size());
    }
    CHECK_FALSE(conn.poll_chat());
}

TEST_CASE("GameConnection: local chat groups validate together and filter their rows individually") {
    plugin::Hooks hooks;
    ConnectionOptions options;
    options.hooks = &hooks;
    mq_test::World world("hailstone_local_chat_group", options);
    auto& conn = *world.conn;
    using Access = GameConnectionTestAccess;
    Access::ticket(conn).server_name = "Test Server";
    Access::client_options(conn).set(game::ClientOption::Log, 1);
    Access::open_chat_log(conn, "groups");
    REQUIRE(conn.chat_logging());

    std::vector<plugin::ChatLine> seen;
    hooks.on_chat(plugin::Hooks::kClient, [&](plugin::ChatLine& line) {
        seen.push_back(line);
        if (line.text == "filtered row") return plugin::Flow::Drop;
        if (line.text == "rewrite this") line.text = "rewritten row";
        if (line.text == "colored row") line.color = 0x895fbc;
        if (line.text == "unsafe rewrite") line.text = "unsafe\nrewrite";
        return plugin::Flow::Continue;
    });

    CHECK_FALSE(conn.write_chat_group("", {"valid row"}));
    CHECK_FALSE(conn.write_chat_group(std::string(kChatGroupMaxTitleBytes + 1, 't'), {"valid row"}));
    CHECK_FALSE(conn.write_chat_group("title\r", {"valid row"}));
    CHECK_FALSE(conn.write_chat_group("title", {}));
    CHECK_FALSE(conn.write_chat_group("title", std::vector<std::string>(kChatGroupMaxRows + 1, "valid row")));
    CHECK_FALSE(conn.write_chat_group("title", {"valid row", ""}));
    CHECK_FALSE(conn.write_chat_group("title", {std::string(kChatGroupMaxRowBytes + 1, 'x')}));
    CHECK_FALSE(conn.write_chat_group("title", {"valid row", std::string("bad\0row", 7)}));
    CHECK_FALSE(conn.write_chat_group("title", {"valid row", "bad\x12row"}));
    CHECK_FALSE(conn.write_chat_group("title", {"valid row", "bad\xc2\x85row"}));
    CHECK(seen.empty());
    CHECK_FALSE(conn.poll_chat());
    CHECK_FALSE(std::filesystem::exists(conn.chat_log_path()));

    ZoneChange answer;
    answer.success = 1;
    Access::handle_zone(conn, encode(answer));
    const auto zoning = conn.poll_chat();
    REQUIRE(zoning);
    CHECK(zoning->text == "Zoning...");
    conn.zone_client_message("transfer notice");
    seen.clear();

    const std::string title = "Title <literal>";
    const std::string plain = "first\trow <literal>";
    {
        plugin::CallerScope caller(plugin::kCapRead, "fixture-addon");
        REQUIRE(conn.write_chat_group(title, {plain, "filtered row", "rewrite this", "colored row", "unsafe rewrite"}));
    }
    const auto colored = conn.poll_chat();
    REQUIRE(colored);
    CHECK(colored->text == "colored row");
    CHECK(colored->rgb == 0x895fbc);
    CHECK(colored->group.empty());
    auto event = conn.poll_chat();
    REQUIRE(event);
    CHECK(event->kind == ChatEvent::Kind::System);
    CHECK(event->text == title);
    const std::vector<std::string> expected{plain, "rewritten row"};
    CHECK(event->group == expected);
    CHECK_FALSE(conn.poll_chat());
    CHECK(conn.take_zone_client_messages() == std::vector<net::GameConnection::ZoneClientMessage>{{"transfer notice"}});
    REQUIRE(seen.size() == 5);
    CHECK(seen[0].text == plain);
    CHECK(seen[0].from_code);
    CHECK(seen[0].origin_caps == plugin::kCapRead);
    CHECK(seen[2].text == "rewrite this");

    // An add-on's lines stay out of the chat log (Hailstone: it holds what the game said); the game's own go in.
    Access::chat(conn, "the game's line");
    REQUIRE(conn.poll_chat()); // (the chat window's copy)
    Access::flush_chat_log(conn); // the writer's thread puts the lines in the file
    std::ifstream file(conn.chat_log_path(), std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    CHECK(log.find("] the game's line\n") != std::string::npos);
    CHECK(log.find(plain) == std::string::npos);
    CHECK(log.find("rewritten row") == std::string::npos);
    CHECK(log.find("colored row") == std::string::npos);
    CHECK(log.find(title) == std::string::npos);
    CHECK(log.find("filtered row") == std::string::npos);
    CHECK(log.find("unsafe") == std::string::npos);

    CHECK(conn.write_chat_group("invisible", {"filtered row"}));
    CHECK_FALSE(conn.poll_chat());
}

// ---------------------------------------------------------------- zoning

TEST_CASE("game files: connections given one load share it; a reload is the connection's own") {
    Rig rig; // (its game folder, and a connection that loaded its own)
    const auto files = net::GameFiles::load(rig.game);
    auto options = quick_options();
    options.files = files;
    net::GameConnection a(rig.game, options);
    net::GameConnection b(rig.game, options);
    CHECK(a.game_files() == files);
    CHECK(b.game_files() == files);
    CHECK(&a.strings() == &files->strings);
    CHECK(&b.strings() == &files->strings);
    CHECK(&a.spell_table() == files->spells.get());
    CHECK(&b.character_property_sets() == &files->property_sets);
    CHECK(a.world().height_tables == files->heights);
    CHECK(rig.conn.game_files() != files); // given none: its own load
    REQUIRE(rig.conn.game_files());
    // The server's files came (ClientApp's reload): read again from the folder, for that connection alone.
    a.reload_game_files();
    CHECK(a.game_files() != files);
    CHECK(b.game_files() == files);
}

TEST_CASE("mock server: a connection that presents nothing keeps no cue past its update") {
    auto options = quick_options();
    options.presentation = false;
    Rig rig(MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    CHECK_FALSE(rig.conn.presentation());
    CHECK(rig.conn.take_weather().empty()); // (a window has the zone's weather here)

    // Switched on (a copy drawn): kept for the take, as a window's.
    rig.conn.set_presentation(true);
    rig.server.zone.send_reliable(encode(Weather{1, 7, 0}));
    std::vector<Weather> got;
    REQUIRE(rig.until([&] {
        got = rig.conn.take_weather();
        return !got.empty();
    }));
    CHECK(got.front().kind == 1);

    // Off again: what is queued goes at once, and what comes later at the end of the update that brought it.
    rig.conn.receive_zone_packet_for_test(encode(Weather{1, 7, 0}));
    rig.conn.set_presentation(false);
    CHECK(rig.conn.take_weather().empty());
    rig.conn.receive_zone_packet_for_test(encode(Weather{1, 7, 0}));
    rig.conn.update();
    CHECK(rig.conn.take_weather().empty());
}

TEST_CASE("mock server: zoning discards queued weather from the departing zone") {
    Rig rig;
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.take_weather().size() == 1);

    // The old zone delivers snow before it answers the zone change, while no consumer is draining the queue.
    rig.server.zone.send_reliable(encode(Weather{1, 7, 0}));
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && rig.conn.state() == ConnectionState::InZone; }));

    // The destination's weather arrives before OP_NewZone and must survive the handoff.
    const auto weather = rig.conn.take_weather();
    REQUIRE(weather.size() == 1);
    CHECK(weather.front().kind == 0xff);
    CHECK(weather.front().intensity == 0);
}

TEST_CASE("mock server: zone environment updates are bounded and discarded on zoning") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    auto send = [&](std::uint16_t wire, ByteWriter body) {
        server.zone.send_reliable(AppPacket(wire, body.take()));
    };
    ByteWriter sky;
    sky.le<std::uint32_t>(1);
    sky.fixed_string("forest", 32);
    sky.fixed_string("clouds", 32);
    sky.fixed_string("cavern", 32);
    sky.fixed_string("clear", 32);
    sky.le<std::uint32_t>(22);
    sky.le<std::uint32_t>(6);
    sky.le<std::int32_t>(9);
    send(kZoneEnvironmentOverrides, std::move(sky));
    auto emitter = [&](const char* name, std::int32_t lifetime) {
        ByteWriter body;
        body.fixed_string(name, 64);
        body.f32(0.0f);
        body.f32(20.0f);
        body.f32(0.0f);
        body.le(lifetime);
        send(kNamedEnvironmentEmitter, std::move(body));
    };
    emitter("Smoke", 7000);
    emitter("smoke", -1);

    auto effect = [&](std::uint32_t slot, std::uint32_t state) {
        ByteWriter body;
        body.le(state);
        body.le(slot);
        body.f32(75.0f);
        body.le<std::uint32_t>(1000);
        body.le<std::uint32_t>(0x007a4020);
        send(kZonePostEffect, std::move(body));
    };
    effect(2, 1);
    effect(4, 3);
    effect(99, 1);
    effect(2, 99);

    auto wave = [&](std::uint32_t spawn) {
        ByteWriter body;
        body.le(spawn);
        body.le<std::int32_t>(42);
        send(kPositionalWave, std::move(body));
    };
    wave(conn.world().player_id);
    wave(0xffff);

    auto send_text = [&](std::uint16_t wire, std::string_view value) {
        ByteWriter body;
        detail::write_cstring(body, value);
        send(wire, std::move(body));
    };
    send_text(to_wire(Op::PlayMP3), "rain.MP3");
    send_text(to_wire(Op::PlayMP3), "../rain.mp3");
    send_text(to_wire(Op::PlayMP3), "https://example.invalid/rain.mp3");
    send_text(to_wire(Op::PlayMP3), "CON.mp3");
    send_text(kWelcomeScreenUrl, "https://example.invalid/welcome");
    REQUIRE(rig.until([&] { return !conn.welcome_screen_url().empty(); }));

    REQUIRE(conn.environment_overrides());
    CHECK(conn.environment_overrides()->environment_override == "cavern");
    CHECK(conn.environment_overrides()->secondary_parameter == 9);
    CHECK(conn.environment_overrides()->lighting_hour() == 6);
    auto emitters = conn.take_environment_emitters();
    REQUIRE(emitters.size() == 1);
    CHECK(emitters.front().name == "smoke");
    CHECK(emitters.front().lifetime_ms == -1);
    CHECK(emitters.front().position.y == 20.0f);
    auto effects = conn.take_zone_post_effects();
    REQUIRE(effects[2]);
    REQUIRE(effects[4]);
    CHECK(effects[2]->rgb == 0x007a4020);
    CHECK(effects[2]->amount(250.0) == doctest::Approx(0.1875f));
    CHECK(effects[4]->amount(250.0) == doctest::Approx(0.5625f));
    CHECK(effects[4]->amount(1100.0) == 0.0f);
    auto cues = conn.take_sound_cues();
    REQUIRE(std::count_if(cues.begin(), cues.end(), [](const auto& cue) {
        return cue.kind == SoundCue::Kind::PositionalWave && cue.spell == 42;
    }) == 1);
    CHECK(conn.take_zone_mp3() == "rain.MP3");

    send_text(to_wire(Op::PlayMP3), "");
    std::optional<std::string> track;
    REQUIRE(rig.until([&] { return (track = conn.take_zone_mp3()).has_value(); }));
    CHECK(track->empty());
    emitter("smoke", 0);
    effect(0, 2);
    wave(conn.world().player_id);
    send_text(to_wire(Op::PlayMP3), "other.mp3");
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK_FALSE(conn.environment_overrides());
    CHECK(conn.take_environment_emitters().empty());
    CHECK_FALSE(conn.take_zone_post_effects()[0]);
    CHECK_FALSE(conn.take_zone_mp3());
    CHECK(conn.welcome_screen_url().empty());
    cues = conn.take_sound_cues();
    CHECK(std::none_of(cues.begin(), cues.end(), [](const auto& cue) { return cue.kind == SoundCue::Kind::PositionalWave; }));
}

TEST_CASE("mock server: precipitation commands send the requested intensity for a GM") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    const auto sent = [&] {
        return std::count_if(server.zone_log.begin(), server.zone_log.end(),
                             [](const auto& p) { return p.opcode == kRainSnowOpcode; });
    };
    conn.send_command("/rain 55");
    rig.run_for(std::chrono::milliseconds(30));
    CHECK(sent() == 0);
    server.zone.send_reliable(encode(SpawnAppearance{static_cast<std::uint16_t>(conn.world().player_id), 20, 1}));
    REQUIRE(rig.until([&] { return conn.player_is_gm(); }));
    conn.send_command("/rain 155 4");
    REQUIRE(rig.until([&] { return sent() == 1; }));
    conn.send_command("/snow off");
    REQUIRE(rig.until([&] { return sent() == 2; }));
    const auto first = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                    [](const auto& p) { return p.opcode == kRainSnowOpcode; });
    REQUIRE(first->data.size() == 20);
    ByteReader rain(first->data);
    CHECK(rain.le<std::uint32_t>() == 1);
    CHECK(rain.le<std::uint32_t>() == 0);
    CHECK(rain.le<std::uint32_t>() == 100);
    CHECK(rain.le<std::uint32_t>() <= 23);
    CHECK(rain.le<std::uint32_t>() == 4);
    const auto last = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                                   [](const auto& p) { return p.opcode == kRainSnowOpcode; });
    REQUIRE(last->data.size() == 20);
    ByteReader snow(last->data);
    CHECK(snow.le<std::uint32_t>() == 0);
    CHECK(snow.le<std::uint32_t>() == 1);
    CHECK(snow.le<std::uint32_t>() == 0);
    CHECK(snow.le<std::uint32_t>() == 0);
    CHECK(snow.le<std::uint32_t>() == 1);
}

TEST_CASE("mock server: zone lines and server-requested zoning go through world again") {
    // docs/protocol/rof2-packets.md, "Zoning, camp": C->Z OP_ClientUpdate and OP_ZoneChange (success 0); the zone
    // answers success 1; the client leaves, reconnects to world with LoginInfo::zoning and enters the new zone.
    plugin::Hooks hooks;
    hooks.on_chat(plugin::Hooks::kClient, [](plugin::ChatLine& line) {
        if (line.text == "notice to drop") return plugin::Flow::Drop;
        if (line.text == "notice to recolor") line.color = 0x895fbc;
        if (line.text == "notice to rewrite") line.text = "rewritten notice";
        return plugin::Flow::Continue;
    });
    ConnectionOptions options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat();

    // A refused request (a negative answer other than -1, EQEmu subtracts one more from its own negatives) prints
    // a line and frees the request.
    server.zone_change_answers = {-2};
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    CHECK(conn.zone_change_pending());
    CHECK_FALSE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f))); // ignored while one is pending
    REQUIRE(rig.until([&] { return !conn.zone_change_pending(); }));
    CHECK(has_line(rig.chat(), "You can't go there right now."));
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(MockEqServer::count(server.zone_log, Op::ZoneChange) == 1);
    conn.zone_client_message("notice after refusal");
    CHECK(has_line(rig.chat(), "notice after refusal"));
    CHECK(conn.take_zone_client_messages().empty());

    // "Not ready" (-1) within 7 s: the same request again 500 ms later (RequestZoneChangeStatusBlocking); then yes.
    server.zone_change_answers = {-1, 1};
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == 3; }));
    // Each request is OP_ClientUpdate (the zone point is chosen from it), then OP_ZoneChange.
    std::vector<ZoneChange> requests;
    for (const auto& p : server.zone_log)
        if (is_op(p, Op::ZoneChange)) requests.push_back(*decode_zone_change(p));
    REQUIRE(requests.size() == 3);
    for (const auto& r : requests) {
        CHECK(r.char_name == "Gennro");
        CHECK(r.zone_id == 1);
        CHECK(r.instance_id == 0);
        CHECK(r.success == 0);
        CHECK(r.zone_reason == 0);
        CHECK(r.x == 20.0f); // world (10, 20, 3) -> server x = 20, y = 10
        CHECK(r.y == 10.0f);
        CHECK(r.z == 3.0f);
    }
    CHECK(in_order(server.zone_log, {Op::ClientUpdate, Op::ZoneChange}));
    REQUIRE(rig.until([&] { return conn.state() == ConnectionState::Zoning; }));
    conn.zone_client_message("notice to drop");
    conn.zone_client_message("notice to recolor");
    conn.zone_client_message("notice to rewrite");

    // The answer: world again, with zoning set, then the new zone's zone-in.
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    REQUIRE(server.login_infos.size() == 2);
    CHECK(server.login_infos[1].zoning);
    CHECK(server.login_infos[1].account_id == "77");
    CHECK(server.login_infos[1].session_key == "ABCDEFGHIJ");
    CHECK(MockEqServer::count(server.world_log, Op::EnterWorld) == 2);
    auto last_enter = std::find_if(server.world_log.rbegin(), server.world_log.rend(),
                                   [](const AppPacket& p) { return is_op(p, Op::EnterWorld); });
    REQUIRE(last_enter != server.world_log.rend());
    CHECK(decode_enter_world(*last_enter)->name == "Gennro"); // the name world sent while zoning
    CHECK_FALSE(conn.zone_change_pending());
    bool saw_zoning = false, saw_tinted_notice = false;
    while (auto line = conn.poll_chat()) {
        saw_zoning |= line->text == "Zoning...";
        saw_tinted_notice |= line->text == "notice to recolor" && line->rgb == 0x895fbc;
        CHECK(line->text != "notice to drop");
        CHECK(line->text != "rewritten notice");
    }
    CHECK(saw_zoning);
    CHECK(saw_tinted_notice);
    CHECK(conn.take_zone_client_messages() == std::vector<net::GameConnection::ZoneClientMessage>{{"rewritten notice"}});
    // MoveToZone: on the success answer OP_DeleteSpawn with our own id (4 bytes); the zone drops the link, then world.
    auto own_delete = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                   [](const AppPacket& p) { return is_op(p, Op::DeleteSpawn); });
    REQUIRE(own_delete != server.zone_log.end());
    CHECK(own_delete->data.size() == 4);
    CHECK(decode_delete_spawn(*own_delete) == 7u);
    CHECK(server.own_delete_spawns == 1);
    CHECK(in_order(server.zone_log, {Op::ZoneChange, Op::DeleteSpawn}));
    // The tribute lists are not asked for again.
    CHECK(MockEqServer::count(server.zone_log, Op::SendTributes) == 1);
    CHECK(conn.zone_id() == 1);
    REQUIRE(conn.zone_info());
    CHECK(conn.zone_info()->zone_short_name == "qeynos");
    CHECK(conn.world().zone_long_name == "South Qeynos");
    // The old zone's spawns are gone, the new zone's are in.
    CHECK(conn.world().spawns.count(101) == 0);
    CHECK(conn.world().spawns.count(102) == 0);
    CHECK(conn.world().spawns.count(201) == 1);
    CHECK(conn.world().player_id == 7);
    CHECK(near(conn.world().spawns.at(7).position.x, 10.0f));
    CHECK(conn.zone_points().empty()); // qeynos has none in the mock
    CHECK(server.zone.sessions() == 2); // a fresh zone session

    // The server may ask too (death, gate, #zone): OP_RequestClientZoneChange, answered with OP_ZoneChange.
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClientReady) == 2; }));
    server.request_zone_change(2, -285.0f, -148.0f, 3.5f);
    REQUIRE(rig.until([&] { return server.zone_entries == 3 && conn.state() == ConnectionState::InZone; }));
    CHECK(conn.zone_id() == 2);
    CHECK(server.login_infos.size() == 3);
    CHECK(conn.world().spawns.count(101) == 1);
    CHECK(conn.world().spawns.count(201) == 0);
    auto last_change = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                                    [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(last_change != server.zone_log.rend());
    auto asked = decode_zone_change(*last_change);
    REQUIRE(asked);
    CHECK(asked->zone_id == 2);
    CHECK(asked->zone_reason == 0x0b); // the request's type is passed back
    CHECK(conn.error().empty());
}

TEST_CASE("mock server: the next zone is announced before OP_NewZone, once, and called off when the way there ends") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_character_select());
    CHECK_FALSE(conn.zone_announced());

    // A login: the character's zone from the list, once world has given the zone's address.
    conn.enter_world("Gennro");
    CHECK_FALSE(conn.zone_announced()); // (world may still refuse)
    REQUIRE(rig.until([&] { return conn.zone_announced(); }));
    CHECK_FALSE(conn.zone_to_load_pending());
    CHECK(conn.take_announced_zone() == std::optional<std::string>("qeynos2"));
    CHECK_FALSE(conn.take_announced_zone());
    CHECK(conn.zone_announced()); // taken, and still on the way
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK_FALSE(conn.zone_announced()); // OP_NewZone: take_zone_to_load names it now
    CHECK(conn.take_zone_to_load() == std::optional<std::string>("qeynos2"));

    // A refused zone change announces nothing.
    server.zone_change_answers = {-2};
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return !conn.zone_change_pending(); }));
    CHECK_FALSE(conn.zone_announced());
    CHECK_FALSE(conn.take_announced_zone());

    // An agreed one: the zone's name at the server's yes. Not taken in time, it goes when OP_NewZone comes.
    server.zone_change_answers = {1};
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return conn.zone_announced(); }));
    CHECK(conn.state() == ConnectionState::Zoning);
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK_FALSE(conn.zone_announced());
    CHECK_FALSE(conn.take_announced_zone());
    CHECK(conn.take_zone_to_load() == std::optional<std::string>("qeynos"));

    // The connection given up on the way: called off.
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClientReady) == 2; }));
    server.zone_change_answers = {1};
    REQUIRE(conn.request_zone_change(2, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return conn.zone_announced(); }));
    conn.disconnect();
    CHECK_FALSE(conn.zone_announced());
    CHECK_FALSE(conn.take_announced_zone());
}

TEST_CASE("mock server: a zone the client has no name for, and Return Home's, are not announced") {
    bool announced = false;
    SUBCASE("Return Home: not the zone in the character list") {
        Rig rig;
        REQUIRE(rig.to_character_select());
        rig.conn.enter_world("Gennro", true);
        REQUIRE(rig.until([&] {
            announced |= rig.conn.zone_announced();
            return rig.conn.state() == ConnectionState::InZone;
        }));
    }
    SUBCASE("an id outside the zone table") {
        constexpr std::uint16_t kUnknownZone = 64999;
        MockConfig config = MockConfig::standard();
        config.characters.front().zone_id = kUnknownZone;
        MockZone& zone = config.zones[kUnknownZone];
        zone.id = kUnknownZone;
        zone.short_name = "homemade";
        zone.long_name = "Homemade";
        Rig rig(std::move(config));
        REQUIRE(rig.to_character_select());
        rig.conn.enter_world("Gennro");
        REQUIRE(rig.until([&] {
            announced |= rig.conn.zone_announced();
            return rig.conn.state() == ConnectionState::InZone;
        }));
        CHECK(rig.conn.take_zone_to_load() == std::optional<std::string>("homemade"));
    }
    CHECK_FALSE(announced);
}

TEST_CASE("mock server: East Freeport reports the mapped source X before zoning to North Ro") {
    MockConfig config = MockConfig::standard();
    config.characters.front().zone_id = 10;
    MockZone& east_freeport = config.zones[10];
    east_freeport.id = 10;
    east_freeport.short_name = "freporte";
    east_freeport.long_name = "East Freeport";
    east_freeport.zone_points = {{11, 4173.0f, 999999.0f, -27.0f, 256.0f, 34}};
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return conn.zone_points().size() == 1; }));
    REQUIRE(conn.current_zone_dword() == 10);
    const glm::vec3 walk_position(-1200.0f, -670.0f, -50.0f);
    conn.set_player_motion(walk_position, 0.0f, glm::vec3(0.0f), true);

    auto rows = conn.zone_point_rows();
    float location[] = {walk_position.x, walk_position.y, walk_position.z};
    auto target = game::resolve_teleport_index("DRNTP00255000011", -1,
                                               static_cast<std::int32_t>(conn.current_zone_dword()), location, rows);
    REQUIRE(target.ok);
    REQUIRE(target.destination == 34);
    game::TeleportBPlayer player;
    player.zone = 10;
    player.x = location[0];
    player.y = location[1];
    player.z = location[2];
    game::TeleportBHooks hooks;
    hooks.position_sample = [](int) {};
    hooks.send_client_update = [&] { conn.send_zone_line_position({player.x, player.y, player.z}); };
    hooks.save_physics = [] {};
    hooks.move_to_zone = [&](const game::MoveToZoneCall& move) { conn.move_to_zone(move); };
    hooks.rewind_reset = [] {};

    server.zone_change_answers = {-1, -2};
    conn.record_position_sample(game::kPositionZoneLine, &walk_position);
    REQUIRE(game::do_teleport_b(player, {target.destination, target.x, target.y, target.z, target.heading}, 5, hooks));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == 1; }));
    // Preserve the mapped X through the retry even when a subsequent frame updates movement.
    conn.set_player_motion(walk_position + glm::vec3(0.0f, 2.0f, 0.0f), 0.0f, glm::vec3(0.0f), true);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == 2; }));
    CHECK(in_order(server.zone_log, {Op::FloatListThing, Op::ClientUpdate, Op::ZoneChange}));
    const auto request = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                      [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(request != server.zone_log.end());
    const auto retry = std::find_if(std::next(request), server.zone_log.end(),
                                    [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(retry != server.zone_log.end());
    CHECK(std::none_of(std::next(request), retry, [](const AppPacket& p) { return is_op(p, Op::ClientUpdate); }));
    const auto source = std::find_if(std::make_reverse_iterator(request), server.zone_log.rend(),
                                     [](const AppPacket& p) { return is_op(p, Op::ClientUpdate); });
    REQUIRE(source != server.zone_log.rend());
    const auto update = decode_client_position_update(*source);
    REQUIRE(update);
    // EQEmu keeps this last reported server X when the zone point's target X is 999999.
    CHECK(update->motion.x == 374.0f);
    CHECK(update->motion.y == -1200.0f);
    CHECK(update->motion.z == -50.0f);
    const auto change = decode_zone_change(*request);
    REQUIRE(change);
    CHECK(change->zone_id == 34);
    CHECK(change->x == 374.0f);
    CHECK(change->y == 4173.0f);
    CHECK(change->z == -27.0f);
    REQUIRE(rig.until([&] { return !conn.zone_change_pending() && server.client_updates.size() == 2; }));
    CHECK(server.client_updates.back().motion.x == -668.0f);
}

TEST_CASE("mock server: a refused zone line reports the real position again; no reports while any change waits") {
    MockConfig config = MockConfig::standard();
    config.characters.front().zone_id = 10;
    MockZone& east_freeport = config.zones[10];
    east_freeport.id = 10;
    east_freeport.short_name = "freporte";
    east_freeport.long_name = "East Freeport";
    east_freeport.zone_points = {{11, 4173.0f, 999999.0f, -27.0f, 256.0f, 34}};
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return conn.zone_points().size() == 1; }));
    const glm::vec3 walk_position(-1200.0f, -670.0f, -50.0f);
    conn.set_player_motion(walk_position, 0.0f, glm::vec3(0.0f), true);

    // The translated crossing (server x -670 + 1044) goes out, the request is refused, and the player has not
    // moved: the next ordinary report still puts the server back on the real position.
    server.zone_change_answers = {-2};
    const std::size_t before = server.client_updates.size();
    conn.send_zone_line_position(walk_position + glm::vec3(0.0f, 1044.0f, 0.0f));
    game::MoveToZoneCall move;
    move.zone = 34;
    move.x = walk_position.x;
    move.y = walk_position.y + 1044.0f;
    move.z = walk_position.z;
    conn.move_to_zone(move);
    REQUIRE(rig.until([&] { return !conn.zone_change_pending() && server.client_updates.size() >= before + 2; }));
    CHECK(server.client_updates[before].motion.x == 374.0f);
    CHECK(server.client_updates.back().motion.x == -670.0f);
    CHECK(server.client_updates.back().motion.y == -1200.0f);

    // A server-requested change (type 0x0b) waits the same way: nothing between the request and its retry,
    // although the player moves (RequestZoneChangeStatusBlocking @0x52cee0 keeps the main loop from running).
    server.zone_change_answers = {-1, -2};
    const int changes = MockEqServer::count(server.zone_log, Op::ZoneChange);
    server.request_zone_change(2, -285.0f, -148.0f, 3.5f);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == changes + 1; }));
    conn.set_player_motion(walk_position + glm::vec3(5.0f, 0.0f, 0.0f), 0.0f, glm::vec3(0.0f), true);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == changes + 2; }));
    auto first = server.zone_log.end();
    int seen = 0;
    for (auto it = server.zone_log.begin(); it != server.zone_log.end(); ++it)
        if (is_op(*it, Op::ZoneChange) && ++seen == changes + 1) first = it;
    REQUIRE(first != server.zone_log.end());
    const auto retry = std::find_if(std::next(first), server.zone_log.end(),
                                    [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(retry != server.zone_log.end());
    CHECK(std::none_of(std::next(first), retry, [](const AppPacket& p) { return is_op(p, Op::ClientUpdate); }));
    REQUIRE(rig.until([&] { return !conn.zone_change_pending(); }));
    CHECK(conn.state() == ConnectionState::InZone);
}

// ---------------------------------------------------------------- doors and portals

TEST_CASE("zone door definitions update and remove a clickable switch") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    const auto at = conn.world().player()->position;
    DoorRecord gate;
    gate.door_id = 38;
    gate.name = "PORTC1";
    gate.x = at.y;
    gate.y = at.x;
    gate.z = at.z;
    auto single = encode_spawn_doors({gate});
    single.opcode = kOpAddDoor;
    zone.send_reliable(single);
    REQUIRE(rig.until([&] { return conn.door(gate.door_id); }));
    REQUIRE(conn.click_door(gate.door_id, 0.0f));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::ClickDoor) == 1; }));

    gate.name = "PORTC2";
    single = encode_spawn_doors({gate});
    single.opcode = kOpDoorDefinition;
    zone.send_reliable(single);
    ByteWriter spell;
    spell.le<std::uint32_t>(gate.door_id);
    spell.le<std::int32_t>(1234);
    zone.send_reliable(AppPacket(kOpDoorSpell, spell.take()));
    REQUIRE(rig.until([&] { return conn.door(gate.door_id)->param == 1234; }));
    CHECK(conn.door(gate.door_id)->name == "PORTC2");
    CHECK(conn.doors().size() == 1);

    gate.visible = 0;
    single = encode_spawn_doors({gate});
    single.opcode = kOpDoorDefinition;
    conn.set_door_target(gate.door_id);
    zone.send_reliable(single);
    REQUIRE(rig.until([&] { return !conn.door(gate.door_id); }));
    CHECK_FALSE(conn.door_target());
    CHECK_FALSE(conn.click_door(gate.door_id, 0.0f));

    ByteWriter reason;
    detail::write_cstring(reason, "Keep closed");
    zone.send_reliable(AppPacket(kOpDoorText, reason.take()));
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "DOOR Keep closed"); }));
}

TEST_CASE("zone coin removal stays separate from ordinary ground items and named props") {
    Rig rig;
    REQUIRE(rig.to_zone());
    const auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    constexpr std::uint32_t id = 500;
    GroundObject item;
    item.name = "IT63_ACTORDEF";
    item.drop_id = id;
    item.object_type = 1;
    zone.send_reliable(encode(item));

    ByteWriter pile;
    pile.zeros(8);
    pile.le<std::uint32_t>(5);
    pile.zeros(12);
    pile.le(id);
    pile.zeros(28);
    for (auto component : {10.0f, 20.0f, 30.0f, 64.0f}) pile.f32(component);
    pile.zeros(8);
    pile.fixed_string("IT63_ACTORDEF", 32);
    zone.send_reliable(AppPacket(kOpLooseCoin, pile.take()));
    REQUIRE(rig.until([&] { return conn.loose_coins().contains(id) && !conn.ground_objects().empty(); }));
    CHECK(conn.loose_coins().at(id).position == game::server_to_world({20.0f, 10.0f, 30.0f}));

    ByteWriter prop;
    prop.zeros(16);
    prop.fixed_string("TOWER", 20);
    prop.fixed_string("TOWER01", 28);
    for (auto component : {1.0f, 10.0f, 20.0f, 30.0f, 64.0f, 4.0f}) prop.f32(component);
    const AppPacket named(kOpNamedSceneObject, prop.take());
    zone.send_reliable(named);
    zone.send_reliable(named);

    ByteWriter removal;
    removal.le(id);
    removal.le<std::uint32_t>(conn.world().player_id);
    zone.send_reliable(AppPacket(kOpLooseCoinRemoved, removal.take()));
    REQUIRE(rig.until([&] { return !conn.loose_coins().contains(id); }));
    REQUIRE(conn.named_scene_objects().size() == 1);
    CHECK(conn.named_scene_objects().front().actor.tilt_y == 4.0f);
    REQUIRE(conn.ground_objects().size() == 1);
    CHECK(conn.ground_objects().front().drop_id == id);
}

TEST_CASE("zone spline definitions drive remote actors and both path overlays") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    constexpr std::uint32_t target = 101, path_id = 24;
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    REQUIRE(conn.world().spawns.contains(target));
    const auto& spawn = conn.world().spawns.at(target);
    const auto player_at = conn.world().player()->position;

    ByteWriter paths;
    paths.le<std::uint32_t>(1);
    detail::write_cstring(paths, "ferry");
    paths.le(path_id);
    for (const float value : {10.0f, 20.0f, 30.0f, 0.0f}) paths.f32(value);
    paths.le<std::uint8_t>(0);
    paths.le<std::uint32_t>(3);
    for (const float distance : {0.0f, 50.0f, 100.0f}) {
        for (const float value : {distance, 0.0f, 0.0f, 40.0f, 0.0f, 0.0f, 32.0f, distance, 0.0f}) paths.f32(value);
    }
    paths.le<std::uint32_t>(1);
    paths.le(target);
    paths.le<std::uint8_t>(1);
    paths.zeros(6);
    paths.f32(20.0f);
    paths.zeros(24);
    auto snapshot = AppPacket(kOpSplinePaths, paths.take());
    REQUIRE(decode_spline_paths(snapshot));
    zone.send_reliable(snapshot);
    REQUIRE(rig.until([&] { return spawn.spline_motion; }));
    CHECK(spawn.position == glm::vec3(30.0f, 20.0f, 30.0f));
    CHECK(spawn.heading == doctest::Approx(32.0f));
    clock.advance(100ms);
    rig.step();
    CHECK(spawn.position.x == doctest::Approx(34.0f));
    CHECK(conn.world().player()->position == player_at);

    auto control = [&](SplineAction action, std::uint32_t actor, std::uint8_t opt, float distance) {
        ByteWriter body;
        body.le(static_cast<std::uint32_t>(action));
        body.le(actor);
        body.le(path_id);
        body.le(opt);
        body.zeros(7);
        body.le<std::uint32_t>(4);
        body.f32(distance);
        body.le(opt);
        body.zeros(27);
        zone.send_reliable(AppPacket(kOpSplineControl, body.take()));
    };
    control(SplineAction::ShowControlPoints, 0, 1, 0);
    REQUIRE(rig.until([&] { return conn.spline_lines().size() == 2; }));
    CHECK(conn.spline_lines().front().from == glm::vec3(10.0f, 20.0f, 30.0f));
    CHECK(conn.spline_lines().front().to == glm::vec3(60.0f, 20.0f, 30.0f));
    control(SplineAction::ShowSamples, 0, 1, 0);
    REQUIRE(rig.until([&] { return conn.spline_lines().size() == 5; }));
    CHECK(conn.spline_lines()[2].to == glm::vec3(35.0f, 20.0f, 30.0f));

    control(SplineAction::SetPaused, target, 1, 40);
    REQUIRE(rig.until([&] { return spawn.position.x == 50.0f; }));
    clock.advance(100ms);
    rig.step();
    CHECK(spawn.position.x == 50.0f);
    control(SplineAction::SetDistance, target, 0, 75);
    REQUIRE(rig.until([&] { return spawn.position.x == 85.0f; }));
    control(SplineAction::Unbind, target, 0, 0);
    REQUIRE(rig.until([&] { return !spawn.spline_motion; }));

    snapshot.data.pop_back();
    CHECK_FALSE(decode_spline_paths(snapshot));
    ByteWriter empty;
    empty.le<std::uint32_t>(0);
    zone.send_reliable(AppPacket(kOpSplinePaths, empty.take()));
    REQUIRE(rig.until([&] { return conn.spline_lines().empty(); }));
}

TEST_CASE("mock server: a portcullis moves only on the zone's door packets") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    clock.hold();
    const auto at = conn.world().player()->position;
    DoorRecord gate;
    gate.door_id = 4;
    gate.name = "TESTGATE";
    gate.open_type = 0x4c;
    gate.door_param = 0;
    gate.x = at.y;
    gate.y = at.x;
    gate.z = at.z;
    server.zone.send_reliable(encode_spawn_doors({gate}));
    REQUIRE(rig.until([&] { return conn.door(gate.door_id) != nullptr; }));
    const auto& door = *conn.door(gate.door_id);

    REQUIRE(conn.click_door(gate.door_id, 0.0f));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClickDoor) == 1; }));
    const auto sent = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                   [](const AppPacket& p) { return is_op(p, Op::ClickDoor); });
    const auto click = decode_click_door(*sent);
    REQUIRE(click);
    CHECK(click->door_id == gate.door_id);
    CHECK(click->player_id == conn.world().player_id);
    clock.advance(500ms);
    rig.step();
    CHECK(door.state == game::kSwitchClosed);
    CHECK(door.z == gate.z);

    server.zone.send_reliable(encode(MoveDoor{gate.door_id, game::kSwitchOpening}));
    REQUIRE(rig.until([&] { return conn.door_moves_seen() == 1; }));
    CHECK(door.state == game::kSwitchOpening);
    clock.advance(500ms);
    rig.step();
    CHECK(door.z == doctest::Approx(gate.z + 4.5f));
    for (int i = 0; i < 4; ++i) {
        clock.advance(500ms);
        rig.step();
    }
    CHECK(door.state == game::kSwitchOpen);
    CHECK(door.z == gate.z + 22.0f);

    server.zone.send_reliable(encode(MoveDoor{gate.door_id, game::kSwitchClosing}));
    REQUIRE(rig.until([&] { return conn.door_moves_seen() == 2; }));
    CHECK(door.state == game::kSwitchClosing);
    for (int i = 0; i < 9; ++i) {
        clock.advance(500ms);
        rig.step();
    }
    CHECK(door.state == game::kSwitchClosed);
    CHECK(door.z == gate.z);
}

TEST_CASE("mock server: a moving environmental trap can be disarmed and rearmed by the zone") {
    constexpr std::uint8_t trap_types[] = {130, 140}; // swinging axe and crushing block
    for (auto type : trap_types) {
        CAPTURE(type);
        ManualClock clock;
        auto options = quick_options();
        options.session.clock = clock.source();
        Rig rig(MockConfig::standard(), options);
        auto& conn = rig.conn;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        clock.hold();
        const auto at = conn.world().player()->position;
        DoorRecord trap;
        trap.door_id = 3;
        trap.name = "TESTTRAP";
        trap.open_type = type;
        trap.state_at_spawn = game::kSwitchOpen;
        trap.invert_state = game::kSwitchOpen;
        trap.x = at.y;
        trap.y = at.x;
        trap.z = at.z;
        server.zone.send_reliable(encode_spawn_doors({trap}));
        REQUIRE(rig.until([&] { return conn.door(trap.door_id) != nullptr; }));
        const auto& door = *conn.door(trap.door_id);
        clock.advance(100ms);
        rig.step();
        REQUIRE(door.state == game::kSwitchOpening);

        CHECK_FALSE(conn.click_door(trap.door_id, 0.0f, -1, 0));
        REQUIRE(conn.click_door(trap.door_id, 0.0f, -1, 1));
        REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClickDoor) == 1; }));
        const auto sent = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                       [](const AppPacket& p) { return is_op(p, Op::ClickDoor); });
        const auto click = decode_click_door(*sent);
        REQUIRE(click);
        CHECK(click->door_id == trap.door_id);
        CHECK(click->player_id == conn.world().player_id);
        CHECK(click->item_id == 0xffffffffu);
        CHECK(click->pick_skill == 1);

        server.zone.send_reliable(encode(MoveDoor{trap.door_id, game::kSwitchTriggered}));
        REQUIRE(rig.until([&] { return conn.door_moves_seen() == 1; }));
        const float z = door.z;
        const float angle = door.door_angle;
        for (int i = 0; i < 30; ++i) {
            clock.advance(500ms);
            rig.step();
        }
        CHECK(door.state == game::kSwitchTriggered);
        CHECK(door.z == z);
        CHECK(door.door_angle == angle);

        server.zone.send_reliable(encode(MoveDoor{trap.door_id, trap.invert_state}));
        REQUIRE(rig.until([&] { return conn.door_moves_seen() == 2; }));
        clock.advance(100ms);
        rig.step();
        CHECK(door.state != game::kSwitchTriggered);
        CHECK((door.z != z || door.door_angle != angle));
    }
}

TEST_CASE("mock server: stationary portals still await the zone's travel request") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    const auto at = conn.world().player()->position;
    DoorRecord portal;
    portal.name = "TESTPORTAL";
    portal.x = at.y;
    portal.y = at.x;
    portal.z = at.z;

    constexpr std::uint8_t kPortalTypes[] = {0x39, 0x3a};
    int clicks = 0;
    for (std::uint8_t type : kPortalTypes) {
        portal.door_id = type;
        portal.open_type = type;
        server.zone.send_reliable(encode_spawn_doors({portal}));
        REQUIRE(rig.until([&] { return conn.door(portal.door_id) != nullptr; }));
        REQUIRE(conn.click_door(portal.door_id, 0.0f));
        ++clicks;
        REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClickDoor) == clicks; }));
        const auto moves = conn.door_moves_seen();
        server.zone.send_reliable(encode(MoveDoor{portal.door_id, game::kSwitchOpening}));
        REQUIRE(rig.until([&] { return conn.door_moves_seen() > moves; }));
        CHECK(conn.door(portal.door_id)->state == game::kSwitchClosed);
        REQUIRE(conn.click_door(portal.door_id, 0.0f));
        ++clicks;
        REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClickDoor) == clicks; }));
    }
    CHECK_FALSE(conn.zone_change_pending());
    CHECK(MockEqServer::count(server.zone_log, Op::ZoneChange) == 0);
    server.request_zone_change(1, at.y, at.x, at.z);
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK(conn.zone_id() == 1);
    CHECK(conn.doors().empty());
}

// ---------------------------------------------------------------- world containers

TEST_CASE("mock server: a tradeskill station opens in the tradeskill window, its own window only by Experiment") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    ClickObjectAction forge;
    forge.drop_id = 12;
    forge.type = 16; // a forge: a combine container
    forge.name = "Forge";
    GroundObject station;
    station.drop_id = forge.drop_id;
    station.object_type = 16;
    const auto at = conn.world().player()->position;
    station.x = at.y;
    station.y = at.x;
    station.z = at.z;
    conn.receive_zone_packet_for_test(encode(station));
    REQUIRE(conn.click_object(forge.drop_id));
    conn.receive_zone_packet_for_test(encode(forge));
    REQUIRE(conn.world_container());
    CHECK(conn.tradeskill().open);
    CHECK(conn.tradeskill().world);
    CHECK_FALSE(conn.world_container()->window);
    // The tradeskill window's close button hides it; the container gets no window of its own.
    conn.close_tradeskill();
    REQUIRE(conn.world_container());
    CHECK_FALSE(conn.world_container()->window);
    // Experiment: the container in its own window, the tradeskill window closed.
    REQUIRE(conn.click_object(forge.drop_id));
    conn.receive_zone_packet_for_test(encode(forge));
    REQUIRE(conn.tradeskill().open);
    conn.show_world_container_window();
    CHECK(conn.world_container()->window);
    CHECK_FALSE(conn.tradeskill().open);
    conn.close_world_container();
    CHECK_FALSE(conn.world_container());
    // A container that is not a combine container opens in its own window.
    ClickObjectAction box = forge;
    box.type = 1;
    box.name = "Box";
    REQUIRE(conn.click_object(box.drop_id));
    conn.receive_zone_packet_for_test(encode(box));
    REQUIRE(conn.world_container());
    CHECK_FALSE(conn.tradeskill().open);
    CHECK(conn.world_container()->window);
}

// ---------------------------------------------------------------- camp

TEST_CASE("mock server: game popup answers work during camp without advancing logout") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.conn.camp();
    REQUIRE(rig.until([&] { return rig.server.camp_requests == 1; }));
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    CHECK(rig.conn.large_dialog()->token != 0);
    CHECK(rig.conn.large_dialog()->camp_token == rig.conn.current_camp_token());
    rig.conn.answer_large_dialog(1);
    CHECK_FALSE(rig.conn.large_dialog());
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::PopupResponse) == 1; }));
    const auto response = std::find_if(rig.server.zone_log.begin(), rig.server.zone_log.end(),
        [](const auto& p) { return is_op(p, Op::PopupResponse); });
    REQUIRE(response != rig.server.zone_log.end());
    ByteReader bytes(response->data);
    CHECK(bytes.le<std::uint32_t>() == 0);
    CHECK(bytes.le<std::uint32_t>() == 901);
    CHECK(rig.conn.state() == ConnectionState::Camping);
    CHECK(rig.server.logouts == 0);
    // An ordinary popup answer does not promise camp completion.
    rig.server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK_FALSE(rig.conn.camped_out());
    CHECK(rig.conn.link_death().has_value());
}

TEST_CASE("mock server: a guarded server camp answer normalizes only its actual current camp disconnect") {
    for (bool cancel : {false, true}) {
        CAPTURE(cancel);
        Rig rig;
        REQUIRE(rig.to_zone());
        rig.conn.send_command("/camp desktop");
        REQUIRE(rig.until([&] { return rig.server.camp_requests == 1; }));
        rig.conn.receive_zone_packet_for_test(game_popup());
        REQUIRE(rig.conn.large_dialog());
        const auto dialog = *rig.conn.large_dialog();
        CHECK_FALSE(rig.conn.answer_large_dialog(dialog.token, dialog.camp_token + 1, 1, true));
        CHECK(rig.conn.answer_large_dialog(dialog.token, dialog.camp_token, 1, true));
        CHECK_FALSE(rig.conn.answer_large_dialog(dialog.token, dialog.camp_token, 1, true));
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::PopupResponse) == 1; }));
        CHECK(rig.conn.state() == ConnectionState::Camping);
        CHECK(rig.server.logouts == 0); // the server may decline it; no timer or packet was advanced
        if (cancel) {
            rig.conn.set_sitting(false);
            CHECK(rig.conn.current_camp_token() == 0);
        }
        rig.server.zone.send_disconnect();
        REQUIRE(rig.until_state(ConnectionState::Disconnected));
        if (cancel) {
            CHECK_FALSE(rig.conn.camped_out());
            CHECK(rig.conn.link_death().has_value());
        } else {
            REQUIRE(rig.conn.camped_out());
            CHECK(*rig.conn.camped_out() == 1); // preserve the ordinary desktop destination
            CHECK_FALSE(rig.conn.link_death());
        }
    }
}

TEST_CASE("mock server: popup tokens retire on replacement, expiry and camp cancellation") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.conn.camp();
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    const auto old = *rig.conn.large_dialog();
    rig.conn.receive_zone_packet_for_test(game_popup()); // even identical server IDs replace the lifetime
    REQUIRE(rig.conn.large_dialog());
    CHECK(rig.conn.large_dialog()->token != old.token);
    CHECK_FALSE(rig.conn.answer_large_dialog(old.token, old.camp_token, 1, true));
    const auto current = *rig.conn.large_dialog();
    rig.conn.camp(); // cancel; the old offer must not complete the next camp
    rig.conn.camp();
    CHECK(rig.conn.current_camp_token() != current.camp_token);
    CHECK_FALSE(rig.conn.answer_large_dialog(current.token, current.camp_token, 1, true));
    CHECK_FALSE(rig.conn.answer_large_dialog(current.token, 0, 0, false)); // Yes/No is not an OK dialog
    rig.conn.receive_zone_packet_for_test(game_popup(false));
    REQUIRE(rig.conn.large_dialog());
    CHECK_FALSE(rig.conn.answer_large_dialog(rig.conn.large_dialog()->token, 0, 1, false));
    const auto expiring = rig.conn.large_dialog()->token;
    GameConnectionTestAccess::expire_large_dialog(rig.conn);
    CHECK_FALSE(rig.conn.answer_large_dialog(expiring, 0, 0, false));
    // The ordinary UI timeout's close response remains available, with its distinct close ID.
    CHECK(rig.conn.answer_large_dialog(expiring, 0, 3, false));
}

TEST_CASE("mock server: popup send reentry or refusal cannot commit a stale camp completion") {
    plugin::Hooks hooks;
    auto options = quick_options(); options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    rig.conn.camp();
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    const auto d = *rig.conn.large_dialog();
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
        to_wire(Op::PopupResponse), [&](AppPacket&) {
            CHECK_FALSE(rig.conn.answer_large_dialog(d.token, d.camp_token, 1, true));
            rig.conn.receive_zone_packet_for_test(game_popup());
            return plugin::Flow::Continue;
        });
    CHECK_FALSE(rig.conn.answer_large_dialog(d.token, d.camp_token, 1, true));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::PopupResponse) == 0);
    rig.server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK_FALSE(rig.conn.camped_out());
    CHECK(rig.conn.link_death().has_value());
}

TEST_CASE("mock server: a refused outgoing camp does not create a camp lifetime") {
    plugin::Hooks hooks;
    auto options = quick_options(); options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out,
        to_wire(Op::Camp), [](AppPacket&) { return plugin::Flow::Drop; });
    rig.conn.camp();
    CHECK(rig.conn.state() == ConnectionState::InZone);
    CHECK(rig.conn.current_camp_token() == 0);
    CHECK(rig.server.camp_requests == 0);
    CHECK(rig.server.logouts == 0);
}

TEST_CASE("mock server: local death retires an accepted camp disconnect hint") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.conn.camp();
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    const auto dialog = *rig.conn.large_dialog();
    REQUIRE(rig.conn.answer_large_dialog(dialog.token, dialog.camp_token, 1, true));
    Death death;
    death.spawn_id = rig.conn.world().player_id;
    death.corpse_id = death.spawn_id;
    rig.conn.receive_zone_packet_for_test(encode(death));
    CHECK(rig.conn.player_status().dead);
    CHECK(rig.conn.current_camp_token() == 0);
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    CHECK_FALSE(rig.conn.answer_large_dialog(rig.conn.large_dialog()->token, dialog.camp_token, 1, true));
    rig.server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK_FALSE(rig.conn.camped_out());
    CHECK(rig.conn.link_death().has_value());
}

TEST_CASE("mock server: an accepted camp hint never turns timeout or socket loss into completion") {
    for (bool socket_loss : {false, true}) {
        CAPTURE(socket_loss);
        ManualClock clock;
        auto options = quick_options(); options.session.clock = clock.source();
        options.session.idle_timeout = std::chrono::seconds(60);
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        rig.conn.camp();
        rig.conn.receive_zone_packet_for_test(game_popup());
        REQUIRE(rig.conn.large_dialog());
        const auto dialog = *rig.conn.large_dialog();
        REQUIRE(rig.conn.answer_large_dialog(dialog.token, dialog.camp_token, 1, true));
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::PopupResponse) == 1; }));
        if (socket_loss) GameConnectionTestAccess::lose_zone_socket(rig.conn);
        else {
            clock.hold();
            rig.conn.simulate_link_loss();
            clock.advance(std::chrono::seconds(61));
        }
        REQUIRE(rig.until_state(ConnectionState::Disconnected));
        CHECK_FALSE(rig.conn.camped_out());
        CHECK(rig.conn.link_death().has_value());
        CHECK(rig.server.logouts == 0);
    }
}

TEST_CASE("mock server: popup lifetimes retire on real zoning and opaque context survives ordinary camp") {
    Rig rig;
    REQUIRE(rig.to_zone());
    const auto context = rig.conn.interaction_context();
    rig.conn.camp();
    CHECK(rig.conn.interaction_context() == context);
    rig.conn.set_sitting(false);
    CHECK(rig.conn.interaction_context() == context);
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    const auto dialog = *rig.conn.large_dialog();
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until_state(ConnectionState::Zoning));
    CHECK_FALSE(rig.conn.large_dialog());
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK(rig.conn.interaction_context() != context);
    CHECK_FALSE(rig.conn.answer_large_dialog(dialog.token, 0, 1, false));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::PopupResponse) == 0);
    rig.conn.receive_zone_packet_for_test(game_popup());
    REQUIRE(rig.conn.large_dialog());
    CHECK(rig.conn.large_dialog()->token != dialog.token);
    const auto new_context = rig.conn.interaction_context();
    const auto player = rig.conn.world().player_id;
    ++GameConnectionTestAccess::world(rig.conn).spawns.at(player).incarnation;
    CHECK(rig.conn.interaction_context() != new_context);
    Rig other;
    REQUIRE(other.to_zone());
    CHECK(other.conn.interaction_context() != rig.conn.interaction_context());
    rig.conn.disconnect();
    CHECK_FALSE(rig.conn.large_dialog());
}

TEST_CASE("mock server: camping sits, sends OP_Camp and ends when the zone drops the link") {
    // docs/protocol/rof2-packets.md: C->Z OP_Camp, then after the client's own 30 s timer OP_Logout; the zone drops
    // the link. The 30 s timer cannot be waited out here (no clock seam), so the test covers what happens before it
    // and the link drop; the OP_Logout step was checked live (2026-10-25).
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat();

    CHECK(conn.in_zone());
    conn.camp();
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(conn.in_zone()); // the plugins' in_zone: their windows stay up while camping
    CHECK(conn.sitting());
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    // Sitting down comes first: OP_SpawnAppearance {me, 14, 110}, then OP_Camp.
    CHECK(in_order(server.zone_log, {Op::SpawnAppearance, Op::Camp}));
    auto appearance = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                   [](const AppPacket& p) { return is_op(p, Op::SpawnAppearance); });
    REQUIRE(appearance != server.zone_log.end());
    auto a = decode_spawn_appearance(*appearance);
    REQUIRE(a);
    CHECK(a->spawn_id == 7);
    CHECK(a->type == 14);
    CHECK(a->parameter == 110);
    CHECK(has_line(rig.chat(), "CAMPING")); // eqstr 12293
    CHECK(server.logouts == 0);

    // Standing up abandons the camp (PlayerZoneClient::ChangePosition: 12290).
    conn.set_sitting(false);
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(has_line(rig.chat(), "[12290]")); // no template in the fixture file: the id in brackets

    // So does the sit key (and moving forward while sitting, ProcessControls' auto stand): CEverQuest::Sit.
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(conn.sitting());
    rig.chat();
    conn.sit_toggle();
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(!conn.sitting());
    CHECK(has_line(rig.chat(), "[12290]"));

    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(rig.until([&] { return server.camp_requests == 3; }));
    // The camp saves first (Save(0, 1, 0x21): OP_Save), then OP_Camp {0}.
    CHECK(in_order(server.zone_log, {Op::Save, Op::Camp}));
    auto save = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                             [](const AppPacket& p) { return is_op(p, Op::Save); });
    REQUIRE(save != server.zone_log.rend());
    auto sv = decode_save(*save);
    REQUIRE(sv);
    CHECK(sv->kind == 0x21);
    CHECK(MockEqServer::count(server.zone_log, Op::Save) == 3);
    // The zone dropping the link during the camp's 30 s is the original's link death (DoMainLoop's
    // HandleWorldDisconnect), not a camp's end: the app shows the disconnected screen, then goes the camp's way.
    server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(!conn.camped_out());
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.link_death()->camp_kind == 0);
}

TEST_CASE("mock server: a camp warning waits before sitting, saving or starting Fast Camp") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    conn.set_fast_camp(true);
    std::vector<std::uint32_t> requests;
    conn.set_camp_warning_handler([&](std::uint32_t kind) {
        requests.push_back(kind);
        return true;
    });
    conn.send_command("/camp server", CommandSource::Player);
    REQUIRE(requests == std::vector<std::uint32_t>{2});
    REQUIRE(conn.state() == ConnectionState::InZone);
    CHECK_FALSE(conn.sitting());
    CHECK_FALSE(has_line(rig.chat(), "CAMPING"));
    conn.say("Still here"); // reliable marker after any packets the camp would have sent
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ChannelMessage) == 1; }));
    CHECK(MockEqServer::count(server.zone_log, Op::SpawnAppearance) == 0);
    CHECK(MockEqServer::count(server.zone_log, Op::Save) == 0);
    CHECK(server.camp_requests == 0);
    CHECK(server.logouts == 0);

    SUBCASE("confirm once with the original destination") {
        conn.confirm_camp(requests.front());
        REQUIRE(conn.state() == ConnectionState::Camping);
        conn.confirm_camp(requests.front()); // a repeated answer cannot cancel the camp
        REQUIRE(conn.state() == ConnectionState::Camping);
        CHECK(requests.size() == 1);
        REQUIRE(rig.until_state(ConnectionState::Disconnected));
        CHECK(server.camp_requests == 1);
        CHECK(server.logouts == 1);
        CHECK(in_order(server.zone_log, {Op::SpawnAppearance, Op::Save, Op::Camp, Op::Logout}));
        REQUIRE(conn.camped_out());
        CHECK(*conn.camped_out() == 2);
    }
    SUBCASE("an unanswered warning does not change the destination after link death") {
        server.zone.send_disconnect();
        REQUIRE(rig.until_state(ConnectionState::Disconnected));
        REQUIRE(conn.link_death());
        CHECK(conn.link_death()->camp_kind == 0);
    }
    SUBCASE("confirmation rechecks command eligibility") {
        conn.send_command("/safelock test");
        REQUIRE(conn.interface_locked());
        conn.confirm_camp(requests.front());
        CHECK(conn.state() == ConnectionState::InZone);
        CHECK_FALSE(conn.sitting());
    }
}

TEST_CASE("mock server: automated camp commands never wait for a player in a windowed client") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    conn.set_fast_camp(true);
    int prompts = 0;
    conn.set_camp_warning_handler([&](std::uint32_t) {
        ++prompts;
        return true;
    });
    std::uint32_t destination = 0;
    SUBCASE("a script or plugin sends a command through the ordinary command interpreter") {
        conn.send_command("/camp");
    }
    SUBCASE("a queued social runs later with no plugin caller") {
        Config config;
        app::ActionsUi actions(config, rig.dir.path() / "hailstone.ini");
        actions.hot_buttons().social(0).lines[0] = "/camp desktop";
        actions.press_social(0);
        conn.set_game_steps(std::vector<std::int64_t>{101});
        actions.update(conn, nullptr, {});
        conn.set_game_steps(std::nullopt);
        destination = 1;
    }
    SUBCASE("a launcher exit proceeds even with a previous player request unanswered") {
        conn.send_command("/camp server", CommandSource::Player);
        REQUIRE(conn.state() == ConnectionState::InZone);
        REQUIRE(prompts == 1);
        prompts = 0;
        conn.camp_command("desktop");
        destination = 1;
    }
    CHECK(prompts == 0);
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    REQUIRE(conn.camped_out());
    CHECK(*conn.camped_out() == destination);
    CHECK(rig.server.camp_requests == 1);
}

TEST_CASE("mock server: a camp without a warning starts normally and a second /camp bypasses the warning") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    int calls = 0;
    conn.set_camp_warning_handler([&](std::uint32_t kind) {
        ++calls;
        return kind != 0;
    });
    conn.camp(); // hot button
    REQUIRE(conn.state() == ConnectionState::Camping);
    CHECK(calls == 1);
    conn.send_command("/camp desktop", CommandSource::Player);
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(calls == 1);
    CHECK(has_line(rig.chat(), "[12290]"));
}

TEST_CASE("mock server: inventory and utility actions work during the camp countdown until logout") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    auto count = [&](Op op) { return MockEqServer::count(server.zone_log, op); };

    const auto slot = ItemSlot::possessions(29);
    Item item;
    item.id = 6021;
    item.name = "Camp test item";
    item.slot = slot;
    GameConnectionTestAccess::inventory(conn).put(slot, item);
    REQUIRE(conn.inventory().at(slot));
    game::Spawn npc;
    npc.id = 6022;
    npc.name = "camp_test_npc00";
    npc.is_npc = true;
    conn.world_for_test().spawns[npc.id] = npc;

    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    CHECK(conn.sitting());
    CHECK(app::right_click_spawn(conn, npc.id, true, true));
    conn.consider(npc.id);
    conn.set_titles_open(true);
    CHECK(conn.use_item(slot));
    REQUIRE(rig.until([&] {
        return count(Op::Consider) == 1 && count(Op::RequestTitles) == 1 && count(Op::ItemVerifyRequest) == 1;
    }));
    CHECK(server.logouts == 0);
    CHECK(conn.state() == ConnectionState::Camping);

    server.drop_on_logout = false;
    GameConnectionTestAccess::expire_camp(conn);
    REQUIRE(rig.until([&] { return server.logouts == 1; }));
    REQUIRE_FALSE(conn.in_zone_before_exit());
    conn.consider(conn.world().player_id);
    conn.set_titles_open(true);
    CHECK_FALSE(conn.use_item(slot));
    conn.send_command("/say already logging out");
    rig.run_for(40ms);
    CHECK(count(Op::ChannelMessage) == 0);
    CHECK(count(Op::Consider) == 1);
    CHECK(count(Op::RequestTitles) == 1);
    CHECK(count(Op::ItemVerifyRequest) == 1);
}

TEST_CASE("mock server: chat item and say links work during the camp countdown") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);

    const auto item = make_item(1003, "Silk Mask", 2);
    game::ItemLink item_link;
    item_link.item_id = item.id;
    game::ItemLink say_link;
    say_link.item_id = 0xF423F; // EQEmu's say link item (see commerce_test.cpp).
    conn.request_item(item_link);
    conn.request_item(say_link);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ItemLinkClick) == 2; }));
    CHECK(in_order(server.zone_log, {Op::Camp, Op::ItemLinkClick, Op::ItemLinkClick}));
    std::vector<std::uint32_t> requested_items;
    for (const auto& packet : server.zone_log) {
        if (!is_op(packet, Op::ItemLinkClick)) continue;
        const auto request = decode_item_link_click(packet);
        REQUIRE(request);
        requested_items.push_back(request->item_id);
    }
    CHECK(requested_items == std::vector<std::uint32_t>{item.id, say_link.item_id});

    server.zone.send_reliable(encode_item_packet(true, {kItemPacketViewLink, item}));
    std::optional<Item> shown;
    REQUIRE(rig.until([&] { shown = conn.take_item_display(); return shown.has_value(); }));
    CHECK(shown->id == item.id);
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(server.logouts == 0);

    server.drop_on_logout = false;
    conn.set_fast_camp(true);
    REQUIRE(rig.until([&] { return server.logouts == 1; }));
    REQUIRE(conn.state() == ConnectionState::Camping);
    conn.request_item(item_link);
    conn.send_zone_packet(AppPacket(0x7f01));
    REQUIRE(rig.until([&] {
        return std::any_of(server.zone_log.begin(), server.zone_log.end(), [](const AppPacket& packet) {
            return packet.opcode == 0x7f01;
        });
    }));
    CHECK(MockEqServer::count(server.zone_log, Op::ItemLinkClick) == 2);
}

TEST_CASE("mock server: a zone change ends a camp, and the next zone starts without one") {
    // EnterZone's ResetClientStateForZone(1) @0x5319f0 clears the camp's time and kind: no OP_Logout, no camp's end,
    // and a link death in the next zone is not the camp's desktop.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClientReady) == 1; }));
    conn.say("/camp desk");
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    server.request_zone_change(2, -285.0f, -148.0f, 3.5f);
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK(conn.zone_id() == 2);
    CHECK(server.logouts == 0);
    CHECK_FALSE(conn.camped_out());
    server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.link_death()->camp_kind == 0);
}

TEST_CASE("mock server: a rider keeps its mount buff while the next zone builds its classic actor") {
    constexpr std::uint32_t first_mount = 103;
    constexpr std::uint32_t next_mount = 202;
    constexpr std::uint32_t summon_spell = 1130;
    constexpr std::uint32_t summon_slot = 2;
    constexpr std::uint8_t level = 60;
    constexpr std::uint16_t vah_shir = 130;
    constexpr std::uint16_t horse = 216;
    auto config = MockConfig::standard();
    config.characters.front().race = vah_shir;
    config.characters.front().class_ = 15; // Beastlord
    config.characters.front().level = level;
    const std::string mount_name = game::mount_name_for(config.characters.front().name);
    config.zones.at(2).spawns.push_back(make_spawn(mount_name, first_mount, 1, horse, -285.0f, -148.0f, 3.5f));
    config.zones.at(1).spawns.push_back(make_spawn(mount_name, next_mount, 1, horse, 40.0f, 30.0f, 3.0f));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    auto& server = rig.server;
    // Passage of Time needs a BaseData row for the player before it processes spell affects.
    std::filesystem::create_directories(rig.dir.path() / "Resources");
    std::ofstream(rig.dir.path() / "Resources" / "BaseData.txt") << "60^15^500^800^300^3^5^0.75^14^1.25\n";
    rig.game.rescan();
    conn.reload_game_files(); // (its game files were read with the rig, as the client reads them again)
    auto spells = std::make_shared<game::SpellTable>();
    REQUIRE(spells->parse(mq_test::spell_line({{0, std::to_string(summon_spell)}, {1, "Fixture Mount"},
                                             {86, "113"}, {16, "1"}, {17, "10"}})) == 1);
    conn.set_spell_table_for_test(spells);
    conn.set_illusion_mounts(false);
    REQUIRE(rig.to_zone());
    const auto give_mount_buff = [&] {
        BuffPacket buff;
        buff.entity_id = conn.world().player_id;
        buff.slot = summon_slot;
        buff.buff.effect_type = 2;
        buff.buff.spell_id = summon_spell;
        buff.buff.level = level;
        buff.buff.duration = 10;
        server.zone.send_reliable(encode(buff));
        REQUIRE(rig.until([&] { return conn.spell_state().buffs[summon_slot].spell == summon_spell; }));
    };
    give_mount_buff();
    conn.smooth(0.0f, {}, [](const game::Spawn&) { return game::WorldState::ActorModel{true, false}; });
    REQUIRE(conn.mount_id() == first_mount);

    server.request_zone_change(1, 40.0f, 30.0f, 3.0f);
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK(conn.zone_id() == 1);
    REQUIRE(conn.profile());
    CHECK(conn.profile()->race == vah_shir);
    REQUIRE(conn.world().player());
    CHECK(conn.world().player()->race == vah_shir);
    CHECK_FALSE(conn.world().spawns.contains(first_mount));
    CHECK(conn.mount_id() == 0);
    give_mount_buff();
    rig.chat();

    // The new zone's horse is ready first. The rider's classic actor has no tunic attachment point.
    conn.smooth(0.0f, {}, [](const game::Spawn& spawn) -> std::optional<game::WorldState::ActorModel> {
        if (spawn.race == vah_shir) return std::nullopt;
        return game::WorldState::ActorModel{};
    });
    REQUIRE(conn.world().spawns.at(next_mount).actor_made);
    REQUIRE_FALSE(conn.world().player()->actor_made);
    conn.passage_of_time_for_test(conn.spell_state().last_buff_tick_ms + 6001);
    CHECK(conn.spell_state().buffs[summon_slot].tics == 9);
    CHECK(conn.mount_id() == 0);
    CHECK(conn.world().spawns.at(next_mount).rider_id == 0);
    CHECK_FALSE(has_line(rig.chat(), "[5524]"));

    conn.smooth(0.0f, {}, [](const game::Spawn&) { return game::WorldState::ActorModel{}; });
    CHECK(conn.mount_id() == next_mount);
    CHECK(conn.controlled_id() == next_mount);
    CHECK(conn.world().spawns.at(next_mount).rider_id == conn.world().player_id);
    CHECK(conn.spell_state().buffs[summon_slot].spell == summon_spell);
    CHECK_FALSE(has_line(rig.chat(), "[5524]"));
    // A reliable marker ensures any earlier buff removal request has reached the mock server.
    conn.say("Ready to ride");
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ChannelMessage) == 1; }));
    CHECK(MockEqServer::count(server.zone_log, Op::BuffRemoveRequest) == 0);
}

TEST_CASE("mock server: fast camp sends OP_Logout right after OP_Camp and ends the camp") {
    // Hailstone's fast_camp option (not the original's): no 30 s wait. Off, the camp waits (the test above).
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    CHECK_FALSE(conn.fast_camp());
    conn.set_fast_camp(true);
    conn.say("/camp desk");
    REQUIRE(rig.until([&] { return server.logouts == 1; }));
    CHECK(server.camp_requests == 1);
    CHECK(in_order(server.zone_log, {Op::Save, Op::Camp, Op::Logout}));
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    REQUIRE(conn.camped_out());
    CHECK(*conn.camped_out() == 1);
    CHECK(!conn.link_death());
}

TEST_CASE("mock server: a server extension can block the client fast camp shortcut") {
    struct CampPolicy : game::ServerExtension {
        bool blocked = true;
        bool block_client_fast_camp(const GameConnection&) const override { return blocked; }
    };
    auto policy = std::make_shared<CampPolicy>();
    auto options = quick_options();
    options.plugins = policy;
    Rig rig(MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    rig.conn.set_fast_camp(true);
    REQUIRE(rig.conn.client_fast_camp_blocked());
    rig.conn.camp();
    REQUIRE(rig.until([&] { return rig.server.camp_requests == 1; }));
    CHECK(rig.conn.state() == ConnectionState::Camping);
    CHECK(rig.server.logouts == 0);
    CHECK(rig.conn.fast_camp());

    SUBCASE("the normal countdown can finish") {
        GameConnectionTestAccess::expire_camp(rig.conn);
    }
    SUBCASE("retiring the restriction keeps this countdown and restores the shortcut for the next camp") {
        policy->blocked = false;
        CHECK_FALSE(rig.conn.client_fast_camp_blocked());
        rig.step();
        rig.conn.say("Still camping");
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::ChannelMessage) == 1; }));
        CHECK(rig.conn.state() == ConnectionState::Camping);
        CHECK(rig.server.logouts == 0);
        rig.conn.set_sitting(false);
        REQUIRE(rig.conn.state() == ConnectionState::InZone);
        rig.conn.camp();
    }
    REQUIRE(rig.until([&] { return rig.server.logouts == 1; }));
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    REQUIRE(rig.conn.camped_out());
    CHECK_FALSE(rig.conn.link_death());
}

TEST_CASE("Options: a blocked Fast Camp reads off and keeps the player's saved choice") {
    struct CampPolicy : game::ServerExtension {
        bool blocked = true;
        bool block_client_fast_camp(const GameConnection&) const override { return blocked; }
    };
    auto policy = std::make_shared<CampPolicy>();
    auto options = quick_options();
    options.plugins = policy;
    Rig rig(MockConfig::standard(), std::move(options));
    Config config;
    config.set_bool("game.fast_camp", true);

    CHECK(app::fast_camp_option(config, &rig.conn, "fast_camp_blocked") == 1);
    CHECK(app::fast_camp_option(config, &rig.conn, "fast_camp") == 0);
    CHECK(app::set_fast_camp_option(config, &rig.conn, "fast_camp", 0));
    CHECK(config.get_bool("game.fast_camp", false)); // unchanged
    CHECK_FALSE(rig.conn.fast_camp());
    CHECK(app::set_fast_camp_option(config, &rig.conn, "fast_camp_blocked", 0)); // read only
    CHECK(app::fast_camp_option(config, &rig.conn, "fast_camp_blocked") == 1);

    policy->blocked = false;
    CHECK(app::fast_camp_option(config, &rig.conn, "fast_camp_blocked") == 0);
    CHECK(app::fast_camp_option(config, &rig.conn, "fast_camp") == 1); // the saved choice is back
    CHECK(app::set_fast_camp_option(config, &rig.conn, "fast_camp", 0));
    CHECK_FALSE(config.get_bool("game.fast_camp", true));
    CHECK(app::set_fast_camp_option(config, &rig.conn, "fast_camp", 1));
    CHECK(rig.conn.fast_camp());
    // Without a session nothing blocks it; other names are not these options.
    CHECK(app::fast_camp_option(config, nullptr, "fast_camp") == 1);
    CHECK(app::fast_camp_option(config, nullptr, "fast_camp_blocked") == 0);
    CHECK_FALSE(app::fast_camp_option(config, nullptr, "show_helm"));
    CHECK_FALSE(app::set_fast_camp_option(config, nullptr, "show_helm", 1));
}

TEST_CASE("mock server: /camp on a mount requires a stopped rider") {
    // Send_OP_Camp @0x5317a0 refuses a mounted player (12291 standing, 12292 sitting). Hailstone's deliberate
    // difference (docs/mechanics.md "Camp"): a stopped rider can camp without sitting.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat();
    auto& w = conn.world_for_test();
    REQUIRE(w.player());
    const std::uint32_t me = w.player_id;
    auto& horse = w.spawns[9000];
    horse.id = 9000;
    horse.name = w.player()->name + "`s_Mount00";
    horse.race = 216;
    horse.is_npc = true;
    horse.rider_id = me;
    w.spawns[me].mount_id = 9000;
    const auto at = conn.player_position();
    conn.camp();
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(!conn.sitting());
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    CHECK(in_order(server.zone_log, {Op::Save, Op::Camp}));
    CHECK(MockEqServer::count(server.zone_log, Op::SpawnAppearance) == 0); // no sit
    CHECK(has_line(rig.chat(), "CAMPING")); // eqstr 12293
    CHECK_FALSE(has_line(rig.chat(), "[12291]"));
    // Turning in place and the vertical bob of levitation are not riding away.
    conn.set_player_motion(at, 128.0f, {}, false);
    conn.set_player_motion(at, 128.0f, {0, 0, 0.05f}, true);
    rig.step();
    REQUIRE(conn.state() == ConnectionState::Camping);
    SUBCASE("a movement step with no remaining velocity also interrupts camp") {
        conn.set_player_motion(at + glm::vec3(0.5f, 0, 0), 128.0f, {}, true);
        CHECK(conn.state() == ConnectionState::InZone);
        CHECK(has_line(rig.chat(), "[12290]"));
    }
    SUBCASE("riding away interrupts camp even if stopped by the next update") {
        GameConnectionTestAccess::expire_camp(conn);
        const auto moved = at + glm::vec3(0, 0.5f, 0);
        conn.set_player_motion(moved, 128.0f, {0, 0.5f, 0}, true); // strafe with zero run speed
        conn.set_player_motion(moved, 128.0f, {}, false);
        rig.step();
        REQUIRE(conn.state() == ConnectionState::InZone);
        CHECK(has_line(rig.chat(), "[12290]"));
        CHECK(conn.mount_id() == 9000);
        CHECK(server.logouts == 0);

        // Fast Camp cannot start while backing up. A later camp after stopping goes to character select.
        conn.set_fast_camp(true);
        conn.set_speed_run(-0.5f);
        conn.say("/camp desktop");
        REQUIRE(conn.state() == ConnectionState::InZone);
        CHECK(has_line(rig.chat(), "[12290]"));
        conn.set_speed_run(0.0f);
        conn.camp();
        REQUIRE(rig.until_state(ConnectionState::Disconnected));
        REQUIRE(conn.camped_out());
        CHECK(*conn.camped_out() == 0);
        CHECK(server.camp_requests == 2);
        CHECK(server.logouts == 1);
    }
    SUBCASE("a stationary rider can finish camping") {
        GameConnectionTestAccess::expire_camp(conn);
        REQUIRE(rig.until([&] { return server.logouts == 1; }));
        CHECK(in_order(server.zone_log, {Op::Camp, Op::Logout}));
    }
    SUBCASE("getting off cancels the camp") {
        w.spawns[me].mount_id = 0;
        rig.step();
        CHECK(conn.state() == ConnectionState::InZone);
        CHECK(has_line(rig.chat(), "[12683]"));

        // Sitting, then mounted (12292 in the original): camps too.
        conn.set_sitting(true);
        REQUIRE(conn.sitting());
        w.spawns[me].mount_id = 9000;
        conn.camp();
        CHECK(conn.state() == ConnectionState::Camping);
        REQUIRE(rig.until([&] { return server.camp_requests == 2; }));
        CHECK_FALSE(has_line(rig.chat(), "[12292]"));
    }
}

TEST_CASE("mock server: on a boat the position goes out in its frame; a right click asks for the helm") {
    // PackPlayerPositionUpdateOnVehicle (DoMainLoop @0x53e0de): the physics block in the vehicle's frame with its
    // id; RightClickedOnPlayer's boat case: OP_ControlBoat {id, 1} for the boat stood on; ProcessControls lets go
    // ({id, 0}) when the player steps off.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto& w = conn.world_for_test();
    auto& boat = w.spawns[9001];
    boat.id = 9001;
    boat.name = "a_boat000";
    boat.race = 141;
    boat.gender = 2;
    boat.is_npc = true;
    boat.position = glm::vec3(100.0f, 200.0f, -10.0f);
    boat.heading = 128.0f; // a quarter turn
    conn.set_standing_on(9001);
    conn.set_standing_on(9001);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::BoardBoat) == 1; }));
    const auto board = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return is_op(p, Op::BoardBoat); });
    REQUIRE(board != server.zone_log.end());
    REQUIRE(board->data.size() == 64);
    CHECK(ByteReader(board->data).fixed_string(64) == "a_boat000");
    // Two units ahead of the boat along its heading (world +y at heading 128), on its deck.
    conn.set_player_motion(glm::vec3(100.0f, 202.0f, -5.0f), 128.0f, glm::vec3(0.0f), true);
    conn.send_position_now();
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ClientUpdate) > 0; }));
    std::optional<ClientPositionUpdate> u;
    for (const auto& p : server.zone_log)
        if (is_op(p, Op::ClientUpdate)) u = decode_client_position_update(p);
    REQUIRE(u);
    CHECK(u->vehicle_id == 9001);
    // In the boat's frame: 2 forward (the frame's first axis is world x, sent as the server's y), 5 up, heading 0.
    CHECK(u->motion.y == doctest::Approx(2.0f).epsilon(0.01));
    CHECK(u->motion.x == doctest::Approx(0.0f).scale(1.0));
    CHECK(u->motion.z == doctest::Approx(5.0f));
    CHECK(u->motion.heading == doctest::Approx(0.0f).scale(1.0));
    CHECK(conn.right_click_boat(9001));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ControlBoat) == 1; }));
    auto take = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                             [](const AppPacket& p) { return is_op(p, Op::ControlBoat); });
    REQUIRE(take->data.size() == 8);
    CHECK(std::to_integer<int>(take->data[0]) == 0x29); // 9001 = 0x2329
    CHECK(std::to_integer<int>(take->data[4]) == 1);
    conn.set_standing_on(0);
    conn.set_standing_on(0);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::LeaveBoat) == 1; }));
    const auto leave = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return is_op(p, Op::LeaveBoat); });
    REQUIRE(leave != server.zone_log.end());
    CHECK(leave->data.empty());
    CHECK(MockEqServer::count(server.zone_log, Op::BoardBoat) == 1);
}

TEST_CASE("mock server: a vehicle transfer uses the normal zone request and its error only cancels that transfer") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    const std::uint16_t destination_zone = conn.zone_id() == 2 ? 3 : 2;
    server.zone_change_answers = {-1, -1};
    auto transfer = [&](std::string_view name, bool keep) {
        ByteWriter w;
        w.fixed_string(name, 64);
        w.le(destination_zone);
        w.le<std::uint16_t>(1);
        for (float value : {21.0f, 31.0f, 11.0f, 0.0f}) w.f32(value);
        w.le<std::uint8_t>(keep);
        w.zeros(3);
        return AppPacket(kOpVehicleTransfer, w.take());
    };
    conn.receive_zone_packet_for_test(transfer("Unrecognized ferry", true));
    CHECK(MockEqServer::count(server.zone_log, Op::ZoneChange) == 0);
    conn.receive_zone_packet_for_test(transfer("Channel ferry", false));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == 1; }));
    const auto sent = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return is_op(p, Op::ZoneChange); });
    REQUIRE(sent != server.zone_log.end());
    const auto request = decode_zone_change(*sent);
    REQUIRE(request);
    CHECK(request->zone_id == destination_zone);
    CHECK(request->instance_id == 1);
    CHECK(request->y == 21.0f);
    CHECK(request->x == 31.0f);
    CHECK(request->z == 11.0f);

    rig.chat();
    conn.receive_zone_packet_for_test(AppPacket(kOpVehicleTransferError));
    CHECK(has_line(rig.chat(), "The vehicle could not transfer you to the next zone."));
    conn.receive_zone_packet_for_test(transfer("Channel ferry", true));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::ZoneChange) == 2; }));
    conn.receive_zone_packet_for_test(AppPacket(kOpVehicleTransferError));
    CHECK(conn.request_zone_change(destination_zone, 1, glm::vec3(1, 2, 3)));
    conn.receive_zone_packet_for_test(AppPacket(kOpVehicleTransferError));
    CHECK_FALSE(conn.request_zone_change(destination_zone, 1, glm::vec3(1, 2, 3)));
}

TEST_CASE("mock server: directed spawn arcs and physics modifiers apply to the named spawn") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    constexpr std::uint32_t target = 1233, caster = 1234, spell = 4567;
    auto& w = conn.world_for_test();
    w.spawns[target].id = target;
    w.spawns[target].position = {100, 200, 10};
    w.spawns[caster].id = caster;
    w.spawns[caster].position = {90, 200, 10};

    std::vector<std::string> fields(237, "0");
    fields[0] = std::to_string(spell);
    fields[1] = "Fixture gravity";
    std::fill(fields.begin() + 86, fields.begin() + 98, "254");
    fields[86] = "424";
    std::string line;
    for (const auto& field : fields) line += field + '^';
    auto spells = std::make_shared<game::SpellTable>();
    REQUIRE(spells->parse(line) == 1);
    conn.set_spell_table_for_test(spells);
    auto effect = [&](std::uint16_t op, std::int32_t magnitude, std::uint32_t id) {
        ByteWriter out;
        out.le(spell);
        out.le(caster);
        out.le<std::uint32_t>(0);
        out.le(magnitude);
        out.le(id);
        conn.receive_zone_packet_for_test(AppPacket(op, out.take()));
    };
    effect(kOpApplyPhysicsEffect, 100, 7777);
    CHECK(w.spawns.find(7777) == w.spawns.end());
    effect(kOpApplyPhysicsEffect, 100, target);
    CHECK(conn.physics_effect_offset(target) == glm::vec3(1, 0, 0));
    effect(kOpApplyPhysicsEffect, -50, target);
    CHECK(w.spawns.at(target).physics_effects.size() == 1);
    CHECK(conn.physics_effect_offset(target) == glm::vec3(-0.5f, 0, 0));
    effect(kOpRemovePhysicsEffect, 0, target);
    CHECK(w.spawns.at(target).physics_effects.empty());
    CHECK(conn.physics_effect_offset(target) == glm::vec3(0));

    auto arc = [&](float z) {
        ByteWriter out;
        out.le<std::uint32_t>(1);
        out.le<std::int32_t>(-1);
        out.le<std::uint8_t>(1);
        out.le<std::uint8_t>(1);
        out.zeros(2);
        out.f32(4.0f);
        out.f32(110.0f);
        out.f32(200.0f);
        out.f32(z);
        out.le(target);
        return AppPacket(kOpSpawnArc, out.take());
    };
    conn.receive_zone_packet_for_test(arc(1000));
    CHECK_FALSE(w.spawns.at(target).fling);
    conn.receive_zone_packet_for_test(arc(10));
    REQUIRE(w.spawns.at(target).fling);
    CHECK(w.spawns.at(target).fling->velocity.x == doctest::Approx(0.5f));
    CHECK(w.spawns.at(target).fling->velocity.z == 4.0f);
    w.smooth(0.25f, w.spawns.at(target).update_time);
    CHECK(w.spawns.at(target).position.x == doctest::Approx(102.5f));
    CHECK(w.spawns.at(target).position.z > 10.0f);

    ByteWriter start;
    start.le(caster);
    conn.receive_zone_packet_for_test(AppPacket(kOpSpawnFlingStart, start.take()));
    CHECK(w.spawns.at(caster).fling.has_value());
}

TEST_CASE("mock server: the boat being driven is forgotten on a zone change") {
    // WorldState::driven_id keeps a driven boat out of smooth_vehicles; the new zone may reuse its id for another
    // vehicle, so the zone change lets go of it as it does of controlled_boat.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto& w = conn.world_for_test();
    auto& boat = w.spawns[9001];
    boat.id = 9001;
    boat.race = 141;
    boat.gender = 2;
    boat.is_npc = true;
    ByteWriter take;
    take.le<std::uint32_t>(9001);
    take.le<std::uint8_t>(1);
    take.zeros(3);
    conn.receive_zone_packet_for_test(AppPacket(to_wire(Op::ControlBoat), take.take()));
    REQUIRE(conn.controlled_boat() == 9001);
    CHECK(conn.world().driven_id == 9001);
    server.zone_change_answers = {1};
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK(conn.controlled_boat() == 0);
    CHECK(conn.world().driven_id == 0);
}

TEST_CASE("mock server: /camp desk and /camp server send their kind; a camp ends at character select again") {
    // Cmd_camp: the argument's first four letters against eqstr 13258 "desk" and 13259 "server".
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto last_camp_kind = [&] {
        auto it = std::find_if(server.zone_log.rbegin(), server.zone_log.rend(),
                               [](const AppPacket& p) { return is_op(p, Op::Camp); });
        std::uint32_t kind = 0xffffffff;
        if (it != server.zone_log.rend() && it->data.size() >= 4) std::memcpy(&kind, it->data.data(), 4);
        return kind;
    };
    conn.say("/camp DESKTOP");
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    CHECK(last_camp_kind() == 1);
    conn.say("/camp"); // a second /camp cancels, and the kind goes back to 0
    CHECK(conn.state() == ConnectionState::InZone);
    conn.say("/camp serv");
    REQUIRE(rig.until([&] { return server.camp_requests == 2; }));
    CHECK(last_camp_kind() == 2);
    conn.say("/camp");
    conn.say("/camp desk");
    REQUIRE(rig.until([&] { return server.camp_requests == 3; }));
    CHECK(last_camp_kind() == 1);
    // A link death during it keeps the kind: DoMainLoop's exit goes to the desktop (0x1e5 with the quit flag at 0xdd2664 1).
    server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(!conn.camped_out());
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.link_death()->camp_kind == 1);

    // The app's camp_finished: a new connection on the same ticket logs in with zoning 0 and reaches character
    // select, and the character enters the world again.
    GameConnection again(rig.game, quick_options());
    again.start(conn.ticket());
    REQUIRE(rig.until([&] { again.update(); return again.state() == ConnectionState::CharacterSelect; }));
    again.enter_world("Gennro");
    REQUIRE(rig.until([&] { again.update(); return again.state() == ConnectionState::InZone; }));
}

TEST_CASE("mock server: batches share ordinary movement and server position corrections snap") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    constexpr std::uint16_t walker = 450, vehicle = 451;
    server.add_spawn(make_spawn("Walker", walker, 1, 1, 10.0f, 20.0f, 30.0f));
    server.add_spawn(make_spawn("Ferry", vehicle, 1, 141, 100.0f, 200.0f, 50.0f, 128.0f));
    REQUIRE(rig.until([&] { return conn.world().spawns.contains(walker) && conn.world().spawns.contains(vehicle); }));

    SpawnPositionUpdate first;
    first.spawn_id = walker;
    first.motion.x = 13.75f;
    first.motion.y = -23.25f;
    first.motion.z = 42.0f;
    first.motion.heading = 32.0f;
    first.motion.delta_x = 1.0f;
    first.motion.animation = 17;
    SpawnPositionUpdate second;
    second.spawn_id = vehicle;
    second.motion.x = 100.0f;
    second.motion.y = 200.0f;
    second.motion.z = 50.0f;
    second.motion.heading = 128.0f;
    ByteWriter batch;
    batch.le<std::uint32_t>(2);
    batch.bytes(encode(first).data);
    batch.bytes(encode(second).data);
    server.zone.send_reliable(AppPacket(kOpSpawnPositionBatch, batch.take()));
    REQUIRE(rig.until([&] { return conn.world().spawns.at(walker).position.y == 13.75f; }));
    CHECK(conn.world().spawns.at(walker).position.x == -23.25f);
    CHECK(conn.world().spawns.at(walker).heading == 32.0f);
    CHECK(conn.world().spawns.at(walker).velocity.y == 1.0f);

    first.motion.x = 15.0f;
    server.zone.send_reliable(encode(first));
    REQUIRE(rig.until([&] { return conn.world().spawns.at(walker).position.y == 15.0f; }));
    first.motion.x = 99.0f;
    ByteWriter incomplete;
    incomplete.le<std::uint32_t>(2);
    incomplete.bytes(encode(first).data);
    server.zone.send_reliable(AppPacket(kOpSpawnPositionBatch, incomplete.take()));

    ByteWriter reset;
    reset.le<std::uint32_t>(walker);
    reset.f32(-94.25f);
    reset.f32(38.5f);
    reset.f32(9.0f);
    const auto correction = [](std::uint32_t on_vehicle) {
        ByteWriter w;
        w.zeros(4);
        w.f32(8.0f);
        w.f32(-4.0f);
        w.f32(2.5f);
        w.f32(16.75f);
        w.zeros(8);
        w.le(on_vehicle);
        return AppPacket(kOpRubberbandPlayer, w.take());
    };
    server.zone.send_reliable(correction(990));
    server.zone.send_reliable(AppPacket(kOpSpawnPositionReset, reset.take()));
    REQUIRE(rig.until([&] { return conn.world().spawns.at(walker).display_position.x == -94.25f; }));
    CHECK_FALSE(conn.take_server_motion_correction());
    CHECK((conn.world().spawns.at(walker).display_position == glm::vec3(-94.25f, 38.5f, 9.0f)));
    CHECK((conn.world().spawns.at(walker).velocity == glm::vec3(0.0f)));
    CHECK(conn.world().spawns.at(walker).heading == 32.0f);

    std::optional<GameConnection::ServerMotionCorrection> applied;
    auto next_correction = [&] {
        applied = conn.take_server_motion_correction();
        return applied.has_value();
    };
    server.zone.send_reliable(correction(vehicle));
    REQUIRE(rig.until(next_correction));
    REQUIRE(applied->position);
    CHECK(near(applied->position->x, 204.0f));
    CHECK(near(applied->position->y, 108.0f));
    CHECK(near(applied->position->z, 52.5f));
    CHECK(applied->heading == 144.0f);
    CHECK_FALSE(applied->settle_on_ground);
    CHECK_FALSE(conn.take_server_motion_correction());

    REQUIRE(conn.zone_info());
    const auto zone = *conn.zone_info();
    server.zone.send_reliable(AppPacket(kOpRestoreLocalPosition));
    REQUIRE(rig.until(next_correction));
    CHECK(applied->position == glm::vec3(zone.safe_y, zone.safe_x, zone.safe_z));
    CHECK(applied->settle_on_ground);
    CHECK_FALSE(applied->heading);
    REQUIRE(conn.world().player());
    CHECK(conn.world().player()->display_heading == 144.0f);
}

TEST_CASE("mock server: named freezes and control restores stay local to the addressed player") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    const auto own = static_cast<std::uint16_t>(conn.world().player_id);
    auto control = [&](std::uint16_t opcode, std::string_view target) {
        ByteWriter w;
        w.fixed_string(target, target.size() + 1);
        server.zone.send_reliable(AppPacket(opcode, w.take()));
    };
    auto marker = [&] {
        server.hp_update(static_cast<std::int16_t>(own), 3210, 5000);
        return rig.until([&] { return conn.player_status().hp == 3210; });
    };
    control(kOpFreezePlayer, "AnotherPlayer");
    REQUIRE(marker());
    CHECK_FALSE(conn.server_frozen());

    auto freeze = [&](std::uint16_t op) {
        control(op, "Gennro");
        return rig.until([&] { return conn.server_frozen(); });
    };
    auto unfreeze = [&](std::uint16_t op) {
        control(op, "Gennro");
        return rig.until([&] { return !conn.server_frozen(); });
    };
    conn.record_position_sample(game::kPositionMove);
    const int history = MockEqServer::count(server.zone_log, Op::FloatListThing);
    REQUIRE(freeze(kOpFreezePlayer));
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::FloatListThing) > history; }));
    CHECK(conn.player_status().stand_state == kStandFreeze);
    CHECK_FALSE(conn.set_stand_state(kStandStanding));
    control(kOpUnfreezePlayer, "AnotherPlayer");
    server.zone.send_reliable(encode(SpawnAppearance{own, kAppearanceAnimation, kStandStanding}));
    server.hp_update(static_cast<std::int16_t>(own), 3211, 5000);
    REQUIRE(rig.until([&] { return conn.player_status().hp == 3211; }));
    CHECK(conn.server_frozen());
    CHECK(conn.player_status().stand_state == kStandFreeze);
    REQUIRE(unfreeze(kOpUnfreezePlayer));
    CHECK(conn.player_status().stand_state == kStandStanding);
    REQUIRE(freeze(kOpHoldPlayerFrozen));
    REQUIRE(unfreeze(kOpUnfreezePlayerAlternate));
    REQUIRE(freeze(kOpHoldPlayerFrozen));

    server.zone.send_reliable(AppPacket(kOpPlayerControlRestored));
    REQUIRE(rig.until([&] { return !conn.server_frozen(); }));
    const auto chat = rig.chat();
    CHECK(std::ranges::any_of(chat, [](const ChatEvent& event) {
        return event.text == "You have control of yourself again.";
    }));
    REQUIRE(freeze(kOpFreezePlayer));
    conn.disconnect();
    CHECK_FALSE(conn.server_frozen());
}

TEST_CASE("mock server: movement boundary and landing reports respect the active zone") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.zone_info());
    auto zone = *conn.zone_info();
    zone.underworld = -20.0f;
    zone.underworld_teleport_index = 19;
    server.zone.send_reliable(encode(zone));
    REQUIRE(rig.until([&] { return conn.zone_info() && conn.zone_info()->underworld_teleport_index == 19; }));
    auto run_at = [&](float z) {
        conn.set_player_motion({125.5f, -91.25f, z}, 20.0f, {0.0f, 0.0f, -1.0f}, true);
        return conn.report_underworld_crossing();
    };
    auto count = [&](std::uint16_t opcode) {
        return std::ranges::count_if(server.zone_log, [=](const AppPacket& p) { return p.opcode == opcode; });
    };
    CHECK_FALSE(run_at(-19.0f));
    CHECK_FALSE(run_at(-20.0f));
    CHECK_FALSE(run_at(-21.25f));
    CHECK_FALSE(run_at(-22.0f));
    conn.report_fling_landing();
    REQUIRE(rig.until([&] { return count(kOpFlingLanding) == 1; }));
    REQUIRE(count(0x2eb3) == 1);
    const auto report = std::ranges::find_if(server.zone_log, [](const AppPacket& p) { return p.opcode == 0x2eb3; });
    ByteReader reader(report->data);
    CHECK(reader.le<std::uint32_t>() == conn.world().player_id);
    CHECK(reader.f32() == 125.5f);
    CHECK(reader.f32() == -91.25f);
    CHECK(reader.f32() == -21.25f);
    const auto landing = std::ranges::find_if(server.zone_log, [](const AppPacket& p) {
        return p.opcode == kOpFlingLanding;
    });
    CHECK(landing->data.empty());
    zone.underworld_teleport_index = 1;
    server.zone.send_reliable(encode(zone));
    REQUIRE(rig.until([&] { return conn.zone_info() && conn.zone_info()->underworld_teleport_index == 1; }));
    CHECK_FALSE(run_at(0.0f));
    ByteWriter name;
    name.fixed_string("Gennro", 7);
    server.zone.send_reliable(AppPacket(kOpFreezePlayer, name.take()));
    REQUIRE(rig.until([&] { return conn.server_frozen(); }));
    CHECK_FALSE(run_at(-23.0f));
    REQUIRE(rig.until([&] { return count(0x2eb3) == 2; }));
    server.zone.send_reliable(AppPacket(kOpPlayerControlRestored));
    REQUIRE(rig.until([&] { return !conn.server_frozen(); }));
    auto recovery = run_at(-24.0f);
    REQUIRE(recovery);
    CHECK(recovery->zone == 1);
    CHECK(recovery->x == 10.0f);
    CHECK(recovery->y == 20.0f);
    CHECK(recovery->z == 3.0f);
    CHECK(recovery->reason == 22);
    CHECK_FALSE(run_at(-25.0f));
}

// ---------------------------------------------------------------- world and zone failures, reconnecting

TEST_CASE("mock server: character list changes and a zone that is not available") {
    MockConfig config = MockConfig::standard();
    config.zone_unavailable = true;
    Rig rig(std::move(config));
    REQUIRE(rig.to_character_select());
    REQUIRE(rig.conn.characters().size() == 1);

    // OP_ZoneUnavail answers OP_EnterWorld: back to character select with the zone named.
    rig.conn.enter_world("Gennro");
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    CHECK(rig.conn.error() == "That zone is not available (qeynos2).");
    CHECK(rig.server.zone_entries == 0);
    CHECK(rig.server.zone.sessions() == 0); // no zone connection was made

    // OP_DeleteCharacter: world sends a fresh list.
    rig.conn.delete_character("Gennro");
    REQUIRE(rig.until([&] { return rig.conn.characters().empty(); }));
    CHECK(rig.conn.state() == ConnectionState::CharacterSelect);
    CHECK(MockEqServer::count(rig.server.world_log, Op::DeleteCharacter) == 1);
}

TEST_CASE("mock server: Return Home sends OP_EnterWorld with the home flag, a plain enter without it") {
    MockConfig config = MockConfig::standard();
    config.zone_unavailable = true; // each enter comes back to character select
    Rig rig(std::move(config));
    REQUIRE(rig.to_character_select());
    auto last_enter = [&] {
        auto it = std::find_if(rig.server.world_log.rbegin(), rig.server.world_log.rend(),
                               [](const AppPacket& p) { return is_op(p, Op::EnterWorld); });
        REQUIRE(it != rig.server.world_log.rend());
        return *it;
    };

    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    CHECK(decode_enter_world(last_enter())->return_home == 0);

    rig.conn.enter_world("Gennro", true);
    CHECK(rig.conn.status() == "Returning home as Gennro");
    REQUIRE(rig.until_state(ConnectionState::CharacterSelect));
    AppPacket p = last_enter();
    auto e = decode_enter_world(p);
    REQUIRE(e);
    CHECK(e->name == "Gennro");
    CHECK(e->tutorial == 0);
    // DoCharacterSelection: byte 0x44 the home flag, byte 0x45 set with it
    CHECK(e->return_home == 0x101);
    CHECK(p.data[0x44] == std::byte{1});
    CHECK(p.data[0x45] == std::byte{1});
}

TEST_CASE("mock server: a wrong session key gets the world connection dropped") {
    Rig rig;
    WorldTicket ticket = rig.server.ticket();
    ticket.session_key = "WRONGKEY00";
    rig.conn.start(ticket);
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(rig.conn.error() == "lost the connection to the world server: the server closed the session");
    CHECK(rig.conn.characters().empty());
    REQUIRE(rig.conn.link_death()); // HandleWorldDisconnect(…, 1): the front end
    CHECK(!rig.conn.link_death()->in_game);
}

TEST_CASE("mock server: a failure on the world link ends its queue; a packet behind it is not handled") {
    Rig rig;
    REQUIRE(rig.to_character_select());
    // Waiting for the address after OP_EnterWorld (the only state that takes it), a short OP_ZoneServerInfo fails
    // the connection; a good one in the same datagram behind it must not start a zone connection afterwards.
    GameConnectionTestAccess::state(rig.conn) = ConnectionState::EnteringWorld;
    AppPacket good = encode(ZoneServerInfo{"127.0.0.1", rig.server.zone.port()});
    AppPacket bad = good;
    bad.data.resize(4);
    rig.server.world.send_reliable_combined({bad, good});
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(rig.conn.error() == "could not read the zone server address");
    rig.run_for(100ms);
    CHECK(rig.conn.state() == ConnectionState::Disconnected);
    CHECK(MockEqServer::count(rig.server.world_log, Op::WorldComplete) == 0);
    CHECK(rig.server.zone.sessions() == 0);
}

TEST_CASE("mock server: the target window keeps RoF2's 42 or 55 buff slots, the pet window 97") {
    // CTargetWnd::RefreshTargetBuffs @0x76a1b0: slot < 42 for a player or mercenary target, < 55 otherwise;
    // CPetInfoWnd_HandlePetBuffWindow @0x7101b0: below 97 (its 98 is an off-by-one).
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.server.add_spawn(make_spawn("a_rat", 4321, 1, 1, 0.0f, 0.0f, 0.0f));
    rig.server.add_spawn(make_spawn("Visitor", 4322, 0, 1, 0.0f, 0.0f, 0.0f));
    REQUIRE(rig.until([&] { return rig.conn.world().spawns.contains(4321) && rig.conn.world().spawns.contains(4322); }));
    BuffIcons icons;
    icons.all_buffs = 1;
    for (std::uint32_t slot : {3u, 41u, 42u, 54u, 55u, 96u, 97u, 5000u, 0xfffffffeu})
        icons.entries.push_back({slot, 12, 10, 0, "Gennro"});
    const auto slots = [&] {
        std::vector<std::uint32_t> out;
        for (const auto& [slot, buff] : rig.conn.spell_state().target_buffs) out.push_back(slot);
        return out;
    };

    // An NPC target: below 55.
    GameConnectionTestAccess::world(rig.conn).target_id = 4321;
    icons.entity_id = 4321;
    rig.server.zone.send_reliable(encode(icons, true)); // OP_TargetBuffs
    REQUIRE(rig.until([&] { return !rig.conn.spell_state().target_buffs.empty(); }));
    CHECK(slots() == std::vector<std::uint32_t>{3, 41, 42, 54});

    // A player target: below 42.
    GameConnectionTestAccess::world(rig.conn).target_id = 4322;
    icons.entity_id = 4322;
    rig.server.zone.send_reliable(encode(icons, true));
    REQUIRE(rig.until([&] { return rig.conn.spell_state().target_buffs_entity == 4322; }));
    CHECK(slots() == std::vector<std::uint32_t>{3, 41});

    // A mercenary counts as a player.
    GameConnectionTestAccess::world(rig.conn).spawns.at(4321).mercenary = true;
    GameConnectionTestAccess::world(rig.conn).target_id = 4321;
    icons.entity_id = 4321;
    rig.server.zone.send_reliable(encode(icons, true));
    REQUIRE(rig.until([&] { return rig.conn.spell_state().target_buffs_entity == 4321; }));
    CHECK(slots() == std::vector<std::uint32_t>{3, 41});

    icons.entity_id = 4321;
    AppPacket pet = encode(icons, false);
    pet.opcode = to_wire(Op::PetBuffWindow);
    rig.server.zone.send_reliable(pet);
    REQUIRE(rig.until([&] { return !rig.conn.pet_buffs().empty(); }));
    REQUIRE(rig.conn.pet_buffs().size() == 6);
    CHECK(rig.conn.pet_buffs()[5].first == 96);
}

TEST_CASE("mock server: losing the zone connection ends the session, and start() connects again") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());

    // The zone server closes the session.
    server.zone.send_disconnect();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(conn.error() == "lost the connection to the zone server: the server closed the session");
    REQUIRE(conn.link_death()); // in game, no camp: character select after the disconnected screen
    CHECK(conn.link_death()->in_game);
    CHECK(conn.link_death()->camp_kind == 0);

    // start() with the same ticket runs the whole sequence again on fresh sessions.
    REQUIRE(rig.to_zone());
    CHECK(conn.error().empty());
    CHECK(server.login_infos.size() == 2);
    CHECK(server.zone_entries == 2);
    CHECK(server.world.sessions() == 2);
    CHECK(server.zone.sessions() == 2);
    CHECK(conn.world().spawns.size() == 3); // the zone's spawns, not twice
    CHECK(conn.world().player_id == 7);

    // The zone does not know the session any more (it restarted): OP_OutOfSession.
    server.zone.send_out_of_session();
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(conn.error().find("lost the connection to the zone server") == 0);
    CHECK(conn.error().find("OP_OutOfSession") != std::string::npos);
}

TEST_CASE("mock server: the chat server named by OP_SetChatServer2 is connected once in zone") {
    MockConfig config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    // The UCS connection is its own session on the address in the packet (one-byte opcodes), and its first packet
    // is the mail login. The mock only records what arrives (its protocol is not scripted).
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); }));
    CHECK(rig.server.ucs.sessions() == 1);
    std::string text;
    for (std::byte b : rig.server.ucs_log.front().data) text.push_back(static_cast<char>(std::to_integer<unsigned char>(b)));
    CHECK(text.find("mock.Gennro") != std::string::npos);
    CHECK(text.find("12345678") != std::string::npos);
}

TEST_CASE("mock server: a rejected chat login requests fresh credentials once per outage") {
    MockConfig config = MockConfig::standard();
    config.send_chat_server = true;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return rig.server.ucs_log.size() == 1; }));
    auto count_queries = [&] { return MockEqServer::count(rig.server.zone_log, Op::QueryUCSServerStatus); };
    auto send_login_result = [&](bool accepted) {
        ByteWriter w;
        w.le<std::uint8_t>(accepted ? 1 : 0);
        if (accepted) {
            w.le<std::uint32_t>(1);
            w.le<std::uint32_t>(0);
            detail::write_cstring(w, "SOE.EQ.mock.Gennro");
        }
        rig.server.ucs.send_reliable(AppPacket(ucs::kMailLogin, w.take()));
    };
    auto send_endpoint = [&](std::string_view name, int port) {
        ByteWriter w;
        detail::write_cstring(w, "127.0.0.1," + std::to_string(port) +
                                    ",mock." + std::string(name) + ",C87654321");
        rig.server.zone.send_reliable(make_packet(Op::SetChatServer2, std::move(w)));
    };
    send_login_result(false);
    REQUIRE(rig.until([&] { return count_queries() == 1; }));
    for (const auto& p : rig.server.zone_log)
        if (is_op(p, Op::QueryUCSServerStatus)) CHECK(p.data.empty());

    rig.server.zone.send_reliable(make_empty(Op::SetChatServer2));
    send_endpoint("SomeoneElse", rig.server.ucs.port());
    rig.run_for(std::chrono::milliseconds(50));
    CHECK(count_queries() == 1);
    CHECK(rig.server.ucs.sessions() == 1);
    send_endpoint("Gennro", rig.server.ucs.port());
    send_endpoint("SomeoneElse", rig.server.ucs.port());
    send_endpoint("Gennro", 0);
    REQUIRE(rig.until([&] { return rig.server.ucs_log.size() == 2; }));
    CHECK(rig.server.ucs.sessions() == 2);
    const auto& key_bytes = rig.server.ucs_log.back().data;
    const std::string_view login(reinterpret_cast<const char*>(key_bytes.data()), key_bytes.size());
    CHECK(login.find("87654321") != std::string_view::npos);
    send_login_result(true);
    REQUIRE(rig.until([&] { return rig.conn.chat_server_connected(); }));
    send_endpoint("Gennro", rig.server.ucs.port());
    send_endpoint("Gennro", 0);
    rig.run_for(std::chrono::milliseconds(50));
    CHECK(rig.conn.chat_server_connected());
    CHECK(rig.server.ucs.sessions() == 2);
    CHECK(count_queries() == 1);
}

TEST_CASE("mock server: copies of zone chat require consent and stop on cancellation") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto request = [&](std::string_view character, std::string_view recipient) {
        ByteWriter w;
        w.fixed_string(character, 64);
        detail::write_cstring(w, recipient);
        rig.server.zone.send_reliable(AppPacket(kOpChatCopyRequest, w.take()));
    };
    auto count_copies = [&] {
        return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(),
                             [](const AppPacket& p) { return p.opcode == kOpChatCopyLine; });
    };
    rig.server.zone.send_reliable(AppPacket(kOpChatCopyRequest, std::vector<std::byte>(128, std::byte{0x61})));
    request("OtherCharacter", "Listener");
    rig.run_for(std::chrono::milliseconds(40));
    CHECK_FALSE(rig.conn.confirmation());

    request("Gennro", "Listener");
    REQUIRE(rig.until([&] { return rig.conn.confirmation().has_value(); }));
    REQUIRE(rig.conn.confirmation()->id == kConfirmChatCopy);
    CHECK(rig.conn.confirmation()->text.find("private tells") != std::string::npos);
    CHECK(rig.conn.confirmation()->text.find("Listener") != std::string::npos);
    rig.conn.say("while pending");
    rig.conn.answer_confirmation(false);
    rig.conn.say("after declining");
    request("Gennro", "Listener");
    rig.run_for(std::chrono::milliseconds(40));
    CHECK_FALSE(rig.conn.confirmation());
    CHECK(count_copies() == 0);

    request("gennro", "OtherListener");
    REQUIRE(rig.until([&] { return rig.conn.confirmation().has_value(); }));
    rig.conn.answer_confirmation(true);
    rig.conn.say("outgoing line");
    ChannelMessage incoming;
    incoming.sender = "Friend";
    incoming.target = "Gennro";
    incoming.channel = 7;
    incoming.language_skill = 100;
    incoming.message = "incoming tell";
    rig.server.zone.send_reliable(encode(incoming));
    REQUIRE(rig.until([&] { return count_copies() == 2; }));
    for (const auto& p : rig.server.zone_log) {
        if (p.opcode != kOpChatCopyLine) continue;
        ByteReader r(p.data);
        CHECK(r.fixed_string(64) == "OtherListener");
        auto target = r.fixed_string(64);
        auto sender = r.fixed_string(64);
        const auto channel = r.le<std::uint32_t>();
        if (channel == 8) {
            CHECK(target.empty());
            CHECK(sender == "Gennro");
            CHECK(r.cstring() == "outgoing line");
        } else {
            CHECK(channel == 7);
            CHECK(target == "Gennro");
            CHECK(sender == "Friend");
            CHECK(r.cstring() == "incoming tell");
        }
        REQUIRE(r.remaining() == 4);
        CHECK(r.le<std::uint32_t>() == 0);
    }
    rig.conn.say("/chatcopy off");
    rig.conn.say("after turning it off");
    request("Gennro", "ThirdListener");
    REQUIRE(rig.until([&] { return rig.conn.confirmation().has_value(); }));
    rig.conn.answer_confirmation(true);

    ByteWriter cancel;
    detail::write_cstring(cancel, "Gennro");
    rig.server.zone.send_reliable(AppPacket(kOpChatCopyCancel, cancel.take()));
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "Zone chat copying has stopped."); }));
    rig.conn.say("after cancellation");
    rig.run_for(std::chrono::milliseconds(40));
    CHECK(count_copies() == 2);
}

TEST_CASE("mock server: mail is addressed with OP_LogServer's short name, before and after the chat server") {
    // __ServerName is OP_LogServer's worldshortname (+0x24; WorldAuthenticationHandler::OnRoutePacket 0x562f69), not
    // OP_SetChatServer2's name, which only logs in to the chat server (Handle_OP_SetChatServer2 @0x4b82b0). The mock
    // sends "mock" in the chat server's packet; here OP_LogServer says otherwise, to tell the two apart.
    MockConfig config = MockConfig::standard();
    config.send_chat_server = true;
    config.world_short_name = "mockworld";
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    CHECK(rig.conn.mail_server() == "mockworld");
    REQUIRE(rig.until([&] { return !rig.server.ucs_log.empty(); })); // the chat server is connected
    CHECK(rig.conn.mail_server() == "mockworld");
    CHECK(rig.conn.mail_own_address() == "SOE.EQ.mockworld.Gennro");
}

TEST_CASE("mock server: with no short name in OP_LogServer, the server's name is the login's server name") {
    // (mail_server() names the server for mail addresses and the chat log's file alike)
    // Hailstone's stand-in: the original would leave the server out of the name.
    MockConfig config = MockConfig::standard();
    config.world_short_name.clear();
    const std::string login_name = config.server_name;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    CHECK(rig.conn.mail_server() == login_name);
}

TEST_CASE("chat server: the host is looked up off the frame; the connection is neither up nor failed meanwhile") {
    // ChatServerConnect runs while the player is in the zone: a slow DNS must not stop the frame. connect() returns
    // at once; update() opens the session once the lookup has answered.
    net::ChatServer chat;
    net::ChatServerInfo info;
    info.host = "127.0.0.1";
    info.port = 9; // nothing answers: the session stays Connecting
    info.server_short_name = "mock";
    info.character = "Gennro";
    chat.connect(info);
    CHECK(chat.resolving()); // until an update() has taken the answer, however fast it came
    CHECK_FALSE(chat.failed());
    CHECK_FALSE(chat.connected());
    chat.send_command("join test"); // kept for the login
    auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (chat.resolving() && std::chrono::steady_clock::now() < give_up) {
        chat.update();
        std::this_thread::yield();
    }
    CHECK_FALSE(chat.resolving());
    CHECK_FALSE(chat.failed()); // a session, connecting
    // A lookup given up on is dropped: a new connect, then a disconnect before it answers.
    chat.connect(info);
    chat.disconnect();
    CHECK_FALSE(chat.resolving());
    CHECK(chat.failed());
}

// ---------------------------------------------------------------- lossy, duplicating, reordering links

namespace {

// The texts of the say lines the client sent, in the order the server received them.
std::vector<std::string> said(const std::vector<AppPacket>& log) {
    std::vector<std::string> out;
    for (const auto& p : log)
        if (is_op(p, Op::ChannelMessage))
            if (auto m = decode_channel_message(p)) out.push_back(m->message);
    return out;
}

// Pumps until `n` more chat lines have arrived, appending them to `lines`.
bool chat_lines(Rig& rig, std::vector<std::string>& lines, std::size_t n) {
    std::size_t want = lines.size() + n;
    return rig.until([&] {
        for (auto& e : rig.chat()) lines.push_back(e.text);
        return lines.size() >= want;
    });
}

} // namespace

TEST_CASE("mock server: the zone link loses, duplicates and reorders datagrams in both directions") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat();
    std::vector<std::string> lines;

    // ---- server -> client
    // A duplicated datagram shows its line once. (Reliable delivery is in order, so the marker behind it proves the
    // duplicate has been through the client too.)
    server.zone.script_outgoing({Fate::Duplicate});
    server.chat("Guard_Bob", 8, "dup");
    server.chat("Guard_Bob", 8, "marker");
    REQUIRE(chat_lines(rig, lines, 2));
    CHECK(lines == std::vector<std::string>{"SAY Guard Bob: dup", "SAY Guard Bob: marker"});
    lines.clear();

    // Two datagrams held back and delivered after the third, in reverse: the third is acknowledged out of order,
    // nothing shows until the first arrives, and then all three show in order.
    server.zone.script_outgoing({Fate::Hold, Fate::Hold});
    server.chat("Guard_Bob", 8, "r1");
    server.chat("Guard_Bob", 8, "r2");
    server.chat("Guard_Bob", 8, "r3");
    REQUIRE(rig.until([&] { return server.zone.is_acked(static_cast<std::uint16_t>(server.zone.next_sequence() - 1)); }));
    CHECK(rig.chat().empty());
    server.zone.release_held(true);
    REQUIRE(chat_lines(rig, lines, 3));
    CHECK(lines == std::vector<std::string>{"SAY Guard Bob: r1", "SAY Guard Bob: r2", "SAY Guard Bob: r3"});
    lines.clear();

    // A lost datagram: later ones are acknowledged out of order and wait; the server's resend (EQEmu resends the
    // unacknowledged on any ack) releases all three in order.
    REQUIRE(rig.until([&] { return server.zone.unacked() == 0; }));
    server.zone.script_outgoing({Fate::Drop});
    server.chat("Guard_Bob", 8, "l1");
    server.chat("Guard_Bob", 8, "l2");
    server.chat("Guard_Bob", 8, "l3");
    REQUIRE(rig.until([&] { return server.zone.unacked() == 1; }));
    CHECK(rig.chat().empty());
    CHECK(server.zone.resend_unacked() == 1);
    REQUIRE(chat_lines(rig, lines, 3));
    CHECK(lines == std::vector<std::string>{"SAY Guard Bob: l1", "SAY Guard Bob: l2", "SAY Guard Bob: l3"});
    REQUIRE(rig.until([&] { return server.zone.unacked() == 0; }));
    lines.clear();

    // ---- client -> server
    // The client's datagram is lost; the next one gets through, the server acknowledges it out of order, and the
    // client sends the lost one again (fast resend). Both arrive in order, once each.
    server.zone.script_incoming({Fate::Drop});
    conn.say("c1");
    REQUIRE(rig.until([&] { return server.zone.stats.dropped_in == 1; }));
    conn.say("c2");
    REQUIRE(rig.until([&] { return said(server.zone_log) == std::vector<std::string>{"c1", "c2"}; }));

    // The server's acknowledgement is lost: the client times out, sends the packet again, the server sees a
    // duplicate (acknowledges it again, does not deliver it twice) and the client goes quiet.
    server.zone.drop_next_acks(1);
    int duplicates = server.zone.stats.duplicates_in;
    conn.say("c3");
    REQUIRE(rig.until([&] { return server.zone.stats.duplicates_in == duplicates + 1; }));
    REQUIRE(rig.until([&] {
        return !server.zone_log.empty() && said(server.zone_log) == std::vector<std::string>{"c1", "c2", "c3"};
    }));
    rig.run_for(50ms);
    CHECK(said(server.zone_log) == std::vector<std::string>{"c1", "c2", "c3"});

    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(conn.error().empty());
    CHECK(server.zone.stats.bad_datagrams == 0);
}

// ---------------------------------------------------------------- timeouts

TEST_CASE("mock server: keepalives do not extend a missing world reply") {
    ManualClock clock;
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    options.session.clock = clock.source();
    options.session.service_interval = 0ms;
    Rig rig(MockConfig::standard(), options);
    bool withheld = false;
    const auto hold = [&](Op op) {
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(op),
                        [&](AppPacket&) {
                            withheld = true;
                            return plugin::Flow::Drop;
                        });
    };
    std::string expected;
    SUBCASE("the initial character list") {
        hold(Op::SendCharInfo);
        rig.conn.start(rig.server.ticket());
        expected = "character list";
    }
    SUBCASE("name approval during character creation") {
        REQUIRE(rig.to_character_select());
        rig.conn.create_character("Newname", {});
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.world_log, Op::ApproveName) == 1; }));
        withheld = true; // the mock never answers name approval
        expected = "name approval";
    }
    SUBCASE("the zone address after choosing a character") {
        REQUIRE(rig.to_character_select());
        hold(Op::ZoneServerInfo);
        rig.conn.enter_world("Gennro");
        expected = "zone server address";
    }
    SUBCASE("the world server's transfer reply") {
        REQUIRE(rig.to_zone());
        hold(Op::EnterWorld);
        REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
        expected = "resume zoning";
    }
    REQUIRE(rig.until([&] { return withheld && rig.server.world.unacked() == 0; }));
    clock.hold();
    for (int i = 0; i < 18; ++i) {
        REQUIRE(rig.conn.state() != ConnectionState::Disconnected);
        clock.advance(10s);
        rig.server.world.send_keepalive();
        rig.step();
    }
    CHECK(rig.conn.state() == ConnectionState::Disconnected);
    CHECK(rig.conn.error().find(expected) != std::string::npos);
    CHECK_FALSE(rig.conn.link_death());
}

TEST_CASE("mock server: character selection and add-on consent leave time for the player's decision") {
    ManualClock clock;
    plugin::Hooks hooks;
    std::optional<AppPacket> held;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::World, plugin::Direction::In, to_wire(Op::ZoneServerInfo),
                    [&](AppPacket& packet) {
                        if (held) return plugin::Flow::Continue;
                        held = packet;
                        return plugin::Flow::Drop;
                    });
    auto options = quick_options();
    bool consent = false;
    options.waiting_for_consent = [&] { return consent; };
    options.hooks = &hooks;
    options.session.clock = clock.source();
    options.session.service_interval = 0ms;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_character_select());
    auto pause = [&] {
        for (int i = 0; i < 4; ++i) {
            clock.advance(60s);
            rig.server.world.send_keepalive();
            rig.step();
        }
    };
    clock.hold();
    pause();
    REQUIRE(rig.conn.state() == ConnectionState::CharacterSelect);
    rig.conn.enter_world("Gennro");
    REQUIRE(rig.until([&] { return held && rig.server.world.unacked() == 0; }));
    consent = true;
    pause();
    REQUIRE(rig.conn.state() == ConnectionState::EnteringWorld);
    consent = false;
    rig.step();
    rig.server.world.send_reliable(*held);
    REQUIRE(rig.until_state(ConnectionState::InZone));
}

TEST_CASE("mock server: each zone admission step gets its own deadline, even during a transfer") {
    ManualClock clock;
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    options.session.clock = clock.source();
    options.session.service_interval = 0ms;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    bool hold_weather = true, hold_completion = true;
    std::optional<AppPacket> weather, completion;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::In, to_wire(Op::Weather),
                    [&](AppPacket& p) {
                        if (!hold_weather) return plugin::Flow::Continue;
                        weather = p;
                        return plugin::Flow::Drop;
                    });
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::In, to_wire(Op::WorldObjectsSent),
                    [&](AppPacket& p) {
                        if (!hold_completion) return plugin::Flow::Continue;
                        completion = p;
                        return plugin::Flow::Drop;
                    });
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return weather && rig.server.zone.unacked() == 0; }));
    REQUIRE(rig.server.zone_entries == 2);
    REQUIRE(rig.conn.state() == ConnectionState::ZoneEntering);
    clock.hold();
    auto advance = [&](std::chrono::milliseconds time) {
        clock.advance(time);
        rig.server.zone.send_keepalive();
        rig.step();
    };
    advance(90s);
    bool missing_weather = false, missing_completion = false;
    SUBCASE("weather never arrives") { missing_weather = true; }
    SUBCASE("completion never arrives") { missing_completion = true; }
    SUBCASE("a delayed completion still works") {}
    if (missing_weather) {
        advance(90s);
        CHECK(rig.conn.state() == ConnectionState::Disconnected);
        CHECK(rig.conn.error().find("weather") != std::string::npos);
        return;
    }
    hold_weather = false;
    rig.server.zone.send_reliable(*weather);
    REQUIRE(rig.until([&] { return completion && rig.server.zone.unacked() == 0; }));
    advance(90s); // past the first deadline, but we have made progress
    REQUIRE(rig.conn.state() == ConnectionState::ZoneEntering);
    rig.server.zone.send_reliable(*weather); // a duplicate is not progress
    REQUIRE(rig.until([&] { return rig.server.zone.unacked() == 0; }));
    advance(89999ms);
    REQUIRE(rig.conn.state() == ConnectionState::ZoneEntering);
    if (missing_completion) {
        advance(1ms);
        CHECK(rig.conn.state() == ConnectionState::Disconnected);
        CHECK(rig.conn.error().find("zone to finish loading") != std::string::npos);
        CHECK_FALSE(rig.conn.link_death());
        CHECK(MockEqServer::count(rig.server.zone_log, Op::ClientReady) == 1);
    } else {
        hold_completion = false;
        rig.server.zone.send_reliable(*completion);
        REQUIRE(rig.until([&] {
            return rig.conn.state() == ConnectionState::InZone &&
                   MockEqServer::count(rig.server.zone_log, Op::ClientReady) == 2;
        }));
        CHECK(rig.conn.zone_id() == 1);
    }
}

TEST_CASE("mock server: an unavailable destination during a transfer ends the previous character session") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.server.config.zone_unavailable = true;
    REQUIRE(rig.conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(rig.conn.error().find("not available") != std::string::npos);
    CHECK(rig.server.zone_entries == 1);
}

TEST_CASE("mock server: a world server that never answers fails the connection") {
    // ConnectionOptions::session shortens the 10 s connect timeout; nothing listens on the mock side.
    platform::UdpSocket silent;
    std::string error;
    auto local = platform::Endpoint::v4(127, 0, 0, 1, 0);
    REQUIRE(silent.open(platform::Endpoint::Family::V4, error, &local));
    ConnectionOptions options = quick_options();
    options.session.connect_timeout = 250ms;
    EmptyGameDir dir;
    GameDir game(dir.path());
    GameConnection conn(game, options);
    WorldTicket ticket;
    ticket.account_id = 77;
    ticket.session_key = "ABCDEFGHIJ";
    ticket.world_host = "127.0.0.1";
    ticket.world_port = silent.local_endpoint()->port;
    conn.start(ticket);
    CHECK(conn.state() == ConnectionState::WorldConnecting);
    REQUIRE(pump([&] { conn.update(); }, [&] { return conn.state() == ConnectionState::Disconnected; }));
    CHECK(conn.error().find("lost the connection to the world server: no session response from 127.0.0.1:") == 0);
    CHECK(!conn.link_death()); // it never connected
}

TEST_CASE("mock server: a silent zone link dies after the idle timeout, a keepalive keeps it alive") {
    // The client's limit is 180 s without a datagram (the original's); ConnectionOptions::session shortens it. EQEmu
    // sends a keepalive after 9 s of silence (docs/protocol/session.md, Timings). The sessions run on a held clock
    // from the zone-in on, so only the test's advances count.
    ConnectionOptions options = quick_options();
    options.session.idle_timeout = 400ms;
    ManualClock clock;
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();

    for (int i = 0; i < 8; ++i) {
        clock.advance(80ms);
        auto before = rig.conn.zone_session_stats()->datagrams_received;
        rig.server.zone.send_keepalive();
        REQUIRE(rig.until([&] { return rig.conn.zone_session_stats()->datagrams_received > before; }));
    }
    CHECK(rig.conn.state() == ConnectionState::InZone);

    clock.advance(401ms);
    REQUIRE(rig.until_state(ConnectionState::Disconnected));
    CHECK(rig.conn.error().find("lost the connection to the zone server: connection to 127.0.0.1:") == 0);
    CHECK(rig.conn.error().find("timed out") != std::string::npos);
}

TEST_CASE("mock server: the Options' chat filters go to the zone (OP_SetServerFilter) and to the character's chat.ini") {
    // The character's files under a scratch servers/ folder; the asset folder's eqclient.ini is only read.
    EmptyGameDir servers;
    ConnectionOptions options = quick_options();
    options.profile_id = "test-server";
    options.servers_dir = servers.path();
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    auto& server = rig.server;
    const std::string eqclient = "[Options]\nBadWord=0\n";
    { std::ofstream(rig.dir.path() / "eqclient.ini", std::ios::binary) << eqclient; }
    rig.game.rescan();
    test::seed_defaults(rig.game);
    // An earlier build's characters/<name>/ (no world folder): copied to the world's folder on entering the world.
    const std::filesystem::path unsorted = servers.path() / "test-server" / "characters" / "Gennro" / "chat.ini";
    std::filesystem::create_directories(unsorted.parent_path());
    { std::ofstream(unsorted, std::ios::binary) << "[TextColors]\nUser_1_Red=10\n"; }
    REQUIRE(rig.to_zone());
    // Sent once the zone-in completes: [Defaults] ServerFilter, then the 34 settings, the defaults (guild chat shown:
    // 1, at EQEmu's FilterGuildChat 1).
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::SetServerFilter) == 1; }));
    auto filter_packet = [&](int n) {
        int seen = 0;
        for (const auto& p : server.zone_log)
            if (from_wire(p.opcode) == Op::SetServerFilter && ++seen == n) return p;
        return AppPacket{};
    };
    auto setting = [](const AppPacket& p, int f) {
        std::uint32_t v = 0;
        std::memcpy(&v, p.data.data() + (f + 1) * 4, 4);
        return v;
    };
    AppPacket first = filter_packet(1);
    CHECK(first.data.size() == 140);
    std::uint32_t server_filter = 1;
    std::memcpy(&server_filter, first.data.data(), 4);
    CHECK(server_filter == 0); // no [Defaults] ServerFilter
    CHECK(setting(first, 0) == 1);
    CHECK(setting(first, game::kFilterBadWord) == 0);
    // PC spells to "group only" (2): sent again, kept for the next start.
    conn.change_chat_filter(7, 2);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::SetServerFilter) == 2; }));
    CHECK(setting(filter_packet(2), 7) == 2);
    CHECK(conn.chat_filters().mode(7) == 4);
    IniFile ini;
    REQUIRE(ini.load(servers.path() / "test-server" / "characters" / "Mock EQEmu" / "Gennro" / "chat.ini"));
    CHECK(ini.get_int("Options", "PCSpells", -1) == 2);
    conn.change_server_filter(true);
    REQUIRE(rig.until([&] { return MockEqServer::count(server.zone_log, Op::SetServerFilter) == 3; }));
    CHECK(ByteReader(filter_packet(3).data).le<std::uint32_t>() == 1);
    REQUIRE(ini.load(servers.path() / "test-server" / "characters" / "Mock EQEmu" / "Gennro" / "chat.ini"));
    CHECK(ini.get_int("Defaults", "ServerFilter", 0) == 1);
    CHECK(ini.get_int("TextColors", "User_1_Red", -1) == 10); // the copied file's
    IniFile old_ini;
    REQUIRE(old_ini.load(unsorted));
    CHECK_FALSE(old_ini.get("Options", "PCSpells")); // the earlier build's file is left as it was
    std::ifstream in(rig.dir.path() / "eqclient.ini", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == eqclient);
}

TEST_CASE("game clock: elapsed minutes carry through the EQ calendar") {
    ManualClock clock;
    clock.hold();
    ConnectionOptions options;
    options.session.clock = clock.source();
    EmptyGameDir dir;
    GameDir game(dir.path());
    GameConnection conn(game, options);
    CHECK_FALSE(conn.time_of_day());
    CHECK_FALSE(conn.current_time_of_day());
    auto check_time = [&](int hour, int minute, int day, int month, std::uint32_t year) {
        const auto time = conn.current_time_of_day();
        REQUIRE(time);
        CHECK(time->hour == hour);
        CHECK(time->minute == minute);
        CHECK(time->day == day);
        CHECK(time->month == month);
        CHECK(time->year == year);
    };
    conn.receive_zone_packet_for_test(encode(TimeOfDay{14, 58, 27, 12, 3200}));
    check_time(14, 58, 27, 12, 3200);
    clock.advance(2999ms);
    check_time(14, 58, 27, 12, 3200);
    clock.advance(1ms);
    check_time(14, 59, 27, 12, 3200);
    clock.advance(3000ms);
    check_time(15, 0, 27, 12, 3200);
    REQUIRE(conn.time_of_day());
    CHECK(conn.time_of_day()->hour == 14); // the sky's packet snapshot stays unchanged
    CHECK(conn.time_of_day()->minute == 58);

    conn.receive_zone_packet_for_test(encode(TimeOfDay{24, 59, 28, 12, 3200}));
    clock.advance(2999ms);
    check_time(24, 59, 28, 12, 3200);
    clock.advance(1ms);
    check_time(1, 0, 1, 1, 3201);
    // A long gap carries whole years too: a year and one day, hour and minute.
    clock.advance(std::chrono::milliseconds{(12LL * 28 * 24 * 60 + 24 * 60 + 61) * 3000});
    check_time(2, 1, 2, 1, 3202);
}

TEST_CASE("game clock: every server time packet replaces the elapsed-time reference") {
    ManualClock clock;
    clock.hold();
    ConnectionOptions options;
    options.session.clock = clock.source();
    EmptyGameDir dir;
    GameDir game(dir.path());
    GameConnection conn(game, options);
    const auto packet = encode(TimeOfDay{8, 59, 5, 6, 3200});
    conn.receive_zone_packet_for_test(packet);
    clock.advance(2999ms);
    conn.receive_zone_packet_for_test(packet); // even an identical packet starts a new reference
    clock.advance(1ms);
    auto time = conn.current_time_of_day();
    REQUIRE(time);
    CHECK(time->hour == 8);
    CHECK(time->minute == 59);
    clock.advance(2999ms);
    time = conn.current_time_of_day();
    REQUIRE(time);
    CHECK(time->hour == 9);
    CHECK(time->minute == 0);

    conn.receive_zone_packet_for_test(encode(TimeOfDay{4, 10, 2, 3, 3199}));
    time = conn.current_time_of_day();
    REQUIRE(time);
    CHECK(time->hour == 4);
    CHECK(time->minute == 10);
    CHECK(time->day == 2);
    CHECK(time->month == 3);
    CHECK(time->year == 3199);
    clock.advance(3000ms);
    time = conn.current_time_of_day();
    REQUIRE(time);
    CHECK(time->hour == 4);
    CHECK(time->minute == 11);
}

TEST_CASE("mock server: /time reports the advancing game hour and the local time") {
    ManualClock clock;
    ConnectionOptions options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    {
        std::ofstream strings(rig.dir.path() / "eqstr_us.txt", std::ios::app);
        strings << "6706 GAME %1\n12389 LOCAL %1\n";
    }
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    clock.hold();
    rig.chat();
    rig.conn.receive_zone_packet_for_test(encode(TimeOfDay{13, 59, 28, 12, 3200}));
    rig.conn.send_command("/time");
    auto lines = rig.chat();
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].kind == ChatEvent::Kind::System);
    CHECK(lines[0].text.starts_with("GAME "));
    CHECK(lines[0].text.ends_with("December 28, 3200 - 12 PM"));
    CHECK(lines[1].text.starts_with("LOCAL "));
    CHECK(lines[1].text.size() > std::strlen("LOCAL "));

    clock.advance(3000ms);
    rig.conn.send_command("/time");
    lines = rig.chat();
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].text.starts_with("GAME "));
    CHECK(lines[0].text.ends_with("December 28, 3200 - 1 PM"));
    CHECK(lines[1].text.starts_with("LOCAL "));
    CHECK(lines[1].text.size() > std::strlen("LOCAL "));
}

TEST_CASE("mock server: /time on Luclin and in the Plane of Time says the time cannot be told, then the local time") {
    Rig rig;
    {
        std::ofstream strings(rig.dir.path() / "eqstr_us.txt", std::ios::app);
        strings << "4036 NO MEANING\n6706 GAME %1\n12388 NO SUN\n12389 LOCAL %1\n";
    }
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    rig.conn.receive_zone_packet_for_test(encode(TimeOfDay{13, 59, 28, 12, 3200}));
    const auto time_in = [&](std::uint16_t zone_id, const char* short_name) {
        NewZone zone;
        zone.zone_id = zone_id;
        zone.zone_short_name = short_name;
        rig.conn.receive_zone_packet_for_test(encode(zone));
        REQUIRE(rig.conn.zone_id() == zone_id);
        rig.chat();
        rig.conn.send_command("/time");
        return rig.chat();
    };
    auto lines = time_in(152, "nexus");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].kind == ChatEvent::Kind::System);
    CHECK(lines[0].text == "NO SUN");
    CHECK(lines[1].text.starts_with("LOCAL "));

    lines = time_in(219, "potimea");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].text == "NO MEANING");
    CHECK(lines[1].text.starts_with("LOCAL "));

    lines = time_in(223, "potimeb");
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].text == "NO MEANING");

    lines = time_in(2, "qeynos2"); // back on Norrath
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].text.starts_with("GAME "));
    CHECK(lines[1].text.starts_with("LOCAL "));
}

TEST_CASE("mock server: an item preview request is answered with the held item; an unknown id gets nothing") {
    Rig rig;
    REQUIRE(rig.to_zone());
    const net::Item* sword = rig.conn.inventory().at(net::ItemSlot::possessions(net::kSlotPrimary));
    REQUIRE(sword);
    // Alt + right click (Send_OP_ItemPreviewRequest): the mock answers on the same opcode, as EQEmu's
    // Handle_OP_ItemPreview, and the preview has the item.
    rig.conn.preview_item(sword);
    CHECK(rig.conn.item_preview().open);
    REQUIRE(rig.until([&] { return rig.server.item_previews == 1; }));
    REQUIRE(rig.until([&] { return rig.conn.item_preview().item.has_value(); }));
    CHECK(rig.conn.item_preview().item->id == 1001);
    CHECK(rig.conn.item_preview().item->name == "Short Sword");

    // An id the character does not hold: no answer, the count stays.
    rig.conn.preview_item_id(999999);
    CHECK_FALSE(rig.until([&] { return rig.server.item_previews != 1; }, std::chrono::milliseconds(300)));
}

TEST_CASE("mock server: a character's spells fill its book and gems in order; a report's text is kept") {
    MockConfig config = MockConfig::standard();
    config.characters[0].spells = {200, 14};
    std::vector<std::string> said;
    config.on_report = [&](const std::string& text) { said.push_back(text); };
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.profile());
    const auto& p = *rig.conn.profile();
    REQUIRE(p.mem_spells.size() >= 3);
    CHECK(p.mem_spells[0] == 200);
    CHECK(p.mem_spells[1] == 14); // (Strike: a nuke, which needs its target in sight)
    CHECK(p.mem_spells[2] == 0xffffffffu);
    REQUIRE(p.spell_book.size() >= 3);
    CHECK(p.spell_book[0] == 200);
    CHECK(p.spell_book[1] == 14);
    CHECK(p.spell_book[2] == 0xffffffffu);

    rig.conn.send_command("/report Guard_Bob");
    REQUIRE(rig.until([&] { return rig.server.reports.size() == 1; }));
    CHECK(rig.server.reports[0].starts_with("Guard_Bob|Gennro|"));
    REQUIRE(said.size() == 1);
    CHECK(said[0] == rig.server.reports[0]);
}

TEST_CASE("mock server: with xtarget_slots the extended target list is sent at zone-in and a slot request answered") {
    MockConfig config = MockConfig::standard();
    config.xtarget_slots = 5;
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return rig.conn.xtargets().slots.size() == 5; }));
    CHECK(rig.conn.xtargets().slots[0].spawn_id == 0);
    // A specific NPC by name (as /xtarget set 1 Guard_Bob, or the window's "set current target"): its spawn.
    std::uint32_t bob = 0;
    for (const auto& [id, s] : rig.conn.world().spawns)
        if (s.name == "Guard_Bob") bob = id;
    REQUIRE(bob != 0);
    rig.conn.xtarget_request(0, 3, "Guard_Bob");
    REQUIRE(rig.until([&] { return rig.conn.xtargets().slots[0].spawn_id == bob; }));
    CHECK(rig.conn.xtargets().slots[0].name == "Guard_Bob");
    CHECK(rig.conn.xtargets().slots[0].status != 0);
    // A name not in the zone: the slot comes back empty (and a specific NPC slot turns back into an auto hater).
    const int before = rig.server.xtarget_requests;
    rig.conn.xtarget_request(1, 3, "Nobody_Here");
    REQUIRE(rig.until([&] { return rig.server.xtarget_requests == before + 1; }));
    REQUIRE(rig.until([&] { return rig.conn.xtargets().slots[1].type == 1; }));
    CHECK(rig.conn.xtargets().slots[1].spawn_id == 0);
}
