#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <utility>

#include "core/file_writer.h"
#include "core/ini_file.h"
#include "game/group.h"
#include "game/social.h"
#include "game/world_state.h"
#include "mock_server/harness.h"
#include "net/group_packets.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

TEST_CASE("recent teammates: a party filling up, zoning and disbanding") {
    game::RecentTeammates history;
    game::WorldState world;
    game::GuildState guild;
    game::GroupState party;
    world.zone_long_name = "First zone";
    REQUIRE(party.add("Me", 70, false, {}));
    REQUIRE(party.add("Merc", 65, true, "Me"));
    history.observe(party, world, guild, "me", 100);
    CHECK(history.groups().empty());
    REQUIRE(party.add("Tank", 65, false, {}));
    history.observe(party, world, guild, "me", 101);
    REQUIRE(party.add("Healer", 65, false, {}));
    history.observe(party, world, guild, "me", 102);
    REQUIRE(history.groups().size() == 1);
    REQUIRE(history.groups().front().members.size() == 2);
    CHECK(history.groups().front().members.front().level == 0); // placeholder in the group packet
    const auto revision = history.revision();
    std::swap(party.slots[2], party.slots[3]);
    history.observe(party, world, guild, "me", 103);
    CHECK(history.revision() == revision);
    world.zone_long_name = "Second zone";
    history.observe(party, world, guild, "me", 104);
    REQUIRE(history.groups().size() == 1);
    CHECK(history.groups().front().zone == "Second zone");
    CHECK(history.groups().front().when == 104);
    REQUIRE(party.remove("Tank"));
    history.observe(party, world, guild, "me", 105);
    CHECK(history.contains("Tank"));
    REQUIRE(party.add("Other", 65, false, {}));
    history.observe(party, world, guild, "me", 106);
    REQUIRE(history.groups().size() == 2);
    CHECK(history.groups().front().when == 106);
    CHECK(history.groups().front().members.size() == 2);
    CHECK(history.groups().back().members.size() == 2);
    history.observe({}, world, guild, "me", 107);
    history.observe(party, world, guild, "me", 108);
    REQUIRE(history.groups().size() == 3);
    CHECK(history.groups().front().when == 108);
}

TEST_CASE("recent teammates: only visible spawn details and public guild names") {
    game::RecentTeammates history;
    game::WorldState world;
    game::GroupState party;
    game::GuildState guild;
    REQUIRE(party.add("Me", 70, false, {}));
    REQUIRE(party.add("Tank", 65, false, {}));
    history.observe(party, world, guild, "Me", 10);
    auto& player = world.spawns[20];
    player.id = 20;
    player.name = "Tank";
    player.class_id = 3;
    player.race = 8;
    player.gender = 1;
    player.level = 52;
    player.guild_id = 123;
    player.guild_show = true;
    history.observe(party, world, guild, "Me", 11);
    REQUIRE(history.groups().size() == 1);
    REQUIRE(history.groups().front().members.size() == 1);
    const auto current = [&] { return history.groups().front().members.front(); };
    CHECK(current().guild.empty());
    CHECK(current().level == 52);
    CHECK(current().class_id == 3);
    CHECK(current().race == 8);
    CHECK(current().gender == 1);
    guild.names[123] = "Friends";
    history.observe(party, world, guild, "Me", 12);
    CHECK(current().guild == "Friends");
    player.guild_show = false;
    history.observe(party, world, guild, "Me", 13);
    CHECK(current().guild.empty());
    player.guild_show = true;
    player.anon = 1;
    history.observe(party, world, guild, "Me", 14);
    CHECK(current().guild.empty());
    CHECK(current().level == 0);
    CHECK(current().class_id == 0);
    CHECK(current().race == 0);
    CHECK(current().gender == 2);
    player.anon = 2;
    history.observe(party, world, guild, "Me", 15);
    CHECK(current().guild == "Friends"); // roleplaying still shows the guild
    CHECK(current().class_id == 0);
    CHECK(history.groups().size() == 1);
}

TEST_CASE("recent teammates: a late mercenary spawn corrects an unmarked roster slot") {
    game::RecentTeammates history;
    game::WorldState world;
    game::GroupState party;
    REQUIRE(party.add("Me", 70, false, {}));
    REQUIRE(party.add("Helper", 65, false, {}));
    history.observe(party, world, {}, "Me", 10);
    REQUIRE(history.contains("Helper"));
    auto& merc = world.spawns[20];
    merc.id = 20;
    merc.name = "Helper";
    merc.is_npc = true;
    merc.mercenary = true;
    history.observe(party, world, {}, "Me", 11);
    CHECK(history.groups().empty());
}

