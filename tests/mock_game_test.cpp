// Offline integration tests: a real GameConnection (world and zone sessions, the SOE layer under them) against the
// in-process mock EQEmu in tests/mock_server/. The scripts follow docs/protocol/rof2-packets.md section 1 and
// docs/protocol/session.md; where the client does something those documents do not settle, the test says so and
// docs/unknowns.md has the row.

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>

#include "app/actions_ui.h"
#include "app/fast_camp_option.h"
#include "assets/character.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "game/coords.h"
#include "game/item_links.h"
#include "game/mounts.h"
#include "game/position_tracker.h"
#include "game/spawn_animation.h"
#include "game/spells.h"
#include "game/zoning.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/chat_server.h"
#include "net/door_packets.h"
#include "net/group_packets.h"
#include "net/packet_io.h"
#include "net/player_packets.h"
#include "net/spell_packets.h"
#include "net/tribute_packets.h"
#include "platform/udp_socket.h"
#include "plugin/hooks.h"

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

TEST_CASE("mock server: the same zone-in with the zone stream compressed and XORed") {
    // EQEmu may compress the zone stream (Network:CompressZoneStream); the profile alone is ~25 KB, so this also
    // reassembles dozens of compressed fragments.
    MockConfig config = MockConfig::standard();
    config.zone_params.passes = {soe::EncodePass::Compression, soe::EncodePass::Xor};
    Rig rig(std::move(config));
    check_full_zone_in(rig);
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

TEST_CASE("mock server: /camp on a mount camps from the saddle; getting off cancels it") {
    // Send_OP_Camp @0x5317a0 refuses a mounted player (12291 standing, 12292 sitting). Hailstone's deliberate
    // difference (docs/mechanics.md "Camp"): the camp goes ahead on a mount without sitting, and holds while mounted.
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
    conn.camp();
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(!conn.sitting());
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    CHECK(in_order(server.zone_log, {Op::Save, Op::Camp}));
    CHECK(MockEqServer::count(server.zone_log, Op::SpawnAppearance) == 0); // no sit
    CHECK(has_line(rig.chat(), "CAMPING")); // eqstr 12293
    CHECK_FALSE(has_line(rig.chat(), "[12291]"));
    // Still mounted and standing: the camp tick keeps it.
    rig.step();
    CHECK(conn.state() == ConnectionState::Camping);
    // Off the mount, standing: cancelled as any other stand (12683).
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

TEST_CASE("mock server: the target and pet windows keep no buff slot past RoF2's 97") {
    Rig rig;
    REQUIRE(rig.to_zone());
    BuffIcons icons;
    icons.entity_id = 4321;
    icons.all_buffs = 1;
    for (std::uint32_t slot : {3u, 96u, 97u, 5000u, 0xfffffffeu}) icons.entries.push_back({slot, 12, 10, 0, "Gennro"});
    rig.server.zone.send_reliable(encode(icons, true)); // OP_TargetBuffs
    AppPacket pet = encode(icons, false);
    pet.opcode = to_wire(Op::PetBuffWindow);
    rig.server.zone.send_reliable(pet);
    REQUIRE(rig.until([&] { return !rig.conn.pet_buffs().empty(); })); // in order: the target's came first
    const auto& target = rig.conn.spell_state().target_buffs;
    REQUIRE(target.size() == 2);
    CHECK(target[0].first == 3);
    CHECK(target[1].first == 96);
    REQUIRE(rig.conn.pet_buffs().size() == 2);
    CHECK(rig.conn.pet_buffs()[1].first == 96);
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
