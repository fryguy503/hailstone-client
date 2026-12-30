// Groups, raids, tasks and expeditions: the shared task and expedition commands (/task*, /dz*), the task window's
// shared task page, /grouproles with its role sets, /groupleader, and the group role changes (CGroupBase_SetMemberRole).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>

#include "app/lua_ui.h"
#include "core/ini_file.h"
#include "game/combat.h"
#include "game/group_role_sets.h"
#include "game/leadership.h"
#include "game/target_indicator.h"
#include "mock_server/harness.h"
#include "mq/parse.h"
#include "mq/tlo.h"
#include "net/dz_packets.h"
#include "net/group_packets.h"
#include "net/notice_packets.h"
#include "net/packet_io.h"
#include "net/social_packets.h"
#include "net/task_packets.h"
#include "core/byte_io.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

std::string field(const AppPacket& p, std::size_t at, std::size_t n = 64) {
    std::string s;
    for (std::size_t i = at; i < at + n && i < p.data.size() && p.data[i] != std::byte{0}; ++i)
        s.push_back(static_cast<char>(p.data[i]));
    return s;
}

std::vector<AppPacket> sent(const MockEqServer& server, Op op) {
    std::vector<AppPacket> out;
    for (const auto& p : server.zone_log)
        if (p.opcode == to_wire(op)) out.push_back(p); // 0x36e8 is both OP_AvaliableTask and OP_SharedTaskAddPlayer
    return out;
}

// EQEmu's pass-through DelegateAbility_Struct, authored from field offsets rather than the client encoder.
AppPacket raid_delegate(std::uint32_t ability, std::uint32_t member, bool removed, std::uint32_t entity,
                        const std::string& name) {
    ByteWriter w;
    w.le(ability);
    w.le(member);
    w.le<std::uint32_t>(removed ? 1u : 0u);
    w.zeros(8);
    w.le(entity);
    w.zeros(4);
    w.fixed_string(name, 64);
    return AppPacket(0x2b33, w.take());
}

AppPacket leadership_target(std::uint16_t opcode, std::uint32_t entity, std::uint32_t number) {
    ByteWriter w;
    w.le(entity);
    w.le(number);
    w.zeros(64);
    return AppPacket(opcode, w.take());
}

// Puts the mock's character (Gennro) in a group led by `leader` with the others.
void group_up(MockEqServer& server, const std::string& leader, std::vector<std::string> others) {
    GroupUpdateB u;
    u.group_id = 7;
    u.leader = leader;
    std::uint32_t slot = 0;
    GroupUpdateMember me;
    me.slot = slot++;
    me.name = "Gennro";
    u.members.push_back(me);
    for (auto& n : others) {
        GroupUpdateMember m;
        m.slot = slot++;
        m.name = n;
        u.members.push_back(m);
    }
    server.zone.send_reliable(encode(u));
}

AppPacket group_index_packet(const std::string& name, std::int32_t index) {
    ByteWriter w;
    w.fixed_string(name, 64);
    w.le(index);
    return AppPacket(0x063a, w.take());
}

AppPacket leadership_table_packet(std::uint16_t opcode, std::uint32_t group_rank, std::uint32_t raid_rank) {
    ByteWriter w;
    w.fixed_string("DifferentName", 64);
    for (int i = 0; i < 64; ++i) w.le<std::uint32_t>(i == 7 ? group_rank : i == 22 ? raid_rank : 0);
    return AppPacket(opcode, w.take());
}

std::vector<ChatEvent> wait_for_social_packets(Rig& rig) {
    constexpr std::uint32_t kFence = 987123;
    rig.server.zone.send_reliable(encode(SimpleMessage{kFence, 0, 0}));
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& line : rig.chat()) lines.push_back(std::move(line));
        return has_line(lines, "[987123]");
    }));
    std::erase_if(lines, [](const ChatEvent& line) { return line.text == "[987123]"; });
    return lines;
}

} // namespace

TEST_CASE("shared tasks: the commands' packets") {
    AppPacket a = encode_shared_task_add_player("Friend");
    CHECK(a.opcode == 0x36e8);
    REQUIRE(a.data.size() == 72);
    CHECK(field(a, 8) == "Friend");
    CHECK(encode_shared_task_remove_player("x").opcode == 0x4865);
    CHECK(encode_shared_task_make_leader("x").opcode == 0x37f2);
    CHECK(encode_shared_task_make_leader(std::string(90, 'n')).data.size() == 72);
    CHECK(field(encode_shared_task_make_leader(std::string(90, 'n')), 8).size() == 63);
    AppPacket list = encode_shared_task_player_list();
    CHECK(list.opcode == 0x5727);
    CHECK(list.data.size() == 8);
    AppPacket quit = encode_shared_task_quit();
    CHECK(quit.opcode == 0x322e);
    CHECK(quit.data.size() == 12);
}

TEST_CASE("group roles: GroupRole_GetName, GroupRoles_FormatList and OP_GroupRoles") {
    CHECK(std::string(game::group_role_name(1)) == "Main Tank");
    CHECK(std::string(game::group_role_name(3)) == "Puller");
    CHECK(game::group_role_name(0) == nullptr);
    CHECK(game::group_role_name(4) == nullptr);
    CHECK(game::format_group_roles(0, true) == "None");
    CHECK(game::format_group_roles(1 | 4, true) == "(1) Main Tank, (3) Puller");
    CHECK(game::format_group_roles(2 | 4, false) == "Main Assist, Puller");

    GroupRole r;
    r.member = "Tank";
    r.leader = "Gennro";
    r.role = 2;
    r.on = 1;
    AppPacket p = encode_group_role(r);
    REQUIRE(p.data.size() == 148);
    CHECK(p.opcode == 0x70e2);
    auto back = decode_group_role(p);
    REQUIRE(back);
    CHECK(back->member == "Tank");
    CHECK(back->leader == "Gennro");
    CHECK(back->role == 2);
    CHECK(back->on == 1);
}

TEST_CASE("group role sets: saved and read back from [GroupRoleLoadouts], sorted, found by name") {
    game::GroupRoleSets sets;
    CHECK(sets.free_slot() == 0);
    auto& s = sets.at(0);
    s.in_use = true;
    s.name = "Zeta";
    s.members[0] = {1, "Tank"};
    s.members[1] = {6, "Helper"};
    auto& t = sets.at(1);
    t.in_use = true;
    t.name = "alpha";
    sets.sort();
    CHECK(sets.at(0).name == "alpha"); // in use first, by name, case ignored
    CHECK(sets.find("ZETA") == 1);
    CHECK(sets.find("none") == -1);
    CHECK(sets.free_slot() == 2);
    CHECK(sets.take_dirty());
    IniFile ini;
    sets.save(ini);
    CHECK(ini.get_string("GroupRoleLoadouts", "GroupRoleLoadout2.name2") == "Helper");
    CHECK(ini.get_int("GroupRoleLoadouts", "GroupRoleLoadout2.roles2", 0) == 6);
    CHECK(ini.get_int("GroupRoleLoadouts", "GroupRoleLoadout3.inuse", -1) == 0);
    game::GroupRoleSets back;
    back.load(ini);
    CHECK(back.at(1).name == "Zeta");
    CHECK(back.at(1).members[0].name == "Tank");
    CHECK(back.at(1).members[0].roles == 1);
    CHECK_FALSE(back.at(2).in_use);
}

TEST_CASE("mock server: /dz, /task commands, the task window's shared task page and /grouproles") {
    Rig rig(MockConfig::standard(), quick_options());
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());

    // /dzaddplayer, /dzswapplayer (removed first, then added), /dzquit and /dzplayerlist go to the server as typed.
    conn.send_command("/dzaddplayer Friend extra");
    conn.send_command("/dzswapplayer Out In");
    conn.send_command("/dzquit");
    conn.send_command("/dzplayerlist");
    conn.send_command("/dzlisttimers");
    REQUIRE(rig.until([&] { return !sent(server, Op::DzListTimers).empty(); }));
    auto add = sent(server, Op::DzAddPlayer);
    REQUIRE(add.size() == 1);
    CHECK(field(add[0], 8) == "Friend");
    auto swap = sent(server, Op::DzSwapPlayer);
    REQUIRE(swap.size() == 1);
    CHECK(field(swap[0], 8) == "In");
    CHECK(field(swap[0], 72) == "Out");
    CHECK(sent(server, Op::DzQuit).size() == 1);
    CHECK(sent(server, Op::DzPlayerList).size() == 1);

    // /taskaddplayer, /taskmakeleader, /taskquit.
    conn.send_command("/taskaddplayer Pal");
    conn.send_command("/taskmakeleader Pal");
    conn.send_command("/taskquit");
    REQUIRE(rig.until([&] { return !sent(server, Op::SharedTaskQuit).empty(); }));
    auto tadd = sent(server, Op::SharedTaskAddPlayer);
    REQUIRE(tadd.size() == 1);
    CHECK(field(tadd[0], 8) == "Pal");
    CHECK(field(sent(server, Op::SharedTaskMakeLeader).at(0), 8) == "Pal");

    // The member list's leader and the member change.
    server.zone.send_reliable(encode(std::vector<SharedTaskMember>{{"Gennro", true}, {"Pal", false}}));
    REQUIRE(rig.until([&] { return conn.tasks().shared_members.size() == 2; }));
    CHECK(conn.tasks().shared_leader == "Gennro");
    CHECK(conn.shared_task_is_leader());
    server.zone.send_reliable(encode(SharedTaskMemberChange{false, "Pal"}));
    REQUIRE(rig.until([&] { return conn.tasks().shared_members.size() == 1; }));
    // The page's Remove Player with nothing selected sends nothing (0x230f).
    std::size_t removes = sent(server, Op::SharedTaskRemovePlayer).size();
    conn.shared_task_remove_selected(std::nullopt);
    conn.shared_task_remove_selected(std::string("Gennro"));
    REQUIRE(rig.until([&] { return sent(server, Op::SharedTaskRemovePlayer).size() == removes + 1; }));

    // /grouproles: not in a group sends nothing; in a group the leader sets a role by number.
    conn.send_command("/grouproles set Tank 1");
    group_up(server, "Gennro", {"Tank", "Healer"});
    REQUIRE(rig.until([&] { return conn.group().active && conn.group().count() == 3; }));
    conn.send_command("/grouproles set Tank 1");
    conn.send_command("/grouproles u Healer 3"); // "u": a prefix of unset
    conn.send_command("/grouproles set Tank 9");  // no such role (0x1db0)
    REQUIRE(rig.until([&] { return sent(server, Op::GroupRoles).size() == 2; }));
    auto roles = sent(server, Op::GroupRoles);
    auto first = decode_group_role(roles[0]);
    REQUIRE(first);
    CHECK(first->member == "Tank");
    CHECK(first->leader == "Gennro");
    CHECK(first->role == 1);
    CHECK(first->on == 1);
    auto second = decode_group_role(roles[1]);
    REQUIRE(second);
    CHECK(second->member == "Healer");
    CHECK(second->role == 3);
    CHECK(second->on == 0);

    // The server's role change (EQEmu's RoleNumber 3 is the puller); a role is one member's at a time.
    GroupRole change;
    change.member = "Healer";
    change.leader = "Gennro";
    change.role = 3;
    change.on = 1;
    AppPacket cp = encode_group_role(change);
    server.zone.send_reliable(cp);
    REQUIRE(rig.until([&] { return conn.group().slots[2].puller; }));
    change.member = "Tank";
    server.zone.send_reliable(encode_group_role(change));
    REQUIRE(rig.until([&] { return conn.group().slots[1].puller; }));
    CHECK_FALSE(conn.group().slots[2].puller);

    // Role sets: save the group's roles, load them (the leader sends each member's three roles).
    conn.send_command("/grouproles roleset save Raiders");
    REQUIRE(rig.until([&] { return conn.group_role_sets().find("raiders") == 0; }));
    CHECK(conn.group_role_sets().at(0).members[1].name == "Tank");
    CHECK(conn.group_role_sets().at(0).members[1].roles == 4);
    std::size_t before = sent(server, Op::GroupRoles).size();
    conn.send_command("/grouproles roleset load Raiders");
    REQUIRE(rig.until([&] { return sent(server, Op::GroupRoles).size() == before + 9; }));
    conn.send_command("/grouproles roleset delete Raiders");
    REQUIRE(rig.until([&] { return conn.group_role_sets().find("Raiders") == -1; }));
}