TEST_CASE("recent teammates: notes follow a name through groups and a reload on this character only") {
    ScratchDir dir("recent_teammates");
    const auto file = dir.path() / "recent_teammates.ini";
    game::RecentTeammates history;
    history.load(file);
    game::GroupState party;
    REQUIRE(party.add("Friend", 65, false, {}));
    history.observe(party, {}, {}, "Me", 4102444800LL);
    CHECK_FALSE(history.set_note("Stranger", "text"));
    CHECK_FALSE(history.set_note("Friend", "a\n[Header]"));
    CHECK_FALSE(history.set_note("Friend", "a\rb"));
    CHECK_FALSE(game::RecentTeammates::valid_note("\xc0\x80"));
    CHECK_FALSE(game::RecentTeammates::valid_note("\xe2\x82"));
    CHECK_FALSE(game::RecentTeammates::valid_note("\xed\xa0\x80"));
    CHECK_FALSE(game::RecentTeammates::valid_note("\xf4\x90\x80\x80"));
    std::string note = "  Party = ";
    while (note.size() < 178) note += 'a';
    note += "\xc3\xa9 ";
    CHECK_FALSE(history.set_note("Friend", note + "!"));
    REQUIRE(history.set_note("friend", note));
    history.observe({}, {}, {}, "Me", 4102444801LL);
    history.observe(party, {}, {}, "Me", 4102444802LL);
    const auto before = history.revision();
    const auto owner = history.character_id();
    history.load(dir.path() / "another.ini");
    CHECK(history.revision() > before);
    CHECK(history.character_id() != owner);
    CHECK(history.groups().empty());
    CHECK(history.note("Friend").empty());
    history.load(file);
    REQUIRE(history.groups().size() == 2);
    CHECK(history.groups().front().when == 4102444802LL);
    CHECK(history.note("FRIEND") == note);
    REQUIRE(history.set_note("Friend", ""));
    history.load(file);
    CHECK(history.note("Friend").empty());
    CHECK(core::file_writer().flush(file));
    // a damaged newest group leaves the one after it
    IniFile damaged;
    REQUIRE(damaged.load(file));
    damaged.set("Group0", "When", "");
    REQUIRE(damaged.save(file));
    history.load(file);
    REQUIRE(history.groups().size() == 1);
    CHECK(history.groups().front().when == 4102444800LL);
}

TEST_CASE("recent teammates: bounded history drops a note only when its last group leaves") {
    game::RecentTeammates history;
    for (int i = 0; i <= game::RecentTeammates::kMaxGroups; ++i) {
        game::GroupState party;
        REQUIRE(party.add("Friend" + std::to_string(i), 1, false, {}));
        REQUIRE(party.add("Regular", 1, false, {}));
        history.observe(party, {}, {}, "Me", i);
        if (i == 0) {
            REQUIRE(history.set_note("Friend0", "old"));
            REQUIRE(history.set_note("Regular", "keep"));
        }
    }
    REQUIRE(history.groups().size() == game::RecentTeammates::kMaxGroups);
    CHECK(history.groups().back().when == 1);
    CHECK_FALSE(history.contains("Friend0"));
    CHECK(history.note("Friend0").empty());
    CHECK(history.note("regular") == "keep");
}

TEST_CASE("recent teammates: a confirmed group can be invited again without accepting an incoming invite") {
    ScratchDir dir("recent_invites");
    auto options = quick_options();
    options.servers_dir = dir.path();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    auto& history = conn.recent_teammates();
    CHECK(history.groups().empty());
    CHECK_FALSE(conn.invite_teammate("Friend"));
    GroupUpdateB roster;
    roster.leader = "Gennro";
    roster.members.emplace_back().name = "Gennro";
    auto& friend_slot = roster.members.emplace_back();
    friend_slot.slot = 1;
    friend_slot.name = "Friend";
    zone.send_reliable(encode(roster));
    REQUIRE(rig.until([&] { return history.contains("Friend"); }));
    CHECK_FALSE(conn.invite_teammate("Friend"));
    REQUIRE(history.set_note("Friend", "private"));
    zone.send_reliable(encode(GroupJoin{"", "Other", 0, 65}));
    REQUIRE(rig.until([&] { return history.contains("Other"); }));
    REQUIRE(history.groups().size() == 1);
    zone.send_reliable(encode_group_generic(Op::GroupDisbandYou, {"Gennro", "Gennro"}));
    REQUIRE(rig.until([&] { return !conn.group().active; }));
    zone.send_reliable(encode(GroupInvite{"Gennro", "Stranger"}));
    REQUIRE(rig.until([&] { return conn.group().inviter == "Stranger"; }));
    CHECK_FALSE(history.contains("Stranger"));
    CHECK_FALSE(conn.invite_teammate("Friend"));
    CHECK(conn.group().inviter == "Stranger");
    conn.decline_group_invite();
    REQUIRE(conn.invite_teammate("Friend"));
    const auto& log = rig.server.zone_log;
    REQUIRE(rig.until([&] {
        return std::any_of(log.begin(), log.end(), [](const AppPacket& p) { return p.opcode == to_wire(Op::GroupInvite); });
    }));
    for (const auto& p : log) {
        CHECK(p.opcode != to_wire(Op::GroupFollow));
        CHECK(p.opcode != to_wire(Op::GroupFollow2));
        if (p.opcode != to_wire(Op::GroupInvite)) continue;
        auto invite = decode_group_invite(p);
        REQUIRE(invite);
        CHECK(invite->invitee == "Friend");
        CHECK(invite->inviter == "Gennro");
    }
    const auto file = conn.own_files().recent_teammates();
    REQUIRE(core::file_writer().flush(file));
    game::RecentTeammates saved;
    saved.load(file);
    CHECK(saved.note("friend") == "private");
    CHECK(saved.contains("Other"));
}