TEST_CASE("mock server: only the replacement expedition invitation can be answered") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const DzInvite first{"Alfa", "First", false, "", 1, 11};
    const DzInvite second{"Beta", "Second", true, "Prior", 2, 22};
    bool accept = true;
    SUBCASE("replace the visible invitation and accept the swap") {}
    SUBCASE("replace a queued invitation without disturbing the visible question") {
        conn.send_command("/surname Example");
        REQUIRE(conn.confirmation());
        REQUIRE(conn.confirmation()->id == kConfirmSurname);
        accept = false;
    }
    conn.receive_zone_packet_for_test(encode(first));
    conn.receive_zone_packet_for_test(encode(second));
    if (!accept) {
        REQUIRE(conn.confirmation());
        REQUIRE(conn.confirmation()->id == kConfirmSurname);
        conn.answer_confirmation(false);
    }
    REQUIRE(conn.confirmation());
    CHECK(conn.confirmation()->id == kConfirmDzInvite);
    CHECK(conn.confirmation()->text.find("Beta") != std::string::npos);
    CHECK(conn.confirmation()->text.find("Second") != std::string::npos);
    CHECK(conn.confirmation()->text.find("replacing Prior") != std::string::npos);
    conn.answer_confirmation(accept);
    CHECK_FALSE(conn.confirmation());
    CHECK_FALSE(conn.expedition().invite);
    conn.send_zone_packet(encode_random_request(1, 1));
    REQUIRE(rig.until([&] { return !sent(rig.server, Op::RandomReq).empty(); }));
    const auto replies = sent(rig.server, Op::DzExpeditionInviteResponse);
    REQUIRE(replies.size() == 2);
    CHECK(replies[0].data == encode_dz_invite_response(first, false).data);
    CHECK(replies[1].data == encode_dz_invite_response(second, accept).data);
}

TEST_CASE("mock server: zoning discards the expedition invitation with its question") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    conn.receive_zone_packet_for_test(encode(DzInvite{"Alfa", "First", false, "", 1, 11}));
    REQUIRE(conn.expedition().invite);
    REQUIRE(conn.request_zone_change(1, 0, glm::vec3(10.0f, 20.0f, 3.0f)));
    REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
    CHECK_FALSE(conn.confirmation());
    CHECK_FALSE(conn.expedition().invite);
}

TEST_CASE("mock server: expedition commands and invitation answers work until camp sends Logout") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    conn.send_command("/dzlisttimers");
    conn.dz_add_player("Friend");
    DzInvite invite;
    invite.inviter = "Leader";
    invite.expedition = "Test Expedition";
    server.zone.send_reliable(encode(invite));
    REQUIRE(rig.until([&] { return conn.confirmation() && conn.confirmation()->id == kConfirmDzInvite; }));
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return !sent(server, Op::DzExpeditionInviteResponse).empty(); }));
    CHECK(sent(server, Op::DzListTimers).size() == 1);
    CHECK(field(sent(server, Op::DzAddPlayer).at(0), 8) == "Friend");

    server.drop_on_logout = false;
    conn.set_fast_camp(true);
    REQUIRE(rig.until([&] { return server.logouts == 1; }));
    conn.send_command("/dzlisttimers");
    conn.dz_add_player("Too Late");
    conn.send_zone_packet(encode_random_request(1, 1));
    REQUIRE(rig.until([&] { return !sent(server, Op::RandomReq).empty(); }));
    CHECK(sent(server, Op::DzListTimers).size() == 1);
    CHECK(sent(server, Op::DzAddPlayer).size() == 1);
}

TEST_CASE("mock server: OP_GroupRename renames the member it names") {
    // HandleWorldMessage sends 0x5c24 to HandleWorldMessage_Group: GroupGeneric {old name, new name}.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    group_up(server, "Gennro", {"Member", "Friend"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));
    CHECK(to_wire(Op::GroupRename) == 0x5c24);
    server.zone.send_reliable(encode_group_generic(Op::GroupRename, {"Member", "Renamed"}));
    REQUIRE(rig.until([&] { return conn.group().has_member("Renamed"); }));
    CHECK_FALSE(conn.group().has_member("Member"));
    CHECK(conn.group().has_member("Friend"));
    CHECK(conn.group().count() == 3);
}

TEST_CASE("Group indicator pins: a late roster after zoning preserves pins until a confirmed departure") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    auto& server = rig.server;
    group_up(server, "Leader", {"Leader", "Friend"});
    REQUIRE(rig.until([&] { return c.group().count() == 3; }));
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.get_option = [](std::string_view key) { return key == "group_indicators" ? 1 : 0; };
    app::UiApi api(host);
    auto& pins = host.group_indicator_pins;
    REQUIRE(api.click_child("GroupWindow", "Hailstone_GroupPin1"));
    REQUIRE(api.click_child("GroupWindow", "Hailstone_GroupPin2"));
    REQUIRE(pins.pinned("Friend"));
    REQUIRE(pins.pinned("Leader"));

    const auto entries = server.zone_entries;
    server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return server.zone_entries == entries + 1 && c.state() == ConnectionState::InZone; }));
    REQUIRE_FALSE(c.group().active);
    // The loading screen is gone. The new zone has not sent GroupUpdateB yet.
    for (int frame = 0; frame < 120; ++frame) pins.retain(c.group());
    REQUIRE(pins.pinned("Friend"));
    REQUIRE(pins.pinned("Leader"));

    group_up(server, "Leader", {"Friend", "Leader"});
    REQUIRE(rig.until([&] { return c.group().count() == 3; }));
    pins.retain(c.group());
    CHECK(api.child_checked("GroupWindow", "Hailstone_GroupPin1").value_or(false));
    CHECK(api.child_checked("GroupWindow", "Hailstone_GroupPin2").value_or(false));
    c.receive_zone_packet_for_test(encode_group_generic(Op::GroupDisbandOther, {"Gennro", "Friend"}));
    pins.retain(c.group());
    CHECK_FALSE(pins.pinned("Friend"));
    REQUIRE(pins.pinned("Leader"));

    // The old group can end and a new one arrive between two HUD frames.
    for (const auto op : {Op::GroupDisbandYou, Op::GroupDelete}) {
        c.receive_zone_packet_for_test(encode_group_generic(op, {"Gennro", ""}));
        REQUIRE_FALSE(c.group().active);
        group_up(server, "Leader", {"Leader"});
        REQUIRE(rig.until([&] { return c.group().count() == 2; }));
        pins.retain(c.group());
        CHECK(pins.empty());
        REQUIRE(api.click_child("GroupWindow", "Hailstone_GroupPin1"));
        REQUIRE(pins.pinned("Leader"));
    }
}

TEST_CASE("mock server: the group Disband button works until camp sends Logout") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    group_up(server, "Leader", {"Leader", "Friend"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);

    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(api.click_child("GroupWindow", "DisbandButton"));
    REQUIRE(rig.until([&] { return !sent(server, Op::GroupDisband).empty(); }));
    const auto requests = sent(server, Op::GroupDisband);
    REQUIRE(requests.size() == 1);
    const auto leave = decode_group_generic(requests.front());
    REQUIRE(leave);
    CHECK(leave->name1 == "Gennro");
    CHECK(leave->name2 == "Gennro");
    CHECK(server.camp_requests == 1);
    CHECK(server.logouts == 0);
    CHECK(conn.group().active); // membership changes only on the server's reply

    server.zone.send_reliable(encode_group_generic(Op::GroupDisbandYou, {"Gennro", "Gennro"}));
    REQUIRE(rig.until([&] { return !conn.group().active; }));
    CHECK(conn.state() == ConnectionState::Camping);

    group_up(server, "Leader", {"Leader", "Friend"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));
    server.drop_on_logout = false;
    conn.set_fast_camp(true);
    REQUIRE(rig.until([&] { return server.logouts == 1; }));
    REQUIRE(conn.state() == ConnectionState::Camping); // still waiting for the zone to disconnect
    api.click_child("GroupWindow", "DisbandButton");
    conn.send_command("/disband");
    conn.send_zone_packet(encode_random_request(1, 1)); // barrier behind anything the two entry points queued
    REQUIRE(rig.until([&] { return !sent(server, Op::RandomReq).empty(); }));
    CHECK(sent(server, Op::GroupDisband).size() == 1);
}

TEST_CASE("mock server: a camping group leader can target, remove, promote, and assign roles") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    group_up(server, "Gennro", {"Member", "Friend"});
    const auto member = make_spawn("Member", 501, 0, 1, 0, 0, 0);
    server.add_spawn(member);
    REQUIRE(rig.until([&] { return conn.group().count() == 3 && conn.world().spawns.contains(member.spawn_id); }));
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);

    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(rig.until([&] { return server.camp_requests == 1; }));
    const auto first_action = server.zone_log.size();
    REQUIRE(api.click_child("GroupWindow", "Gauge1"));
    CHECK(conn.world().target_id == member.spawn_id);
    conn.send_command("/disband");
    REQUIRE(rig.until([&] { return !sent(server, Op::GroupDisband).empty(); }));

    // EQEmu uses the client's target when deciding who the leader is removing.
    const auto start = server.zone_log.begin() + static_cast<std::ptrdiff_t>(first_action);
    const auto target = std::find_if(start, server.zone_log.end(), [](const AppPacket& p) {
        return is_op(p, Op::TargetMouse);
    });
    const auto disband = std::find_if(start, server.zone_log.end(), [](const AppPacket& p) {
        return is_op(p, Op::GroupDisband);
    });
    REQUIRE(target < disband);
    CHECK(decode_target(*target) == member.spawn_id);
    const auto remove = decode_group_generic(*disband);
    REQUIRE(remove);
    CHECK(remove->name1 == "Member");
    CHECK(remove->name2 == "Gennro");

    server.zone.send_reliable(encode_group_generic(Op::GroupDisbandOther, {"Gennro", "Member"}));
    REQUIRE(rig.until([&] { return conn.group().count() == 2; }));
    CHECK(conn.group().has_member("Friend"));
    conn.send_command("/grouproles set Friend 2");
    conn.send_command("/makeleader Friend");
    REQUIRE(rig.until([&] { return !sent(server, Op::GroupMentor).empty(); }));
    const auto roles = sent(server, Op::GroupRoles);
    REQUIRE(roles.size() == 1);
    const auto role = decode_group_role(roles.front());
    REQUIRE(role);
    CHECK(role->member == "Friend");
    CHECK(role->leader == "Gennro");
    CHECK(role->role == 2);
    CHECK(role->on == 1);
    const auto requests = sent(server, Op::GroupMakeLeader);
    REQUIRE(requests.size() == 1);
    const auto promote = decode_group_make_leader(requests.front());
    REQUIRE(promote);
    CHECK(promote->current_leader == "Gennro");
    CHECK(promote->new_leader == "Friend");
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(server.logouts == 0);
}

TEST_CASE("mock server: group invitations and Group Finder work during camp") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    conn.group_search_post_player(false);
    conn.group_search_post_group(false);
    conn.group_search_query_players();
    conn.group_search_query_groups();
    REQUIRE(rig.until([&] {
        return !sent(server, Op::LFGCommand).empty() && !sent(server, Op::LFPCommand).empty() &&
               !sent(server, Op::LFGGetMatchesRequest).empty() && !sent(server, Op::LFPGetMatchesRequest).empty();
    }));
    CHECK(server.camp_requests == 1);
    REQUIRE(conn.social().lfg);
    REQUIRE(conn.group_search().lfp.on);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);

    server.zone.send_reliable(encode(GroupInvite{"Gennro", "First"}));
    REQUIRE(rig.until([&] { return conn.group().inviter == "First"; }));
    REQUIRE(api.click_child("GroupWindow", "DeclineButton"));
    REQUIRE(rig.until([&] { return !sent(server, Op::CancelInvite).empty(); }));
    const auto cancel = decode_group_cancel(sent(server, Op::CancelInvite).front());
    REQUIRE(cancel);
    CHECK(cancel->inviter == "First");
    CHECK(cancel->invitee == "Gennro");
    CHECK(cancel->reason == kCancelDeclined);
    CHECK(conn.group().inviter.empty());
    CHECK(sent(server, Op::GroupDisband).empty());

    conn.send_command("/invite Other");
    REQUIRE(rig.until([&] { return !sent(server, Op::GroupInvite).empty(); }));
    const auto invite = decode_group_invite(sent(server, Op::GroupInvite).front());
    REQUIRE(invite);
    CHECK(invite->inviter == "Gennro");
    CHECK(invite->invitee == "Other");

    server.zone.send_reliable(encode(GroupInvite{"Gennro", "Second"}, true));
    REQUIRE(rig.until([&] { return conn.group().inviter == "Second"; }));
    REQUIRE(api.click_child("GroupWindow", "FollowButton"));
    conn.send_zone_packet(encode_random_request(1, 1));
    REQUIRE(rig.until([&] { return !sent(server, Op::RandomReq).empty(); }));

    const auto follows = sent(server, Op::GroupFollow2);
    REQUIRE(follows.size() == 1);
    const auto follow = decode_group_follow(follows.front());
    REQUIRE(follow);
    CHECK(follow->inviter == "Second");
    CHECK(follow->invitee == "Gennro");
    CHECK(conn.group().inviter.empty());
    CHECK_FALSE(conn.social().lfg);
    CHECK_FALSE(conn.group_search().lfp.on);
    const auto lfg = sent(server, Op::LFGCommand);
    const auto lfp = sent(server, Op::LFPCommand);
    REQUIRE(lfg.size() == 2);
    REQUIRE(lfp.size() == 2);
    CHECK(lfg.front().data.at(4) == std::byte{1});
    CHECK(lfp.front().data.at(4) == std::byte{1});
    CHECK(lfg.back().data == encode(LfgCommand{}).data);
    CHECK(lfp.back().data == encode(LfpCommand{}).data);
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(server.logouts == 0);
}

TEST_CASE("mock server: the group slot key alternates between a member and their current pet") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    group_up(server, "Gennro", {"Member"});

    const auto member = make_spawn("Member", 501, 0, 1, 0, 0, 0);
    const auto pet = make_spawn("Charmed", 502, 1, 1, 0, 0, 0);
    auto swarm = make_spawn("Temporary", 503, 1, 1, 0, 0, 0);
    auto merc = make_spawn("Mercenary", 504, 1, 1, 0, 0, 0);
    auto dying_pet = make_spawn("FormerPet", 505, 1, 1, 0, 0, 0);
    swarm.pet_owner_id = merc.pet_owner_id = dying_pet.pet_owner_id = member.spawn_id;
    swarm.temp_pet = 1;
    merc.is_mercenary = 1;
    const auto& spawns = conn.world().spawns;
    for (const auto& spawn : {member, pet, swarm, merc, dying_pet}) server.add_spawn(spawn);
    REQUIRE(rig.until([&] { return conn.group().count() == 2 && spawns.contains(dying_pet.spawn_id); }));
    server.zone.send_reliable(encode(Death{.spawn_id = dying_pet.spawn_id, .corpse_id = dying_pet.spawn_id}));
    REQUIRE(rig.until([&] { return spawns.at(dying_pet.spawn_id).is_corpse; }));
    REQUIRE(spawns.at(swarm.spawn_id).temp_pet);
    REQUIRE(spawns.at(merc.spawn_id).mercenary);
    REQUIRE(spawns.at(dying_pet.spawn_id).is_npc);
    REQUIRE(spawns.at(dying_pet.spawn_id).targetable);
    for (auto id : {swarm.spawn_id, merc.spawn_id, dying_pet.spawn_id})
        REQUIRE(spawns.at(id).pet_owner_id == member.spawn_id);

    const auto before = sent(server, Op::TargetMouse).size();
    // These are the same group slot action and target packets used when F2 is bound to PARTY1.
    const auto press_group_key = [&](std::uint32_t target) {
        conn.target_group_member(1);
        CHECK(conn.world().target_id == target);
    };
    press_group_key(member.spawn_id);
    press_group_key(member.spawn_id); // a swarm pet, mercenary and corpse are all ineligible

    const auto charm = [&](bool on) {
        ByteWriter payload;
        payload.le(member.spawn_id);
        payload.le(pet.spawn_id);
        payload.le<std::uint32_t>(on ? 1u : 0u);
        server.zone.send_reliable(make_packet(Op::Charm, std::move(payload)));
        REQUIRE(rig.until([&] {
            return conn.world().spawns.at(pet.spawn_id).pet_owner_id == (on ? member.spawn_id : 0u);
        }));
    };
    charm(true);

    conn.set_target(0);
    press_group_key(member.spawn_id);
    press_group_key(pet.spawn_id);
    press_group_key(member.spawn_id);

    conn.set_target(0);
    conn.set_target(member.spawn_id); // another source selected the owner before pressing the group key
    press_group_key(pet.spawn_id);
    charm(false);
    press_group_key(member.spawn_id);
    press_group_key(member.spawn_id);

    const std::vector<std::uint32_t> expected{member.spawn_id, 0, member.spawn_id, pet.spawn_id, member.spawn_id,
                                              0, member.spawn_id, pet.spawn_id, member.spawn_id};
    const auto marks_before = sent(server, Op::RandomReq).size();
    conn.send_zone_packet(encode_random_request(1, 1)); // reliable barrier after the last target change
    REQUIRE(rig.until([&] { return sent(server, Op::RandomReq).size() == marks_before + 1; }));
    const auto targets = sent(server, Op::TargetMouse);
    REQUIRE(targets.size() == before + expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) CHECK(decode_target(targets[before + i]) == expected[i]);
}

TEST_CASE("mock server: the self target key alternates between the player and their pet solo and in a group") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    const auto player = conn.world().player_id;
    REQUIRE(player != 0);
    REQUIRE_FALSE(conn.group().active);

    auto pet = make_spawn("Companion", 502, 1, 1, 0, 0, 0);
    pet.is_pet = true;
    pet.pet_owner_id = player;
    server.add_spawn(pet);
    REQUIRE(rig.until([&] { return conn.world().spawns.contains(pet.spawn_id); }));

    const auto cycle_self_key = [&] {
        conn.set_target(0);
        conn.target_group_member(0); // F1 / TARGETME
        CHECK(conn.world().target_id == player);
        conn.target_group_member(0);
        CHECK(conn.world().target_id == pet.spawn_id);
        conn.target_group_member(0);
        CHECK(conn.world().target_id == player);
    };
    cycle_self_key();
    group_up(server, "Gennro", {"Member"});
    REQUIRE(rig.until([&] { return conn.group().active; }));
    cycle_self_key();

    server.remove_spawn(pet.spawn_id);
    REQUIRE(rig.until([&] { return !conn.world().spawns.contains(pet.spawn_id); }));
    conn.target_group_member(0);
    CHECK(conn.world().target_id == player);
}

TEST_CASE("mock server: group role requests validate the current leader and roster without predicting state") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    conn.send_group_role("Gennro", 1, true); // not connected
    REQUIRE(rig.to_zone());
    conn.send_group_role("Gennro", 1, true); // solo
    group_up(server, "Gennro", {"Tank", "Healer"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));

    // A reliable packet after the requests is a barrier for assertions that no role packet was sent.
    auto flush = [&] {
        const auto before = sent(server, Op::RandomReq).size();
        conn.send_zone_packet(encode_random_request(1, 1));
        REQUIRE(rig.until([&] { return sent(server, Op::RandomReq).size() == before + 1; }));
    };
    conn.send_group_role("Outsider", 1, true);
    conn.send_group_role("", 2, true);
    conn.send_group_role("Tank", 0, true);
    conn.send_group_role("Tank", -1, true);
    conn.send_group_role("Tank", 4, true);
    conn.send_command("/grouproles set Tank 999999999999999999999999999999");
    flush();
    CHECK(sent(server, Op::GroupRoles).empty());

    // Self may fill every role. Case-insensitive selections send the canonical roster name.
    for (int role = 1; role <= 3; ++role) conn.send_group_role("gEnNrO", role, true);
    flush();
    auto requests = sent(server, Op::GroupRoles);
    REQUIRE(requests.size() == 3);
    for (int i = 0; i < 3; ++i) {
        auto request = decode_group_role(requests[static_cast<std::size_t>(i)]);
        REQUIRE(request);
        CHECK(request->member == "Gennro");
        CHECK(request->leader == "Gennro");
        CHECK(request->role == i + 1);
        CHECK(request->on == 1);
    }
    CHECK_FALSE(conn.group().slots[0].main_tank);
    CHECK_FALSE(conn.group().slots[0].main_assist);
    CHECK_FALSE(conn.group().slots[0].puller);

    server.zone.send_reliable(encode_group_leader_change("Tank"));
    REQUIRE(rig.until([&] { return conn.group().is_leader("Tank"); }));
    conn.send_group_role("Gennro", 2, true); // menu opened before losing leadership
    conn.send_command("/grouproles set Gennro 1");
    flush();
    CHECK(sent(server, Op::GroupRoles).size() == 3);

    group_up(server, "Gennro", {"Healer"});
    REQUIRE(rig.until([&] { return conn.group().count() == 2 && conn.group().is_leader("Gennro"); }));
    conn.send_group_role("Tank", 1, true); // menu opened before that member left
    conn.send_command("/safelock password");
    REQUIRE(conn.interface_locked());
    conn.send_group_role("Healer", 1, true);
    flush();
    CHECK(sent(server, Op::GroupRoles).size() == 3);
}

TEST_CASE("mock server: confirmed group roles reach autocombat TLOs and survive roster refreshes") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    group_up(server, "Gennro", {"Tank", "Healer"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));
    mq::Registry registry;
    mq::register_game_tlos(registry);
    mq::Context context;
    context.registry = &registry;
    context.conn = &conn;
    auto tlo = [&](std::string_view text) { return mq::parse_macro_data(context, text); };
    CHECK(tlo("${Group.MainAssist.Name}") == "NULL");

    server.zone.send_reliable(encode_group_role({"Gennro", "Gennro", 2, 1}));
    REQUIRE(rig.until([&] { return conn.group().slots[0].main_assist; }));
    CHECK(tlo("${Group.MainAssist.Name}") == "Gennro");
    CHECK(tlo("${Group.Member[0].MainAssist}") == "TRUE");
    server.zone.send_reliable(encode_group_role({"Tank", "Gennro", 2, 1}));
    REQUIRE(rig.until([&] { return conn.group().slots[1].main_assist; }));
    CHECK_FALSE(conn.group().slots[0].main_assist);
    CHECK(tlo("${Group.MainAssist.Name}") == "Tank");
    server.zone.send_reliable(encode_group_role({"Tank", "Gennro", 2, 0}));
    REQUIRE(rig.until([&] { return !conn.group().slots[1].main_assist; }));
    CHECK(tlo("${Group.MainAssist.Name}") == "NULL");

    GroupUpdateB update;
    update.group_id = 7;
    update.leader = "Gennro";
    GroupUpdateMember me;
    me.name = "Gennro";
    me.main_assist = 1;
    me.puller = 1;
    GroupUpdateMember merc;
    merc.slot = 1;
    merc.name = "Merc";
    merc.merc = 1;
    merc.main_tank = 1;
    update.members = {me, merc};
    server.zone.send_reliable(encode(update));
    REQUIRE(rig.until([&] { return conn.group().slots[1].merc; }));
    CHECK(tlo("${Group.MainAssist.Name}") == "Gennro");
    CHECK(tlo("${Group.Puller.Name}") == "Gennro");
    CHECK(tlo("${Group.MainTank.Name}") == "Merc");
    conn.send_group_role("Merc", 2, true);
    conn.send_group_role("Merc", 3, true);
    conn.send_group_role("Merc", 1, false);
    REQUIRE(rig.until([&] { return sent(server, Op::GroupRoles).size() >= 1; }));
    auto requests = sent(server, Op::GroupRoles);
    REQUIRE(requests.size() == 1);
    CHECK(decode_group_role(requests[0])->role == 1);
    CHECK(decode_group_role(requests[0])->on == 0);
    CHECK(conn.group().slots[1].main_tank); // still awaiting the server

    server.zone.send_reliable(encode_group_generic(Op::GroupDisbandYou, {"Gennro", "Gennro"}));
    REQUIRE(rig.until([&] { return !conn.group().active; }));
    CHECK(tlo("${Group.MainTank.Name}") == "NULL");
    CHECK(tlo("${Group.MainAssist.Name}") == "NULL");
    CHECK(tlo("${Group.Puller.Name}") == "NULL");
}

TEST_CASE("mock server: the leadership abilities' commands and messages (marks, inspect buffs, clear marks)") {
    Rig rig(MockConfig::standard(), quick_options());
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto abilities = [&] {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> v;
        for (const auto& p : sent(server, Op::DoGroupLeadershipAbility)) {
            ByteReader r(p.data);
            std::uint32_t a = r.le<std::uint32_t>();
            v.emplace_back(a, r.le<std::uint32_t>());
        }
        return v;
    };

    // Not in a group of three: nothing goes out (the size line 0x2263); a bad mark number: the usage line.
    conn.set_target(101);
    conn.send_command("/gmarknpc 2");
    conn.send_command("/marknpc 4");
    group_up(server, "Gennro", {"Tank", "Healer"});
    REQUIRE(rig.until([&] { return conn.group().count() == 3; }));
    // Without the leader's Mark NPC rank 2 the ability is not active (0x21c2).
    conn.send_command("/gmarknpc 2");
    GroupLeadershipUpdate u;
    u.ranks[0] = 3; // Mark NPC
    u.ranks[6] = 1; // Inspect Buffs
    server.zone.send_reliable(encode(u));
    REQUIRE(rig.until([&] { return conn.leadership().active_ranks[0] == 3; }));
    conn.send_command("/gmarknpc 2");
    REQUIRE(rig.until([&] { return abilities().size() == 1; }));
    CHECK(abilities()[0] == std::pair<std::uint32_t, std::uint32_t>{0, 2});

    // EQEmu accepts mark numbers 1..3; repeating a mark must not send the unsupported native toggle value 0.
    server.zone.send_reliable(encode_mark_npc(Op::MarkNPC, MarkNpc{101, 2, "a_rat001"}));
    REQUIRE(rig.until([&] { return conn.leadership().group_marks[1] == 101; }));
    conn.send_command("/marknpc 2");
    REQUIRE(rig.until([&] { return abilities().size() == 2; }));
    CHECK(abilities()[1] == std::pair<std::uint32_t, std::uint32_t>{0, 2});
    server.zone.send_reliable(encode_mark_npc(Op::MarkNPC, MarkNpc{101, 0, "a_rat001"}));
    REQUIRE(rig.until([&] { return conn.leadership().group_marks[1] == 0; }));

    // /inspectbuffs needs a player of the group targeted (0x225d otherwise): ourselves here.
    conn.send_command("/inspectbuffs");
    conn.set_target(server.config.own_spawn_id);
    conn.send_command("/inspectbuffs");
    REQUIRE(rig.until([&] { return abilities().size() == 3; }));
    CHECK(abilities()[2] == std::pair<std::uint32_t, std::uint32_t>{6, 1});

    // /clearmarks from the group leader: OP_ClearNPCMarks; the server's answer clears them.
    server.zone.send_reliable(encode_mark_npc(Op::MarkNPC, MarkNpc{102, 1, "Guard_Bob"}));
    REQUIRE(rig.until([&] { return conn.leadership().group_marks[0] == 102; }));
    conn.send_command("/clearmarks");
    REQUIRE(rig.until([&] { return sent(server, Op::ClearNPCMarks).size() == 1; }));
    server.zone.send_reliable(make_empty(Op::ClearNPCMarks));
    REQUIRE(rig.until([&] { return conn.leadership().group_marks[0] == 0; }));

    // A delegated marker and OP_InspectBuffs' lines.
    server.zone.send_reliable(encode(DelegateAbility{1, 0, 0, 55, "Tank"}));
    REQUIRE(rig.until([&] { return conn.leadership().group_marker == 55; }));
    InspectBuffs b;
    b.spells[0] = 200;
    b.ticks[0] = 10;
    server.zone.send_reliable(encode(b));
    bool header = false;
    REQUIRE(rig.until([&] {
        while (auto e = conn.poll_chat())
            if (e->color == 0x14a) header = true;
        return header;
    }));

    // /findpc: no Find Path to PC rank: 0x2269; a short name: 0x2273 (nothing is sent either way).
    conn.send_command("/findpc Tank");
    conn.send_command("/findpc Abc");
    CHECK(sent(server, Op::FindPersonRequest).empty());
}

TEST_CASE("mock server: raid leadership (ranks, raid marks, delegation, the leader's buttons, hot buttons)") {
    Rig rig(MockConfig::standard(), quick_options());
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto raid_commands = [&] {
        std::vector<RaidGeneral> v;
        for (const auto& p : sent(server, Op::RaidInvite)) {
            ByteReader r(p.data);
            RaidGeneral g;
            g.action = r.le<std::uint32_t>();
            g.player_name = r.fixed_string(64);
            r.skip(4);
            g.leader_name = r.fixed_string(64);
            g.parameter = r.le<std::uint32_t>();
            v.push_back(g);
        }
        return v;
    };
    auto abilities = [&] {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> v;
        for (const auto& p : sent(server, Op::DoGroupLeadershipAbility)) {
            ByteReader r(p.data);
            std::uint32_t a = r.le<std::uint32_t>();
            v.emplace_back(a, r.le<std::uint32_t>());
        }
        return v;
    };

    // A raid of 18 led by us.
    RaidUpdate add;
    add.general.action = kRaidAddMember;
    add.general.leader_name = "Gennro";
    add.level = 60;
    for (int i = 0; i < 18; ++i) {
        add.general.player_name = i == 0 ? std::string("Gennro") : "Member" + std::to_string(i);
        add.general.parameter = static_cast<std::uint32_t>(i / 6);
        server.zone.send_reliable(encode_raid_update(add));
    }
    REQUIRE(rig.until([&] { return conn.raid().members.size() == 18; }));

    // Without the raid leader's ranks the raid mark is refused (nothing sent); OP_RaidUpdate 30 brings them.
    conn.set_target(101);
    conn.send_command("/rmarknpc 2");
    RaidUpdate lead;
    lead.general.action = kRaidSetLeader;
    lead.general.player_name = lead.general.leader_name = "Gennro";
    lead.leadership[16] = 3; // Raid Mark NPC
    lead.leadership[17] = 1; // NPC Health
    lead.leadership[0x13] = 1;
    lead.leadership[0x14] = 1;
    lead.leadership[0x1c] = 1;
    server.zone.send_reliable(encode_raid_update(lead));
    REQUIRE(rig.until([&] { return conn.leadership().active_ranks[16] == 3; }));
    CHECK(conn.raid().leader == "Gennro");
    CHECK(conn.leadership().active_ranks[0x13] == 1);
    CHECK(conn.leadership().active_ranks[0] == 0); // the group ranks are not the raid packet's
    conn.send_command("/rmarknpc 2");
    REQUIRE(rig.until([&] { return abilities().size() == 1; }));
    CHECK(abilities()[0] == std::pair<std::uint32_t, std::uint32_t>{0x10, 2});

    // The raid leadership update (14) replaces them.
    RaidUpdate ranks;
    ranks.general.action = kRaidSetLeaderAbilities;
    ranks.general.player_name = ranks.general.leader_name = "Gennro";
    ranks.leadership[16] = 2;
    ranks.leadership[0x13] = 1;
    ranks.leadership[0x14] = 1;
    ranks.leadership[0x1c] = 1;
    server.zone.send_reliable(encode_raid_update(ranks));
    REQUIRE(rig.until([&] { return conn.leadership().active_ranks[16] == 2; }));

    // The leadership window's hot buttons: Raid Mark NPC has three, enabled up to the active rank; passive abilities
    // have none. A type 11 hot button runs the ability (value / 8, value % 8).
    CHECK(conn.leadership_hot_button_enabled(16, 2));
    CHECK_FALSE(conn.leadership_hot_button_enabled(16, 3));
    CHECK_FALSE(conn.leadership_hot_button_enabled(17, 1));
    CHECK_FALSE(conn.leadership_hot_button_enabled(0x13, 2)); // one hot button
    CHECK(game::leadership_hot_button_value(16, 3) == 0x83);
    conn.activate_leadership_ability(16, 1);
    REQUIRE(rig.until([&] { return abilities().size() == 2; }));
    CHECK(abilities()[1] == std::pair<std::uint32_t, std::uint32_t>{0x10, 1});

    // Delegating the raid's main assist (0x13) to a raid member target: OP_RaidDelegateAbility 3 with its name, then
    // OP_DoGroupLeadershipAbility. Our own spawn is a raid member.
    conn.set_target(server.config.own_spawn_id);
    conn.activate_leadership_ability(0x13, 1);
    REQUIRE(rig.until([&] { return sent(server, Op::RaidDelegateAbility).size() == 1; }));
    auto d = decode_delegate_ability(sent(server, Op::RaidDelegateAbility)[0]);
    REQUIRE(d);
    CHECK(d->ability == 3);
    CHECK(d->name == "Gennro");
    REQUIRE(rig.until([&] { return abilities().size() == 3; }));
    CHECK(abilities()[2] == std::pair<std::uint32_t, std::uint32_t>{0x13, 1});

    // The server's delegation: a marker (EQEmu numbers them 0) and a main assist; their Role column flags.
    server.zone.send_reliable(encode(DelegateAbility{4, 0, 0, 77, "Member1"}, Op::RaidDelegateAbility));
    REQUIRE(rig.until([&] { return conn.leadership().raid_markers[0] == 77; }));
    server.zone.send_reliable(encode(DelegateAbility{3, 1, 0, 78, "Member2"}, Op::RaidDelegateAbility));
    REQUIRE(rig.until([&] { return conn.leadership().raid_assists[0] == 78; }));
    CHECK(conn.leadership().raid_assist_names[0] == "Member2");
    auto member = [&](const std::string& n) {
        for (const auto& m : conn.raid().members)
            if (m.name == n) return m;
        return game::RaidMember{};
    };
    CHECK(member("Member1").marker);
    CHECK(member("Member2").main_assist);
    server.zone.send_reliable(encode(DelegateAbility{4, 0, 1, 77, "Member1"}, Op::RaidDelegateAbility));
    REQUIRE(rig.until([&] { return conn.leadership().raid_markers[0] == 0; }));
    CHECK_FALSE(member("Member1").marker);

    // The raid main assist's target (OP_SetGroupTarget number 1).
    server.zone.send_reliable(encode_mark_npc(Op::SetGroupTarget, MarkNpc{101, 1, ""}));
    REQUIRE(rig.until([&] { return conn.leadership().assist_targets[1] == 101; }));

    // The leader's buttons and commands as CRaid sends them.
    std::size_t before = raid_commands().size();
    conn.send_command("/setloottype 5");  // out of range: nothing
    conn.send_command("/setloottype 33"); // not one digit: 5094
    conn.send_command("/setloottype 3");
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 1; }));
    CHECK(raid_commands().back().action == 0x20);
    CHECK(raid_commands().back().player_name == "Gennro");
    CHECK(raid_commands().back().parameter == 3);
    CHECK(conn.raid().loot_type == 3);
    conn.send_command("/addraidlooter"); // no raid target: 5095
    conn.set_raid_target("Member3");
    CHECK(conn.raid().target == "Member3");
    conn.send_command("/addraidlooter");
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 2; }));
    CHECK(raid_commands().back().action == 0x21);
    CHECK(raid_commands().back().player_name == "Gennro");
    CHECK(raid_commands().back().leader_name == "Member3");
    conn.send_command("/addraidlooter"); // already a looter: nothing
    conn.send_command("/removeraidlooter");
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 3; }));
    CHECK(raid_commands().back().action == 0x22);
    conn.raid_lock(true);
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 4; }));
    CHECK(raid_commands().back().action == 8);
    CHECK(raid_commands().back().leader_name == "Gennro");
    conn.raid_move_group("Member3", -1);
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 5; }));
    CHECK(raid_commands().back().action == 6);
    CHECK(raid_commands().back().leader_name == "Member3");
    CHECK(raid_commands().back().parameter == 0xffffffffu);
    conn.raid_remove_group_leader("Member3");
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 6; }));
    CHECK(raid_commands().back().action == 7);
    conn.raid_send_leadership_change(std::nullopt);
    REQUIRE(rig.until([&] { return raid_commands().size() == before + 7; }));
    CHECK(raid_commands().back().action == 0x1e);
    CHECK(raid_commands().back().leader_name == "Member3");
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    conn.raid_delegate_ability(4, "");
    conn.raid_delegate_ability(4, conn.raid().target);
    REQUIRE(rig.until([&] { return sent(server, Op::RaidDelegateAbility).size() == 2; }));
    CHECK(decode_delegate_ability(sent(server, Op::RaidDelegateAbility)[1])->ability == 4);
}

TEST_CASE("mock server: raid leader announcements use the name supplied by the server") {
    Rig rig(MockConfig::standard(), quick_options());
    auto& conn = rig.conn;
    {
        std::ofstream strings(rig.dir.path() / "eqstr_us.txt", std::ios::app);
        REQUIRE(strings);
        strings << "5069 You are now the leader of the raid.\n"
                   "5070 %1 is now the leader of your raid.\n";
    }
    conn.reload_game_files();
    REQUIRE(rig.to_zone());
    rig.chat();

    RaidUpdate lead;
    lead.general.action = kRaidSetLeader;
    lead.general.player_name = "Member1";
    lead.general.leader_name = "Member2";
    conn.receive_zone_packet_for_test(encode_raid_update(lead));
    CHECK(conn.raid().leader == "Member2");
    CHECK(has_line(rig.chat(), "Member2 is now the leader of your raid."));

    lead.general.leader_name.clear();
    conn.receive_zone_packet_for_test(encode_raid_update(lead));
    CHECK(conn.raid().leader == "Member1");
    CHECK(has_line(rig.chat(), "Member1 is now the leader of your raid."));

    lead.general.player_name.clear();
    lead.leadership[16] = 2;
    conn.receive_zone_packet_for_test(encode_raid_update(lead));
    CHECK(conn.raid().leader == "Member1");
    CHECK(conn.leadership().active_ranks[16] == 2);
    CHECK(rig.chat().empty());

    lead.general.player_name = "gEnNrO";
    conn.receive_zone_packet_for_test(encode_raid_update(lead));
    CHECK(conn.raid().leader == "gEnNrO");
    CHECK(has_line(rig.chat(), "You are now the leader of the raid."));
}

TEST_CASE("mock server: raid delegates use EQEmu identities and one-based assist slots") {
    Rig rig(MockConfig::standard(), quick_options());
    auto& conn = rig.conn;
    auto& server = rig.server;
    auto member = [&](const std::string& name) {
        for (const auto& entry : conn.raid().members)
            if (entry.name == name) return entry;
        return game::RaidMember{};
    };
    REQUIRE(rig.to_zone());
    RaidUpdate add;
    add.general.action = kRaidAddMember;
    add.general.leader_name = "Member1";
    add.level = 60;
    for (int i = 0; i < 18; ++i) {
        add.general.player_name = i ? "Member" + std::to_string(i) : "Gennro";
        add.general.parameter = static_cast<std::uint32_t>(i / 6);
        server.zone.send_reliable(encode_raid_update(add));
    }
    RaidUpdate ranks;
    ranks.general.action = kRaidSetLeader;
    ranks.general.player_name = ranks.general.leader_name = "Member1";
    ranks.leadership[16] = ranks.leadership[19] = ranks.leadership[20] = 3;
    server.zone.send_reliable(encode_raid_update(ranks));
    REQUIRE(rig.until([&] { return conn.raid().members.size() == 18 && conn.leadership().active_ranks[16] == 3; }));
    CHECK_FALSE(conn.leadership_ability_active(16, 1));

    const auto own_id = server.config.own_spawn_id;
    server.zone.send_reliable(raid_delegate(4, 0, false, own_id, "Gennro"));
    server.zone.send_reliable(raid_delegate(4, 0, false, 77, "Member1"));
    server.zone.send_reliable(raid_delegate(4, 0, false, 78, "Member2"));
    REQUIRE(rig.until([&] { return conn.leadership().raid_marker_names[2] == "Member2"; }));
    CHECK(conn.leadership_ability_active(16, 3)); // later marker-zero assignments must retain our permission
    CHECK(member("Gennro").marker);
    server.zone.send_reliable(raid_delegate(4, 0, true, 77, "Member1"));
    REQUIRE(rig.until([&] { return !member("Member1").marker; }));
    CHECK(conn.leadership_ability_active(16, 3));
    server.zone.send_reliable(raid_delegate(4, 0, false, 78, "Member2")); // idempotent resend, no duplicate
    REQUIRE(rig.until([&] { return conn.leadership().raid_markers[2] == 78; }));
    CHECK(conn.leadership().raid_markers[1] == 0);

    conn.set_target(101);
    conn.send_command("/rmarknpc 1");
    REQUIRE(rig.until([&] { return sent(server, Op::DoGroupLeadershipAbility).size() == 1; }));
    server.zone.send_reliable(leadership_target(0x5a58, 101, 1));
    REQUIRE(rig.until([&] { return conn.leadership().raid_marks[0] == 101; }));
    conn.send_command("/rmarknpc 1");
    REQUIRE(rig.until([&] { return sent(server, Op::DoGroupLeadershipAbility).size() == 2; }));
    const auto repeated_mark = sent(server, Op::DoGroupLeadershipAbility).back();
    ByteReader repeat(repeated_mark.data);
    CHECK(repeat.le<std::uint32_t>() == 16);
    CHECK(repeat.le<std::uint32_t>() == 1); // native toggle 0 is rejected by stock EQEmu
    server.zone.send_reliable(raid_delegate(4, 0, true, own_id, "Gennro"));
    REQUIRE(rig.until([&] { return !member("Gennro").marker; }));
    CHECK_FALSE(conn.leadership_ability_active(16, 1));

    server.zone.send_reliable(raid_delegate(3, 1, false, 77, "Member1"));
    server.zone.send_reliable(raid_delegate(3, 2, false, 78, "Member2"));
    server.zone.send_reliable(raid_delegate(3, 3, false, 79, "Member3"));
    REQUIRE(rig.until([&] { return conn.leadership().raid_assists[2] == 79; }));
    CHECK(conn.leadership().raid_assists[0] == 77);
    CHECK(conn.leadership().raid_assists[1] == 78);
    CHECK(conn.leadership().raid_assist_slots_known[2]);
    for (std::uint32_t n = 1; n <= 3; ++n)
        server.zone.send_reliable(leadership_target(0x2814, 100 + n, n));
    REQUIRE(rig.until([&] { return conn.leadership().assist_targets[3] == 103; }));
    // EQEmu removal packets can contain the next free slot rather than the removed member's old slot.
    server.zone.send_reliable(raid_delegate(3, 3, true, 77, "Member1"));
    REQUIRE(rig.until([&] { return conn.leadership().raid_assists[0] == 0; }));
    CHECK(conn.leadership().assist_targets[1] == 0);
    CHECK(conn.leadership().assist_targets[2] == 102);
    CHECK(conn.leadership().assist_targets[3] == 103);
    server.zone.send_reliable(raid_delegate(3, 0, false, 80, "Member4")); // zone-in resend, slot unknown
    server.zone.send_reliable(raid_delegate(3, 0, false, 79, "Member3")); // does not overwrite the other delegates
    REQUIRE(rig.until([&] { return conn.leadership().raid_assists[0] == 80; }));
    CHECK(conn.leadership().raid_assists[1] == 78);
    CHECK(conn.leadership().raid_assists[2] == 79);
    CHECK_FALSE(conn.leadership().raid_assist_slots_known[0]);
    server.zone.send_reliable(raid_delegate(3, 0, true, 80, "Member4"));
    REQUIRE(rig.until([&] { return conn.leadership().raid_assists[0] == 0; }));
    CHECK(conn.leadership().assist_targets[2] == 0); // slot is unknown: invalidate stale raid targets safely
    CHECK(conn.leadership().assist_targets[3] == 0);

    GroupLeadershipUpdate group;
    group.ranks[11] = 2;
    server.zone.send_reliable(encode(group));
    REQUIRE(rig.until([&] { return conn.leadership().active_ranks[11] == 2; }));
    server.zone.send_reliable(leadership_target(0x2814, 102, 2));
    REQUIRE(rig.until([&] { return conn.leadership().assist_targets[2] == 102; }));
    ByteWriter deleted;
    deleted.le<std::uint32_t>(78);
    server.zone.send_reliable(make_packet(Op::DeleteSpawn, std::move(deleted)));
    REQUIRE(rig.until([&] { return conn.leadership().raid_markers[2] == 0; }));
    CHECK(conn.leadership().raid_marker_names[2] == "Member2");
    CHECK(member("Member2").marker); // membership identity survives a delegate zoning away
    CHECK(conn.leadership().assist_targets[2] == 0);
    ByteWriter marked_deleted;
    marked_deleted.le<std::uint32_t>(101);
    server.zone.send_reliable(make_packet(Op::DeleteSpawn, std::move(marked_deleted)));
    REQUIRE(rig.until([&] { return conn.leadership().raid_marks[0] == 0; }));
    // Zoning keeps who the delegates are (EQEmu re-announces only those already in the new zone, and its request
    // toggles), and drops the spawn ids and ranks.
    conn.reset_raid_leadership_for_zone(); // what reset_group_for_zone runs
    CHECK(conn.leadership().active_ranks[16] == 0);
    CHECK(conn.leadership().raid_marker_names[2] == "Member2");
    CHECK(member("Member2").marker);
    CHECK(conn.leadership().raid_markers == std::array<std::uint32_t, 3>{});
    CHECK(conn.leadership().assist_targets[2] == 0);
    conn.reset_raid_leadership();
    CHECK(conn.leadership().active_ranks[16] == 0);
    CHECK(conn.leadership().active_ranks[11] == 2);
    CHECK(conn.leadership().raid_marks[0] == 0);
    CHECK(conn.leadership().raid_assist_names[1].empty());
    CHECK_FALSE(member("Member2").main_assist);
    CHECK_FALSE(member("Member2").marker);
}

TEST_CASE("raid leadership: full same-id spawn replacements retire marks and delegate spawn ids") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    conn.receive_zone_packet_for_test(encode(make_spawn("Assist", 78, 0, 1, 0, 0, 0)));
    conn.receive_zone_packet_for_test(raid_delegate(3, 1, false, 78, "Assist"));
    conn.receive_zone_packet_for_test(raid_delegate(4, 0, false, 78, "Assist"));
    conn.receive_zone_packet_for_test(leadership_target(0x5a58, 101, 1));
    conn.receive_zone_packet_for_test(leadership_target(0x2814, 101, 1));
    REQUIRE(conn.leadership().raid_marks[0] == 101);
    REQUIRE(conn.leadership().raid_assists[0] == 78);
    REQUIRE(conn.leadership().assist_targets[1] == 101);

    // Upstream assigns a fresh incarnation even without a preceding DeleteSpawn packet.
    conn.receive_zone_packet_for_test(encode(make_spawn("Replacement", 101, 1, 1, 0, 0, 0)));
    CHECK(conn.leadership().raid_marks[0] == 0);
    CHECK(conn.leadership().assist_targets[1] == 0);
    CHECK(conn.leadership().raid_assists[0] == 78);
    conn.receive_zone_packet_for_test(leadership_target(0x2814, 101, 1));
    conn.receive_zone_packet_for_test(encode(make_spawn("AnotherPlayer", 78, 0, 1, 0, 0, 0)));
    CHECK(conn.leadership().raid_assists[0] == 0);
    CHECK(conn.leadership().raid_markers[0] == 0);
    CHECK(conn.leadership().assist_targets[1] == 0);
    CHECK(conn.leadership().raid_assist_names[0] == "Assist");
    CHECK(conn.leadership().raid_marker_names[0] == "Assist");
}

TEST_CASE("mock server: group and raid assist requests use leadership target ids") {
    auto config = MockConfig::standard();
    auto& spawns = config.zones.at(2).spawns;
    spawns.push_back(make_spawn("Group_Target", 103, 1, 1, -284, -148, 3.5f));
    spawns.push_back(make_spawn("Raid_Target", 104, 1, 1, -308, -148, 3.5f));
    spawns.push_back(make_spawn("FieldCaller", 209, 0, 1, -285, -148, 3.5f));
    spawns.push_back(make_spawn("LeadCaller", 210, 0, 1, -285, -148, 3.5f));
    spawns.push_back(make_spawn("SpareCaller", 211, 0, 1, -285, -148, 3.5f));

    Rig rig(std::move(config));
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.has_gates_of_discord());
    REQUIRE(conn.world().player());
    const auto horizontal_distance = [&](std::uint32_t id) {
        const auto delta = conn.world().spawns.at(id).position - conn.world().player()->position;
        return std::abs(delta.x) + std::abs(delta.y);
    };
    REQUIRE(horizontal_distance(101) == horizontal_distance(104));
    REQUIRE(horizontal_distance(101) < horizontal_distance(102));
    REQUIRE(horizontal_distance(103) < horizontal_distance(101));
    group_up(rig.server, "Gennro", {"FieldCaller"});
    auto group_delegate = raid_delegate(2, 0, false, 209, "FieldCaller");
    group_delegate.opcode = to_wire(Op::DelegateAbility);
    zone.send_reliable(group_delegate);
    RaidUpdate add;
    add.general.action = kRaidAddMember;
    add.general.leader_name = "Gennro";
    for (const auto* name : {"Gennro", "FieldCaller", "LeadCaller", "SpareCaller"}) {
        add.general.player_name = name;
        zone.send_reliable(encode_raid_update(add));
    }
    zone.send_reliable(raid_delegate(3, 1, false, 209, "FieldCaller"));
    zone.send_reliable(raid_delegate(3, 2, false, 210, "LeadCaller"));
    zone.send_reliable(raid_delegate(3, 3, false, 211, "SpareCaller"));
    wait_for_social_packets(rig);
    REQUIRE(conn.group().active);
    REQUIRE(conn.raid().active);

    const auto expect_request = [&](const char* command, Op opcode, std::uint16_t wire, std::uint32_t target) {
        CAPTURE(command);
        const auto count = sent(rig.server, opcode).size();
        conn.send_command(command);
        REQUIRE(rig.until([&] { return sent(rig.server, opcode).size() > count; }));
        const auto packets = sent(rig.server, opcode);
        REQUIRE(packets.size() == count + 1);
        CHECK(packets.back().opcode == wire);
        REQUIRE(packets.back().data.size() == 4);
        CHECK(ByteReader(packets.back().data).le<std::uint32_t>() == target);
    };
    const auto expect_no_request = [&](std::initializer_list<const char*> commands, std::uint32_t next_target) {
        const auto scoped = sent(rig.server, Op::AssistGroup).size();
        const auto regular = sent(rig.server, Op::Assist).size();
        const auto selections = sent(rig.server, Op::TargetMouse).size();
        for (const auto* command : commands) conn.send_command(command);
        conn.set_target(next_target); // later reliable packet fences these commands at the server
        REQUIRE(rig.until([&] { return sent(rig.server, Op::TargetMouse).size() > selections; }));
        CHECK(sent(rig.server, Op::AssistGroup).size() == scoped);
        CHECK(sent(rig.server, Op::Assist).size() == regular);
    };
    expect_no_request({"/assist group", "/assist raid"}, 101);

    zone.send_reliable(leadership_target(0x2814, 103, 0));
    zone.send_reliable(leadership_target(0x2814, 102, 1));
    zone.send_reliable(leadership_target(0x4c9d, 101, 1));
    zone.send_reliable(leadership_target(0x4c9d, 104, 2));
    wait_for_social_packets(rig);
    conn.set_target(0);
    expect_request("/AsSiSt GrOuP", Op::AssistGroup, 0x27f8, 103);
    CHECK(conn.world().target_id == 0);
    zone.send_reliable(encode_assist(103));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 103);

    // EQEmu's UnDelegateMainAssist sends the old target again after turning the role off.
    zone.send_reliable(encode_group_role({"FieldCaller", "Gennro", 2, 1}));
    zone.send_reliable(encode_group_role({"FieldCaller", "Gennro", 2, 0}));
    zone.send_reliable(leadership_target(0x2814, 103, 0));
    wait_for_social_packets(rig);
    CHECK(conn.leadership().assist_targets[0] == 0);
    expect_no_request({"/assist group"}, 102);
    zone.send_reliable(encode_group_role({"FieldCaller", "Gennro", 2, 1}));
    wait_for_social_packets(rig);
    CHECK(conn.leadership().assist_targets[0] == 0); // wait for a fresh confirmation

    expect_request("/assist RaId", Op::AssistGroup, 0x27f8, 101); // nearest, earlier slot wins the tie with 104
    zone.send_reliable(encode_assist(101));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 101);

    zone.send_reliable(leadership_target(0x2814, 999999, 0));
    zone.send_reliable(leadership_target(0x2814, 999998, 1));
    zone.send_reliable(leadership_target(0x4c9d, 0, 1));
    wait_for_social_packets(rig);
    expect_no_request({"/assist group"}, 102);
    expect_request("/assist raid", Op::AssistGroup, 0x27f8, 104);
    zone.send_reliable(encode_assist(104));
    zone.send_reliable(leadership_target(0x2814, 0, 0));
    zone.send_reliable(leadership_target(0x4c9d, 0, 2));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 104);
    expect_no_request({"/assist group", "/assist raid"}, 210);

    expect_request("/assist", Op::Assist, to_wire(Op::Assist), 210);
    expect_request("/assist FieldCaller", Op::Assist, to_wire(Op::Assist), 209);
    zone.send_reliable(encode_assist(103));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 103);

    // Without a usable raid assist target, the same argument can still be a normal name prefix.
    zone.send_reliable(encode(make_spawn("RaidFallback", 212, 0, 1, -285, -148, 3.5f)));
    wait_for_social_packets(rig);
    expect_request("/assist raid", Op::Assist, to_wire(Op::Assist), 212);
}

TEST_CASE("mock server: group assist target survives resends but clears on a change of assist") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    GroupUpdateB roster;
    roster.leader = "Gennro";
    roster.members.resize(2);
    roster.members[0].name = "Gennro";
    roster.members[1].name = "Helper";
    roster.members[1].slot = 1;
    roster.members[1].main_assist = 1;
    const auto confirm = [&] {
        conn.receive_zone_packet_for_test(leadership_target(0x2814, 101, 0));
        REQUIRE(conn.leadership().assist_targets[0] == 101);
    };
    conn.receive_zone_packet_for_test(encode(roster));
    confirm();
    conn.receive_zone_packet_for_test(encode(roster));
    conn.receive_zone_packet_for_test(encode_group_role({"Helper", "Gennro", 2, 1}));
    CHECK(conn.leadership().assist_targets[0] == 101);
    conn.receive_zone_packet_for_test(encode_group_role({"Gennro", "Gennro", 2, 1}));
    CHECK(conn.leadership().assist_targets[0] == 0);
    confirm();
    conn.receive_zone_packet_for_test(encode(roster));
    CHECK(conn.leadership().assist_targets[0] == 0);
    conn.receive_zone_packet_for_test(encode(DelegateAbility{2, 0, 0, 209, "Helper"}));
    confirm();
    conn.receive_zone_packet_for_test(encode(DelegateAbility{2, 0, 0, 209, "Helper"}));
    CHECK(conn.leadership().assist_targets[0] == 101);
    // The roster and the delegation may straddle the replacement's first target, in either order.
    const auto self = conn.world().player_id;
    conn.receive_zone_packet_for_test(encode_group_role({"Gennro", "Gennro", 2, 1}));
    CHECK(conn.leadership().assist_targets[0] == 0);
    confirm();
    conn.receive_zone_packet_for_test(encode(DelegateAbility{2, 0, 0, self, "Gennro"}));
    CHECK(conn.leadership().assist_targets[0] == 101);
    conn.world_for_test().spawns[209].name = "Helper";
    conn.receive_zone_packet_for_test(encode(DelegateAbility{2, 0, 0, 209, "Helper"}));
    CHECK(conn.leadership().assist_targets[0] == 0);
    confirm();
    conn.receive_zone_packet_for_test(encode(roster));
    CHECK(conn.leadership().assist_targets[0] == 101);
    conn.receive_zone_packet_for_test(encode(DelegateAbility{2, 0, 1, 209, "Helper"}));
    CHECK(conn.leadership().assist_targets[0] == 0);
    conn.receive_zone_packet_for_test(leadership_target(0x2814, 101, 0));
    CHECK(conn.leadership().assist_targets[0] == 0);
    conn.receive_zone_packet_for_test(encode(roster));
    confirm();
    roster.members[1].main_assist = 0;
    conn.receive_zone_packet_for_test(encode(roster));
    conn.receive_zone_packet_for_test(leadership_target(0x2814, 101, 0));
    CHECK(conn.leadership().assist_targets[0] == 0);
}

TEST_CASE("mock server: member indices and group assist keep the roster and attack state") {
    auto config = MockConfig::standard();
    config.zones.at(2).spawns.push_back(make_spawn("Helper", 209, 0, 1, -285, -148, 3.5f));
    Rig rig(config);
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    REQUIRE(rig.to_zone());
    group_up(rig.server, "Gennro", {"Helper"});
    GroupRole role;
    role.member = "Helper";
    role.leader = "Gennro";
    role.role = 2;
    role.on = 1;
    zone.send_reliable(encode_group_role(role));
    zone.send_reliable(group_index_packet("hELPer", 5));
    zone.send_reliable(group_index_packet("Departed", 1));
    zone.send_reliable(group_index_packet("", 2));
    zone.send_reliable(AppPacket(0x063a, std::vector<std::byte>(67)));
    wait_for_social_packets(rig);
    CHECK(conn.group().leader == "Gennro");
    REQUIRE(conn.group().slot_of("Helper") == 1);
    CHECK(conn.group().slots[1].main_assist);
    CHECK(conn.group().slots[1].group_index == 5);
    CHECK(conn.group().slots[2].group_index == -1);
    CHECK(conn.group().count() == 2);

    conn.send_command("/assist on");
    REQUIRE(conn.social().attack_on_assist);
    REQUIRE_FALSE(conn.auto_attack());
    REQUIRE(conn.world().spawns.contains(209));
    const auto before = sent(rig.server, Op::TargetMouse).size();
    auto target = encode_assist(209);
    target.opcode = 0x27f8;
    zone.send_reliable(target);
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 209);
    CHECK(conn.group_member_targeted() == 1);
    CHECK_FALSE(conn.auto_attack());

    target = encode_assist(999999);
    target.opcode = 0x27f8;
    zone.send_reliable(target);
    zone.send_reliable(AppPacket(0x27f8, std::vector<std::byte>(3)));
    zone.send_reliable(encode_group_generic(Op::GroupDisbandYou, {"Gennro", "Gennro"}));
    zone.send_reliable(group_index_packet("Gennro", 2));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 209);
    CHECK(sent(rig.server, Op::TargetMouse).size() == before);
    CHECK_FALSE(conn.group().active);
    CHECK(conn.group().slots[0].group_index == -1);
}

TEST_CASE("mock server: scope-specific leadership ranks and raid assist targets preserve roles") {
    Rig rig;
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.has_gates_of_discord());
    group_up(rig.server, "Gennro", {"Helper", "Friend"});
    RaidUpdate create;
    create.general.action = kRaidCreate;
    create.general.leader_name = "Gennro";
    zone.send_reliable(encode_raid_update(create));
    RaidUpdate add;
    add.general.action = kRaidAddMember;
    add.general.leader_name = "Gennro";
    for (const auto* name : {"Gennro", "Helper"}) {
        add.general.player_name = name;
        zone.send_reliable(encode_raid_update(add));
    }
    zone.send_reliable(raid_delegate(3, 1, false, 77, "Helper"));
    zone.send_reliable(encode_group_role({"Helper", "Gennro", 2, 1}));
    zone.send_reliable(leadership_target(0x2814, 102, 0));
    ByteWriter purchased;
    purchased.le<std::uint32_t>(7);
    purchased.le<std::uint32_t>(1);
    purchased.le<std::uint32_t>(5);
    zone.send_reliable(AppPacket(to_wire(Op::UpdateLeadershipAA), purchased.take()));
    zone.send_reliable(leadership_target(0x4c9d, 101, 0));
    zone.send_reliable(leadership_target(0x4c9d, 103, 2));
    zone.send_reliable(leadership_target(0x4c9d, 999, 3));
    zone.send_reliable(leadership_table_packet(0x6261, 3, 88));
    zone.send_reliable(leadership_table_packet(0x4015, 99, 2));
    auto short_table = leadership_table_packet(0x6261, 0, 0);
    short_table.data.pop_back();
    zone.send_reliable(short_table);
    wait_for_social_packets(rig);
    CHECK(conn.group().leader == "Gennro");
    CHECK(conn.raid().leader == "Gennro");
    REQUIRE(conn.raid().find("Helper") != nullptr);
    CHECK(conn.raid().find("Helper")->main_assist);
    CHECK(conn.leadership().raid_assists[0] == 77);
    CHECK(conn.leadership().assist_targets == std::array<std::uint32_t, 4>{102, 101, 0, 103});
    CHECK(conn.leadership().active_ranks[7] == 3);
    CHECK(conn.leadership().active_ranks[22] == 2);
    CHECK(conn.leadership().ranks[7] == 1);
    CHECK(conn.leadership().group_points == 5);

    zone.send_reliable(leadership_target(0x4c9d, 0, 0));
    wait_for_social_packets(rig);
    CHECK(conn.leadership().assist_targets == std::array<std::uint32_t, 4>{102, 0, 0, 103});
    CHECK(conn.leadership().raid_assists[0] == 77);

    RaidUpdate disband;
    disband.general.action = kRaidDisband;
    zone.send_reliable(encode_raid_update(disband));
    zone.send_reliable(leadership_table_packet(0x4015, 3, 2));
    zone.send_reliable(leadership_target(0x4c9d, 101, 0));
    wait_for_social_packets(rig);
    CHECK_FALSE(conn.raid().active);
    CHECK(conn.leadership().assist_targets == std::array<std::uint32_t, 4>{102, 0, 0, 0});
    CHECK(conn.leadership().active_ranks[7] == 3);
    CHECK(conn.leadership().active_ranks[22] == 0);
}

TEST_CASE("mock server: raid assist ring targets follow changes and clears without a personal target") {
    auto config = MockConfig::standard();
    config.zones.at(2).spawns.push_back(make_spawn("Another_NPC", 103, 1, 1, -255, -155, 3.5f));
    config.zones.at(2).spawns.push_back(make_spawn("Group_Target", 104, 1, 1, -295, -145, 3.5f));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    auto ring_targets = [&] { return game::raid_assist_ring_targets(conn.world(), conn.leadership().assist_targets); };
    REQUIRE(rig.to_zone());
    REQUIRE(conn.has_gates_of_discord());
    REQUIRE(conn.world().target_id == 0);

    RaidUpdate add;
    add.general.action = kRaidAddMember;
    add.general.leader_name = "Gennro";
    for (const auto* name : {"Gennro", "AssistOne", "AssistTwo", "AssistThree"}) {
        add.general.player_name = name;
        zone.send_reliable(encode_raid_update(add));
    }
    group_up(rig.server, "Gennro", {"AssistOne"});
    zone.send_reliable(encode_group_role({"AssistOne", "Gennro", 2, 1}));
    zone.send_reliable(raid_delegate(3, 1, false, 77, "AssistOne"));
    zone.send_reliable(raid_delegate(3, 2, false, 78, "AssistTwo"));
    zone.send_reliable(raid_delegate(3, 3, false, 79, "AssistThree"));
    zone.send_reliable(leadership_target(0x2814, 104, 0));
    zone.send_reliable(leadership_target(0x2814, 101, 1));
    zone.send_reliable(leadership_target(0x2814, 102, 2));
    zone.send_reliable(leadership_target(0x4c9d, 103, 2));
    wait_for_social_packets(rig);
    REQUIRE(conn.raid().active);
    CHECK(conn.world().target_id == 0);
    CHECK(ring_targets() == std::array<std::uint32_t, 3>{101, 102, 103});

    conn.set_target(102);
    CHECK(ring_targets() == std::array<std::uint32_t, 3>{101, 102, 103});
    zone.send_reliable(leadership_target(0x2814, 103, 1));
    wait_for_social_packets(rig);
    CHECK(conn.world().target_id == 102);
    CHECK(ring_targets() == std::array<std::uint32_t, 3>{103, 102, 0});

    zone.send_reliable(leadership_target(0x2814, 0, 1));
    wait_for_social_packets(rig);
    CHECK(ring_targets() == std::array<std::uint32_t, 3>{0, 102, 103});
    conn.reset_raid_leadership_for_zone();
    CHECK(conn.leadership().assist_targets[0] == 104);
    CHECK(ring_targets() == std::array<std::uint32_t, 3>{});
}

TEST_CASE("mock server: zone entry rebuilds raid membership and lock from the new zone") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    auto update = [&](std::uint32_t action, std::string name = {}) {
        RaidUpdate u;
        u.general.action = action;
        u.general.leader_name = "Gennro";
        u.general.player_name = std::move(name);
        c.receive_zone_packet_for_test(encode_raid_update(u));
    };
    auto replay = [&](int count) {
        update(kRaidCreate);
        update(kRaidAddMember, "Gennro");
        for (int i = 1; i < count; ++i) update(kRaidAddMember, "Member" + std::to_string(i));
    };
    replay(72);
    update(kRaidLock);
    c.receive_zone_packet_for_test(raid_delegate(3, 1, false, 77, "Member1"));
    c.receive_zone_packet_for_test(raid_delegate(4, 0, false, 78, "Member71"));
    REQUIRE(c.raid().locked);
    REQUIRE(c.raid().members.size() == 72);
    const auto entries = rig.server.zone_entries;
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] {
        return rig.server.zone_entries == entries + 1 && c.state() == ConnectionState::InZone;
    }));
    // A player removed while zoning receives no roster at all.
    CHECK_FALSE(c.raid().active);
    CHECK_FALSE(c.raid().locked);
    CHECK(c.raid().members.empty());
    CHECK(c.leadership().raid_assist_names[0].empty());
    CHECK(c.leadership().raid_marker_names[0].empty());
    SUBCASE("forming a fresh raid cannot restore old roles") {
        c.raid_invite("Member1");
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RaidInvite) == 1; }));
        replay(2);
        REQUIRE(c.raid().find("Member1"));
        CHECK_FALSE(c.raid().find("Member1")->main_assist);
    }
    SUBCASE("returning delegates and a free raid slot") {
        replay(71);
        update(kRaidSetLeader, "Gennro");
        CHECK(c.raid().members.size() == 71);
        CHECK_FALSE(c.raid().is_member("Member71"));
        REQUIRE(c.raid().find("Member1"));
        CHECK(c.raid().find("Member1")->main_assist);
        CHECK(c.leadership().raid_assists[0] == 0);
        CHECK(c.leadership().raid_assist_slots_known[0]);
        c.raid_invite("Newcomer");
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RaidInvite) == 1; }));
        update(kRaidAddMember, "Member71");
        REQUIRE(c.raid().find("Member71"));
        CHECK_FALSE(c.raid().find("Member71")->marker);
        // A subgroup change can reissue Create in the same zone.
        update(kRaidLock);
        update(kRaidCreate);
        update(kRaidRemoveMember, "Member1");
        update(kRaidAddMember, "Member1");
        CHECK(c.raid().locked);
        CHECK(c.raid().members.size() == 72);
        REQUIRE(c.raid().find("Member1"));
        CHECK(c.raid().find("Member1")->main_assist);
    }
    SUBCASE("an explicit removal overrides an old role before the roster arrives") {
        c.receive_zone_packet_for_test(raid_delegate(3, 0, true, 0, "Member1"));
        replay(2);
        REQUIRE(c.raid().find("Member1"));
        CHECK_FALSE(c.raid().find("Member1")->main_assist);
    }
}

TEST_CASE("mock server: leadership denials and NPC reports honor visibility and packet lengths") {
    Rig rig;
    auto& conn = rig.conn;
    auto& zone = rig.server.zone;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app)
        << 0x2258 << " Delegation denied\n"
        << 0x2256 << " NPC level %1, class %2\n"
        << 0x223e << " NPC body %1\n"
        << 0x2237 << " Enchantments: %1\n"
        << 0x2236 << " No enchantments\n"
        << 0x2257 << " Strong resistance to %1\n"
        << 0x21e2 << " Cold\n"
        << 0x2251 << " Special: %1\n"
        << 0x2238 << " Charm\n"
        << 2443 << " Humanoid\n";
    std::filesystem::create_directories(rig.dir.path() / "Resources");
    std::ofstream(rig.dir.path() / "Resources" / "CharacterPropertySets.txt") << "15^1\n";
    rig.game.rescan();
    conn.reload_game_files();
    REQUIRE(rig.to_zone());
    REQUIRE(conn.has_gates_of_discord());
    rig.chat();
    group_up(rig.server, "Gennro", {"Helper", "Friend"});
    auto spells = std::make_shared<game::SpellTable>();
    std::string spell_record = "10^NPC Ward";
    for (int i = 2; i < 237; ++i) spell_record += "^0";
    REQUIRE(spells->parse(spell_record + '\n') == 1);
    conn.set_spell_table_for_test(spells);

    auto report = [](std::int32_t spell_id, std::int32_t grade) {
        ByteWriter w;
        w.le<std::int32_t>(42);
        w.le<std::int32_t>(1);
        w.le<std::int32_t>(15);
        for (int i = 0; i < 97; ++i) w.le<std::int32_t>(i == 96 ? spell_id : 0);
        w.le(grade);
        w.le<std::uint32_t>(1);
        w.le<std::uint32_t>(1);
        return AppPacket(0x4786, w.take());
    };
    auto denial = [](std::uint32_t reason) {
        ByteWriter w;
        w.le<std::uint32_t>(999);
        w.le(reason);
        return AppPacket(0x0eb4, w.take());
    };
    zone.send_reliable(denial(6));
    zone.send_reliable(report(10, 2));
    const auto notices = wait_for_social_packets(rig);
    REQUIRE(notices.size() == 5);
    CHECK(notices[0].text == "Delegation denied");
    CHECK(notices[0].color == 0xd);
    CHECK(notices[1].text == "NPC level 42, class Warrior");
    CHECK(notices[2].text == "NPC body Humanoid");
    CHECK(notices[3].text == "Strong resistance to Cold");
    CHECK(notices[4].text == "Special: Charm");
    CHECK(notices[4].color == 0x14a);

    zone.send_reliable(leadership_table_packet(0x6261, 3, 0));
    zone.send_reliable(report(10, 0));
    zone.send_reliable(report(0, 0));
    const auto with_ranks = wait_for_social_packets(rig);
    CHECK(has_line(with_ranks, "Enchantments: NPC Ward"));
    CHECK(has_line(with_ranks, "No enchantments"));
    CHECK(has_line(with_ranks, "Special: Charm"));
    CHECK_FALSE(has_line(with_ranks, "Strong resistance to Cold"));

    auto short_report = report(10, 2);
    short_report.data.pop_back();
    zone.send_reliable(short_report);
    zone.send_reliable(denial(7));
    zone.send_reliable(AppPacket(0x0eb4, std::vector<std::byte>(7)));
    CHECK(wait_for_social_packets(rig).empty());

    REQUIRE(conn.profile());
    auto limited = *conn.profile();
    limited.expansions &= ~0x40u;
    conn.set_profile_for_test(limited);
    zone.send_reliable(report(10, 2));
    zone.send_reliable(denial(6));
    zone.send_reliable(leadership_table_packet(0x6261, 1, 0));
    CHECK(wait_for_social_packets(rig).empty());
    CHECK(conn.leadership().active_ranks[7] == 3);
}

TEST_CASE("name sprites: the leadership marks around a non-player's name") {
    game::Spawn rat;
    rat.id = 101;
    rat.is_npc = true;
    rat.hp_percent = 42;
    game::NameSpriteMarks m;
    m.raid_marks[1] = 101;
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == "a rat"); // no Gates of Discord
    m.leadership = true;
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == "2 - a rat");
    m.group_marks[0] = 101; // the raid mark wins
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == "2 - a rat");
    m.npc_health = true;
    m.assist_targets[2] = 101;
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == ">> 2 - a rat - 42% <<");
    m = {};
    m.leadership = m.npc_health = true;
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == "a rat"); // neither target nor marked
    m.target_id = 101;
    CHECK(game::name_sprite_with_marks(rat, "a rat", m) == "a rat - 42%");
    game::Spawn corpse = rat;
    corpse.is_corpse = true;
    m.group_marks[2] = 101;
    CHECK(game::name_sprite_with_marks(corpse, "a rat's corpse", m) == "3 - a rat's corpse"); // no HP on a corpse
}
