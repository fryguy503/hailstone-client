// Stock windows over the hs API driven by packets (app/lua_ui_misc.cpp, lua_ui_player.cpp, lua_ui_tint.cpp,
// lua_ui_dialogs.cpp): the respawn window, the context tip window, the colour picker, the options window's Colors
// page, the extended target window's context menu, and the pet window's gauges for several pets.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "ui/dev_screens.h"
#include "seed_defaults.h"
#include "game/accessibility.h"
#include "lua_ui_api_mock.h"

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "app/lua_ui_hotbar.h"
#include "app/lua_ui_values.h"
#include "app/lua_ui_windows.h"
#include "core/byte_io.h"
#include "core/character_files.h"
#include "core/config.h"
#include "core/frame_sections.h"
#include "core/ini_file.h"
#include "core/process_serial.h"
#include "game/bazaar.h"
#include "game/hot_button_menu.h"
#include "game/hotbuttons.h"
#include "game_files.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/adventure_packets.h"
#include "net/game_connection.h"
#include "net/group_packets.h"
#include "net/market_packets.h"
#include "net/notice_packets.h"
#include "net/opcodes.h"
#include "net/packet_io.h"
#include "net/pet_packets.h"
#include "net/player_packets.h"
#include "net/settings_packets.h"
#include "net/social_packets.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"
#include "platform/window.h"
#include "plugin/hooks.h"
#include "plugin/policy.h"
#include "manual_clock.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"
#include "ui/lua/paint_tracking.h"
#include "ui/ui_textures.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

void put_u32(std::vector<std::byte>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xff));
}
void put_f32(std::vector<std::byte>& b, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    put_u32(b, v);
}

// OP_RespawnWindow as EQEmu's SendRespawnBinds writes it.
net::AppPacket respawn_packet(std::uint8_t validity = 1) {
    std::vector<std::byte> b;
    put_u32(b, 0);     // the default option
    put_u32(b, 60000); // time remaining
    put_u32(b, 0);     // delay
    put_u32(b, 2);
    auto option = [&](std::uint32_t id, std::uint32_t zone, const char* name, std::uint8_t availability) {
        put_u32(b, id);
        put_u32(b, zone);
        for (int i = 0; i < 4; ++i) put_f32(b, 0.0f);
        for (const char* c = name; *c; ++c) b.push_back(static_cast<std::byte>(*c));
        b.push_back(std::byte{0});
        b.push_back(static_cast<std::byte>(availability));
    };
    option(0, 2, "Bind Location", 0);
    option(1, 2, "Resurrect", validity);
    return net::AppPacket(net::to_wire(net::Op::RespawnWindow), std::move(b));
}

net::AppPacket respawn_rez_offer(std::uint32_t spell = 100) {
    ByteWriter w;
    w.le<std::uint32_t>(0);
    w.le<std::uint16_t>(2);
    w.le<std::uint16_t>(0);
    for (int i = 0; i < 3; ++i) w.f32(0);
    w.le<std::uint32_t>(0);
    w.fixed_string("Gennro", 64);
    w.le<std::uint32_t>(0);
    w.fixed_string("Healer", 64);
    w.le(spell);
    w.fixed_string("Gennro's corpse", 64);
    w.le<std::uint32_t>(0);
    w.zeros(8);
    return net::AppPacket(net::to_wire(net::Op::RezzRequest), w.take());
}

struct Harness {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch{"ui_windows_test"};
    fs::path dir = dir_scratch.path();
    net::GameConnection conn;
    app::UiHost host;
    std::unique_ptr<app::UiApi> api;
    explicit Harness(const GameDir& game, net::ConnectionOptions options = {}) : conn(game, std::move(options)) {
        fs::remove_all(dir);
        fs::create_directories(dir);
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = &conn;
        api = std::make_unique<app::UiApi>(host);
        api->load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    }
    ~Harness() {
        api.reset();
        ImGui::DestroyContext(ctx);
        fs::remove_all(dir);
    }
};

} // namespace

TEST_CASE("HUD invisibility captions use viewer awareness and the undead display option") {
    test::ScratchDir game_scratch("ui_invisibility");
    GameDir game(game_scratch.path());
    Harness t(game);
    auto& world = t.conn.world_for_test();
    world.player_id = 10;
    world.target_id = 11;
    world.spawns[10].id = 10;
    auto& target = world.spawns[11];
    target.id = 11;
    target.name = "Visitor";
    target.invis_rank = 2;

    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "6702"}, {1, "Fixture IVU"}, {86, "28"}})) == 1);
    t.conn.set_spell_table_for_test(table);
    auto& spells = net::GameConnectionTestAccess::spells(t.conn);
    spells.target_buffs_entity = target.id;
    game::BuffSlot undead;
    undead.spell = 6702;
    spells.target_buffs.emplace_back(0, undead);

    bool enabled = false;
    t.host.get_option = [&](std::string_view key) { return key == "show_invis_undead" && enabled ? 1 : 0; };
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), &lua_close);
    REQUIRE(lua);
    luaL_openlibs(lua.get());
    lua_newtable(lua.get());
    t.api->register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    const auto check_captions = [&](std::string_view expected) {
        lua_settop(lua.get(), 0);
        REQUIRE(luaL_dostring(lua.get(), R"lua(
            local character = hs.UI.character
            local _, raw = character.Gauge(6)
            local _, caption = character.Gauge(6, true)
            local label = character.Label(28)
            return raw, caption, label, character.Label(28, true)
        )lua") == LUA_OK);
        for (int i = 1; i <= 4; ++i) REQUIRE(lua_isstring(lua.get(), i));
        CHECK(std::string_view(lua_tostring(lua.get(), 1)) == "Visitor");
        CHECK(std::string_view(lua_tostring(lua.get(), 2)) == expected);
        CHECK(std::string_view(lua_tostring(lua.get(), 3)) == "Visitor");
        CHECK(std::string_view(lua_tostring(lua.get(), 4)) == expected);
    };
    check_captions("Visitor");
    world.spawns[10].gm = true;
    check_captions("(Visitor)");
    enabled = true;
    check_captions("([Visitor])");
    target.invis_rank = 0;
    check_captions("[Visitor]");
    target.is_corpse = true;
    check_captions("Visitor");

    // The player's own caption marks Sneak + Hide even without a spawn appearance update.
    auto& me = world.spawns[10];
    me.name = "Hero";
    me.last_name = "Smith";
    t.conn.note_hide_state(true, true);
    lua_settop(lua.get(), 0);
    REQUIRE(luaL_dostring(lua.get(), R"lua(
        local character = hs.UI.character
        local _, plain = character.Gauge(1)
        local _, marked = character.Gauge(1, true)
        return plain, marked
    )lua") == LUA_OK);
    REQUIRE(lua_isstring(lua.get(), 1));
    REQUIRE(lua_isstring(lua.get(), 2));
    CHECK(std::string_view(lua_tostring(lua.get(), 1)) == "Hero\nSmith");
    CHECK(std::string_view(lua_tostring(lua.get(), 2)) == "(Hero)\nSmith");
}

TEST_CASE("Group window targets a member or their nearest player corpse") {
    test::ScratchDir game_scratch("ui_windows_group_target");
    GameDir game(game_scratch.path());
    Harness t(game);
    net::GameConnectionTestAccess::state(t.conn) = net::ConnectionState::InZone;
    auto& group = net::GameConnectionTestAccess::group(t.conn);
    group.active = true;
    group.slots[0].name = "Leader";
    group.slots[2].name = "Member";
    group.slots[3].name = "Mercenary";
    group.slots[3].merc = true;

    auto& world = t.conn.world_for_test();
    world.player_id = 10;
    auto spawn = [&](std::uint32_t id, const char* name, float x) -> game::Spawn& {
        auto& s = world.spawns[id];
        s.id = id;
        s.name = name;
        s.position = {x, 0, 0};
        return s;
    };
    spawn(10, "Leader", 0);
    spawn(11, "Member", 15);
    auto& mount = spawn(12, "Member01", 15);
    mount.is_npc = true;
    mount.rider_id = 11;
    spawn(13, "mEmBeR's corpse13", 25).is_corpse = true;
    spawn(14, "Member's corpse14", 40).is_corpse = true;
    spawn(15, "Member`s_corpse15", 5).is_corpse = true;
    spawn(16, "Membership's corpse16", 10).is_corpse = true;
    spawn(17, "Mercenary01", 15).is_npc = true;

    REQUIRE(t.api->click_child("GroupWindow", "HPLabel1", "left"));
    CHECK(world.target_id == 11);
    REQUIRE(t.api->click_child("GroupWindow", "HPLabel1", "left"));
    CHECK(t.conn.group_member_targeted() == 2);

    world.spawns.erase(11);
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "left"));
    CHECK(world.target_id == 13);
    CHECK(t.conn.group_member_targeted() == 2);

    world.spawns.erase(13);
    t.conn.target_group_member(1); // F2 shares the group-row action.
    CHECK(world.target_id == 14);

    world.spawns.erase(14);
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "left"));
    CHECK(world.target_id == 0);

    REQUIRE(t.api->click_child("GroupWindow", "Gauge2", "left"));
    CHECK(world.target_id == 17);
    // A mercenary flag on the numbered spawn takes precedence over an ordinary exact-name NPC.
    world.spawns.at(17).mercenary = true;
    spawn(18, "Mercenary", 10).is_npc = true;
    ++world.spawn_set_serial;
    t.conn.set_target(0);
    t.conn.target_group_member(2);
    CHECK(world.target_id == 17);
}

TEST_CASE("Group gauges, row clicks and F2 resolve the same player and current pet despite NPC name collisions") {
    test::ScratchDir scratch("group_name_collision");
    GameDir game(scratch.path());
    Harness t(game);
    auto& c = t.conn;
    net::GameConnectionTestAccess::state(c) = net::ConnectionState::InZone;
    auto& group = net::GameConnectionTestAccess::group(c);
    group.active = true;
    group.slots[0].name = "Local";
    group.slots[1].name = "Abelia";
    auto& world = c.world_for_test();
    world.player_id = 10;
    auto add = [&](std::uint32_t id, const char* name, bool npc, std::uint8_t hp) {
        auto& s = world.spawns[id];
        s.id = id;
        s.name = name;
        s.is_npc = npc;
        s.hp_known = true;
        s.hp_percent = hp;
        ++world.spawn_set_serial;
    };
    add(10, "Local", false, 90);
    add(13, "Cloud", true, 74);
    for (std::uint32_t player : {11u, 12u}) {
        add(23 - player, "Abelia001", true, 26);
        add(player, "Abelia", false, 81);
        c.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{13, net::kAppearancePet, player}));
        CHECK(app::ui_gauge(t.host, 11).value == 810);
        CHECK(app::ui_gauge(t.host, 17).value == 740);
        c.set_target(23 - player);
        CHECK(c.group_member_targeted() == -1);
        REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "left"));
        CHECK(world.target_id == player);
        c.set_target(0);
        c.target_group_member(1);
        CHECK(world.target_id == player);
        c.target_group_member(1);
        CHECK(world.target_id == 13);
        c.set_target(0);
        REQUIRE(t.api->click_child("GroupWindow", "PetGauge1", "left"));
        CHECK(world.target_id == 13);
        world.spawns.at(13).targetable = false;
        CHECK(app::ui_gauge(t.host, 17).value == -1);
        world.spawns.at(13).targetable = true;
        c.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{13, net::kAppearancePet, 10}));
        CHECK(app::ui_gauge(t.host, 17).value == -1);
        CHECK(c.group_member_pet(10) == &world.spawns.at(13));

        // Same-id replacement with the player's name but no living player left in the zone.
        add(player, "Abelia", true, 30);
        CHECK(app::ui_gauge(t.host, 11).value == -2);
        c.target_group_member(1);
        CHECK(world.target_id == 0);
    }
}

TEST_CASE("Group indicator pins: local toggles follow the member across roster changes and ignore stale menus") {
    test::ScratchDir scratch("group_pin");
    GameDir game(scratch.path());
    Harness t(game);
    net::PlayerProfile profile;
    profile.name = "Viewer";
    t.conn.set_profile_for_test(profile);
    net::GroupUpdateB group;
    group.leader = "Leader";
    group.members.resize(3);
    group.members[0].name = profile.name;
    group.members[1].slot = 1;
    group.members[1].name = "Leader";
    group.members[2].slot = 2;
    group.members[2].name = "Other";
    t.conn.receive_zone_packet_for_test(net::encode(group));
    auto& pins = t.host.group_indicator_pins;
    bool enabled = false;
    t.host.get_option = [&](std::string_view key) { return key == "group_indicators" && enabled ? 1 : 0; };
    CHECK_FALSE(t.api->child_shown("GroupWindow", "Hailstone_GroupPin1").value_or(true));
    CHECK_FALSE(t.api->click_child("GroupWindow", "Hailstone_GroupPin1"));
    CHECK(pins.empty());

    enabled = true;
    CHECK_FALSE(t.api->click_child("GroupWindow", "Hailstone_GroupPin3"));
    REQUIRE(t.api->click_child("PlayerWindow", "PlayerHP", "right"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK(t.host.menus[0].rows.size() == 5); // no pin for self
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    REQUIRE(t.host.menus[0].rows.size() == 6);
    const auto& rows = t.host.menus[0].rows;
    CHECK(rows[1].text == "Show offscreen arrow");
    CHECK(rows[1].enabled);
    CHECK_FALSE(rows[1].check);
    CHECK_FALSE(rows[2].enabled); // not the leader
    REQUIRE(t.api->menu_click(0, 1));
    CHECK(pins.pinned("leader"));
    CHECK(t.api->child_checked("GroupWindow", "Hailstone_GroupPin1").value_or(false));
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    CHECK(t.host.menus[0].rows[1].check);
    std::swap(group.members[1].name, group.members[2].name);
    t.conn.receive_zone_packet_for_test(net::encode(group));
    pins.retain(t.conn.group());
    CHECK_FALSE(t.api->child_checked("GroupWindow", "Hailstone_GroupPin1").value_or(true));
    CHECK(t.api->child_checked("GroupWindow", "Hailstone_GroupPin2").value_or(false));
    REQUIRE(t.api->click_child("GroupWindow", "Hailstone_GroupPin1"));
    REQUIRE(t.api->menu_click(0, 1));
    CHECK_FALSE(pins.pinned("Leader"));
    CHECK(pins.pinned("OTHER"));
    CHECK(t.conn.world().target_id == 0);

    REQUIRE(t.api->click_child("GroupWindow", "Gauge2", "right"));
    group.leader = "New";
    group.members[2].name = "New";
    group.members[1].name = "Replacement";
    t.conn.receive_zone_packet_for_test(net::encode(group));
    pins.retain(t.conn.group());
    CHECK(pins.empty());
    REQUIRE(t.api->menu_click(0, 1)); // the previous leader is no longer grouped
    CHECK(pins.empty());
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    enabled = false;
    REQUIRE(t.api->menu_click(0, 1));
    CHECK(pins.empty());
}

TEST_CASE("Group role menus: self, member rows, permissions and confirmed role checks") {
    hailstone::test::ScratchDir game_scratch("ui_windows_group_roles");
    GameDir game(game_scratch.path());
    Harness t(game);
    net::PlayerProfile pp;
    pp.name = "Leader";
    t.conn.set_profile_for_test(pp);
    CHECK_FALSE(t.api->child_shown("GroupWindow", "Hailstone_RolesButton").has_value());
    CHECK_FALSE(t.api->click_child("GroupWindow", "Hailstone_RolesButton"));
    CHECK_FALSE(t.api->context_menu("PlayerWindow", 10, 20));
    CHECK_FALSE(t.api->context_menu("GroupWindow", 10, 20));

    net::GroupUpdateB group;
    group.leader = "Leader";
    net::GroupUpdateMember self;
    self.name = "Leader";
    self.slot = 0;
    self.main_tank = 1;
    group.members.push_back(self);
    net::GroupUpdateMember member;
    member.name = "Member";
    member.slot = 1;
    member.main_assist = 1;
    group.members.push_back(member);
    net::GroupUpdateMember merc;
    merc.name = "Mercenary";
    merc.slot = 2;
    merc.merc = 1;
    group.members.push_back(merc);
    t.conn.receive_zone_packet_for_test(net::encode(group));

    // There is no roster button or background role menu. A member's name is the entry point.
    CHECK_FALSE(t.api->child_shown("GroupWindow", "Hailstone_RolesButton").has_value());
    CHECK_FALSE(t.api->click_child("GroupWindow", "Hailstone_RolesButton"));
    CHECK_FALSE(t.api->context_menu("GroupWindow", 20, 30));
    CHECK_FALSE(t.api->context_menu("PlayerWindow", 20, 30));
    CHECK(t.host.menus.empty());
    t.host.click_rect = {20, 30, 80, 50}; // a pad right click anchors to the member's item
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK(t.host.menus[0].x == 80);
    CHECK(t.host.menus[0].y == 40);
    REQUIRE(t.host.menus[0].rows.size() == 5);
    CHECK(t.host.menus[0].rows[0].text == "Member");

    // The player's own name offers the same roles even though the group gauges omit self.
    REQUIRE(t.api->click_child("PlayerWindow", "PlayerHP", "right"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK(t.host.menus[0].rows[0].text == "Leader");
    CHECK(t.host.menus[0].rows[1].check);
    CHECK_FALSE(t.host.menus[0].rows[2].check);
    CHECK(t.host.menus[0].rows[1].enabled);
    CHECK(t.host.menus[0].rows[2].enabled);
    CHECK(t.host.menus[0].rows[3].enabled);
    CHECK(t.api->child_shown("PlayerWindow", "GroupRoleTank").value_or(false));

    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    REQUIRE(t.host.menus.size() == 1);
    const auto& member_rows = t.host.menus[0].rows;
    REQUIRE(member_rows.size() == 5);
    CHECK(member_rows[0].text == "Member");
    CHECK_FALSE(member_rows[1].check);
    CHECK(member_rows[2].check);
    CHECK(t.api->child_shown("GroupWindow", "GroupRoleAssist1").value_or(false));
    // Heading, the three roles and the zone note: no "Window" row (the gamepad pack has no window menu for it; the
    // modern frame menu is the rest of the frame's right click).
    CHECK(member_rows[4].text == "Assign in the same zone; clear roles from any zone");
    CHECK_FALSE(member_rows[4].enabled);
    for (const auto& row : member_rows) CHECK(row.text != "Window");

    REQUIRE(t.api->click_child("GroupWindow", "Gauge2", "right"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK(t.host.menus[0].rows[0].text == "Mercenary");
    CHECK(t.host.menus[0].rows[1].enabled); // mercenaries may tank, but cannot assist or pull
    CHECK_FALSE(t.host.menus[0].rows[2].enabled);
    CHECK_FALSE(t.host.menus[0].rows[3].enabled);

    // A server refresh changes the checks and the authority, without a local optimistic role assignment.
    group.leader = "Member";
    group.members[1].main_assist = 0;
    group.members[1].puller = 1;
    t.conn.receive_zone_packet_for_test(net::encode(group));
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    CHECK_FALSE(t.host.menus[0].rows[2].check);
    CHECK(t.host.menus[0].rows[3].check);
    CHECK_FALSE(t.host.menus[0].rows[1].enabled);
    CHECK_FALSE(t.host.menus[0].rows[2].enabled);
    CHECK_FALSE(t.host.menus[0].rows[3].enabled);
    CHECK_FALSE(t.api->menu_click(0, 1));

    // A member a box plays, which the display can show now: Attach first, under the heading (Hailstone's own). The
    // menu reads the display's "box_attachable" option (its own in a window, sent to a shown box's windows) and sets
    // it to attach: here the host answers it from a launch as ClientApp::option_choices does.
    ui::BoxLaunchView launch;
    launch.set = "Raid";
    ui::BoxLaunchRow box;
    box.username = "acct1";
    box.character = "member"; // (any case)
    box.state = "inWorld";
    box.running = box.headless = true;
    launch.rows = {ui::BoxLaunchRow{}, box};
    std::optional<std::pair<std::string, int>> set;
    t.host.option_choices = [&](std::string_view o) {
        return o == "box_attachable" ? ui::box_attachable_names(launch) : std::vector<std::string>{};
    };
    t.host.set_option = [&](std::string_view o, int v) { set = {std::string(o), v}; };
    CHECK(ui::box_attachable_names(launch) == std::vector<std::string>{"", "member"}); // (by row)
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    REQUIRE(t.host.menus.size() == 1);
    REQUIRE(t.host.menus[0].rows.size() == 6);
    CHECK(t.host.menus[0].rows[0].text == "Member");
    CHECK(t.host.menus[0].rows[1].text == "Attach to Member");
    CHECK(t.host.menus[0].rows[1].enabled);
    t.host.menus[0].rows[1].act();
    REQUIRE(set);
    CHECK(set->first == "box_attachable");
    CHECK(set->second == 1); // its launch row
    // Not when it cannot be attached to now: shown already, a window rather than a box, out of the world, this
    // window's own row, or the display a normal login.
    const auto attach_offered = [&] {
        REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
        return t.host.menus[0].rows[1].text.starts_with("Attach");
    };
    launch.rows[1].shown = true;
    CHECK_FALSE(attach_offered());
    launch.rows[1].shown = false;
    launch.rows[1].headless = false;
    CHECK_FALSE(attach_offered());
    launch.rows[1].headless = true;
    launch.rows[1].state = "characterSelect";
    CHECK_FALSE(attach_offered());
    launch.rows[1].state = "camping";
    CHECK(attach_offered());
    launch.rows[1].self = true;
    CHECK_FALSE(attach_offered());
    launch.rows[1].self = false;
    launch.can_show = false;
    CHECK_FALSE(attach_offered());
    t.host.option_choices = nullptr; // (no options: no Attach)
    t.host.set_option = nullptr;
    launch.can_show = true;
    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    CHECK(t.host.menus[0].rows.size() == 5);

    t.host.menus.clear();
    t.conn.set_client_option_for_session(game::ClientOption::ContextMenus, 0);
    CHECK_FALSE(t.api->context_menu("GroupWindow", 20, 30));
    CHECK(t.api->click_child("GroupWindow", "Gauge1", "right"));
    CHECK(t.host.menus.empty());
    CHECK(t.api->click_child("PlayerWindow", "PlayerHP", "right"));
    CHECK(t.host.menus.empty());
}

TEST_CASE("Raid member menus: clicked identities, grouped and ungrouped rows, and stale authority") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    {
        test::Rig rig;
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        app::UiHost host;
        host.conn = &conn;
        host.in_game = host.ui_ready = true;
        app::UiApi api(host);
        std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
        luaL_openlibs(lua.get());
        lua_newtable(lua.get());
        api.register_functions(lua.get());
        lua_setglobal(lua.get(), "hs");
        auto run = [&](const std::string& code) {
            INFO(code);
            REQUIRE(luaL_dostring(lua.get(), code.c_str()) == LUA_OK);
            lua_settop(lua.get(), 0);
        };
        auto member = [&](const std::string& name, std::uint32_t group, bool add = true) {
            net::RaidUpdate update;
            update.general.action = add ? net::kRaidAddMember : net::kRaidRemoveMember;
            update.general.player_name = name;
            update.general.parameter = group;
            conn.receive_zone_packet_for_test(net::encode_raid_update(update));
        };
        member("Gennro", 0);
        for (int i = 1; i <= 17; ++i) member("Member" + std::to_string(i), static_cast<std::uint32_t>(i / 6));
        member("Ungrouped", 0xffffffffu);
        auto authority = [&](const std::string& leader, std::uint32_t marker_rank = 1) {
            net::RaidUpdate update;
            update.general.action = net::kRaidSetLeader;
            update.general.leader_name = leader;
            update.leadership[19] = 1;
            update.leadership[20] = marker_rank;
            update.leadership[28] = 1;
            conn.receive_zone_packet_for_test(net::encode_raid_update(update));
        };
        authority("Gennro");
        auto open = [&](const std::string& list, const std::string& name) {
            const auto rows = api.list_rows("RaidWindow", list);
            auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
                return row.size() > 1 && row[1] == name;
            });
            REQUIRE(found != rows.end());
            run("hs.ListClick('RaidWindow', '" + list + "', " + std::to_string(found - rows.begin()) + ", 'right')");
        };
        auto action = [&](const std::string& label) -> app::UiHost::MenuRow {
            REQUIRE(host.menus.size() == 1);
            const auto& rows = host.menus[0].rows;
            auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.text == label; });
            REQUIRE(found != rows.end());
            return *found; // menus may be replaced while the captured callback remains open
        };
        auto delegates = [&] {
            std::vector<net::DelegateAbility> result;
            for (const auto& packet : rig.server.zone_log)
                if (packet.opcode == net::to_wire(net::Op::RaidDelegateAbility))
                    if (auto decoded = net::decode_delegate_ability(packet)) result.push_back(*decoded);
            return result;
        };
        conn.set_raid_target("Member1");
        open("RAID_PlayerList", "Member2");
        REQUIRE(host.menus.size() == 1);
        CHECK(host.menus[0].rows.front().text == "Member2");
        CHECK(host.menus[0].rows[1].text == "Main Assist"); // (no box plays Member2: no Attach)
        {
            // A member a box plays, which the display can show now: Attach first, under the heading.
            ui::BoxLaunchView launch;
            ui::BoxLaunchRow box;
            box.character = "Member2";
            box.state = "inWorld";
            box.running = box.headless = true;
            launch.rows = {box};
            std::optional<int> set;
            host.option_choices = [&](std::string_view o) {
                return o == "box_attachable" ? ui::box_attachable_names(launch) : std::vector<std::string>{};
            };
            host.set_option = [&](std::string_view o, int v) {
                if (o == "box_attachable") set = v;
            };
            open("RAID_PlayerList", "Member2");
            REQUIRE(host.menus.size() == 1);
            CHECK(host.menus[0].rows[0].text == "Member2");
            REQUIRE(host.menus[0].rows[1].text == "Attach to Member2");
            host.menus[0].rows[1].act();
            CHECK(set == 0);
            launch.can_show = false; // a normal login: none
            open("RAID_PlayerList", "Member2");
            CHECK(host.menus[0].rows[1].text == "Main Assist");
            host.option_choices = nullptr;
            host.set_option = nullptr;
            open("RAID_PlayerList", "Member2");
        }
        auto assist = action("Main Assist");
        REQUIRE(assist.enabled);
        CHECK_FALSE(assist.check);
        conn.set_raid_target("Member1");
        assist.act();
        REQUIRE(rig.until([&] { return delegates().size() == 1; }));
        CHECK(delegates()[0].ability == 3);
        CHECK(delegates()[0].name == "Member2");

        open("RAID_NotInGroupPlayerList", "Ungrouped");
        CHECK(host.menus[0].rows.front().text == "Ungrouped");
        auto mark = action("Mark NPC");
        REQUIRE(mark.enabled);
        conn.set_raid_target("Member1");
        mark.act();
        REQUIRE(rig.until([&] { return delegates().size() == 2; }));
        CHECK(delegates()[1].ability == 4);
        CHECK(delegates()[1].name == "Ungrouped");

        // A server update that already achieved a checkbox's captured intent must not toggle it back off.
        open("RAID_PlayerList", "Member2");
        auto pending_assist = action("Main Assist").act;
        conn.receive_zone_packet_for_test(net::encode(net::DelegateAbility{3, 1, 0, 0, "Member2"}, net::Op::RaidDelegateAbility));
        pending_assist();
        open("RAID_PlayerList", "Member2");
        CHECK(action("Main Assist").check);

        auto handoffs = [&] {
            const auto expected = net::encode(net::RaidGeneral{net::kRaidCmdMakeLeader, "Gennro", "Member2"});
            return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), [&](const auto& packet) {
                return packet.opcode == expected.opcode && packet.data == expected.data;
            });
        };
        action("Make Raid Leader").act();
        REQUIRE(host.confirm);
        CHECK(host.confirm->text == "Make Member2 the raid leader?");
        CHECK(handoffs() == 0);
        auto confirm_departed = host.confirm->done;
        member("Member2", 0, false);
        confirm_departed(true);
        member("Member2", 0);
        open("RAID_PlayerList", "Member2");
        action("Make Raid Leader").act();
        REQUIRE(host.confirm);
        auto confirm_selected = host.confirm->done;
        conn.set_raid_target("Member1");
        confirm_selected(true);
        REQUIRE(rig.until([&] { return handoffs() == 1; }));

        // The selected-member control is the keyboard/controller entry to the same captured-name menu.
        conn.set_raid_target("Member2");
        REQUIRE(api.click_child("RaidWindow", "RAID_MemberActionsButton"));
        REQUIRE(host.menus.size() == 1);
        CHECK(host.menus[0].rows.front().text == "Member2");
        auto removed = action("Mark NPC").act;
        member("Member2", 0, false);
        conn.set_raid_target("Member1");
        removed(); // a departed member must never redirect an old action to the current selection
        member("Member2", 0);

        open("RAID_PlayerList", "Member2");
        auto lost_leader = action("Main Assist").act;
        authority("Member1");
        lost_leader();
        open("RAID_PlayerList", "Member2");
        CHECK_FALSE(action("Main Assist").enabled);
        authority("Gennro");

        open("RAID_PlayerList", "Member2");
        auto lost_rank = action("Mark NPC").act;
        authority("Gennro", 0);
        lost_rank();
        open("RAID_PlayerList", "Member2");
        CHECK_FALSE(action("Mark NPC").enabled);
        authority("Gennro");

        // Raid IDs may be zero on both sides of a disband/reform. Old callbacks must still expire.
        conn.receive_zone_packet_for_test(net::encode(net::DelegateAbility{3, 1, 1, 0, "Member2"}, net::Op::RaidDelegateAbility));
        open("RAID_PlayerList", "Member2");
        auto before_reform = action("Main Assist");
        REQUIRE(before_reform.enabled);
        CHECK_FALSE(before_reform.check);
        action("Make Raid Leader").act();
        REQUIRE(host.confirm);
        auto confirm_before_reform = host.confirm->done;
        REQUIRE(conn.raid().id == 0);
        net::RaidUpdate lifecycle;
        lifecycle.general.action = net::kRaidDisband;
        conn.receive_zone_packet_for_test(net::encode_raid_update(lifecycle));
        lifecycle.general.action = net::kRaidCreate;
        lifecycle.general.leader_name = "Gennro";
        conn.receive_zone_packet_for_test(net::encode_raid_update(lifecycle));
        member("Gennro", 0);
        for (int i = 1; i <= 17; ++i) member("Member" + std::to_string(i), static_cast<std::uint32_t>(i / 6));
        member("Ungrouped", 0xffffffffu);
        authority("Gennro");
        REQUIRE(conn.raid().id == 0);
        before_reform.act();
        confirm_before_reform(true);
        rig.run_for(std::chrono::milliseconds(30));
        CHECK(delegates().size() == 2);
        CHECK(handoffs() == 1);
        open("RAID_PlayerList", "Member2");
        action("Main Assist").act();
        REQUIRE(rig.until([&] { return delegates().size() == 3; }));
        CHECK(delegates().back().ability == 3);
        CHECK(delegates().back().name == "Member2");

        open("RAID_PlayerList", "Member2");
        auto context_disabled = action("Mark NPC").act;
        host.menus.clear();
        conn.set_client_option_for_session(game::ClientOption::ContextMenus, 0);
        context_disabled();
        open("RAID_PlayerList", "Member2");
        CHECK(host.menus.empty());
        CHECK_FALSE(api.child_state("RaidWindow", "RAID_MemberActionsButton").value_or(true));
        CHECK_FALSE(api.click_child("RaidWindow", "RAID_MemberActionsButton"));
        CHECK(host.menus.empty());
        conn.set_client_option_for_session(game::ClientOption::ContextMenus, 1);

        open("RAID_PlayerList", "Member2");
        auto locked = action("Mark NPC").act;
        conn.send_command("/safelock test");
        REQUIRE(conn.interface_locked());
        locked();
        rig.run_for(std::chrono::milliseconds(30));
        CHECK(delegates().size() == 3);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Parcel HUD: both packs show the current parcel status and ignore invalid updates") {
    for (const std::string pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("ui_windows_parcel_status");
        GameDir game(scratch.path());
        Harness t(game);
        net::PlayerProfile profile;
        profile.name = "Gennro";
        t.conn.set_profile_for_test(profile);
        t.api->show("PlayerWindow", true);

        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1600, 900);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        ui::lua::LuaUi lua(source, scratch.path() / "pack.txt");
        lua.set_entry_scripts({pack == "modern" ? "player.lua" : "hud.lua"});
        lua.add_ui_api([&](lua_State* state) {
            t.api->register_functions(state);
            lua_pushcfunction(state, [](lua_State* L) { lua_pushboolean(L, true); return 1; });
            lua_setfield(state, -2, "InGame");
            lua_pushcfunction(state, [](lua_State* L) {
                const std::string_view name = luaL_checkstring(L, 1);
                lua_getglobal(L, "parcelWithArt");
                const bool with_art = lua_toboolean(L, -1) != 0;
                lua_pop(L, 1);
                if (!with_art || (name != "A_ParcelsIcon" && name != "A_ParcelsOverLimitIcon")) {
                    lua_pushnil(L);
                    return 1;
                }
                lua_pushvalue(L, 1);
                lua_setglobal(L, "parcelAnimation");
                static int fixture_texture;
                lua_pushlightuserdata(L, &fixture_texture);
                lua_pushvalue(L, -1);
                lua_setglobal(L, "parcelTexture");
                for (int uv : {0, 0, 1, 1}) lua_pushinteger(L, uv);
                lua_pushinteger(L, 25);
                lua_pushinteger(L, 15);
                return 7;
            });
            lua_setfield(state, -2, "UiAnimation");
            hailstone::test::sync_ui_api_aliases(state);
        });
        REQUIRE(lua.run_for_test("", R"lua(
          local draw, image = ui.DrawText, ui.DrawImage
          ui.DrawText = function(x, y, r, g, b, a, value, ...)
            if value == 'Parcels waiting' or value == 'Parcel limit exceeded' then parcelText = value end
            return draw(x, y, r, g, b, a, value, ...)
          end
          ui.DrawImage = function(texture, x0, y0, x1, y1, ...)
            if texture == parcelTexture then
              parcelSprite = parcelAnimation
              parcelAspect = (x1 - x0) / (y1 - y0)
              return
            end
            return image(texture, x0, y0, x1, y1, ...)
          end
          return true
        )lua") == "true");

        const auto show = [&](std::string_view text, bool waiting, bool over_limit, std::string_view sprite = {}) {
            CHECK(t.api->child_shown("PlayerWindow", "PW_ParcelsIcon") == waiting);
            CHECK(t.api->child_shown("PlayerWindow", "PW_ParcelsOverLimitIcon") == over_limit);
            REQUIRE(lua.run_for_test("", "parcelText, parcelSprite, parcelAspect = '', '', 0; return true") == "true");
            io.DeltaTime = 1.0f / 60.0f;
            t.api->begin_frame();
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(lua.run_for_test("", "return parcelText") == text);
            CHECK(lua.run_for_test("", "return parcelSprite") == sprite);
            if (!sprite.empty())
                CHECK(lua.run_for_test("", "return math.abs(parcelAspect - 25/15) < 0.01") == "true");
        };
        const auto wire = net::to_wire(net::Op::ShopParcelIcon);
        const auto update = [&](std::uint32_t status) {
            ByteWriter w;
            w.le(status);
            t.conn.receive_zone_packet_for_test(net::AppPacket(wire, w.take()));
        };
        show("", false, false);
        update(1);
        show("Parcels waiting", true, false);
        t.conn.receive_zone_packet_for_test(net::AppPacket(wire, {std::byte{0}}));
        update(7);
        show("Parcels waiting", true, false);
        REQUIRE(lua.run_for_test("", "parcelWithArt = true; return true") == "true");
        show("", true, false, "A_ParcelsIcon");
        update(2);
        show("", false, true, "A_ParcelsOverLimitIcon");
        REQUIRE(lua.run_for_test("", "parcelWithArt = false; return true") == "true");
        show("Parcel limit exceeded", false, true);
        update(0);
        show("", false, false);
    }
}

TEST_CASE("Group role icons: player and member flags follow confirmed assignments and disband") {
    test::ScratchDir game_scratch("ui_windows_group_role_icons");
    GameDir game(game_scratch.path());
    Harness t(game);
    net::PlayerProfile pp;
    pp.name = "Leader";
    t.conn.set_profile_for_test(pp);
    const std::array<const char*, 3> roles = {"GroupRoleTank", "GroupRoleAssist", "GroupRolePuller"};
    for (const char* role : roles) {
        CHECK_FALSE(t.api->child_shown("PlayerWindow", role).value_or(true));
        CHECK_FALSE(t.api->child_shown("GroupWindow", std::string(role) + "1").value_or(true));
    }

    net::GroupUpdateB group;
    group.leader = "Leader";
    net::GroupUpdateMember self;
    self.name = "Leader";
    self.slot = 0;
    self.main_tank = self.main_assist = self.puller = 1;
    group.members.push_back(self);
    net::GroupUpdateMember member;
    member.name = "Member";
    member.slot = 1;
    group.members.push_back(member);
    t.conn.receive_zone_packet_for_test(net::encode(group));

    for (std::size_t i = 0; i < roles.size(); ++i) {
        CHECK(t.api->child_shown("PlayerWindow", roles[i]).value_or(false));
        CHECK_FALSE(t.api->child_shown("GroupWindow", std::string(roles[i]) + "1").value_or(true));
    }

    // A confirmed reassignment removes the player's icon and adds the member's matching icon.
    for (int role = 1; role <= 3; ++role) {
        net::GroupRole change;
        change.leader = "Leader";
        change.member = "Member";
        change.role = role;
        change.on = 1;
        t.conn.receive_zone_packet_for_test(net::encode_group_role(change));
        const auto index = static_cast<std::size_t>(role - 1);
        CHECK_FALSE(t.api->child_shown("PlayerWindow", roles[index]).value_or(true));
        CHECK(t.api->child_shown("GroupWindow", std::string(roles[index]) + "1").value_or(false));
    }

    t.conn.receive_zone_packet_for_test(net::encode_group_generic(net::Op::GroupDisbandYou, {"Leader", "Member"}));
    for (const char* role : roles) {
        CHECK_FALSE(t.api->child_shown("PlayerWindow", role).value_or(true));
        CHECK_FALSE(t.api->child_shown("GroupWindow", std::string(role) + "1").value_or(true));
    }
    t.host.menus.clear();
    CHECK_FALSE(t.api->click_child("PlayerWindow", "PlayerHP", "right"));
    CHECK(t.host.menus.empty());
}

TEST_CASE("Group role UI packs: icons beside fitted names and name right clicks in player and group windows") {
    for (const std::string pack : {"modern", "gamepad"}) {
        INFO(pack);
        test::ScratchDir scratch("ui_windows_group_role_pack");
        GameDir game(scratch.path());
        Harness t(game);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1600, 900);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        ui::lua::LuaUi lua(source, scratch.path() / "pack.txt");
        lua.set_entry_scripts(pack == "modern" ? std::vector<std::string>{"player.lua", "group.lua"}
                                                : std::vector<std::string>{"hud.lua", "group.lua"});
        lua.add_ui_api([&](lua_State* state) {
            t.api->register_functions(state);
            lua_pushcfunction(state, [](lua_State* L) { lua_pushboolean(L, true); return 1; });
            lua_setfield(state, -2, "InGame");
            hailstone::test::sync_ui_api_aliases(state);
        });
        // Observe the real shipped helper and text drawing without substituting either renderer.
        REQUIRE(lua.run_for_test("", R"lua(
          partyRoleDraws, partyNameRects, partyRoleTips = {}, {}, {}
          local register, load, text, tooltip = ui.window, dofile, ui.DrawText, ui.SetTooltip
          ui.window = function(name, fn)
            return register(name, function(...)
              partyRoleWindow = name
              fn(...)
              partyRoleWindow = nil
            end)
          end
          dofile = function(path)
            local module = load(path)
            if path == 'lib/role_icons.lua' then
              local draw = module.Draw
              module.Draw = function(mask, x, y, size, gap, colors)
                if mask > 0 then partyRoleDraws[partyRoleWindow] = {mask, x, y, size, module.Width(mask, size, gap)} end
                return draw(mask, x, y, size, gap, colors)
              end
            end
            return module
          end
          ui.DrawText = function(x, y, r, g, b, a, value, ...)
            if value:match('^Leader') or value:match('^Member') then
              local w, h = ui.CalcTextSize(value)
              partyNameRects[partyRoleWindow] = {x, y, w, h}
            end
            return text(x, y, r, g, b, a, value, ...)
          end
          ui.SetTooltip = function(value)
            partyRoleTips[value] = true
            return tooltip(value)
          end
          return true
        )lua") == "true");

        net::PlayerProfile pp;
        pp.name = "LeaderWithAnExtremelyLongNameForRoleLayout";
        t.conn.set_profile_for_test(pp);
        net::GroupUpdateB group;
        group.leader = pp.name;
        net::GroupUpdateMember self;
        self.name = pp.name;
        self.main_tank = self.main_assist = self.puller = 1;
        group.members.push_back(self);
        net::GroupUpdateMember member;
        member.name = "MemberWithAnExtremelyLongNameForRoleLayout";
        member.slot = 1;
        group.members.push_back(member);
        t.conn.receive_zone_packet_for_test(net::encode(group));
        t.api->show("PlayerWindow", true);
        t.api->show("GroupWindow", true);
        const auto frames = [&](int count) {
            for (int i = 0; i < count; ++i) {
                REQUIRE(lua.run_for_test("", "partyRoleDraws,partyNameRects,partyRoleTips={}, {}, {};return true") == "true");
                io.DeltaTime = 1.0f / 60.0f;
                t.api->begin_frame();
                ImGui::NewFrame();
                lua.frame();
                ImGui::Render();
                CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            }
        };
        const auto record = [&](const char* table, const std::string& window, int fields) {
            std::vector<float> values;
            lua_State* state = lua.state();
            lua_getglobal(state, table);
            lua_getfield(state, -1, window.c_str());
            if (lua_istable(state, -1)) {
                for (int i = 1; i <= fields; ++i) {
                    lua_rawgeti(state, -1, i);
                    values.push_back(static_cast<float>(lua_tonumber(state, -1)));
                    lua_pop(state, 1);
                }
            }
            lua_pop(state, 2);
            return values;
        };
        const auto check_icons = [&](const std::string& window) {
            INFO(window);
            const auto icons = record("partyRoleDraws", window, 5);
            const auto name = record("partyNameRects", window, 4);
            REQUIRE(icons.size() == 5);
            REQUIRE(name.size() == 4);
            CHECK(icons[0] == 7); // all three confirmed roles draw on the same name row
            CHECK(icons[4] > icons[3] * 3);
            CHECK(icons[1] >= name[0] + name[2]);
            CHECK(std::abs((icons[2] + icons[3] / 2) - (name[1] + name[3] / 2)) < 2);
            const std::string imgui_name = pack == "modern" ? "###modern." + window + "Window" : window;
            const auto* drawn = ImGui::FindWindowByName(imgui_name.c_str());
            REQUIRE(drawn);
            CHECK(icons[1] >= drawn->Pos.x);
            CHECK(icons[1] + icons[4] <= drawn->Pos.x + drawn->Size.x);
            const float gap = (icons[4] - 3 * icons[3]) / 2;
            const std::array<const char*, 3> labels = {"Main Tank", "Main Assist", "Puller"};
            for (std::size_t role = 0; role < labels.size(); ++role) {
                io.AddMousePosEvent(icons[1] + static_cast<float>(role) * (icons[3] + gap) + icons[3] / 2,
                                   icons[2] + icons[3] / 2);
                frames(2);
                CHECK(lua.run_for_test("", "return partyRoleTips['" + std::string(labels[role]) + "']") == "true");
            }
            return ImVec2(icons[1] + icons[3] / 2, icons[2] + icons[3] / 2);
        };
        const auto right_click = [&](ImVec2 at, const std::string& expected_name) {
            t.host.menus.clear();
            io.AddMousePosEvent(at.x, at.y);
            frames(2);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            frames(1);
            REQUIRE(t.host.menus.size() == 1);
            REQUIRE(t.host.menus[0].rows.size() == 5);
            CHECK(t.host.menus[0].x == doctest::Approx(std::floor(at.x)));
            CHECK(t.host.menus[0].y == doctest::Approx(std::floor(at.y)));
            CHECK(t.host.menus[0].rows[0].text == expected_name);
        };
        frames(3);
        const auto player = check_icons(pack == "modern" ? "Player" : "HUD Player");
        right_click(player, pp.name);

        group.members[0].main_tank = group.members[0].main_assist = group.members[0].puller = 0;
        group.members[1].main_tank = group.members[1].main_assist = group.members[1].puller = 1;
        t.conn.receive_zone_packet_for_test(net::encode(group));
        frames(2);
        const auto group_name = check_icons(pack == "modern" ? "Group" : "HUD Group");
        right_click(group_name, member.name);
        if (pack == "gamepad") {
            REQUIRE(lua.run_for_test("", "GPSTATE.groupOpen=true;return true") == "true");
            frames(3);
            const auto dialog_name = check_icons("Group");
            right_click(dialog_name, member.name);
        }
    }
}

namespace {

// A UI pack's scripts over a Harness, for the group role tests below: frames run as the client runs them.
struct RolePackRig {
    test::ScratchDir scratch;
    GameDir game;
    Harness t;
    std::unique_ptr<ui::lua::LuaUi> lua;
    RolePackRig(const std::string& pack, std::vector<std::string> scripts)
        : scratch("ui_windows_group_role_rig"), game(scratch.path()), t(game) {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1600, 900);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        const auto source = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack;
        lua = std::make_unique<ui::lua::LuaUi>(source, scratch.path() / "pack.txt");
        lua->set_entry_scripts(std::move(scripts));
        lua->add_ui_api([this](lua_State* state) {
            t.api->register_functions(state);
            lua_pushcfunction(state, [](lua_State* L) { lua_pushboolean(L, true); return 1; });
            lua_setfield(state, -2, "InGame");
            hailstone::test::sync_ui_api_aliases(state);
        });
    }
    ~RolePackRig() { lua.reset(); }
    // The player handles input after ImGui's NewFrame and before the UI host and scripts.
    void frames(int count, const std::function<void()>& before = {}) {
        for (int i = 0; i < count; ++i) {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            // This fixture intentionally replaces legacy bindings after registration (including the whole pad table).
            hailstone::test::sync_ui_api_aliases(lua->state());
            ImGui::NewFrame();
            if (before) before();
            t.api->begin_frame();
            lua->frame();
            ImGui::Render();
            const bool errors_visible = ImGui::FindWindowByName("UI errors") != nullptr;
            std::string errors;
            if (errors_visible) {
                for (const auto& error : lua->load_status().errors) {
                    if (!errors.empty()) errors += "\n";
                    errors += error;
                }
            }
            CHECK_MESSAGE(!errors_visible, errors);
        }
    }
    std::string run(const std::string& code) { return lua->run_for_test("", code); }
    void group(const std::string& self) {
        net::PlayerProfile pp;
        pp.name = self;
        t.conn.set_profile_for_test(pp);
        net::GroupUpdateB g;
        g.leader = self;
        net::GroupUpdateMember me;
        me.name = self;
        g.members.push_back(me);
        net::GroupUpdateMember member;
        member.name = "Member";
        member.slot = 1;
        g.members.push_back(member);
        t.conn.receive_zone_packet_for_test(net::encode(g));
    }
};

void seed_pet_window(RolePackRig& r) {
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    conn.world_for_test().player_id = 10;
    net::Spawn pet;
    pet.spawn_id = 21;
    pet.name = "Fixture Pet";
    pet.race = 1;
    pet.class_ = 13;
    pet.npc = 1;
    pet.is_pet = true;
    pet.pet_owner_id = conn.world().player_id;
    pet.hp_percent = 80;
    pet.targetable = pet.targetable_with_hotkey = true;
    conn.receive_zone_packet_for_test(net::encode(pet));
    net::Spawn other = pet;
    other.spawn_id = 22;
    other.name = "Other Pet";
    other.hp_percent = 55;
    conn.receive_zone_packet_for_test(net::encode(other));
    conn.set_pet_list({{pet.spawn_id, 13}, {other.spawn_id, 13}});
    conn.set_window_pet(pet.spawn_id);

    net::Spawn target = pet;
    target.spawn_id = 23;
    target.name = "Fixture Target";
    target.is_pet = false;
    target.pet_owner_id = 0;
    target.hp_percent = 36;
    conn.receive_zone_packet_for_test(net::encode(target));
    ByteWriter target_id;
    target_id.le(static_cast<std::uint32_t>(target.spawn_id));
    conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::PetHoTT), target_id.take()));

    auto spells = std::make_shared<game::SpellTable>();
    REQUIRE(spells->parse(mq_test::spell_line({{0, "11"}, {1, "Fixture Ward"}, {83, "1"}})) == 1);
    conn.set_spell_table_for_test(spells);
    net::BuffIcons buffs;
    buffs.entity_id = pet.spawn_id;
    buffs.all_buffs = 1;
    buffs.entries = {{7, 11, 10, 0, "Caster"}};
    auto packet = net::encode(buffs, false);
    packet.opcode = net::to_wire(net::Op::PetBuffWindow);
    conn.receive_zone_packet_for_test(packet);
    REQUIRE(conn.pets().focused == pet.spawn_id);
    REQUIRE(conn.pet_buffs().size() == 1);
    r.t.api->show("PetInfoWindow", true);
}

// The screen rectangle the script hook below saved for the drawn text starting with `prefix` (empty when none).
std::vector<float> drawn_text_rect(RolePackRig& r) {
    std::vector<float> v;
    lua_State* L = r.lua->state();
    lua_getglobal(L, "roleTextRect");
    if (lua_istable(L, -1))
        for (int i = 1; i <= 4; ++i) {
            lua_rawgeti(L, -1, i);
            v.push_back(static_cast<float>(lua_tonumber(L, -1)));
            lua_pop(L, 1);
        }
    lua_pop(L, 1);
    return v;
}

constexpr const char* kTextRectHook = R"lua(
  roleTextPrefix, roleTextRect, rolePopups = nil, nil, {}
  local text, popup = ui.DrawText, ui.OpenPopup
  ui.DrawText = function(x, y, r, g, b, a, value, ...)
    if roleTextPrefix and type(value) == 'string' and value:sub(1, #roleTextPrefix) == roleTextPrefix then
      local w, h = ui.CalcTextSize(value)
      roleTextRect = {x, y, w, h}
    end
    return text(x, y, r, g, b, a, value, ...)
  end
  ui.OpenPopup = function(id, ...)
    rolePopups[id] = true
    return popup(id, ...)
  end
  return true
)lua";

} // namespace

TEST_CASE("Minimap: idle fading follows movement, zone and map choices, ignoring heading and game time") {
    RolePackRig r("modern", {"minimap.lua"});
    auto& host = r.t.host;
    host.zone_long_name = "Fixture";
    host.feet_valid = true;
    host.game_hour = 5.0f;
    REQUIRE(r.lua->set_setting("hud.idleFade.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDelay", "100"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDuration", "0"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeOpacity", "25"));
    REQUIRE(r.run(R"lua(
        local draw = hs.DrawMinimap
        hs.DrawMinimap = function(...)
            minimapAlpha = ui.GetStyleAlpha()
            return draw(...)
        end
        return true
    )lua") == "true");
    const auto check = [&](int frames, const char* expected) {
        REQUIRE(r.run("minimapAlpha = nil; return true") == "true");
        r.frames(frames);
        CHECK(r.run(expected) == "true");
    };
    constexpr auto visible = "return minimapAlpha == 1";
    constexpr auto idle = "return minimapAlpha == 0.25";
    check(2, visible);
    check(10, idle);
    host.heading += 64.0f;
    host.game_hour += 0.5f;
    check(2, idle);
    for (int axis : {0, 1}) { // Each step restarts the countdown, which runs once the player stops.
        for (int step = 0; step < 10; ++step) {
            host.feet[axis] += 1.0f;
            check(2, visible);
        }
        check(10, idle);
    }
    ++host.zone_entry; // Re-entering even the same zone is a new view.
    check(2, visible);
    check(10, idle);
    REQUIRE(r.lua->set_setting("minimap.range", "150"));
    check(2, visible);
    check(10, idle);
    REQUIRE(r.lua->set_setting("minimap.rotate", "1"));
    check(2, visible);
    check(10, idle);
    REQUIRE(r.lua->set_setting("hud.idleFade.Minimap", "Custom"));
    REQUIRE(r.lua->set_setting("hud.fadeOpacity.Minimap", "50"));
    REQUIRE(r.lua->set_setting("hud.fadeDuration.Minimap", "0"));
    REQUIRE(r.lua->set_setting("hud.fadeDelay.Minimap", "0"));
    REQUIRE(r.lua->set_setting("hud.fadeChange.Minimap", "0"));
    ++host.zone_entry;
    host.feet[0] += 10.0f;
    check(2, "return minimapAlpha == 0.5");
    REQUIRE(r.lua->set_setting("hud.idleFade.Minimap", "Off"));
    check(2, visible);
    REQUIRE(r.lua->set_setting("hud.minimap", "0"));
    check(2, "return minimapAlpha == nil");
}

TEST_CASE("Click casting: both packs edit bindings and protect reserved shortcuts") {
    constexpr auto window = "ClickCastingWindow";
    for (const std::string pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        const bool modern = pack == "modern";
        RolePackRig r(pack, {"click_casting.lua"});
        Config config;
        app::ActionsUi actions(config, r.scratch.path() / "hailstone.ini");
        r.t.host.actions = &actions;
        auto& model = actions.click_casting;
        auto& conn = r.t.conn;
        net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
        auto table = std::make_shared<game::SpellTable>();
        REQUIRE(table->parse(mq_test::spell_line({{0, "6101"}, {1, "Fixture Ward"}, {83, "1"}, {98, "5"}})) == 1);
        conn.set_spell_table_for_test(table);
        net::GameConnectionTestAccess::spells(conn).gems[1].spell = 6101;
        r.frames(2);
        REQUIRE(r.t.api->replaces(window)); // Required for the EQ menu even when the editor is closed.
        CHECK_FALSE(r.t.api->shown(window));
        r.t.api->show(window, true);
        r.frames(3);
        REQUIRE(r.t.api->shown(window));

        // Observe widget bounds, then send real mouse events through ImGui and the pack's editor.
        REQUIRE(r.run(R"lua(
          for _, field in ipairs({"Button", "InvisibleButton", "Checkbox"}) do
            local original = ui[field]
            ui[field] = function(id, ...)
              local value, changed = original(id, ...)
              if id == wanted then roleTextRect = {ui.GetItemRect()} end
              return value, changed
            end
          end
          return true
        )lua") == "true");
        const auto click = [&](const char* id, int button = ImGuiMouseButton_Left) {
            CAPTURE(std::string(id));
            REQUIRE(r.run(std::format("wanted = '{}'; roleTextRect = nil; return true", id)) == "true");
            r.frames(2);
            const auto rect = drawn_text_rect(r);
            REQUIRE(rect.size() == 4);
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent((rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2);
            r.frames(2);
            io.AddMouseButtonEvent(button, true);
            r.frames(1);
            io.AddMouseButtonEvent(button, false);
            r.frames(2);
        };
        CHECK_FALSE(model.enabled);
        // Closing from outside the editor (for example /clickcast) discards only the unsaved draft.
        click(modern ? "+ Add binding" : "##add");
        // The first frame over the field can already contain Mouse 4. Deliver the key
        // before the pack draws, just as the player update does on a fresh HUD frame.
        constexpr int hot = static_cast<int>(game::KeyCommand::HOT1_1);
        REQUIRE(r.run(std::format("wanted = '{}'; roleTextRect = nil; return true",
                                  modern ? "Shift + Left" : "##capture")) == "true");
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(1, 1);
        r.frames(2);
        const auto field = drawn_text_rect(r);
        REQUIRE(field.size() == 4);
        platform::InputState input;
        input.focused = true;
        const auto keys = [&] {
            CHECK(actions.process_keys(input, true, io.WantCaptureMouse).empty());
            input.key_events.clear();
        };
        for (const bool shift : {false, true}) {
            CAPTURE(shift);
            REQUIRE(actions.keymap().bind(hot, 1, game::KeyCombo{0xf1, shift}));
            io.AddMousePosEvent(1, 1);
            r.frames(2);
            r.t.api->begin_frame(false); // an idle update reusing the last paint
            CHECK(actions.process_keys(input, true).empty());
            if (shift) {
                // ImGui splits this modifier and the following pointer move over two paints.
                io.AddKeyEvent(ImGuiMod_Shift, true);
                input.key_down[0x2a] = true;
                input.key_events.push_back({0x2a, true, false});
            }
            io.AddMousePosEvent((field[0] + field[2]) / 2, (field[1] + field[3]) / 2);
            io.AddMouseButtonEvent(3, true);
            input.key_events.push_back({0xf1, true, false});
            r.frames(2, keys);
            CHECK(r.run(std::format("local d = {}_click_casting.draft; return d.button == 3 and d.mods == {} "
                                    "and d.conflict ~= nil", pack, shift ? 1 : 0)) == "true");
            io.AddMouseButtonEvent(3, false);
            input.key_events.push_back({0xf1, false, false});
            if (shift) {
                io.AddKeyEvent(ImGuiMod_Shift, false);
                input.key_down[0x2a] = false;
                input.key_events.push_back({0x2a, false, false});
            }
            r.frames(2, keys);
            CHECK_FALSE(actions.keymap().held(hot));
        }
        r.t.api->show(window, false);
        CHECK_FALSE(model.recording);
        REQUIRE(actions.keymap().bind(hot, 1, game::KeyCombo{0xf1}));
        input.key_events = {{0xf1, true, false}, {0xf1, false, false}};
        CHECK(actions.process_keys(input, true, true).size() == 2);
        REQUIRE(actions.keymap().bind(hot, 1, {}));
        r.frames(2);
        CHECK_FALSE(r.t.api->shown(window));
        r.t.api->show(window, true);
        r.frames(2);
        click(modern ? "Enable click casting" : "##enabled");
        click(modern ? "Raid frames" : "##raid");
        CHECK(model.enabled);
        CHECK(model.group);
        CHECK_FALSE(model.raid);
        click(modern ? "+ Add binding" : "##add");
        click("Shift"); // The suggested Shift + Left becomes the reserved plain left click.
        click(modern ? "Save" : "##save");
        CHECK(model.bindings.empty());
        click("Ctrl");
        click(modern ? "Save" : "##save");
        REQUIRE(model.bindings.size() == 1);
        REQUIRE(model.find(ImGuiMouseButton_Left, 2));
        CHECK(model.find(ImGuiMouseButton_Left, 2)->spell == 6101);

        // Warm the populated list, without the probe allocating a rectangle on each draw.
        REQUIRE(r.run("wanted = nil; return true") == "true");
        r.frames(30);
        auto& bytes = core::frame_sections::current_bytes();
        auto& times = core::frame_sections::current();
        bytes.clear();
        times.clear();
        constexpr int frames = 120;
        r.frames(frames);
        const auto editor = [](const auto& row) { return row.first == std::string_view("Lua window Click Casting"); };
        const auto allocation = std::find_if(bytes.begin(), bytes.end(), editor);
        const auto time = std::find_if(times.begin(), times.end(), editor);
        REQUIRE(allocation != bytes.end());
        REQUIRE(time != times.end());
        MESSAGE(pack, " Click Casting - ", static_cast<double>(allocation->second) / frames, " B/frame, ",
                time->second / frames, " ms/frame");
        CHECK(allocation->second < 512 * frames);
        bytes.clear();
        times.clear();

        click(modern ? "+ Add binding" : "##add");
        click("Shift");
        click("Ctrl"); // Already assigned. Leave the saved shortcut and this draft intact.
        click(modern ? "Save" : "##save");
        CHECK(model.bindings.size() == 1);
        click(modern ? "Cancel" : "##cancel");
        click(modern ? "##edit" : "##row");
        click(modern ? "Ctrl + Left" : "##capture", ImGuiMouseButton_Middle);
        click(modern ? "Save" : "##save");
        REQUIRE(model.bindings.size() == 1);
        REQUIRE(model.find(ImGuiMouseButton_Middle, 0));
        CHECK(model.find(ImGuiMouseButton_Middle, 0)->spell == 6101);
        click(modern ? "##edit" : "##row");
        click(modern ? "Remove" : "##remove");
        CHECK(model.bindings.empty());
        if (modern) {
            r.t.host.close_top_window = true;
            r.frames(2);
            CHECK_FALSE(r.t.host.close_top_window);
        } else {
            click("##close");
        }
        r.frames(3);
        CHECK_FALSE(r.t.api->shown(window));
        CHECK(r.t.api->replaces(window));
    }
}

TEST_CASE("Click casting: group and raid rows own a bound press through cancellation in both packs") {
    using Access = net::GameConnectionTestAccess;
    for (const std::string pack : {"modern", "gamepad"}) {
        for (const std::string script : {"group.lua", "raid.lua", "hud.lua"}) {
            const bool modern = pack == "modern";
            if (modern && script == "hud.lua") continue;
            CAPTURE(pack);
            CAPTURE(script);
            const bool raid = script == "raid.lua";
            RolePackRig r(pack, {script});
            Config config;
            app::ActionsUi actions(config, r.scratch.path() / "hailstone.ini");
            r.t.host.actions = &actions;
            auto& model = actions.click_casting;
            model.enabled = true;
            model.bindings = {{ImGuiMouseButton_Left, 1, 6101}, {ImGuiMouseButton_Right, 1, 6101},
                              {ImGuiMouseButton_Middle, 4, 6101}};
            auto& conn = r.t.conn;
            Access::state(conn) = net::ConnectionState::InZone;
            r.group("Leader");
            if (raid) {
                game::RaidMember row;
                row.name = "Willow";
                row.group = 0;
                REQUIRE(Access::raid(conn).add(row));
                Access::raid(conn).active = true;
            } else {
                REQUIRE(Access::group(conn).add("Willow", 50, false, ""));
            }
            r.t.api->show(raid ? "RaidWindow" : "GroupWindow", true);
            net::Spawn member;
            member.name = "Willow";
            member.spawn_id = 20;
            member.race = 1;
            member.hp_percent = 100;
            member.targetable = member.targetable_with_hotkey = true;
            conn.receive_zone_packet_for_test(net::encode(member));
            auto table = std::make_shared<game::SpellTable>();
            REQUIRE(table->parse(mq_test::spell_line({{0, "6101"}, {1, "Fixture Ward"}, {9, "100"},
                                                      {83, "1"}, {98, "5"}})) == 1);
            conn.set_spell_table_for_test(table);
            auto& gem = Access::spells(conn).gems[0];
            gem.spell = 6101;
            REQUIRE(r.run(kTextRectHook) == "true");
            r.frames(1);
            if (!modern && script == "group.lua") REQUIRE(r.run("GPSTATE.groupOpen = true; return true") == "true");
            REQUIRE(r.run("roleTextPrefix = 'Willow'; return true") == "true");
            r.frames(3);
            const auto rect = drawn_text_rect(r);
            REQUIRE(rect.size() == 4);
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2);
            io.AddKeyEvent(ImGuiMod_Shift, true);
            r.frames(2);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            r.frames(1);
            REQUIRE(model.press);
            CHECK(model.press->raid == raid);
            CHECK(model.press->name == member.name);
            CHECK(model.press->spawn == member.spawn_id);
            if (!modern) {
                // Leave the row without crossing the drag threshold. No row gets
                // a chance to see Shift go up and back down during this excursion.
                const auto threshold = io.MouseDragThreshold;
                io.MouseDragThreshold = io.DisplaySize.x + io.DisplaySize.y;
                io.AddMousePosEvent(1, 1);
                r.frames(1);
                io.AddKeyEvent(ImGuiMod_Shift, false);
                r.frames(1);
                io.AddKeyEvent(ImGuiMod_Shift, true);
                io.AddMousePosEvent(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2);
                r.frames(2);
                REQUIRE(model.press);
                CHECK(model.press->spawn == 0);
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                r.frames(2);
                CHECK_FALSE(model.press);
                CHECK(conn.world().target_id == 0);
                io.MouseDragThreshold = threshold;
                io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                r.frames(1);
                REQUIRE(model.press);
                CHECK(model.press->spawn == member.spawn_id);
            }
            io.AddKeyEvent(ImGuiMod_Shift, false); // cancel before release, don't fall back to targeting
            r.frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            r.frames(2);
            CHECK_FALSE(model.press);
            CHECK(conn.world().target_id == 0);

            // Let the modern HUD's Alt-drag handle settle over the row before pressing Middle.
            io.AddKeyEvent(ImGuiMod_Alt, true);
            r.frames(3);
            // A later assignment in the alternate hotbar bank suspends the saved shortcut.
            constexpr int hot = static_cast<int>(game::KeyCommand::HOT1_1);
            constexpr game::KeyCombo alt_middle{0xf0, false, false, true};
            REQUIRE(actions.keymap().bind(hot, 1, alt_middle));
            io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true);
            r.frames(1);
            CHECK_FALSE(model.press);
            io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false);
            r.frames(2);
            CHECK(conn.world().target_id == 0);

            REQUIRE(actions.keymap().bind(hot, 1, {}));
            io.AddMouseButtonEvent(ImGuiMouseButton_Middle, true);
            r.frames(1);
            REQUIRE(model.press);
            CHECK(model.press->binding.button == ImGuiMouseButton_Middle);
            CHECK(model.press->binding.mods == 4);
            CHECK(model.press->spawn == member.spawn_id);
            io.AddKeyEvent(ImGuiMod_Alt, false);
            r.frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Middle, false);
            r.frames(2);
            CHECK_FALSE(model.press);
            CHECK(conn.world().target_id == 0);

            gem.spell = game::kNoSpell; // a failed bound right click still owns the menu gesture
            io.AddKeyEvent(ImGuiMod_Shift, true);
            r.frames(1);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
            r.frames(1);
            REQUIRE(model.press);
            CHECK(model.press->spawn == 0);
            io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
            r.frames(2);
            CHECK_FALSE(model.press);
            CHECK(r.t.host.menus.empty());
            CHECK(conn.world().target_id == 0);
        }
    }
}

TEST_CASE("Group indicator pins: Modern stock and custom card pin clicks do not target the member") {
    RolePackRig r("modern", {"group.lua"});
    r.group("Leader");
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    r.t.api->show("GroupWindow", true);
    net::Spawn member;
    member.spawn_id = 20;
    member.name = "Member";
    member.race = 1;
    member.hp_percent = 95;
    member.targetable = member.targetable_with_hotkey = true;
    conn.receive_zone_packet_for_test(net::encode(member));
    bool enabled = false;
    r.t.host.get_option = [&](std::string_view key) { return key == "group_indicators" && enabled ? 1 : 0; };
    // Record the real pin's centre, leaving hit testing, dragging and drawing in the pack.
    REQUIRE(r.run(R"lua(
      local load = dofile
      dofile = function(path)
        local module = load(path)
        if path == "lib/role_icons.lua" then
          local draw = module.Pin
          module.Pin = function(x, y, size, on, ...)
            roleTextRect = {x, y, size, size}
            pinChecked = on
            return draw(x, y, size, on, ...)
          end
        end
        return module
      end
      return true
    )lua") == "true");
    r.frames(3);
    CHECK(drawn_text_rect(r).empty());
    enabled = true;
    const auto click_pin = [&] {
        REQUIRE(r.run("roleTextRect = nil; return true") == "true");
        r.frames(3);
        const auto rect = drawn_text_rect(r);
        REQUIRE(rect.size() == 4);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(2);
        CHECK(conn.world().target_id == 0);
    };
    click_pin();
    CHECK(r.t.host.group_indicator_pins.pinned("Member"));
    CHECK(r.run("return pinChecked") == "true");
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Apply('Party', 'Class Blocks', false)") == "true");
    click_pin();
    CHECK(r.t.host.group_indicator_pins.empty());
    CHECK(r.run("return pinChecked") == "false");
}

TEST_CASE("Group indicator pins: showing everyone hides pin controls and preserves selections in both packs") {
    for (const bool pad : {false, true}) {
        RolePackRig r(pad ? "gamepad" : "modern", {pad ? "hud.lua" : "group.lua"});
        r.group("Leader");
        r.t.api->show("GroupWindow", true);
        bool all = false;
        r.t.host.get_option = [&](std::string_view key) {
            return key == "group_indicators" || (key == "group_indicator_all" && all) ? 1 : 0;
        };
        REQUIRE(r.t.api->click_child("GroupWindow", "Hailstone_GroupPin1"));
        r.frames(3);
        const auto check = [&] {
            return r.run("local _, pin = hs.UI.windows.ChildState('GroupWindow', 'Hailstone_GroupPin1'); "
                         "return tostring(pin)");
        };
        REQUIRE(check() == "true");
        REQUIRE(r.t.api->click_child("GroupWindow", "Gauge1", "right"));
        REQUIRE(r.t.host.menus.size() == 1);
        REQUIRE(r.t.host.menus[0].rows.size() == 6);
        REQUIRE(r.t.host.menus[0].rows[1].check);

        all = true;
        REQUIRE(r.t.api->menu_click(0, 1)); // an old menu must not clear the saved selection
        CHECK_FALSE(r.t.api->click_child("GroupWindow", "Hailstone_GroupPin1"));
        CHECK_FALSE(r.t.api->child_shown("GroupWindow", "Hailstone_GroupPin1").value_or(true));
        r.frames(2);
        CHECK(check() == "nil"); // false would draw an unselected pin
        REQUIRE(r.t.api->click_child("GroupWindow", "Gauge1", "right"));
        REQUIRE(r.t.host.menus.size() == 1);
        REQUIRE(r.t.host.menus[0].rows.size() == 5);
        CHECK(r.t.host.menus[0].rows[1].text == "Main Tank");
        all = false;
        r.frames(2);
        CHECK(check() == "true");
    }
}

TEST_CASE("Group indicator pins: warmed group HUDs reuse their Lua storage in both packs") {
    for (const bool pad : {false, true}) {
        const auto* pack = pad ? "gamepad" : "modern";
        RolePackRig r(pack, {pad ? "hud.lua" : "group.lua"});
        r.group("Leader");
        auto& conn = r.t.conn;
        net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
        r.t.api->show("GroupWindow", true);
        net::Spawn member;
        member.spawn_id = 20;
        member.name = "Member";
        member.race = 1;
        member.hp_percent = 95;
        conn.receive_zone_packet_for_test(net::encode(member));
        bool enabled = false;
        r.t.host.get_option = [&](std::string_view key) { return key == "group_indicators" && enabled ? 1 : 0; };
        constexpr int frames = 120;
        const std::string_view section = pad ? "Lua window HUD Group" : "Lua window Group";
        auto& bytes = core::frame_sections::current_bytes();
        auto& times = core::frame_sections::current();
        const auto sample = [&](bool changing) {
            auto& actor = conn.world_for_test().spawns.at(20);
            int step = 0;
            const auto update = [&] {
                actor.hp_percent = static_cast<std::uint8_t>(changing ? 90 + (step++ % 10) : 95);
            };
            r.frames(30, update);
            bytes.clear();
            times.clear();
            r.frames(frames, update);
            const auto by_name = [&](const auto& entry) { return entry.first == section; };
            const auto alloc = std::find_if(bytes.begin(), bytes.end(), by_name);
            const auto time = std::find_if(times.begin(), times.end(), by_name);
            REQUIRE(alloc != bytes.end());
            REQUIRE(time != times.end());
            MESSAGE(std::format("{} {} {} {} B/frame, {} ms/frame", pack, enabled ? "pinned" : "off",
                                changing ? "HP changing" : "steady",
                                static_cast<double>(alloc->second) / frames, time->second / frames));
            return alloc->second;
        };
        const auto off = sample(false);
        const auto off_changing = sample(true);
        enabled = true;
        REQUIRE(r.t.api->click_child("GroupWindow", "Hailstone_GroupPin1"));
        const auto on = sample(false);
        const auto on_changing = sample(true);
        CHECK(on <= off + 32 * frames);
        CHECK(on_changing <= off_changing + 32 * frames);
        bytes.clear();
        times.clear();
    }
}

TEST_CASE("Modern Group: clicking the pet bar targets the pet and clicking the owner bar targets the member") {
    RolePackRig r("modern", {"group.lua"});
    r.group("Leader");
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    r.t.api->show("GroupWindow", true);

    net::Spawn member;
    member.name = "Member";
    member.spawn_id = 20;
    member.race = 1;
    member.hp_percent = 100;
    member.targetable = member.targetable_with_hotkey = true;
    conn.receive_zone_packet_for_test(net::encode(member));

    net::Spawn pet = member;
    pet.name = "FixturePet";
    pet.spawn_id = 21;
    pet.npc = 1;
    pet.is_pet = true;
    pet.pet_owner_id = member.spawn_id;
    pet.hp_percent = 50;
    conn.receive_zone_packet_for_test(net::encode(pet));

    // Read the screen positions from the real bars without replacing their rendering or input.
    REQUIRE(r.run(R"lua(
      groupBarCenters = {}
      local load = dofile
      dofile = function(path)
        local module = load(path)
        if path == 'lib/hud.lua' then
          local draw = module.T.Bar
          module.T.Bar = function(id, x0, y0, x1, y1, ...)
            groupBarCenters[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
            return draw(id, x0, y0, x1, y1, ...)
          end
        end
        return module
      end
      return true
    )lua") == "true");
    r.frames(3);

    const auto click_bar = [&](const char* id) {
        lua_State* state = r.lua->state();
        lua_getglobal(state, "groupBarCenters");
        lua_getfield(state, -1, id);
        REQUIRE(lua_istable(state, -1));
        lua_rawgeti(state, -1, 1);
        const auto x = static_cast<float>(lua_tonumber(state, -1));
        lua_pop(state, 1);
        lua_rawgeti(state, -1, 2);
        const auto y = static_cast<float>(lua_tonumber(state, -1));
        lua_pop(state, 3);

        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(1);
    };

    REQUIRE(conn.world().target_id == 0);
    click_bar("group.pet1");
    CHECK(conn.world().target_id == pet.spawn_id);
    click_bar("group.pet1");
    CHECK(conn.world().target_id == pet.spawn_id);
    click_bar("group.hp1");
    CHECK(conn.world().target_id == member.spawn_id);
    click_bar("group.hp1");
    CHECK(conn.world().target_id == member.spawn_id);
}

TEST_CASE("Unit Frame Manager: per-frame fades keep the stock look and follow Apply and Discard") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    const auto settings = r.scratch.path() / "character.txt";
    r.lua->set_character_settings(settings);
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.Open('Party', 'Frame', 'Visibility')
      for _, id in ipairs(uf.frames) do
        local c = uf.DraftPreview(id)
        assert(c.fadeMode == 'Use global' and c.fadeHover and c.fadeChange and c.fadeOpacity == 20)
        assert(c.fadeDelay == 3000 and c.fadeDuration == 500)
        assert(not c.fadeCombat and not c.fadeTarget and not c.fadePet)
        assert(uf.EditDraft(id, 'fadeMode', 'Custom') and uf.IsStock(id, true))
        assert(uf.Value(id, 'fadeMode') == 'Use global')
      end
      uf.DiscardDraft()
      assert(uf.DraftChanges() == 0 and uf.DraftValue('Party', 'fadeMode') == 'Use global')
      assert(uf.EditDraft('Party', 'fadeMode', 'Custom'))
      assert(uf.EditDraft('Party', 'fadeHover', false))
      assert(uf.EditDraft('Party', 'fadeCombat', true))
      assert(uf.EditDraft('Party', 'fadeDelay', 4200))
      assert(not uf.EditDraft('Party', 'fadeDelay', -1))
      assert(not uf.EditDraft('Party', 'fadeOpacity', 101))
      assert(uf.ApplyDraft())
      local opts = { managed = 'Party' }
      assert(not uf.HudConfig(opts) and opts.idleFade and opts.idleFade.fadeCombat)
      assert(opts.idleFade.fadeDelay == 4200 and not opts.idleFade.fadeHover)
      assert(uf.Value('Player', 'fadeMode') == 'Use global' and uf.IsStock('Party'))
      return true
    )lua") == "true");
    r.frames(2);
    ui::lua::LuaUi saved({}, r.scratch.path() / "pack.txt");
    saved.set_character_settings(settings);
    const auto layout = saved.setting("hud.unitFrames.v2");
    CHECK(layout.find("fadeDelay=4200;") != std::string::npos);
    CHECK(layout == r.lua->setting("hud.unitFrames.v2"));
}

TEST_CASE("Unit Frame Manager: saved fades override the live UI default until reset") {
    RolePackRig r("modern", {"player.lua"});
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Restore("2:Player;Hailstone Default;fade=true;fadeOpacity=35;|Party;Hailstone Default;fade=false;"))
      local player, party = { managed = 'Player' }, { managed = 'Party' }
      assert(not uf.HudConfig(player) and player.idleFade.fadeOpacity == 35)
      assert(not uf.HudConfig(party) and not party.idleFade and not party.fadeOff)
      assert(ui.SetSetting('hud.idleFade.fade', '1') and ui.SetSetting('hud.idleFade.fadeOpacity', '45'))
      uf.HudConfig(party)
      assert(party.idleFade.fadeOpacity == 45 and party.fadeValues)
      uf.HudConfig(player)
      assert(player.idleFade.fadeOpacity == 35)
      assert(uf.Edit('Player', 'fadeMode', 'Use global'))
      assert(uf.Edit('Party', 'fadeMode', 'Off'))
      assert(ui.SetSetting('hud.idleFade.fadeOpacity', '55'))
      uf.HudConfig(player)
      uf.HudConfig(party)
      assert(player.idleFade.fadeOpacity == 55 and not party.idleFade and party.fadeOff)
      assert(uf.Edit('Player', 'fadeMode', 'Custom'))
      uf.HudConfig(player)
      return player.idleFade.fadeOpacity == 35
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: pet effects wake an idle frame without timer or hit-count noise") {
    RolePackRig r("modern", {"pet.lua"});
    seed_pet_window(r);
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.EditDraft('Pet', 'fadeMode', 'Custom'))
      assert(uf.EditDraft('Pet', 'fadeHover', false))
      assert(uf.EditDraft('Pet', 'fadeDelay', 100))
      assert(uf.EditDraft('Pet', 'fadeDuration', 0))
      assert(uf.EditDraft('Pet', 'fadeOpacity', 25))
      assert(uf.ApplyDraft())
      local text = ui.DrawText
      ui.DrawText = function(x, y, r, g, b, a, value, ...)
        if value == 'Fixture Pet' then petAlpha = ui.GetStyleAlpha() end
        return text(x, y, r, g, b, a, value, ...)
      end
      return true
    )lua") == "true");
    const auto check_alpha = [&](int frames, const char* expected) {
        REQUIRE(r.run("petAlpha = nil; return true") == "true");
        r.frames(frames);
        CHECK(r.run(expected) == "true");
    };
    const auto effect = [&](bool present) {
        net::BuffIcons buffs;
        buffs.entity_id = 21;
        buffs.all_buffs = 1;
        if (present) buffs.entries = {{7, 11, 7, 3, "Caster"}};
        auto packet = net::encode(buffs, false);
        packet.opcode = net::to_wire(net::Op::PetBuffWindow);
        r.t.conn.receive_zone_packet_for_test(packet);
    };
    constexpr auto idle = "return petAlpha == 0.25";
    constexpr auto visible = "return petAlpha == 1";
    check_alpha(2, visible);
    check_alpha(10, idle);
    effect(true); // Same spell and slot, new timer and hit count.
    check_alpha(2, idle);
    effect(false);
    check_alpha(2, visible);
    check_alpha(10, idle);
    effect(true);
    check_alpha(2, visible);
    check_alpha(10, idle);
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Pet', 'fadeChange', false)") == "true");
    effect(false);
    check_alpha(2, idle);
}

TEST_CASE("Unit Frame Manager: Party presets keep exact readouts and member and pet actions") {
    RolePackRig r("modern", {"group.lua"});
    r.group("Leader");
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    conn.world_for_test().player_id = 10;
    r.t.api->show("GroupWindow", true);

    net::Spawn member;
    member.name = "Member";
    member.spawn_id = 20;
    member.class_ = 2;
    member.level = 55;
    member.race = 1;
    member.hp_percent = 78;
    member.targetable = member.targetable_with_hotkey = true;
    conn.receive_zone_packet_for_test(net::encode(member));
    net::Spawn pet = member;
    pet.name = "FixturePet";
    pet.spawn_id = 21;
    pet.npc = 1;
    pet.is_pet = true;
    pet.pet_owner_id = member.spawn_id;
    pet.hp_percent = 50;
    conn.receive_zone_packet_for_test(net::encode(pet));
    conn.receive_zone_packet_for_test(net::encode_mob_percent(net::Op::MobManaUpdate,
        {static_cast<std::uint16_t>(member.spawn_id), 62}));
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.Apply('Party', 'Class Blocks', false)
      uf.Edit('Party', 'pet.place', 'Right rail')
      uf.Edit('Party', 'pet.readout', 'Percent')
      uf.Edit('Party', 'mana.readout', 'Current / Max')
      partyCards = {}
      local draw = uf.Draw
      uf.Draw = function(cfg, layout, x, y, scale, id, unit)
        local card = { tint = unit.classColor, captions = {} }
        for name, rect in pairs(layout.rects) do
          card[name] = { x + (rect.x + rect.w / 2) * scale, y + (rect.y + rect.h / 2) * scale }
        end
        for _, row in ipairs(layout.rows) do card.captions[row.entry.id] = row.caption end
        partyCards[id] = card
        return draw(cfg, layout, x, y, scale, id, unit)
      end
      return true
    )lua") == "true");
    r.frames(3);
    CHECK(r.run(R"lua(
      local card = assert(partyCards['group.1'])
      return card.tint ~= nil and card.captions.health == '78%' and card.captions.mana == '62%' and
        card.captions.pet == '50%' and card.pet[1] > card.health[1]
    )lua") == "true");
    const auto member_details = r.run("return hs.UI.windows.Text('GroupWindow', 'Hailstone_PartyMember1')");
    CHECK_MESSAGE(member_details.starts_with("2,55,"), member_details);

    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Apply('Party', 'Value Ledger', false)") == "true");
    r.frames(3);
    CHECK(r.run(R"lua(
      local captions = assert(partyCards['group.1']).captions
      return captions.health == '78%' and captions.mana == '62%'
        and captions.endurance == nil and captions.pet == '50%'
    )lua") == "true");

    conn.receive_zone_packet_for_test(net::encode(net::HailstoneSettings{net::kServerGroupVitals}));
    conn.request_group_vitals();
    conn.receive_zone_packet_for_test(net::encode_group_vitals({
        {member.spawn_id, {7800, 10000}, {1250, 2000}, {320, 800}},
        {pet.spawn_id, {2750, 5500}, {}, {}},
    }));
    // The window must wake for a poll or for the snapshot's expiry, even without another packet.
    for (const char* read : {"return hs.UI.character.GaugeValues(11)", "return hs.GaugeValues(11,1,false)"}) {
        ui::lua::paint::Recording recording;
        CHECK(r.run(read) == "7800");
        CHECK(recording.redraw_at() != std::chrono::steady_clock::time_point::max());
    }
    r.frames(3);
    CHECK(r.run(R"lua(
      local captions = assert(partyCards['group.1']).captions
      return captions.health == '7,800 / 10,000' and captions.mana == '1,250 / 2,000'
        and captions.endurance == '320 / 800' and captions.pet == '2,750 / 5,500'
    )lua") == "true");

    const auto click_bar = [&](const std::string& bar) {
        auto* state = r.lua->state();
        const auto lookup = "local rect = assert(partyCards['group.1']." + bar + "); return rect[1], rect[2]";
        REQUIRE(luaL_dostring(state, lookup.c_str()) == LUA_OK);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(state, -2)), static_cast<float>(lua_tonumber(state, -1)));
        lua_pop(state, 2);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(1);
    };
    click_bar("pet");
    CHECK(conn.world().target_id == pet.spawn_id);
    click_bar("health");
    CHECK(conn.world().target_id == member.spawn_id);

    // Restoring the stock preset must bypass custom rendering immediately.
    REQUIRE(r.run(R"lua(
      partyCards = {}
      dofile('lib/unit_frames.lua').Apply('Party', 'Hailstone Default', false)
      return true
    )lua") == "true");
    r.frames(3);
    CHECK(r.run("return next(partyCards) == nil") == "true");
}

TEST_CASE("Unit Frame Manager: unchanged custom frames and editor reuse their Lua allocations") {
    RolePackRig r("modern", {"group.lua", "unit_frame_manager.lua"});
    r.group("Leader");
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    net::Spawn member;
    member.name = "Member";
    member.spawn_id = 20;
    member.class_ = 2;
    member.level = 55;
    member.race = 1;
    member.hp_percent = 78;
    conn.receive_zone_packet_for_test(net::encode(member));
    r.t.api->show("GroupWindow", true);
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        assert(uf.Apply('Party', 'Class Blocks', false))
        uf.Open('Party')
        return true
    )lua") == "true");
    r.frames(30);
    REQUIRE(ImGui::FindWindowByName("Unit Frame Manager##hailstone") != nullptr);
    REQUIRE(r.t.api->replaces("GroupWindow"));

    auto& sections = core::frame_sections::current_bytes();
    sections.clear();
    constexpr int sample_frames = 60;
    r.frames(sample_frames);
    const auto bytes_for = [&](std::string_view name) {
        const auto entry = std::find_if(sections.begin(), sections.end(),
                                        [&](const auto& row) { return row.first == name; });
        REQUIRE(entry != sections.end());
        return entry->second;
    };
    CHECK(bytes_for("Lua window Group") < 512 * sample_frames);
    CHECK(bytes_for("Lua window Unit Frame Manager") < 512 * sample_frames);
    sections.clear();
}

TEST_CASE("Unit Frame Manager: preset buttons stage, compare, discard and apply across frames") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    const auto click = [&](std::string_view label) {
        REQUIRE(r.run("unitTestClick = '" + std::string(label) + "'; return true") == "true");
        r.frames(2);
        CHECK(r.run("return unitTestClick == nil") == "true");
    };
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Get('Player') == nil and uf.Get('Target') == nil and uf.Get('Party') == nil and uf.IsStock('Pet'))
      uf.Open('Player')
      local button = ui.Button
      ui.Button = function(label, ...)
        local clicked = button(label, ...)
        if label == unitTestClick then
          unitTestClick = nil
          return true
        end
        return clicked
      end
      return true
    )lua") == "true");
    click("Presets & Copy###uf-view-Presets & Copy");
    click("Class Blocks###unit-choose-Class Blocks");
    click("Stage preset###uf-stage-preset");
    click("Show saved layout###uf-compare");
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.editor.savedPreview)
      for _, id in ipairs(uf.Frames()) do
        assert(uf.DraftPreset(id) == 'Class Blocks', id)
        assert(uf.Get(id) == nil, id)
      end
      return uf.DraftChanges() == 6 and uf.Kind('Raid') == nil
    )lua") == "true");
    click("Discard draft###uf-discard");
    CHECK(r.run("return dofile('lib/unit_frames.lua').DraftChanges() == 0") == "true");
    click("Class Blocks###unit-choose-Class Blocks");
    click("Stage preset###uf-stage-preset");
    click("Apply draft###uf-apply");
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      for _, id in ipairs(uf.Frames()) do assert(uf.Style(id) == 'Class Blocks', id) end
      return uf.Get('Target').bars.totHealth.show == 'When available'
        and uf.Get('Target').bars.totHealth.readout == 'Percent'
        and uf.Get('Target').bars.health.readout == 'Percent'
        and uf.Get('Target').showAggroTop and uf.Get('Cast').bars.cast.texture == 'Flat'
    )lua") == "true");
    click("Hailstone Default###unit-choose-Hailstone Default");
    click("Stage preset###uf-stage-preset");
    click("Apply draft###uf-apply");
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      for _, id in ipairs(uf.Frames()) do assert(uf.Get(id) == nil, id) end
      return uf.DraftChanges() == 0
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: Pet presets and edits change the native Pet HUD after Apply") {
    RolePackRig r("modern", {"pet.lua"});
    seed_pet_window(r);
    REQUIRE(r.run(R"lua(
      petHits, petText, petCommands = {}, {}, {}
      local button, text = ui.InvisibleButton, ui.DrawText
      ui.DrawText = function(x, y, red, green, blue, alpha, value, ...)
        if type(value) == 'string' then petText[value] = true end
        return text(x, y, red, green, blue, alpha, value, ...)
      end
      ui.InvisibleButton = function(id, width, height, ...)
        local x, y = ui.GetCursorScreenPos()
        petHits[id] = { x + width / 2, y + height / 2 }
        if id:find('^##Pet%d+_Button') then petCommands[id] = petHits[id] end
        return button(id, width, height, ...)
      end
      function petTargetDrawn()
        for value in pairs(petText) do
          if value:find('Fixture Target', 1, true) then return true end
        end
        return false
      end
      return true
    )lua") == "true");
    r.frames(3);
    constexpr auto window = "###modern.PetInfoWindow";
    REQUIRE(ImGui::FindWindowByName(window));
    CHECK(r.run(R"lua(
      return petHits['##pethp'] and petHits['##Pet2HPGauge'] and petHits['##PetBuff0']
        and petText['Fixture Pet'] and petText['80%'] and petText['Other Pet'] and petTargetDrawn()
        and next(petCommands) ~= nil
    )lua") == "true");

    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.StagePreset('Pet', 'Value Ledger', false))
      assert(uf.StageCopy('Player', 'Pet', 'Health appearance'))
      assert(uf.DraftValue('Pet', 'health.color') == uf.DraftValue('Player', 'health.color'))
      assert(uf.EditDraft('Pet', 'health.readout', 'Percent'))
      assert(uf.EditDraft('Pet', 'width', 320))
      assert(uf.EditDraft('Pet', 'anchor', 'Top left'))
      assert(uf.EditDraft('Pet', 'x', 120))
      assert(uf.EditDraft('Pet', 'y', 210))
      assert(uf.EditDraft('Pet', 'petCommandColumns', 2))
      assert(uf.EditDraft('Pet', 'showPetTarget', false))
      assert(uf.EditDraft('Pet', 'hideNoPet', true))
      assert(uf.IsStock('Pet') and not uf.IsStock('Pet', true))
      assert(uf.IsStock('Player', true))
      assert(uf.ApplyDraft())
      assert(uf.Preset('Pet') == 'Value Ledger' and uf.Get('Pet').width == 320)
      petHits, petText, petCommands = {}, {}, {}
      return true
    )lua") == "true");
    r.frames(3);
    const auto* panel = ImGui::FindWindowByName(window);
    REQUIRE(panel);
    CHECK(panel->Size.x == doctest::Approx(320));
    CHECK(panel->Pos.x == doctest::Approx(120));
    CHECK(panel->Pos.y == doctest::Approx(210));
    CHECK(r.run(R"lua(
      return petHits['##pethp'] and petHits['##Pet2HPGauge'] and petHits['##PetBuff0']
        and petText['Fixture Pet'] and petText['80%'] and not petTargetDrawn()
        and petCommands['##Pet0_Button'][2] < petCommands['##Pet2_Button'][2]
    )lua") == "true");

    const auto click_pet_bar = [&](std::string_view id) {
        auto* state = r.lua->state();
        const auto code = std::format("return table.unpack(assert(petHits['{}']))", id);
        REQUIRE(luaL_dostring(state, code.c_str()) == LUA_OK);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(state, -2)), static_cast<float>(lua_tonumber(state, -1)));
        lua_pop(state, 2);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(1);
    };
    click_pet_bar("##Pet2HPGauge");
    CHECK(r.t.conn.target() == 22);
    CHECK(r.run("return select(2, hs.UI.windows.ChildState('PetInfoWindow', 'PetHPGauge'))") == "false");
    click_pet_bar("##pethp");
    CHECK(r.t.conn.target() == 21);
    CHECK(r.run("return select(2, hs.UI.windows.ChildState('PetInfoWindow', 'PetHPGauge'))") == "true");

    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.EditDraft('Pet', 'showOtherPets', false))
      assert(uf.EditDraft('Pet', 'showPetCommands', false))
      assert(uf.EditDraft('Pet', 'showAuras', false))
      assert(uf.EditDraft('Pet', 'petClick', false))
      assert(uf.ApplyDraft())
      petHits, petText, petCommands = {}, {}, {}
      return true
    )lua") == "true");
    r.frames(3);
    CHECK(r.run(R"lua(
      return petText['Fixture Pet'] and not petText['Other Pet']
        and not petHits['##PetBuff0'] and next(petCommands) == nil
    )lua") == "true");
    r.t.conn.set_target(23);
    click_pet_bar("##pethp"); // the tooltip still uses the hit box while targeting is disabled
    CHECK(r.t.conn.target() == 23);

    r.t.conn.world_for_test().spawns.erase(21);
    r.t.conn.world_for_test().spawns.erase(22);
    r.frames(3);
    CHECK_FALSE(panel->Active);
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Apply('Pet', 'Hailstone Default', false))
      return uf.IsStock('Pet') and uf.Position('Pet').x == 120
    )lua") == "true");
    r.t.api->show("PetInfoWindow", true);
    r.frames(3);
    CHECK(panel->Active);
    CHECK(r.run("return petText['No pet'] == true") == "true");

    // Hidden in the manager: Stock goes, a dashboard has its own design and stays.
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.EditDraft('Pet', 'hidden', true))
      return uf.ApplyDraft() ~= false
    )lua") == "true");
    r.frames(3);
    CHECK_FALSE(panel->Active);
    REQUIRE(r.lua->set_setting("pet.layout", "Compact"));
    r.frames(3);
    CHECK(panel->Active);
}

TEST_CASE("Modern Pet: dashboard layouts share the pet and keep the stock window intact") {
    constexpr auto scene = "assets/e3bb14f8e43f3c542d9539767094d09c1b7be0228d8875ba81a9e61f5f802b17.png";
    const auto decoded = ui::read_interface_content(scene, fs::path(__FILE__).parent_path().parent_path()
                                                               / "ui" / "modern" / scene);
    REQUIRE(decoded.has_value());
    CHECK(decoded->width == 1248);
    CHECK(decoded->height == 208);
    RolePackRig r("modern", {"pet.lua"});
    seed_pet_window(r);
    REQUIRE(r.run(R"lua(
      local hit, draw = ui.InvisibleButton, ui.DrawText
      hits, labels = {}, {}
      ui.InvisibleButton = function(id, ...)
        local pressed = hit(id, ...)
        hits[id] = true
        if id == wanted then wanted = nil; return true end
        return pressed
      end
      ui.DrawText = function(x,y,r,g,b,a,value,...)
        labels[value] = true
        return draw(x,y,r,g,b,a,value,...)
      end
      return true
    )lua") == "true");
    const auto draw = [&](std::string_view key, std::string_view hit = "") {
        if (!key.empty()) REQUIRE(r.lua->set_setting("pet.layout", std::string(key)));
        REQUIRE(r.run(std::format("hits, labels, wanted = {{}}, {{}}, '{}'; return true", hit)) == "true");
        r.frames(3);
        CHECK(r.run("return wanted == '' or wanted == nil") == "true");
        const auto* window = ImGui::FindWindowByName("###modern.PetInfoWindow");
        REQUIRE(window);
        return window->Size;
    };
    const auto stock = draw("");
    CHECK(stock.x == doctest::Approx(240));
    CHECK(r.run("return hits['##Pet0_Button'] and not hits['##PetCommand_attack']") == "true");
    REQUIRE(r.run(R"lua(
      local picker = dofile('lib/pet_layout.lua')
      function toggleBanner()
        local item = ui.MenuItem
        ui.MenuItem = function(label) return label == 'Show banner' end
        picker.BannerMenu()
        ui.MenuItem = item
        return ui.GetSetting('pet.dashboard.portrait')
      end
      return true
    )lua") == "true");
    for (std::string_view layout : {"Commands", "Compact", "Pack"}) {
        INFO(layout);
        const auto small = draw(layout);
        CHECK(r.run(R"lua(
          return hits['##pethp'] and hits['##petfold'] and hits['##petMoreButton']
            and hits['##PetCommand_attack'] and hits['##PetCommand_back']
            and labels['Fixture Pet'] and labels['80%'] and labels['Fixture Target'] and labels['36%']
        )lua") == "true");
        REQUIRE(r.run("return toggleBanner()") == "1");
        const auto banner = draw("");
        CHECK(banner.y >= small.y + 30);
        CHECK(banner.x > small.x);
        REQUIRE(r.run("return toggleBanner()") == "0");
        const auto restored = draw("");
        CHECK(restored.x == small.x);
        CHECK(restored.y == small.y);
    }
    CHECK(draw("Stock").y == stock.y);
    // Pick the new layout through the same combo that Options uses, without closing the HUD.
    REQUIRE(r.run(R"lua(
      local picker = dofile('lib/pet_layout.lua')
      local begin, item, finish = ui.BeginCombo, ui.Selectable, ui.EndCombo
      ui.BeginCombo = function(_, current) return current == 'Stock' end
      ui.Selectable = function(label) return label == 'Commands' end
      ui.EndCombo = function() end
      picker.Combo()
      ui.BeginCombo, ui.Selectable, ui.EndCombo = begin, item, finish
      return picker.Current() == 'Commands'
    )lua") == "true");
    const auto full = draw("");
    CHECK(r.run(R"lua(
      return hits['##PetCommand_attack'] and hits['##PetCommand_back'] and hits['##PetCommand_sit']
        and hits['##PetCommand_focus'] and hits['##PetBuff0'] and not hits['##Pet2HPGauge']
        and labels['Fixture Pet'] and labels['80%'] and labels['Fixture Target'] and labels['36%']
    )lua") == "true");
    draw("", "##petList");
    CHECK(r.run("return labels['Fixture Ward'] and labels['Icons']") == "true");
    const auto folded = draw("", "##petfold");
    CHECK(folded.y < full.y);
    REQUIRE(r.run("hits = {}; return true") == "true");
    r.frames(1);
    CHECK(r.run("return hits['##PetCommand_attack'] and hits['##PetCommand_back'] and not hits['##PetCommand_sit']") == "true");
    draw("", "##petfold");
    const auto compact = draw("Compact");
    CHECK(compact.x < full.x);
    CHECK(compact.y < full.y);
    CHECK(r.run("return hits['##PetCommand_taunt'] and hits['##PetCommand_hold'] and not hits['##PetCommand_sit']") == "true");
    CHECK(draw("Pack", "##Pet2HPGauge").x > full.x);
    CHECK(r.t.conn.target() == 22);
    CHECK(r.run("return select(2, hs.UI.windows.ChildState('PetInfoWindow', 'Pet2HPGauge'))") == "true");
    CHECK(r.run("return labels['Other Pet'] and labels['55%'] and hits['##PetCommand_focus']") == "true");
    draw("", "##pethp");
    CHECK(r.t.conn.target() == 21);
    CHECK(r.run("return select(2, hs.UI.windows.ChildState('PetInfoWindow', 'Pet2HPGauge'))") == "false");
    net::BuffIcons effects;
    effects.entity_id = 21;
    effects.all_buffs = 1;
    for (std::uint32_t slot = 0; slot < net::kPetBuffWindowSlots; ++slot)
        effects.entries.push_back({slot, 11, 10, 0, "Caster"});
    auto update = net::encode(effects, false);
    update.opcode = net::to_wire(net::Op::PetBuffWindow);
    r.t.conn.receive_zone_packet_for_test(update);
    draw("", "##petPrevious");
    CHECK(r.run("return labels['Effects  97'] and hits['##PetBuff96'] and labels['7 / 7']") == "true");
    REQUIRE(r.run(R"lua(
      local picker = dofile('lib/pet_layout.lua')
      local begin, item, finish = ui.BeginMenu, ui.MenuItem, ui.EndMenu
      ui.BeginMenu = function(label) return label == 'Pet layout' end
      ui.MenuItem = function(label) return label == 'Stock' end
      ui.EndMenu = function() end
      picker.Menu()
      ui.BeginMenu, ui.MenuItem, ui.EndMenu = begin, item, finish
      return picker.Current() == 'Stock'
    )lua") == "true");
    CHECK(draw("").x == stock.x);
    CHECK(r.run("return hits['##Pet0_Button'] and not hits['##PetCommand_attack']") == "true");
    CHECK(draw("unrecognized").x == stock.x);
}

TEST_CASE("Gamepad Pet: the live dialog opens each dashboard with the expected commands and targets") {
    RolePackRig r("gamepad", {"pet.lua"});
    seed_pet_window(r);
    r.frames(1); // Load the controller pack and its main menu's Pet action.
    REQUIRE(r.run(R"lua(
      assert(GPSTATE.openPet())
      local button = ui.InvisibleButton
      ui.InvisibleButton = function(id, w, h, ...)
        petButtons[id] = true
        return button(id, w, h, ...)
      end
      return true
    )lua") == "true");
    for (const auto* layout : {"Stock", "Commands", "Compact", "Pack"}) {
        INFO(layout);
        REQUIRE(r.lua->set_setting("pet.layout", layout));
        REQUIRE(r.run("petButtons = {}; return true") == "true");
        r.frames(15);
        REQUIRE(ImGui::FindWindowByName("Pet"));
        CHECK(r.run(R"lua(
          local style = ui.GetSetting('pet.layout')
          local stock = style == 'Stock'
          return petButtons['##pethp'] and (not not petButtons['##Pet2HPGauge']) == (stock or style == 'Pack')
            and (not not petButtons['##Pet0_Button']) == stock
            and (stock or (petButtons['##PetCommand_attack'] and petButtons['##PetCommand_back']
              and petButtons['##PetCommand_more'] and (not not petButtons['##PetCommand_sit']) == (style ~= 'Compact')))
        )lua") == "true");
        auto& bytes = core::frame_sections::current_bytes();
        auto& times = core::frame_sections::current();
        bytes.clear();
        times.clear();
        constexpr int frames = 180;
        r.frames(frames);
        const auto pet = [](const auto& row) { return row.first == std::string_view("Lua window Pet"); };
        const auto allocation = std::find_if(bytes.begin(), bytes.end(), pet);
        const auto time = std::find_if(times.begin(), times.end(), pet);
        REQUIRE(allocation != bytes.end());
        REQUIRE(time != times.end());
        MESSAGE("Gamepad ", layout, " - ", static_cast<double>(allocation->second) / frames, " B/frame, ",
                time->second / frames, " ms/frame");
        bytes.clear();
        times.clear();
    }
}

TEST_CASE("Unit Frame Manager: warmed Pet HUD and editor draws reuse their Lua allocations") {
    RolePackRig r("modern", {"pet.lua", "unit_frame_manager.lua"});
    seed_pet_window(r);
    constexpr auto pet_section = "Lua window Pet";
    constexpr auto editor_section = "Lua window Unit Frame Manager";
    constexpr int sample_frames = 360;
    const auto sample = [&](std::string_view scenario, std::string_view section, bool changing = false) {
        auto& bytes = core::frame_sections::current_bytes();
        auto& times = core::frame_sections::current();
        bytes.clear();
        times.clear();
        if (changing) {
            auto& spawns = r.t.conn.world_for_test().spawns;
            for (int i = 0; i < sample_frames; ++i) {
                spawns.at(21).hp_percent = static_cast<std::uint8_t>(60 + i % 21);
                spawns.at(23).hp_percent = static_cast<std::uint8_t>(20 + i % 17);
                r.frames(1);
            }
        } else {
            r.frames(sample_frames);
        }
        const auto allocation = std::find_if(bytes.begin(), bytes.end(),
                                             [&](const auto& row) { return row.first == section; });
        const auto time = std::find_if(times.begin(), times.end(),
                                       [&](const auto& row) { return row.first == section; });
        REQUIRE(allocation != bytes.end());
        REQUIRE(time != times.end());
        MESSAGE(scenario, " - ", static_cast<double>(allocation->second) / sample_frames, " B/frame, ",
                time->second / sample_frames, " ms/frame");
        CHECK(allocation->second < 512 * sample_frames);
        bytes.clear();
        times.clear();
    };
    r.frames(30);
    REQUIRE(ImGui::FindWindowByName("###modern.PetInfoWindow"));
    sample("Stock Pet", pet_section);
    sample("Stock Pet with changing HP", pet_section, true);
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Pet', 'fadeMode', 'Custom')") == "true");
    r.frames(240); // Reach idle opacity with the default hold and transition.
    sample("Stock Pet with idle fade", pet_section);
    sample("Stock Pet with idle fade and changing HP", pet_section, true);
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Pet', 'fadeMode', 'Use global')") == "true");
    for (const auto* layout : {"Commands", "Compact", "Pack"}) {
        REQUIRE(r.lua->set_setting("pet.layout", layout));
        r.frames(30);
        sample(layout, pet_section);
        sample(std::string(layout) + " with changing HP", pet_section, true);
    }
    REQUIRE(r.lua->set_setting("pet.layout", "Stock"));
    REQUIRE(r.run("dofile('lib/unit_frames.lua').Open('Player'); return true") == "true");
    r.frames(30);
    REQUIRE(ImGui::FindWindowByName("Unit Frame Manager##hailstone"));
    sample("Editor with stock frames", editor_section);
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Apply('Pet', 'Value Ledger', false))
      uf.Open('Pet')
      return true
    )lua") == "true");
    r.frames(30);
    sample("Pet editor with Value Ledger", editor_section);
    REQUIRE(r.run("dofile('lib/unit_frames.lua').editor.open = false; return true") == "true");
    r.frames(3);
    sample("Value Ledger Pet", pet_section);
    sample("Value Ledger Pet with changing HP", pet_section, true);
    r.t.api->show("PetInfoWindow", false);
    r.frames(30);
    CHECK_FALSE(ImGui::FindWindowByName("###modern.PetInfoWindow")->Active);
    sample("Hidden Pet", pet_section);
}

TEST_CASE("Unit Frame Manager: the search catalog follows multiword queries and shows matching fields") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        uf.Open('Party')
        local text = ui.TextWrapped
        ui.TextWrapped = function(label, ...)
          searchLabels[label] = true
          return text(label, ...)
        end
        local input = ui.InputTextWithHint
        ui.InputTextWithHint = function(id, ...)
          if id == '##unit-frame-search' then return searchInput end
          return input(id, ...)
        end
        searchInput, searchLabels = 'PARTY health width', {}
        return true
    )lua") == "true");
    r.frames(3);
    CHECK(r.run("return searchLabels['Party / Health / Width in slot (%)'] and not searchLabels['Player / Health / Width in slot (%)']") == "true");
    REQUIRE(r.run("searchInput, searchLabels = 'width HEALTH Player', {}; return true") == "true");
    r.frames(2);
    CHECK(r.run("return searchLabels['Player / Health / Width in slot (%)'] and not searchLabels['Party / Health / Width in slot (%)']") == "true");
}

TEST_CASE("Unit Frame Manager: an add-on settings page opens only for its owning frame") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    const auto first = r.scratch.path() / "first-addon";
    const auto second = r.scratch.path() / "second-addon";
    fs::create_directory(first);
    fs::create_directory(second);
    constexpr auto first_owner = "plugin:first-addon";
    constexpr auto second_owner = "plugin:second-addon";
    constexpr auto floor = plugin::kCapRead | plugin::kCapUi;
    r.t.host.plugin_caps = [](std::string_view) { return floor; };
    r.lua->set_caller_scope([](std::string_view tag) {
        return std::make_shared<plugin::CallerScope>(std::uint32_t{floor}, tag);
    });
    for (const auto& path : {first, second}) {
        std::ofstream(path / "editor.lua") << R"lua(
          assert(ui.managed_frame_register('fixture', {title = 'Editor Fixture', kind = 'unit'}))
          assert(ui.managed_frame_register('basic', {title = 'Basic Fixture', kind = 'unit'}))
          assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.settings', 'after', 'fixture',
            function(window, section, placement, context)
              assert(window == 'UnitFrameManager' and section == 'addon.settings' and placement == 'after')
              for _, frame in ipairs(ui.managed_frames()) do
                if frame.id == 'fixture' then assert(context.frame == frame.key) end
              end
              ui.Text('Fixture settings')
              paints = (paints or 0) + 1
            end))
        )lua";
    }
    r.lua->set_folders({{first_owner, first}, {second_owner, second}});
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.Open('Player')
      assert(uf.StagePreset('Player', 'Aura Rail', false))
      local button = ui.Button
      ui.Button = function(label, ...)
        buttons[label] = true
        local clicked = button(label, ...)
        if label == nextClick then nextClick = nil; return true end
        return clicked
      end
      buttons = {}
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run("return buttons['Apply draft###uf-apply'] and not buttons['Add-on Settings###uf-view-Add-on Settings']") == "true");
    CHECK(r.run("return not ui.managed_frame_open('fixture')") == "true");
    CHECK(r.lua->run_for_test(first_owner, "return not ui.managed_frame_open('missing') and ui.managed_frame_take_open == nil") == "true");
    REQUIRE(r.run("buttons = {}; return true") == "true");
    REQUIRE(r.lua->run_for_test(first_owner, "return ui.managed_frame_open('fixture')") == "true");
    r.frames(2);
    CHECK(r.lua->run_for_test(first_owner, "return paints == 2") == "true");
    CHECK(r.lua->run_for_test(second_owner, "return paints == nil") == "true");
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      local rows = hs.UI.extensions.ListActions('UnitFrameManager', 'addon.settings', {frame = uf.editor.frame})
      return #rows.sections == 1 and rows.sections[1].owner == 'plugin:first-addon'
        and buttons['Add-on Settings###uf-view-Add-on Settings'] and not buttons['Apply draft###uf-apply']
        and uf.DraftPreset('Player') == 'Aura Rail' and uf.Get('Player') == nil
    )lua") == "true");
    REQUIRE(r.run("buttons = {}; nextClick = 'Design###uf-view-Design'; return true") == "true");
    r.frames(1);
    CHECK(r.run("return nextClick == nil and buttons['Apply draft###uf-apply']") == "true");
    REQUIRE(r.run("buttons = {}; nextClick = 'Add-on Settings###uf-view-Add-on Settings'; return true") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(first_owner, "return paints == 3") == "true");
    CHECK(r.run("return nextClick == nil and not buttons['Apply draft###uf-apply']") == "true");
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      for _, frame in ipairs(ui.managed_frames()) do
        if frame.id == 'basic' then uf.Open(frame.key); break end
      end
      buttons = {}
      return true
    )lua") == "true");
    r.frames(1);
    CHECK(r.run("return not buttons['Add-on Settings###uf-view-Add-on Settings']") == "true");
    REQUIRE(r.lua->run_for_test(second_owner, "return ui.managed_frame_open('fixture')") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(second_owner, R"lua(
      local context = {frame = ui.managed_frames()[2].key}
      return paints == 1 and #hs.UI.extensions.ListActions('UnitFrameManager', 'addon.settings', context).sections == 0
    )lua") == "true");
    r.lua->set_folders({{first_owner, first}});
    REQUIRE(r.run("buttons = {}; return true") == "true");
    r.frames(1);
    CHECK(r.run("return buttons['Apply draft###uf-apply'] and not buttons['Add-on Settings###uf-view-Add-on Settings']") == "true");
    REQUIRE(r.run("ui.window('Unit Frame Manager', function() end); return true") == "true");
    CHECK(r.lua->run_for_test(first_owner, "return not ui.managed_frame_open('fixture')") == "true");
}

TEST_CASE("Unit Frame Manager: a clamped HUD frame drags from its visible edge") {
    RolePackRig r("modern", {"unit_frame_manager.lua", "player.lua"});
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1600, 680);
    net::GameConnectionTestAccess::state(r.t.conn) = net::ConnectionState::InZone;
    r.t.api->show("PlayerWindow", true);
    const auto folder = r.scratch.path() / "drag-addon";
    fs::create_directory(folder);
    constexpr auto owner = "plugin:drag-addon";
    constexpr auto floor = plugin::kCapRead | plugin::kCapUi;
    r.t.host.plugin_caps = [](std::string_view) { return floor; };
    r.lua->set_caller_scope([](std::string_view tag) {
        return std::make_shared<plugin::CallerScope>(std::uint32_t{floor}, tag);
    });
    std::ofstream(folder / "frame.lua") << R"lua(
      assert(ui.managed_frame_register('fixture', {title = 'Tall Fixture', kind = 'raid'}))
      ui.window('Tall HUD', function()
        assert(ui.managed_frame_hud('fixture', 'window', function(x, y) hudX, hudY = x, y end,
          172, 673, 0, 0, false, nil, nil, nil, nil))
      end)
    )lua";
    r.lua->set_folders({{owner, folder}});
    r.frames(2);
    REQUIRE(r.run(R"lua(
      uf = dofile('lib/unit_frames.lua')
      for _, key in ipairs(uf.Frames()) do
        if uf.Label(key) == 'Tall Fixture' then fixture = key end
      end
      assert(uf.Edit(fixture, 'anchor', 'Top left'))
      assert(uf.Edit(fixture, 'snap', false))
      assert(uf.Move(fixture, 1510, 90))
      ui.SetSetting('hud.unlocked', '1')
      ui.SetSetting('hud.scale.PlayerWindow', '2')
      ui.SetSetting('hud.snap', '1')
      assert(uf.Edit('Player', 'anchor', 'Top left'))
      return uf.Move('Player', -80, 17)
    )lua") == "true");
    r.frames(2);
    const auto move = [&](float x, float y) {
        io.AddMousePosEvent(x, y);
        r.frames(2);
    };
    const auto press = [&](bool down) {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        r.frames(2);
    };
    // Only seven pixels are free. Reverse the drag at the top without releasing the button.
    REQUIRE(r.lua->run_for_test(owner, "return hudX == 1428 and hudY == 7") == "true");
    move(1500, 100);
    press(true);
    move(1500, 74);
    CHECK(r.lua->run_for_test(owner, "return hudY == 0") == "true");
    move(1500, 78);
    press(false);
    CHECK(r.lua->run_for_test(owner, "return hudX == 1428 and hudY == 4") == "true");
    CHECK(r.run("local p = uf.Position(fixture); return p.x == 1510 and p.y == 4 and p.anchor == 'Top left'") == "true");

    // Built-in frames use the same handler. A horizontal drag must not snap the other axis.
    const auto* player = ImGui::FindWindowByName("###modern.PlayerWindow");
    REQUIRE(player);
    REQUIRE((player->Pos.x == 0 && player->Pos.y == 34));
    move(30, 50);
    press(true);
    move(50, 50);
    press(false);
    CHECK((player->Pos.x == 20 && player->Pos.y == 34));
    CHECK(r.run("local p = uf.Position('Player'); return p.x == 10 and p.y == 17 and p.anchor == 'Top left'") == "true");
}

TEST_CASE("Unit Frame Manager: add-on Design controls follow the selected inspector component") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    const auto folder = r.scratch.path() / "design-addon";
    fs::create_directory(folder);
    constexpr auto owner = "plugin:design-addon";
    constexpr auto floor = plugin::kCapRead | plugin::kCapUi;
    r.t.host.plugin_caps = [](std::string_view) { return floor; };
    r.lua->set_caller_scope([](std::string_view tag) {
        return std::make_shared<plugin::CallerScope>(std::uint32_t{floor}, tag);
    });
    std::ofstream(folder / "editor.lua") << R"lua(
      assert(ui.managed_frame_register('fixture', {title = 'Editor Fixture', kind = 'raid', resources = {'health'}}))
      assert(ui.managed_frame_register('other', {title = 'Other Fixture', kind = 'unit'}))
      ui.window('Managed HUD test', function()
        local scale = ui.managed_frame_hud('fixture', 'scale')
        assert(scale and scale > 0)
        assert(ui.managed_frame_hud('missing', 'scale') == nil)
        local shown, name = ui.managed_frame_hud('fixture', 'window', function(x, y, w, h, s, editing)
          assert(w == 171 and h == 90 and s == scale and type(editing) == 'boolean')
          assert(not ui.managed_frame_set_settings('fixture', {}))
          assert(ui.managed_frame_hud('other', 'drag') == nil)
          hudX, hudY = x, y
          ui.Text('Owned contents')
        end, 171, 90, 21, 34, false, nil, nil, nil, nil)
        assert(shown and name:find('###modern.addon:', 1, true))
      end)
      assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.draft', 'after', 'fixture',
        function(_, _, _, c)
          assert(type(c.serial) == 'number')
          if c.action == 'status' then checks = (checks or 0) + 1 end
          return false
        end))
      assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.preview', 'after', 'fixture',
        function(_, _, _, c)
          assert(c.width > 0 and c.height > 0 and type(c.settings) == 'table')
          sample = c.sample
          return 171, 90
        end))
      assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.settings', 'after', 'fixture',
        function() legacyPaints = (legacyPaints or 0) + 1 end))
      assert(not pcall(hs.UI.extensions.RegisterSection, 'UnitFrameManager', 'addon.design', 'replace', 'fixture', function() end))
      inlineHandle = assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.design', 'after', 'fixture',
        function(window, section, placement, context)
          assert(window == 'UnitFrameManager' and section == 'addon.design' and placement == 'after')
          for _, frame in ipairs(ui.managed_frames()) do
            if frame.id == 'fixture' then assert(context.frame == frame.key) end
          end
          paints = (paints or 0) + 1
          component, inspectedTab = context.element, context.tab
          inspectorWidth = ui.GetWindowSize()
          ui.Text('Inline settings')
        end))
    )lua";
    r.lua->set_folders({{owner, folder}});
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.Open('Player')
      uf.editor.mode = 'Arrange'
      assert(uf.StagePreset('Player', 'Aura Rail', false))
      local button, text = ui.Button, ui.Text
      ui.Button = function(label, ...)
        buttons[label] = true
        return button(label, ...)
      end
      ui.Text = function(label, ...)
        labels[label] = true
        return text(label, ...)
      end
      buttons, labels = {}, {}
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      for _, key in ipairs(uf.Frames()) do
        if uf.Label(key) == 'Editor Fixture' then
          local pose = uf.Position(key)
          return pose and pose.x == 0 and pose.y == 0 and pose.attach == 'Screen'
        end
      end
    )lua") == "true");
    REQUIRE(r.run("labels = {}; return true") == "true");
    REQUIRE(r.lua->run_for_test(owner, "return ui.managed_frame_open('fixture')") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, R"lua(
      return paints == 1 and legacyPaints == nil and component == 'Frame' and inspectedTab == 'Layout'
        and inspectorWidth < 400 and checks > 0 and sample and hudX == 21 and hudY == 34
    )lua") == "true");
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      return uf.editor.mode == 'Design' and buttons['Apply draft###uf-apply']
        and not buttons['Add-on Settings###uf-view-Add-on Settings']
        and labels['Frame preview'] and not labels['HUD preview']
        and uf.DraftPreset('Player') == 'Aura Rail' and uf.Get('Player') == nil
    )lua") == "true");
    REQUIRE(r.run(R"lua(
      local E = dofile('lib/unit_frames.lua').editor
      E.element, E.tab = 'health', 'Text slots'
      return true
    )lua") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, "return paints == 2 and component == 'health' and inspectedTab == 'Text slots'") == "true");
    REQUIRE(r.run("dofile('lib/unit_frames.lua').editor.search = 'Party health width'; return true") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, "return paints == 2") == "true");
    REQUIRE(r.lua->run_for_test(owner, "return ui.managed_frame_open('fixture')") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, "return paints == 3 and component == 'Frame' and inspectedTab == 'Layout'") == "true");

    REQUIRE(r.lua->run_for_test(owner, "return ui.managed_frame_open('fixture','Arrange')") == "true");
    REQUIRE(r.run("labels = {}; return true") == "true");
    r.frames(1);
    CHECK(r.run("return labels['HUD preview'] and not labels['Frame preview']") == "true");
    REQUIRE(r.lua->run_for_test(owner, "return ui.managed_frame_open('other')") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, "return paints == 3 and legacyPaints == nil") == "true");
    REQUIRE(r.lua->run_for_test(owner, R"lua(
      return hs.UI.extensions.Remove(inlineHandle) and ui.managed_frame_open('fixture')
    )lua") == "true");
    r.frames(1);
    CHECK(r.lua->run_for_test(owner, "return paints == 3 and legacyPaints == 1") == "true");
    CHECK(r.run("return dofile('lib/unit_frames.lua').editor.mode == 'Add-on Settings'") == "true");
}

namespace {
// A Unit Frame Manager with one add-on frame, "fixture", whose settings section counts its draws (paints) and keeps
// its handle (handle). The pack counts ui.SetNextWindowFocus and ListActions calls (focusCalls, listCalls) and reads
// the world through `inGame`.
struct SettingsAddonRig {
    RolePackRig r{"modern", {"unit_frame_manager.lua"}};
    static constexpr auto owner = "plugin:settings-addon";
    SettingsAddonRig() {
        const auto folder = r.scratch.path() / "settings-addon";
        fs::create_directory(folder);
        constexpr auto floor = plugin::kCapRead | plugin::kCapUi;
        r.t.host.plugin_caps = [](std::string_view) { return floor; };
        r.lua->set_caller_scope([](std::string_view tag) {
            return std::make_shared<plugin::CallerScope>(std::uint32_t{floor}, tag);
        });
        std::ofstream(folder / "editor.lua") << R"lua(
          assert(ui.managed_frame_register('fixture', {title = 'Editor Fixture', kind = 'unit'}))
          handle = assert(hs.UI.extensions.RegisterSection('UnitFrameManager', 'addon.settings', 'after', 'fixture',
            function() paints = (paints or 0) + 1 end))
        )lua";
        r.lua->set_folders({{owner, folder}});
        REQUIRE(r.run(R"lua(
          inGame, focusCalls, listCalls = true, 0, 0
          hs.InGame = function() return inGame end
          local list = hs.ExtensionListActions
          hs.ExtensionListActions = function(...) listCalls = listCalls + 1; return list(...) end
          local focus = ui.SetNextWindowFocus
          ui.SetNextWindowFocus = function(...) focusCalls = focusCalls + 1; return focus(...) end
          return true
        )lua") == "true");
    }
    std::string addon(const char* code) { return r.lua->run_for_test(owner, code); }
};
} // namespace

TEST_CASE("Unit Frame Manager: an add-on's open request waits for the world and takes focus once") {
    SettingsAddonRig a;
    auto& r = a.r;
    REQUIRE(r.run("inGame = false; return true") == "true");
    r.frames(1);

    // Asked before a character is in the world: nothing opens, and the request is kept until one is.
    REQUIRE(a.addon("return ui.managed_frame_open('fixture')") == "true");
    r.frames(3);
    CHECK(r.run("return not dofile('lib/unit_frames.lua').editor.open and focusCalls == 0") == "true");
    CHECK(a.addon("return paints == nil") == "true");
    REQUIRE(r.run("inGame = true; return true") == "true");
    r.frames(1);
    CHECK(r.run(R"lua(
      local E = dofile('lib/unit_frames.lua').editor
      return E.open and E.mode == 'Add-on Settings' and focusCalls == 1
    )lua") == "true");
    CHECK(a.addon("return paints == 1") == "true");

    // A request repeated each frame for what is already shown takes no focus.
    for (int i = 0; i < 4; ++i) {
        REQUIRE(a.addon("return ui.managed_frame_open('fixture')") == "true");
        r.frames(1);
    }
    CHECK(r.run("return focusCalls == 1") == "true");
    CHECK(a.addon("return paints == 5") == "true");

    // A request that changes the page takes focus again.
    REQUIRE(r.run("dofile('lib/unit_frames.lua').editor.mode = 'Design'; return true") == "true");
    r.frames(1);
    REQUIRE(a.addon("return ui.managed_frame_open('fixture')") == "true");
    r.frames(1);
    CHECK(r.run(R"lua(
      local E = dofile('lib/unit_frames.lua').editor
      return E.mode == 'Add-on Settings' and focusCalls == 2
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: an add-on's settings page is listed again only when its sections change") {
    SettingsAddonRig a;
    auto& r = a.r;
    r.frames(1);
    REQUIRE(a.addon("return ui.managed_frame_open('fixture')") == "true");
    r.frames(2);
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').editor.mode == 'Add-on Settings'") == "true");

    // The page stays drawn without listing the sections again.
    REQUIRE(r.run("listCalls = 0; return true") == "true");
    r.frames(4);
    CHECK(r.run("return listCalls == 0") == "true");
    CHECK(a.addon("return paints == 6") == "true");

    // Retiring the section is seen without a frame change: the page goes and the manager returns to Design.
    REQUIRE(a.addon("return hs.UI.extensions.Remove(handle)") == "true");
    r.frames(1);
    // Design, legacy, preview and the draft participant are each probed once per registry revision.
    CHECK(r.run("return dofile('lib/unit_frames.lua').editor.mode == 'Design' and listCalls == 4") == "true");
}

TEST_CASE("Unit Frame Manager: new presets preserve each frame's available readouts") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.StagePreset('Player', 'Value Ledger', true))
      for _, frame in ipairs(uf.Frames()) do
        assert(uf.DraftPreset(frame) == 'Value Ledger', frame)
        assert(uf.IsStock(frame), frame)
      end
      local exact = { id = 'health', fraction = 0.8, current = 8000, maximum = 10000 }
      for _, frame in ipairs({'Player', 'Party'}) do
        local cfg = uf.DraftPreview(frame)
        for _, id in ipairs(uf.resources[frame]) do
          assert(uf.Exact(cfg, id) and cfg.bars[id].readoutPlace == 'Value column', frame .. '/' .. id)
          exact.id = id
          assert(uf.Readout(cfg, exact) == '8,000 / 10,000', frame .. '/' .. id)
          assert(uf.Readout(cfg, { id = id, fraction = 0.8 }) == '80%', frame .. '/' .. id)
        end
      end
      for _, frame in ipairs({'Target', 'Extended Targets'}) do
        local cfg = uf.DraftPreview(frame)
        for _, id in ipairs(uf.resources[frame]) do
          local entry = { id = id, fraction = 0.8, value = '137%' }
          assert(not uf.Exact(cfg, id), frame .. '/' .. id)
          assert(uf.Readout(cfg, entry) == (id == 'aggro' and '137%' or '80%'), frame .. '/' .. id)
        end
      end
      local cfg = uf.DraftPreview('Cast')
      assert(cfg.bars.cast.readoutPlace == 'Name row' and cfg.bars.cast.readout == 'Spell and time')
      local cast = dofile('lib/player_cast.lua').Layout(cfg, {name = 'Fixture Song', remaining = 2470, fraction = 0.5}, 160)
      assert(cast.name == 'Fixture Song' and cast.readout == '2.5s' and cast.heading > 0)
      assert(uf.ApplyDraft())
      for _, frame in ipairs(uf.Frames()) do assert(uf.Preset(frame) == 'Value Ledger', frame) end

      assert(uf.StagePreset('Party', 'Twin Rails', true))
      local rails = uf.DraftPreview('Party').bars
      assert(rails.mana.place ~= rails.endurance.place)
      local lanes = {[rails.mana.place] = true, [rails.endurance.place] = true}
      assert(lanes['Left rail'] and lanes['Right rail'])
      for _, frame in ipairs(uf.Frames()) do assert(uf.DraftPreset(frame) == 'Twin Rails', frame) end
      assert(uf.StagePreset('Party', 'Glass', true))
      assert(uf.DraftPreview('Party').bars.health.texture == 'Soft gradient')
      for _, frame in ipairs(uf.Frames()) do assert(uf.DraftPreset(frame) == 'Glass', frame) end
      assert(uf.StagePreset('Party', 'Hailstone Default', true))
      assert(uf.ApplyDraft())
      for _, frame in ipairs(uf.Frames()) do assert(uf.Get(frame) == nil, frame) end
      return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: class tiles, combat strip, and gilded frames apply across the built-in HUD") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      local frames = {'Player', 'Target', 'Party', 'Cast', 'Extended Targets'}
      for _, frame in ipairs(frames) do assert(uf.IsStock(frame), frame) end
      uf.BeginDraft()
      local function stage(preset)
        assert(uf.StagePreset('Party', preset, true), preset)
        for _, frame in ipairs(frames) do assert(uf.DraftPreset(frame) == preset, frame) end
      end
      local function apply(preset)
        assert(uf.ApplyDraft(), preset)
        for _, frame in ipairs(frames) do assert(uf.Preset(frame) == preset, frame) end
      end
      stage('Class Tiles')
      local tiles = uf.DraftPreview('Party').bars.health
      assert(tiles.paint == 'Class' and tiles.readout == 'Percent' and tiles.readoutAlign == 'Center')
      apply('Class Tiles')

      stage('Combat Strip')
      assert(uf.DraftPreview('Party').columns == 5)
      apply('Combat Strip')

      stage('Gilded Frames')
      local gilded = uf.DraftPreview('Party').bars.health
      assert(gilded.texture == 'Soft gradient')
      assert(uf.DraftValue('Party', 'border') == '#b18c50')
      assert(uf.DraftValue('Party', 'health.color') == '#4a83b6')
      assert(uf.DraftPreview('Target').conOutline == false)
      apply('Gilded Frames')

      for _, preset in ipairs(uf.presets) do
        assert(uf.StagePreset('Target', preset, false), preset)
        local target = uf.DraftPreview('Target')
        local tot = target.bars.totHealth
        assert(target.showTot and target.showTotName, preset)
        assert(tot.show == 'When available' and tot.readout == 'Percent', preset)
        if preset ~= 'Hailstone Default' then assert(tot.height >= 12, preset) end
      end
      stage('Hailstone Default')
      apply('Hailstone Default')
      for _, frame in ipairs(frames) do assert(uf.IsStock(frame) and uf.Get(frame) == nil, frame) end
      return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: Compact Vitals fits all available resources in narrow cards") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.EditDraft('Party', 'x', 53))
      assert(uf.StagePreset('Party', 'Compact Vitals', true))
      for _, frame in ipairs(uf.Frames()) do
        local c = uf.DraftPreview(frame)
        assert(uf.IsStock(frame) and c.width <= 244, frame)
        local entries = {}
        for _, id in ipairs(uf.resources[frame]) do
          entries[#entries+1] = {id=id, current=8000, maximum=10000, fraction=0.8, value='137%'}
        end
        local layout = uf.Layout(c, entries)
        assert(#layout.rows == #entries, frame)
        for i, row in ipairs(layout.rows) do
          local a = row.rect
          assert(row.caption and a.x >= 0 and a.x+a.w <= layout.width+0.5 and a.y+a.h <= layout.height, frame)
          for j = 1, i-1 do
            local b = layout.rows[j].rect
            assert(a.x >= b.x+b.w or b.x >= a.x+a.w or a.y >= b.y+b.h or b.y >= a.y+a.h, frame)
          end
          if row.entry.id == 'aggro' then assert(row.caption == '137%') end
        end
        if frame == 'Party' then
          assert(c.width == 160 and layout.height <= 32 and c.showRoles and c.showPet and c.petClick)
          assert(layout.rects.pet.y == layout.rects.mana.y and layout.rects.mana.y == layout.rects.endurance.y)
        elseif frame == 'Player' then
          assert(c.showLevel and c.showClass and c.showXp and c.showAA)
          assert(uf.Readout(c, entries[1]) == '8,000 / 10,000 (80%)')
          assert(uf.Readout(c, entries[2]) == '8,000 / 10,000')
          assert(uf.Readout(c, {id='health',fraction=0.8}) == '80%')
        elseif frame == 'Target' then
          assert(c.showTotName and c.showAggroTop and c.showAuras and c.showAuraTimes)
          assert(c.auraSize >= 22 and layout.rects.aggro.w >= 80)
        elseif frame == 'Extended Targets' then
          assert(layout.rects.aggro.w >= 40)
        elseif frame == 'Cast' then
          local cast = dofile('lib/player_cast.lua').Layout(c, {name='Spell', remaining=2420, fraction=0.3}, 180)
          assert(cast.name == 'Spell' and cast.readout == '2.5s')
        end
      end
      assert(uf.ApplyDraft() and uf.Value('Party','x') == 53)
      for _, frame in ipairs(uf.Frames()) do assert(uf.Preset(frame) == 'Compact Vitals') end
      return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: value columns and adjacent bars use bounded positions") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.StagePreset('Party', 'Value Ledger', false))
      assert(uf.EditDraft('Party', 'mana.hideFull', true))
      assert(uf.EditDraft('Party', 'valueColumnWidth', 50))
      local cfg = uf.DraftPreview('Party')
      local resources = {
        {id = 'health', fraction = 0.8, current = 8000, maximum = 10000},
        {id = 'mana', fraction = 1, current = 1000, maximum = 1000},
        {id = 'endurance', fraction = 0.4, current = 320, maximum = 800},
        {id = 'pet', fraction = 0.5},
      }
      for _, width in ipairs({160, 258}) do
        local layout = uf.Layout(cfg, resources, width)
        assert(layout.valueX > 0 and layout.valueWidth == width / 2 and layout.valueX + layout.valueWidth == width)
        assert(not uf.Readout(cfg, resources[2]))
        for _, entry in ipairs(resources) do
          local bar = assert(layout.rects[entry.id], entry.id)
          assert(bar.x + bar.w <= layout.valueX, entry.id)
          assert(bar.valueX == layout.valueX and bar.valueWidth == layout.valueWidth, entry.id)
        end
      end

      local function edit(id, key, value)
        assert(uf.EditDraft('Party', id .. '.' .. key, value), id .. '/' .. key)
      end
      edit('mana', 'place', 'Top edge')
      edit('endurance', 'place', 'Bottom edge')
      edit('pet', 'place', 'Right rail')
      cfg = uf.DraftPreview('Party')
      local edgeLayout = uf.Layout(cfg, resources, 258)
      local edge = edgeLayout.rects
      assert(edge.mana.x == 0 and edge.mana.y < edge.health.y and edge.mana.y < edge.pet.y)
      assert(edge.endurance.y >= math.max(edge.health.y + edge.health.h, edge.pet.y + edge.pet.h))
      assert(edge.endurance.x == 0 and edge.mana.width == edgeLayout.barWidth and edge.endurance.width == edgeLayout.barWidth)

      edit('mana', 'place', 'Left of health')
      edit('endurance', 'place', 'Right of health')
      edit('pet', 'place', 'Main stack')
      edit('mana', 'hideFull', false)
      edit('mana', 'readoutPlace', 'Left of bar')
      edit('health', 'readoutPlace', 'Fill edge')
      cfg = uf.DraftPreview('Party')
      local side = uf.Layout(cfg, resources, 258).rects
      assert(side.mana.x + side.mana.w <= side.health.x)
      assert(side.endurance.x >= side.health.x + side.health.w)
      assert(side.mana.y < side.health.y + side.health.h and side.mana.y + side.mana.h > side.health.y)
      assert(side.endurance.y < side.health.y + side.health.h and side.endurance.y + side.endurance.h > side.health.y)
      assert(side.mana.valueX + side.mana.valueWidth <= side.mana.x)
      local noHealth = uf.Layout(cfg, { resources[2], resources[3], resources[4] }, 258).rects
      assert(noHealth.health == nil and noHealth.mana.y > noHealth.pet.y and noHealth.endurance.y > noHealth.pet.y)
      return true
    )lua") == "true");
    r.frames(1, [&] {
        CHECK(r.run(R"lua(
          local uf = dofile('lib/unit_frames.lua')
          local cfg = uf.DraftPreview('Party')
          cfg.bars.health.readout = 'Percent'
          local text = ui.DrawText
          local positions = {}
          ui.DrawText = function(x, y, red, green, blue, alpha, value, ...)
            positions[value] = x
            return text(x, y, red, green, blue, alpha, value, ...)
          end
          ui.Begin('Fill edge placement fixture')
          local x, y = ui.GetCursorScreenPos()
          local function draw(fill)
            cfg.bars.health.fill = fill
            for i, fraction in ipairs({0.25, 0.75}) do
              local layout = uf.Layout(cfg, {{id = 'health', fraction = fraction}}, 200)
              uf.Draw(cfg, layout, x, y + 20 * i, 1, 'fixture.' .. i)
            end
            return positions['25%'], positions['75%']
          end
          local ltr25, ltr75 = draw('Left to right')
          positions = {}
          local rtl25, rtl75 = draw('Right to left')
          ui.End()
          ui.DrawText = text
          return ltr75 > ltr25 and rtl75 < rtl25 and ltr25 >= x and rtl25 < x + 200
        )lua") == "true");
    });
}

TEST_CASE("Unit Frame Manager: live layouts reuse geometry and refresh resource rows") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Apply('Party', 'Value Ledger', false))
      assert(uf.Edit('Party', 'mana.readoutPlace', 'Left of bar'))
      assert(uf.Edit('Party', 'mana.hideFull', true))
      assert(uf.Edit('Party', 'order', 'Reverse'))
      local cfg = assert(uf.Get('Party'))
      local resources = {
        {id = 'health', fraction = 0.8, current = 8000, maximum = 10000},
        {id = 'mana', fraction = 0.9, current = 900, maximum = 1000},
        {id = 'endurance', fraction = 0.4, current = 320, maximum = 800},
        {id = 'pet', fraction = 0.5},
      }
      local width = 260
      local layout
      -- LiveLayout keeps the one retained layout (UF.Layout's fourth argument) and lays it out again only when the
      -- bar geometry can have changed.
      local layOut, laidOut = uf.Layout, 0
      uf.Layout = function(...) laidOut = laidOut + 1; return layOut(...) end
      local function draw(reuse)
        local previous, count = layout, laidOut
        layout = uf.LiveLayout(cfg, resources, width, layout)
        assert(previous == nil or layout == previous, "the retained layout is kept")
        assert((laidOut == count) == reuse, reuse and "geometry is reused" or "geometry is laid out again")
        local fresh = layOut(cfg, resources, width)
        assert(layout.height == fresh.height and #layout.rows == #fresh.rows)
        for i, row in ipairs(layout.rows) do
          local expected = fresh.rows[i]
          assert(row.entry == expected.entry and row.caption == expected.caption)
          assert(row.rect ~= nil and row.rect == layout.rects[row.entry.id])
          for key, value in pairs(expected.rect) do assert(row.rect[key] == value) end
          for key, value in pairs(row.rect) do assert(expected.rect[key] == value) end
        end
      end

      draw(false)
      local health = layout.rects.health
      resources[1] = {id = 'health', fraction = 0.2, current = 2000, maximum = 10000}
      draw(true)
      assert(layout.rects.health == health)
      resources[2].fraction, resources[2].current = 1, 1000
      draw(false)
      assert(layout.rects.mana and not layout.rects.mana.valueWidth)
      draw(true)
      resources[4].fraction = nil
      draw(false)
      assert(not layout.rects.pet)
      resources[2], resources[3] = resources[3], resources[2]
      draw(false)
      resources[2].id, resources[3].id = resources[3].id, resources[2].id
      draw(false)
      width = 0
      draw(false)
      width = -5
      draw(true)
      width = 180
      draw(false)
      assert(uf.Edit('Party', 'health.height', 30))
      cfg = assert(uf.Get('Party'))
      draw(false)
      assert(layout.rects.health.h == 30)
      return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: position and color links use the staged source and reject cycles") {
    RolePackRig r("modern", {"player.lua", "target.lua"});
    CHECK(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.EditDraft('Target', 'attach', 'Player'))
      assert(uf.EditDraft('Target', 'x', 16))
      assert(uf.EditDraft('Target', 'y', 8))
      assert(not uf.EditDraft('Player', 'attach', 'Target'))
      assert(uf.IsStock('Target', true) and uf.Position('Target') == nil)
      assert(uf.ApplyDraft())
      assert(uf.IsStock('Target') and uf.Get('Target') == nil)
      local pose = uf.Position('Target')
      assert(pose.attach == 'Player')
      local x, y = uf.AnchorPosition(pose, 200, 80, 1.5, { x = 100, y = 150, w = 300, h = 90 })
      assert(x == 124 and y == 252)
      assert(uf.Move('Target', 25, 12))
      assert(uf.Position('Target').x == 25)
      assert(uf.ResetPosition('Target') and uf.Position('Target') == nil)
      uf.BeginDraft()
      assert(uf.EditDraft('Player', 'background', '#204080'))
      assert(uf.EditDraft('Player', 'width', 360))
      assert(uf.EditDraft('Target', 'linkColors', 'Player'))
      assert(uf.EditDraft('Target', 'attach', 'Player'))
      assert(uf.EditDraft('Target', 'match', true))
      assert(not uf.EditDraft('Player', 'linkColors', 'Target'))
      assert(uf.DraftPreview('Target').background[2] == 64 / 255)
      assert(uf.DraftPreview('Target').width == 360)
      local playerDraft, targetDraft = uf.DraftPreview('Player'), uf.DraftPreview('Target')
      local design, placement = uf.PreviewRevision(), uf.PreviewPositionRevision(true)
      assert(uf.EditDraft('Player', 'x', 32))
      assert(uf.PreviewRevision() == design and uf.PreviewPositionRevision(true) ~= placement)
      assert(uf.DraftPreview('Player') == playerDraft and playerDraft.x == 32)
      assert(uf.DraftPreview('Target') == targetDraft and targetDraft.width == 360)
      assert(uf.StageCopy('Target', 'Party', 'Frame colors'))
      assert(uf.DraftPreview('Party').background[2] == 64 / 255)
      assert(uf.ApplyDraft())
      assert(uf.Get('Target').background[2] == 64 / 255 and uf.Get('Target').width == 360)
      assert(uf.Get('Party').background[2] == 64 / 255)
      local playerStyle, targetStyle = uf.Get('Player'), uf.Get('Target')
      assert(uf.Move('Player', 35, 12))
      assert(uf.Get('Player') == playerStyle and playerStyle.x == 35)
      assert(uf.Get('Target') == targetStyle and targetStyle.width == 360)
      assert(uf.Position('Player').x == 35 and uf.Position('Target').attach == 'Player')
      uf.BeginDraft()
      assert(uf.EditDraft('Player', 'x', 36))
      assert(uf.Move('Player', 37, 12))
      assert(not uf.ApplyDraft() and uf.Position('Player').x == 37 and uf.DraftValue('Player', 'x') == 36)
      return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: moving a preview also moves attached cards without rebuilding them") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        uf.Open('Player')
        assert(uf.EditDraft('Target', 'attach', 'Player'))
        local linked = uf.DraftPreview('Target')
        local anchor, layout = uf.AnchorPosition, uf.Layout
        previewLayouts = 0
        uf.AnchorPosition = function(cfg, w, h, scale, reference)
          if cfg == linked then linkedReferenceX = reference.x end
          return anchor(cfg, w, h, scale, reference)
        end
        uf.Layout = function(...)
          previewLayouts = previewLayouts + 1
          return layout(...)
        end
        return true
    )lua") == "true");
    r.frames(3);
    REQUIRE(r.run(R"lua(
        assert(linkedReferenceX and previewLayouts > 0)
        initialReferenceX, initialLayouts = linkedReferenceX, previewLayouts
        return dofile('lib/unit_frames.lua').EditDraft('Player', 'x', 24)
    )lua") == "true");
    r.frames(2);
    CHECK(r.run("return linkedReferenceX > initialReferenceX and previewLayouts == initialLayouts") == "true");
}

TEST_CASE("Unit Frame Manager: draft paint retains geometry and width follows only matching links") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        uf.Open('Player')
        assert(uf.EditDraft('Player', 'width', 120))
        assert(uf.EditDraft('Party', 'attach', 'Player'))
        assert(uf.EditDraft('Party', 'match', true))
        assert(uf.EditDraft('Party', 'linkColors', 'Player'))
        assert(uf.EditDraft('Target', 'attach', 'Party'))
        assert(uf.EditDraft('Target', 'match', true))
        assert(uf.EditDraft('Target', 'linkColors', 'Party'))
        playerDraft, partyDraft, targetDraft = uf.DraftPreview('Player'), uf.DraftPreview('Party'), uf.DraftPreview('Target')
        castDraft = uf.DraftPreview('Cast')
        previewLayouts, seenLayouts, reusedLayouts = {}, {}, {}
        local layout = uf.Layout
        uf.Layout = function(c, entries, width, geometry)
          local result = layout(c, entries, width, geometry)
          previewLayouts[c] = (previewLayouts[c] or 0) + 1
          if seenLayouts[geometry] then reusedLayouts[c] = true end
          seenLayouts[result] = true
          return result
        end
        return true
    )lua") == "true");
    r.frames(3);
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        assert(previewLayouts[playerDraft] and previewLayouts[partyDraft] and previewLayouts[targetDraft])
        previewLayouts, reusedLayouts = {}, {}
        local paint, fill = partyDraft.background, playerDraft.bars.health.color
        assert(uf.EditDraft('Player', 'background', '#901020'))
        assert(uf.EditDraft('Player', 'health.color', '#301050'))
        assert(uf.EditDraft('Player', 'opacity', 50))
        assert(uf.EditDraft('Player', 'health.opacity', 70))
        assert(uf.EditDraft('Party', 'trackOpacity', 68))
        assert(uf.DraftPreview('Player') == playerDraft and uf.DraftPreview('Party') == partyDraft)
        assert(partyDraft.background == paint and paint[1] == 144 / 255 and targetDraft.background[1] == paint[1])
        assert(playerDraft.bars.health.color == fill and fill[3] == 80 / 255)
        assert(playerDraft.opacity == 50 and playerDraft.bars.health.opacity == 70 and partyDraft.trackOpacity == 68)
        assert(uf.Preview('Player').opacity ~= playerDraft.opacity)
        return true
    )lua") == "true");
    r.frames(2);
    REQUIRE(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        assert(next(previewLayouts) == nil)
        assert(uf.EditDraft('Player', 'width', 144))
        assert(playerDraft.width == 144 and partyDraft.width == 144 and targetDraft.width == 144)
        return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        assert(previewLayouts[playerDraft] and previewLayouts[partyDraft] and previewLayouts[targetDraft])
        assert(reusedLayouts[playerDraft] and reusedLayouts[partyDraft] and reusedLayouts[targetDraft])
        for cfg in pairs(previewLayouts) do
          assert(cfg == playerDraft or cfg == partyDraft or cfg == targetDraft or cfg == castDraft)
        end
        assert(uf.IsStock('Cast', true))
        local stockOpacity = uf.DraftValue('Cast', 'opacity')
        assert(uf.EditDraft('Cast', 'opacity', 47) and not uf.IsStock('Cast', true))
        assert(uf.DraftPreview('Cast') == castDraft and castDraft.opacity == 47)
        assert(uf.EditDraft('Cast', 'opacity', stockOpacity) and uf.IsStock('Cast', true))
        assert(uf.ApplyDraft())
        assert(uf.Get('Target').width == 144 and uf.Get('Target').background[1] == 144 / 255)
        return true
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: cached clipping follows a font face change at the same size") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    CHECK(r.run(R"lua(
        local uf = dofile('lib/unit_frames.lua')
        local realIO, realTextSize = ui.GetIO, ui.CalcTextSize
        local realPushFont, realPopFont = ui.PushFont, ui.PopFont
        local io = setmetatable({fontRevision = 1}, {__index = realIO()})
        local owner, glyphWidth = {}, 5
        ui.GetIO = function() return io end
        ui.CalcTextSize = function(text) return #text * glyphWidth, 13 end
        local function ignoreFont() end
        ui.PushFont, ui.PopFont = ignoreFont, ignoreFont
        local original = uf.Fit(owner, 'name', 'abcdefgh', 30, 3, 1)
        assert(original == 'abc...')
        glyphWidth, io.fontRevision = 6, 2
        local nextFace = uf.Fit(owner, 'name', 'abcdefgh', 30, 3, 1)
        ui.GetIO, ui.CalcTextSize = realIO, realTextSize
        ui.PushFont, ui.PopFont = realPushFont, realPopFont
        return nextFace == 'ab...'
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: assist source and visibility survive preset changes and apply only with the draft") {
    RolePackRig r("modern", {"unit_frame_manager.lua"});
    REQUIRE(r.run(R"lua(
      local uf = dofile("lib/unit_frames.lua")
      uf.Open("Target", "Frame", "Visibility")
      local combo = ui.BeginCombo
      ui.BeginCombo = function(id, caption, ...)
        if id == "##uf-assistSource" then sourceCaption = caption end
        return combo(id, caption, ...)
      end
      return true
    )lua") == "true");
    r.frames(3);
    REQUIRE(r.run(R"lua(
      local uf = dofile("lib/unit_frames.lua")
      assert(sourceCaption == "Auto (raid then group)")
      for _, preset in ipairs(uf.presets) do
        assert(uf.StagePreset("Target", preset))
        local c = uf.DraftPreview("Target")
        assert(c.showAssistMismatch and c.assistSource == "auto", preset)
      end
      assert(uf.EditDraft("Target", "showAssistMismatch", false))
      assert(uf.EditDraft("Target", "assistSource", "raid2"))
      for _, preset in ipairs(uf.presets) do
        assert(uf.StagePreset("Target", preset, true))
        local c = uf.DraftPreview("Target")
        assert(not c.showAssistMismatch and c.assistSource == "raid2", preset)
      end
      assert(uf.StagePreset("Target", "Hailstone Default", true))
      assert(uf.IsStock("Target", true))
      return uf.Preview("Target").assistSource == "auto" and uf.Preview("Target").showAssistMismatch
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
      local uf = dofile("lib/unit_frames.lua")
      assert(sourceCaption == "Raid MA 2" and uf.ApplyDraft())
      assert(uf.Get("Target") == nil)
      local c = uf.Preview("Target")
      return c.assistSource == "raid2" and not c.showAssistMismatch
    )lua") == "true");
}

TEST_CASE("Target HUD: assist mismatch names the confirmed target in both packs and every Modern preset") {
    for (bool modern : {true, false}) {
        CAPTURE(modern);
        RolePackRig r(modern ? "modern" : "gamepad", {modern ? "target.lua" : "hud.lua"});
        auto& conn = r.t.conn;
        net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
        net::PlayerProfile profile;
        profile.name = "Leader";
        profile.expansions = 0x40;
        conn.set_profile_for_test(profile);
        net::GroupUpdateB group;
        group.leader = "Leader";
        group.members.resize(2);
        group.members[0].name = "Leader";
        group.members[1].slot = 1;
        group.members[1].name = "Caller";
        group.members[1].main_assist = 1;
        conn.receive_zone_packet_for_test(net::encode(group));
        auto& world = conn.world_for_test();
        world.player_id = 10;
        world.target_id = 11;
        for (std::uint32_t id : {10u, 11u, 12u}) {
            auto& actor = world.spawns[id];
            actor.id = id;
            actor.name = id == 10 ? "Leader" : id == 11 ? "a_guard01" : "a_shaman02";
            actor.is_npc = id != 10;
            actor.hp_percent = 78;
        }
        const auto confirm = [&](std::uint32_t id) {
            conn.receive_zone_packet_for_test(net::encode_mark_npc(net::Op::SetGroupTarget, {id, 0, ""}));
        };
        r.t.api->show("TargetWindow", true);
        const auto measure = [&](std::string_view scenario) {
            const std::string_view section = modern ? "Lua window Target" : "Lua window HUD Target";
            constexpr int frames = 120;
            r.frames(20);
            auto& bytes = core::frame_sections::current_bytes();
            auto& times = core::frame_sections::current();
            bytes.clear();
            times.clear();
            r.frames(frames);
            const auto matches = [&](const auto& row) { return row.first == section; };
            const auto allocation = std::find_if(bytes.begin(), bytes.end(), matches);
            const auto time = std::find_if(times.begin(), times.end(), matches);
            REQUIRE(allocation != bytes.end());
            REQUIRE(time != times.end());
            MESSAGE(section, " ", scenario, " - ", static_cast<double>(allocation->second) / frames,
                    " B/frame, ", time->second / frames, " ms/frame");
            if (modern) CHECK(allocation->second < 512 * frames);
            bytes.clear();
            times.clear();
        };
        measure("no assist");
        confirm(12);
        measure("off assist");
        auto& tot = world.spawns[13];
        tot.id = 13;
        tot.name = "Corvan";
        tot.hp_percent = 87;
        ByteWriter target_of_target;
        target_of_target.le<std::uint32_t>(13);
        conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::TargetHoTT), target_of_target.take()));
        // A top-anchored frame exposes a jump that the default bottom-aligned layout can hide.
        if (modern) REQUIRE(r.lua->set_setting("hud.pos.TargetWindow", "240,100"));
        REQUIRE(r.run(R"lua(
          local draw = ui.DrawText
          ui.DrawText = function(x, y, red, green, blue, alpha, text, ...)
            if text == "a shaman" then assistY = y end
            if text == "Off assist" or text == "Off assist   |   MA" then warningY = y end
            if text:find("a guard", 1, true) then guardY, guardAlpha = y, ui.GetStyleAlpha() end
            return draw(x, y, red, green, blue, alpha, text, ...)
          end
          local button = ui.InvisibleButton
          ui.InvisibleButton = function(id, ...)
            local pressed = button(id, ...)
            if id == "##tot" or id == "##unitframe.target.totHealth" then
              totHit = {ui.GetItemRect()}
            end
            return pressed
          end
          return true
        )lua") == "true");
        const auto check = [&](bool shown) {
            REQUIRE(r.run("assistY, warningY, guardY, totHit = nil, nil, nil, nil; return true") == "true");
            r.frames(2);
            if (shown)
                CHECK(r.run("return warningY and assistY and guardY and assistY < guardY") == "true");
            else
                CHECK(r.run("return guardY and not warningY and not assistY") == "true");
        };
        const auto check_stable = [&] {
            confirm(12);
            check(true);
            REQUIRE(r.run("offY, offHit = guardY, totHit; return offHit ~= nil") == "true");
            confirm(11);
            check(false);
            CHECK(r.run(R"lua(
              if not totHit or guardY ~= offY then return false end
              for i = 1, 4 do if totHit[i] ~= offHit[i] then return false end end
              return true
            )lua") == "true");
        };
        check_stable();
        confirm(0);
        check(false);

        // Lua doesn't intern long strings. Both packs must return the full previous name to the
        // binding, even if the label is clipped, and release it when the comparison clears.
        auto& named = world.spawns[14];
        named.id = 14;
        named.is_npc = true;
        named.name = "a_wandering_guardian_of_the_frozen_mountain_pass01";
        confirm(14);
        measure("long assist name");
        REQUIRE(r.run(R"lua(
          local read = hs.AssistMismatch
          hs.AssistMismatch = function(source, previous)
            previousAssist = previous
            return read(source, previous)
          end
          return true
        )lua") == "true");
        r.frames(1);
        CHECK(r.run("return previousAssist") == "a wandering guardian of the frozen mountain pass");
        if (!modern) {
            REQUIRE(r.run(R"lua(
              local theme = dofile("lib/theme.lua")
              local fit = theme.fit
              assistFits = 0
              theme.fit = function(text, width)
                if text == previousAssist then assistFits = assistFits + 1 end
                return fit(text, width)
              end
              return true
            )lua") == "true");
            r.frames(2);
            CHECK(r.run("return assistFits") == "0");
            auto& display = ImGui::GetIO().DisplaySize;
            const auto original = display;
            display = ImVec2(1920, 1080);
            r.frames(2);
            display = original;
            CHECK(r.run("return assistFits") == "1");
            confirm(12);
            check(true); // switching directly to another MA target also refits its name
        }
        confirm(0);
        r.frames(2);
        CHECK(r.run("return previousAssist == nil") == "true");
        if (!modern) continue;
        const int presets = std::stoi(r.run("uf = dofile('lib/unit_frames.lua'); return #uf.presets"));
        // A change of assist alone wakes the stock frame when idle fading follows displayed values.
        REQUIRE(r.run(R"lua(
          uf.BeginDraft()
          assert(uf.EditDraft('Target', 'assistSource', 'group'))
          assert(uf.EditDraft('Target', 'fadeMode', 'Custom'))
          assert(uf.EditDraft('Target', 'fadeHover', false))
          assert(uf.EditDraft('Target', 'fadeDelay', 100))
          assert(uf.EditDraft('Target', 'fadeDuration', 0))
          assert(uf.EditDraft('Target', 'fadeOpacity', 25))
          return uf.ApplyDraft() and uf.IsStock('Target')
        )lua") == "true");
        r.frames(10);
        CHECK(r.run("return guardAlpha == 0.25") == "true");
        confirm(12);
        check(true);
        CHECK(r.run("return guardAlpha == 1") == "true");
        r.frames(10);
        CHECK(r.run("return guardAlpha == 0.25") == "true");
        confirm(11);
        check(false);
        CHECK(r.run("return guardAlpha == 1") == "true");
        REQUIRE(r.run("return uf.Edit('Target', 'assistSource', 'auto')") == "true");
        REQUIRE(presets > 1);
        for (int i = 1; i <= presets; ++i) {
            const auto name = r.run(std::format("return uf.presets[{}]", i));
            CAPTURE(name);
            REQUIRE(r.run(std::format("return uf.Apply('Target', uf.presets[{}])", i)) == "true");
            check_stable();
        }
        confirm(12);
        REQUIRE(r.run("return uf.Edit('Target', 'assistSource', 'raid')") == "true");
        check(false);
        REQUIRE(r.run("return uf.Edit('Target', 'assistSource', 'group')") == "true");
        check(true);
        REQUIRE(r.run("return uf.Edit('Target', 'showAssistMismatch', false)") == "true");
        check(false);
    }
}

TEST_CASE("Unit Frame Manager: the stock Target restores con, HP, Target of Target, aggro and effects") {
    RolePackRig r("modern", {"player.lua", "target.lua"});
    net::GameConnectionTestAccess::state(r.t.conn) = net::ConnectionState::InZone;
    net::GameConnectionTestAccess::status(r.t.conn).level = 60;
    auto& world = r.t.conn.world_for_test();
    world.player_id = 10;
    world.target_id = 11;
    auto& player = world.spawns[10];
    player.id = 10;
    player.name = "Lyric";
    player.level = 60;
    auto& target = world.spawns[11];
    target.id = 11;
    target.name = "Sentinel";
    target.incarnation = 1;
    target.level = 55;
    target.is_npc = true;
    target.hp_percent = 100;
    auto& tot = world.spawns[12];
    tot.id = 12;
    tot.name = "Corvan";
    tot.hp_percent = 87;
    ByteWriter target_of_target;
    target_of_target.le<std::uint32_t>(12);
    r.t.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::TargetHoTT), target_of_target.take()));
    r.t.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{0, 11}));
    net::AggroUpdate aggro;
    aggro.secondary_id = 12;
    aggro.entries = {{net::kAggroPlayer, 63}, {net::kAggroSecondary, 89}};
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));

    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "6702"}, {1, "Fixture Effect"}})) == 1);
    r.t.conn.set_spell_table_for_test(table);
    auto& spells = net::GameConnectionTestAccess::spells(r.t.conn);
    spells.target_buffs_entity = 11;
    game::BuffSlot effect;
    effect.spell = 6702;
    spells.target_buffs.emplace_back(0, effect);
    r.t.api->show("PlayerWindow", true);
    r.t.api->show("TargetWindow", true);

    REQUIRE(r.run(R"lua(
      local load = dofile
      targetTrace = {}
      dofile = function(path)
        local T = load(path)
        if path == 'lib/theme.lua' then
          local text, bar, hit = T.Text, T.Bar, T.Hit
          T.Text = function(x, y, value, color, ...)
            if value == 'Sentinel' or value == 'Corvan' or value == '100%' or value == 'Top: Corvan'
                or value == '87%' or value == 'Aggro 137%' or value == 'Target of Target: Corvan' then
              targetTrace[value] = {x, y, color[1], color[2], color[3]}
            end
            return text(x, y, value, color, ...)
          end
          T.Bar = function(key, x, y, right, bottom, scale, fraction, ...)
            if key:match('^target%.') then targetTrace[key] = {x, y, right, bottom, fraction} end
            return bar(key, x, y, right, bottom, scale, fraction, ...)
          end
          T.Hit = function(key, x, y, right, bottom, ...)
            if key == '##tbBuff0' then targetTrace.effect = {x, y, right, bottom} end
            if key == '##unitframe.target.totHealth' then targetTrace.totHit = {x, y, right, bottom} end
            return hit(key, x, y, right, bottom, ...)
          end
        end
        return T
      end
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
      assert(targetTrace.Sentinel and targetTrace.Corvan and targetTrace['100%'] and targetTrace['Top: Corvan'])
      assert(targetTrace['target.hp'][5] == 1 and math.abs(targetTrace['target.tot'][5] - 0.87) < 0.001)
      assert(math.abs(targetTrace['target.aggro'][5] - 0.63) < 0.001)
      assert(targetTrace.effect[2] > targetTrace['target.aggro'][4])
      local conR, conG, conB = hs.UI.windows.ChildColor('TargetWindow', 'A_TargetBoxStaticAnimTop', 'decal')
      assert(conR == targetTrace.Sentinel[3] and conG == targetTrace.Sentinel[4] and conB == targetTrace.Sentinel[5])
      originalTarget = targetTrace
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Apply('Target', 'Aura Rail'))
      assert(uf.Get('Target').showAggroTop)
      targetTrace = {}
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
      assert(targetTrace['Top: Corvan'])
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Edit('Target', 'showAggroTop', false))
      targetTrace = {}
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
      assert(targetTrace['Top: Corvan'] == nil)
      assert(dofile('lib/unit_frames.lua').Apply('Target', 'Value Ledger'))
      targetTrace = {}
      return true
    )lua") == "true");
    net::AggroUpdate ledger_aggro;
    ledger_aggro.entries = {{net::kAggroPlayer, 137}};
    r.t.conn.receive_zone_packet_for_test(net::encode(ledger_aggro));
    r.frames(2);
    CHECK(r.run(R"lua(
      assert(targetTrace['Top: Corvan'] and targetTrace['Aggro 137%'])
      assert(targetTrace['100%'] and targetTrace['87%'])
      assert(targetTrace['Aggro 137%'][1] == targetTrace['87%'][1])
      return true
    )lua") == "true");

    for (const std::string_view preset : {"Class Blocks", "Aura Rail", "Dark Plates", "Compact Rows", "Focus Outline",
                                        "Value Ledger", "Twin Rails", "Glass", "Class Tiles", "Combat Strip", "Gilded Frames", "Compact Vitals"}) {
        CAPTURE(preset);
        REQUIRE(r.run("assert(dofile('lib/unit_frames.lua').Apply('Target', '" + std::string(preset) +
                      "')); targetTrace = {}; return true") == "true");
        r.frames(2);
        CHECK(r.run(R"lua(
          return targetTrace['Target of Target: Corvan'] and targetTrace['87%'] and targetTrace.totHit ~= nil
        )lua") == "true");
    }

    const auto set_target_toggle = [&](std::string_view key, bool enabled) {
        REQUIRE(r.run(std::format("assert(dofile('lib/unit_frames.lua').Edit('Target', '{}', {})); "
                                  "targetTrace = {{}}; return true", key, enabled ? "true" : "false")) == "true");
        r.frames(2);
    };
    set_target_toggle("showTotName", false);
    CHECK(r.run("return not targetTrace['Target of Target: Corvan'] and targetTrace['87%'] and targetTrace.totHit ~= nil") == "true");
    set_target_toggle("showTotName", true);
    set_target_toggle("showTot", false);
    CHECK(r.run("return not targetTrace['Target of Target: Corvan'] and not targetTrace['87%'] and not targetTrace.totHit") == "true");
    set_target_toggle("showTot", true);
    CHECK(r.run("return targetTrace['Target of Target: Corvan'] and targetTrace['87%'] and targetTrace.totHit ~= nil") == "true");

    REQUIRE(r.run(R"lua(
      assert(dofile('lib/unit_frames.lua').Apply('Target', 'Hailstone Default'))
      targetTrace = {}
      return true
    )lua") == "true");
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));
    r.frames(2);
    CHECK(r.run(R"lua(
      for key, original in pairs(originalTarget) do
        local row = assert(targetTrace[key], key)
        for i, value in ipairs(original) do assert(row[i] == value, key) end
      end
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Get('Target') == nil)
      assert(uf.Edit('Player', 'anchor', 'Top left'))
      assert(uf.Edit('Player', 'x', 200))
      assert(uf.Edit('Player', 'y', 130))
      assert(uf.Edit('Target', 'attach', 'Player'))
      assert(uf.Edit('Target', 'y', 8))
      return uf.IsStock('Target')
    )lua") == "true");
    r.frames(3);
    const auto* pw = ImGui::FindWindowByName("###modern.PlayerWindow");
    const auto* tw = ImGui::FindWindowByName("###modern.TargetWindow");
    REQUIRE(pw);
    REQUIRE(tw);
    // Anchors include the reserved assist row. While empty it is outside the window that takes clicks.
    const auto anchored_y = [&] { return std::stof(r.run("local _, y = ui.managed_frame_rect('Target'); return y")); };
    CHECK(tw->Pos.x == doctest::Approx(pw->Pos.x));
    CHECK(anchored_y() == doctest::Approx(pw->Pos.y + pw->Size.y + 8));
    CHECK(tw->Pos.y == doctest::Approx(anchored_y() + 30));

    const auto addon = r.scratch.path() / "anchored-addon";
    fs::create_directory(addon);
    std::ofstream(addon / "frame.lua") << R"lua(
      assert(ui.managed_frame_register('fixture', {title = 'Attachment Fixture', kind = 'unit'}))
      ui.window('Attachment Fixture', function()
        assert(ui.managed_frame_publish_rect('fixture', 310, 180, 160, 40))
      end)
    )lua";
    r.lua->set_folders({{"plugin:attachment-fixture", addon}});
    r.frames(2);
    REQUIRE(r.run(R"lua(
      fixtureKey = assert(ui.managed_frames()[1]).key
      return dofile('lib/unit_frames.lua').Edit('Target', 'attach', fixtureKey)
    )lua") == "true");
    r.frames(2);
    CHECK(tw->Pos.x == doctest::Approx(310));
    CHECK(anchored_y() == doctest::Approx(228));
    CHECK(tw->Pos.y == doctest::Approx(anchored_y() + 30));
    r.lua->set_folders({});
    r.frames(2);
    CHECK(r.run("return ui.managed_frame_rect(fixtureKey) == nil") == "true");

    // Even the displayed names are identical, but the meter is locked to another actor.
    auto& other = world.spawns[13];
    other.id = 13;
    other.incarnation = 2;
    other.is_npc = true;
    other.name = "Sentinel";
    r.t.conn.receive_zone_packet_for_test(net::encode(net::AggroTargetInfo{13, 11}));
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));
    REQUIRE(r.run("targetTrace = {}; return hs.Label(28) == hs.Label(302)") == "true");
    r.frames(2);
    CHECK(r.run("return targetTrace.Sentinel and not targetTrace['target.aggro']") == "true");
}

TEST_CASE("Modern Group and Pet: each resource has a saved readout mode") {
    RolePackRig r("modern", {"group.lua", "pet.lua"});
    REQUIRE(r.run(R"lua(
      local drawText, beginMenu, endMenu, menuItem = ui.DrawText, ui.BeginMenu, ui.EndMenu, ui.MenuItem
      vitalTexts, vitalMenus, vitalChoices = {}, {}, {}
      local reading = false
      local function row(checked)
        local x0, y0, x1, y1 = ui.GetItemRect()
        return {(x0 + x1) / 2, (y0 + y1) / 2, checked = checked}
      end
      ui.DrawText = function(x, y, red, green, blue, a, text, ...)
        vitalTexts[text] = true
        return drawText(x, y, red, green, blue, a, text, ...)
      end
      ui.BeginMenu = function(label, ...)
        local opened = beginMenu(label, ...)
        if label == 'Member HP' or label == 'Member Mana' or label == 'Member Endurance' or label == 'Pet HP' then
          vitalMenus[label] = row()
          reading = opened
        end
        return opened
      end
      ui.EndMenu = function()
        reading = false
        endMenu()
      end
      ui.MenuItem = function(label, checked, ...)
        local clicked = menuItem(label, checked, ...)
        if reading then vitalChoices[label] = row(checked) end
        return clicked
      end
      return true
    )lua") == "true");
    REQUIRE(r.lua->set_setting("test.pos.GroupWindow", "100,100"));
    REQUIRE(r.lua->set_setting("test.pos.PetInfoWindow", "600,100"));
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    conn.world_for_test().player_id = 10;
    r.group("Leader");

    net::Spawn member;
    member.spawn_id = 20;
    member.name = "Member";
    member.class_ = 2;
    member.race = 1;
    member.hp_percent = 78;
    member.targetable = true;
    conn.receive_zone_packet_for_test(net::encode(member));
    net::Spawn member_pet = member;
    member_pet.spawn_id = 21;
    member_pet.name = "MemberPet";
    member_pet.npc = 1;
    member_pet.is_pet = true;
    member_pet.pet_owner_id = member.spawn_id;
    member_pet.hp_percent = 50;
    conn.receive_zone_packet_for_test(net::encode(member_pet));
    net::Spawn own_pet = member_pet;
    own_pet.spawn_id = 22;
    own_pet.name = "OwnPet";
    own_pet.pet_owner_id = conn.world().player_id;
    own_pet.hp_percent = 90;
    conn.receive_zone_packet_for_test(net::encode(own_pet));
    conn.receive_zone_packet_for_test(net::encode_mob_percent(net::Op::MobManaUpdate, {20, 62}));
    conn.receive_zone_packet_for_test(net::encode_mob_percent(net::Op::MobEnduranceUpdate, {20, 35}));
    REQUIRE(conn.pets().focused == own_pet.spawn_id);
    r.t.api->show("GroupWindow", true);
    r.t.api->show("PetInfoWindow", true);

    auto& io = ImGui::GetIO();
    const auto click = [&](ImGuiMouseButton button) {
        io.AddMouseButtonEvent(button, true);
        r.frames(1);
        io.AddMouseButtonEvent(button, false);
        r.frames(3);
    };
    const auto move_to = [&](const std::string& row) {
        auto* state = r.lua->state();
        const auto code = "local row = assert(" + row + "); return row[1], row[2]";
        REQUIRE(luaL_dostring(state, code.c_str()) == LUA_OK);
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(state, -2)), static_cast<float>(lua_tonumber(state, -1)));
        lua_pop(state, 2);
        r.frames(3);
    };
    const auto choose = [&](const char* window, const char* menu, const char* selected, const char* choice) {
        INFO(menu);
        REQUIRE(r.run("vitalMenus, vitalChoices = {}, {}; return true") == "true");
        const auto* frame = ImGui::FindWindowByName(window);
        REQUIRE(frame);
        io.AddMousePosEvent(frame->Pos.x + 10, frame->Pos.y + 12);
        r.frames(2);
        click(ImGuiMouseButton_Right);
        move_to(std::format("vitalMenus['{}']", menu));
        CHECK(r.run(std::format("return vitalChoices['{}'].checked == true", selected)) == "true");
        move_to(std::format("vitalChoices['{}']", choice));
        click(ImGuiMouseButton_Left);
    };
    const auto draw = [&](const char* expected) {
        REQUIRE(r.run("vitalTexts = {}; return true") == "true");
        r.frames(2);
        const auto seen = r.run("local texts = {}; for text in pairs(vitalTexts) do texts[#texts + 1] = text end; "
                                "table.sort(texts); return table.concat(texts, ', ')");
        CHECK_MESSAGE(r.run(expected) == "true", "Expected: ", std::string(expected), "\nDrawn: ", seen);
    };
    constexpr auto group = "###modern.GroupWindow";
    constexpr auto pet = "###modern.PetInfoWindow";

    draw("local t = vitalTexts; return t['78%'] and t['90%'] and not (t['62%'] or t['35%'] or t['50%'])");
    choose(group, "Member Mana", "None", "Percentage");
    draw("local t = vitalTexts; return t['62%'] and not (t['35%'] or t['50%'] or t['1,250 / 2,000'])");

    choose(group, "Member HP", "Percentage", "Both");
    choose(group, "Member Mana", "Percentage", "Both");
    choose(group, "Member Endurance", "None", "Value");
    choose(group, "Pet HP", "None", "Both");
    choose(pet, "Pet HP", "Percentage", "Value");
    draw("local t = vitalTexts; return t['78%'] and t['62%'] and t['50%'] and not (t['35%'] or t['90%'])");

    conn.receive_zone_packet_for_test(net::encode(net::HailstoneSettings{net::kServerGroupVitals}));
    conn.request_group_vitals();
    conn.receive_zone_packet_for_test(net::encode_group_vitals({
        {member.spawn_id, {7800, 10000}, {1250, 2000}, {700, 2000}},
        {member_pet.spawn_id, {2000, 4000}, {}, {}},
        {own_pet.spawn_id, {1800, 2000}, {}, {}},
    }));
    draw("local t = vitalTexts; return t['7,800 / 10,000'] and t['78%'] and t['1,250 / 2,000'] and t['62%'] "
         "and t['700 / 2,000'] and not t['35%'] and t['2,000 / 4,000'] and t['50%'] and t['1,800 / 2,000'] and not t['90%']");

    r.lua->set_character_settings(r.scratch.path() / "character.txt"); // flush the pack settings
    ui::lua::LuaUi saved({}, r.scratch.path() / "pack.txt");
    CHECK(saved.setting("group.hpDisplay") == "both");
    CHECK(saved.setting("group.manaDisplay") == "both");
    CHECK(saved.setting("group.enduranceDisplay") == "value");
    CHECK(saved.setting("group.petHpDisplay") == "both");
    CHECK(saved.setting("pet.hpDisplay") == "value");
}

TEST_CASE("Unit Frame Manager: Cast visibility controls the stock Player cast row") {
    RolePackRig r("modern", {"player.lua"});
    REQUIRE(r.run(R"lua(
      local load, gauge, label = dofile, hs.Gauge, hs.Label
      dofile = function(path)
        local module = load(path)
        if path == 'lib/hud.lua' then
          local bar, text = module.T.Bar, module.T.Text
          module.T.Bar = function(key, x0, y0, x1, y1, scale, fraction, ...)
            if key == 'player.cast' then castTrackDrawn, castFraction = true, fraction end
            return bar(key, x0, y0, x1, y1, scale, fraction, ...)
          end
          module.T.Text = function(x, y, value, ...)
            if value == 'Pulsing' then drewPulsing = true end
            if value == 'Fixture Song' then drewFixtureSong = true end
            return text(x, y, value, ...)
          end
        end
        return module
      end
      hs.Gauge = function(id, ...)
        if id == 7 then castGaugeRead = true end
        return gauge(id, ...)
      end
      hs.Label = function(id, ...)
        local value, red, green, blue = label(id, ...)
        if id == 134 then castLabel = value end
        return value, red, green, blue
      end
      return true
    )lua") == "true");

    net::PlayerProfile profile;
    profile.name = "Soloist";
    profile.class_ = 8;
    r.t.conn.set_profile_for_test(profile);
    net::GameConnectionTestAccess::state(r.t.conn) = net::ConnectionState::InZone;
    r.t.api->show("PlayerWindow", true);
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "717"}, {1, "Fixture Song"}, {13, "600000"}})) == 1);
    r.t.conn.set_spell_table_for_test(table);
    auto& cast = net::GameConnectionTestAccess::spells(r.t.conn).casting;
    const auto character_settings = r.scratch.path() / "character.txt";
    r.lua->set_character_settings(character_settings);

    const auto draw = [&](const char* expected) {
        REQUIRE(r.run("castTrackDrawn, castFraction, castGaugeRead, castLabel, drewPulsing, drewFixtureSong = nil; "
                      "return true") == "true");
        r.frames(2);
        CHECK(r.run(expected) == "true");
        const auto* frame = ImGui::FindWindowByName("###modern.PlayerWindow");
        REQUIRE(frame);
        REQUIRE(frame->Active);
        return frame->Size.y;
    };
    const auto start_cast = [&] {
        cast.spell = 717;
        cast.eta_ms = net::GameConnection::now_ms() + 300000;
    };
    constexpr auto hidden = "return not castTrackDrawn and not castGaugeRead and castLabel == nil";
    constexpr auto empty = "return castTrackDrawn and (castFraction == nil or castFraction == 0) "
                           "and not castGaugeRead and castLabel == nil";
    constexpr auto active = "return castTrackDrawn and castFraction > 0 and castFraction < 1 "
                            "and castGaugeRead and castLabel == 'Fixture Song'";

    const float idle_height = draw(hidden);
    start_cast();
    const float cast_height = draw(active);
    CHECK(cast_height > idle_height);
    cast = {};
    CHECK(draw(hidden) == idle_height);

    const auto apply_cast = [&](std::string_view key, std::string_view value) {
        REQUIRE(r.run(std::format("local uf = dofile('lib/unit_frames.lua'); "
                                  "assert(uf.EditDraft('Cast', '{}', {})); assert(uf.ApplyDraft()); return true",
                                  key, value)) == "true");
    };

    apply_cast("castMode", "'Always'");
    {
        ui::lua::LuaUi saved({}, r.scratch.path() / "pack.txt");
        saved.set_character_settings(character_settings);
        const auto setting = r.lua->setting("hud.unitFrames.v2");
        CHECK_FALSE(setting.empty());
        CHECK(saved.setting("hud.unitFrames.v2") == setting);
    }
    CHECK(draw(empty) == cast_height);
    start_cast();
    CHECK(draw(active) == cast_height);
    cast = {};
    CHECK(draw(empty) == cast_height);

    apply_cast("castMode", "'Casting'");
    CHECK(draw(hidden) == idle_height);

    cast.spell = 717;
    cast.eta_ms = net::GameConnection::now_ms() - 1;
    cast.song_pulse_start_ms = cast.eta_ms;
    CHECK(r.run("local id, name = hs.UI.character.PulsingSong(); return id == 717 and name == 'Fixture Song'") == "true");
    CHECK(draw(hidden) == idle_height);
    apply_cast("showPulsingSongs", "true");
    CHECK(draw("return castTrackDrawn and castFraction == 1 and drewPulsing and drewFixtureSong "
               "and not castGaugeRead") == cast_height);
    cast = {};
    CHECK(r.run("return hs.UI.character.PulsingSong() == nil") == "true");
    CHECK(draw(hidden) == idle_height);
}

namespace {

constexpr const char* kManagedFrameDrawHook = R"lua(
  unitBars, unitText, unitHits = {}, {}, {}
  local load, text, invisible = dofile, ui.DrawText, ui.InvisibleButton
  local filled, castBar = ui.DrawRectFilled, nil
  dofile = function(path)
    local module = load(path)
    if path == 'lib/theme.lua' then
      local bar = module.Bar
      module.Bar = function(key, x0, y0, x1, y1, scale, fraction, ...)
        local entry = {fraction=fraction, width=(x1-x0)/scale, height=(y1-y0)/scale, fills=0}
        unitBars[key] = entry
        if key == 'cast.player.cast' or key == 'cast.window.cast' then castBar = entry end
        bar(key, x0, y0, x1, y1, scale, fraction, ...)
        castBar = nil
      end
    end
    return module
  end
  ui.DrawRectFilled = function(...)
    if castBar then castBar.fills = castBar.fills + 1 end
    return filled(...)
  end
  ui.DrawText = function(x, y, r, g, b, a, value, ...)
    unitText[#unitText + 1] = tostring(value)
    return text(x, y, r, g, b, a, value, ...)
  end
  ui.InvisibleButton = function(id, ...)
    local hit = invisible(id, ...)
    local x0, y0, x1, y1 = ui.GetItemRect()
    unitHits[id] = {(x0+x1)/2, (y0+y1)/2}
    return hit
  end
  return true
)lua";

void reset_managed_frame_draw(RolePackRig& rig) {
    REQUIRE(rig.run("unitBars, unitText, unitHits = {}, {}, {}; return true") == "true");
    rig.frames(1);
}

void click_managed_frame_row(RolePackRig& rig, const std::string& id, ImGuiMouseButton button) {
    auto* L = rig.lua->state();
    lua_getglobal(L, "unitHits");
    lua_getfield(L, -1, id.c_str());
    CAPTURE(id);
    REQUIRE(lua_istable(L, -1));
    lua_rawgeti(L, -1, 1);
    lua_rawgeti(L, -2, 2);
    const auto x = static_cast<float>(lua_tonumber(L, -2));
    const auto y = static_cast<float>(lua_tonumber(L, -1));
    lua_pop(L, 4);

    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    rig.frames(2);
    io.AddMouseButtonEvent(button, true);
    rig.frames(1);
    io.AddMouseButtonEvent(button, false);
    rig.frames(2);
}

} // namespace

TEST_CASE("Unit Frame Manager: Cast timing follows the live spell and renders in one frame") {
    RolePackRig r("modern", {"player.lua", "cast_window.lua"});
    REQUIRE(r.run(kManagedFrameDrawHook) == "true");
    net::PlayerProfile profile;
    profile.name = "Soloist";
    profile.class_ = 8;
    r.t.conn.set_profile_for_test(profile);
    net::GameConnectionTestAccess::state(r.t.conn) = net::ConnectionState::InZone;
    r.t.api->show("PlayerWindow", true);
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "717"}, {1, "Fixture Song"}, {13, "60000"}})) == 1);
    r.t.conn.set_spell_table_for_test(table);
    auto& cast = net::GameConnectionTestAccess::spells(r.t.conn).casting;
    const auto remaining = [&] { return r.t.api->child_text("CastingWindow", "Hailstone_CastTimeRemaining").value_or(""); };
    const auto start_cast = [&](std::int64_t left_ms) {
        cast.spell = 717;
        cast.eta_ms = net::GameConnection::now_ms() + left_ms;
    };
    const auto interrupt_cast = [&] {
        r.t.conn.receive_zone_packet_for_test(net::encode(net::InterruptCast{r.t.conn.world().player_id, 439, {}}));
        r.t.conn.receive_zone_packet_for_test(net::encode(net::ManaChange{100, 100, 717, 0, 0}));
    };

    reset_managed_frame_draw(r);
    CHECK(remaining().empty());
    CHECK(r.run("return not unitBars['player.cast'] and not unitBars['cast.window.cast']") == "true");
    start_cast(12300);
    const auto ms = remaining();
    REQUIRE_FALSE(ms.empty());
    CHECK(std::stoi(ms) > 0);
    CHECK(std::stoi(ms) <= 12300);
    reset_managed_frame_draw(r);
    CHECK(r.run("return unitBars['player.cast'] ~= nil and not unitBars['cast.window.cast']") == "true");

    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.StagePreset('Player', 'Combat Strip', true))
      assert(uf.EditDraft('Cast', 'cast.texture', 'Hailstone'))
      assert(uf.EditDraft('Cast', 'castMode', 'Always'))
      assert(uf.ApplyDraft())
      return true
    )lua") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.player.cast']
      return bar and bar.fraction > 0 and bar.fraction < 1 and bar.fills == 4
        and not unitBars['player.cast'] and not unitBars['cast.window.cast']
    )lua") == "true");
    interrupt_cast();
    reset_managed_frame_draw(r);
    CHECK(r.run("local bar = unitBars['cast.player.cast']; return bar and bar.fraction == 0 and bar.fills == 1") == "true");

    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Edit('Cast', 'dockMode', 'Detached'))
      return true
    )lua") == "true");
    start_cast(12300);
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.window.cast']
      if not bar or bar.fraction <= 0 or bar.fraction >= 1 or unitBars['cast.player.cast'] or unitBars['player.cast'] then return false end
      for _, value in ipairs(unitText) do
        if value:find('Fixture Song', 1, true) and value:match('%d+%.%ds') then return true end
      end
      return false
    )lua") == "true");

    interrupt_cast();
    reset_managed_frame_draw(r);
    CHECK(remaining().empty());
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.window.cast']
      return bar and bar.fraction == 0 and bar.fills == 1 and not unitBars['cast.player.cast']
    )lua") == "true");
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Cast', 'castMode', 'Casting')") == "true");
    start_cast(12300);
    reset_managed_frame_draw(r);
    interrupt_cast();
    reset_managed_frame_draw(r);
    CHECK(r.run("return not unitBars['cast.window.cast'] and not unitBars['cast.player.cast']") == "true");

    start_cast(54000);
    reset_managed_frame_draw(r);
    CHECK(r.run("local bar = unitBars['cast.window.cast']; return bar and bar.fraction < 0.2 and bar.fills == 4") == "true");

    cast.spell = 717;
    cast.eta_ms = net::GameConnection::now_ms() - 1;
    cast.song_pulse_start_ms = cast.eta_ms;
    reset_managed_frame_draw(r);
    CHECK(r.run("return not unitBars['cast.window.cast'] and not unitBars['cast.player.cast']") == "true");

    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Cast', 'showPulsingSongs', true)") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.window.cast']
      if not bar or bar.fraction ~= 1 or unitBars['cast.player.cast'] or unitBars['player.cast'] then return false end
      for _, value in ipairs(unitText) do
        if value:find('Fixture Song', 1, true) and value:find('Pulsing', 1, true) then return true end
      end
      return false
    )lua") == "true");

    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Cast', 'dockMode', 'Attached')") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.player.cast']
      return bar and bar.fraction == 1 and not unitBars['player.cast'] and not unitBars['cast.window.cast']
    )lua") == "true");

    // Always keeps the empty bar with a preset's Cast too (the preset's own choice is Casting).
    cast = {};
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      uf.BeginDraft()
      assert(uf.StagePreset('Player', 'Combat Strip', true))
      assert(uf.EditDraft('Cast', 'cast.texture', 'Hailstone'))
      assert(uf.EditDraft('Cast', 'castMode', 'Always'))
      assert(uf.ApplyDraft())
      return true
    )lua") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local bar = unitBars['cast.player.cast']
      return bar and bar.fraction == 0 and not unitBars['player.cast'] and not unitBars['cast.window.cast']
    )lua") == "true");
}

TEST_CASE("Unit Frame Manager: Extended Targets preserves server slots, genuine aggro, and row actions") {
    RolePackRig r("modern", {"extendedtarget.lua"});
    REQUIRE(r.run(kManagedFrameDrawHook) == "true");
    const auto spawn = [&](std::uint32_t slot, std::uint32_t id, const std::string& name) {
        ByteWriter w;
        w.le<std::uint32_t>(5);
        w.le<std::uint32_t>(1);
        w.le<std::uint32_t>(slot);
        w.le<std::uint8_t>(1);
        w.le<std::uint32_t>(id);
        w.fixed_string(name, name.size() + 1);
        r.t.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::XTargetResponse), w.take()));
        auto& entry = r.t.conn.world_for_test().spawns[id];
        entry.id = id;
        entry.name = name;
        entry.is_npc = true;
        entry.hp_percent = 80;
    };
    spawn(0, 101, "First gnoll");
    spawn(2, 102, "Third gnoll");
    spawn(4, 103, "Fifth gnoll");
    {
        struct Restore {
            game::Accessibility before = game::accessibility();
            ~Restore() { game::set_accessibility(before); }
        } restore;
        game::Accessibility options;
        options.con_labels = true;
        game::set_accessibility(options);
        net::GameConnectionTestAccess::status(r.t.conn).level = 60;
        r.t.conn.world_for_test().spawns.at(101).level = 100;
        CHECK(r.run("return hs.ChildTooltip('ExtendedTargetWnd','ETW_Gauge0')") == "Red");
        CHECK(r.run("return hs.ChildTooltip('ExtendedTargetWnd','ETW_Gauge1')") == "");
        options.con_labels = false;
        game::set_accessibility(options);
        CHECK(r.run("return hs.ChildTooltip('ExtendedTargetWnd','ETW_Gauge0')") == "");
    }
    net::AggroUpdate aggro;
    aggro.entries = {{net::kAggroPlayer, 99}, {net::kAggroXTarget1, 0}, {net::kAggroXTarget1 + 2, 73}};
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));
    const auto pct = [&](int i) {
        return r.t.api->child_text("ExtendedTargetWnd", "ETW_UnitFrameAggroPct" + std::to_string(i)).value_or("");
    };
    CHECK(pct(0) == "0%");
    CHECK(pct(1).empty());
    CHECK(pct(2) == "73%");
    CHECK(pct(4).empty());
    r.t.api->show("ExtendedTargetWnd", true);
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      assert(uf.Edit('Extended Targets', 'width', 270))
      assert(uf.Edit('Extended Targets', 'visibleRows', 2))
      assert(uf.Edit('Extended Targets', 'keepEmpty', false))
      assert(uf.Edit('Extended Targets', 'aggro.show', 'When available'))
      return true
    )lua") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      return unitHits['##ETW_Gauge0'] and unitHits['##ETW_Gauge2'] and not unitHits['##ETW_Gauge1']
        and unitBars['xt.managed.0.aggro'].fraction == 0
        and math.abs(unitBars['xt.managed.2.aggro'].fraction - .73) < .001
        and not unitBars['xt.managed.4.aggro']
    )lua") == "true");
    const auto* window = ImGui::FindWindowByName("###modern.ExtendedTargetWnd");
    REQUIRE(window);
    const float short_height = window->Size.y;
    CHECK(window->Size.x == doctest::Approx(270.0));
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Extended Targets', 'visibleRows', 3)") == "true");
    reset_managed_frame_draw(r);
    CHECK(window->Size.y > short_height);
    click_managed_frame_row(r, "##ETW_Gauge2", ImGuiMouseButton_Left);
    CHECK(r.t.conn.target() == 102);
    click_managed_frame_row(r, "##ETW_Gauge2", ImGuiMouseButton_Right);
    CHECK(r.t.conn.xtargets().selected == 2);
    CHECK_FALSE(r.t.host.menus.empty());

    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Apply('Extended Targets', 'Value Ledger')") == "true");
    aggro.entries = {{net::kAggroXTarget1 + 2, 137}};
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local values = {}
      for _, value in ipairs(unitText) do values[value] = true end
      return values['80%'] and values['137%'] and not values['99%']
    )lua") == "true");
    REQUIRE(r.run(R"lua(
      local uf = dofile('lib/unit_frames.lua')
      local draw = uf.Draw
      uf.Draw = function(cfg, layout, x, y, scale, prefix, unit)
        if prefix == 'xt.managed.2' then
          currentHealth, currentThreat = nil, nil
          for _, row in ipairs(layout.rows) do
            if row.entry.id == 'health' then currentHealth = row.entry.fraction end
            if row.entry.id == 'aggro' then currentThreat = row.entry.fraction end
          end
        end
        return draw(cfg, layout, x, y, scale, prefix, unit)
      end
      return true
    )lua") == "true");
    aggro.entries = {{net::kAggroXTarget1 + 2, 89}};
    r.t.conn.receive_zone_packet_for_test(net::encode(aggro));
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local values = {}
      for _, value in ipairs(unitText) do values[value] = true end
      return values['89%'] and not values['137%'] and math.abs(currentThreat - .89) < .001
    )lua") == "true");
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Edit('Extended Targets', 'health.show', 'Below full')") == "true");
    r.t.conn.world_for_test().spawns.at(102).hp_percent = 100;
    reset_managed_frame_draw(r);
    CHECK(r.run("return currentHealth == nil") == "true");
    r.t.conn.world_for_test().spawns.at(102).hp_percent = 30;
    reset_managed_frame_draw(r);
    CHECK(r.run("return math.abs(currentHealth - .3) < .001") == "true");
}

TEST_CASE("Modern Player: mana and endurance readouts are independently configurable") {
    RolePackRig r("modern", {"player.lua"});
    REQUIRE(r.run(R"lua(
      local load, beginMenu, endMenu, menuItem, tooltip = dofile, ui.BeginMenu, ui.EndMenu, ui.MenuItem, ui.SetTooltip
      readouts, menuRows, readoutChoices = {}, {}, {}
      local resourceMenu = false
      local function row(checked)
        local x0, y0, x1, y1 = ui.GetItemRect()
        return {(x0 + x1) / 2, (y0 + y1) / 2, checked = checked}
      end
      dofile = function(path)
        local module = load(path)
        if path == 'lib/hud.lua' then
          local bar = module.T.Bar
          module.T.Bar = function(key, x0, y0, x1, y1, scale, fraction, color, opts)
            if key == 'player.mana' or key == 'player.end' then
              readouts[key] = {(x0 + x1) / 2, (y0 + y1) / 2,
                value = opts and opts.text, percent = opts and opts.right}
            end
            return bar(key, x0, y0, x1, y1, scale, fraction, color, opts)
          end
        end
        return module
      end
      ui.BeginMenu = function(label, ...)
        local opened = beginMenu(label, ...)
        if label == 'Mana readout' or label == 'Endurance readout' then
          menuRows[label] = row()
          resourceMenu = opened
        end
        return opened
      end
      ui.EndMenu = function()
        resourceMenu = false
        endMenu()
      end
      ui.MenuItem = function(label, checked, ...)
        local clicked = menuItem(label, checked, ...)
        if resourceMenu then readoutChoices[label] = row(checked) end
        return clicked
      end
      ui.SetTooltip = function(text)
        resourceTooltip = text
        tooltip(text)
      end
      return true
    )lua") == "true");
    REQUIRE(r.lua->set_setting("test.pos.PlayerWindow", "100,100"));
    r.t.api->show("PlayerWindow", true);
    net::PlayerProfile profile;
    profile.name = "Soloist";
    profile.class_ = 2;
    r.t.conn.set_profile_for_test(profile);
    auto& world = r.t.conn.world_for_test();
    world.player_id = 10;
    auto& player = world.spawns[10];
    player.id = 10;
    player.class_id = profile.class_;
    auto& status = r.t.conn.player_status_mut();
    status.mana = 1250;
    status.max_mana = 2000;
    status.endurance = 1500;
    status.max_endurance = 2000;

    auto& io = ImGui::GetIO();
    const auto move_to = [&](const std::string& row) {
        REQUIRE(r.run("return " + row + " ~= nil") == "true");
        auto* state = r.lua->state();
        const std::string code = "local row = " + row + "; return row[1], row[2]";
        REQUIRE(luaL_dostring(state, code.c_str()) == LUA_OK);
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(state, -2)), static_cast<float>(lua_tonumber(state, -1)));
        lua_pop(state, 2);
        r.frames(3);
    };
    const auto draw = [&](const char* expected) {
        REQUIRE(r.run("readouts = {}; return true") == "true");
        r.frames(2);
        CHECK(r.run(expected) == "true");
        const auto* frame = ImGui::FindWindowByName("###modern.PlayerWindow");
        REQUIRE(frame);
        return frame->Size.y;
    };
    const auto choose = [&](const char* menu, const char* selected, const char* choice) {
        REQUIRE(r.run("menuRows, readoutChoices = {}, {}; return true") == "true");
        const auto* frame = ImGui::FindWindowByName("###modern.PlayerWindow");
        REQUIRE(frame);
        io.AddMousePosEvent(frame->Pos.x + 10, frame->Pos.y + 12);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
        r.frames(3);
        move_to(std::format("menuRows['{}']", menu));
        CHECK(r.run(std::format("return readoutChoices['{}'].checked == true", selected)) == "true");
        move_to(std::format("readoutChoices['{}']", choice));
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(2);
    };

    const float default_height = draw(
        "local mana, endurance = readouts['player.mana'], readouts['player.end']; "
        "return not mana.value and not mana.percent and not endurance.value and not endurance.percent");
    move_to("readouts['player.mana']");
    CHECK(r.run("return resourceTooltip == 'Mana 1,250 / 2,000'") == "true");
    move_to("readouts['player.end']");
    CHECK(r.run("return resourceTooltip == 'Endurance 1,500 / 2,000'") == "true");

    choose("Mana readout", "None", "Percentage");
    const float mana_height = draw(
        "local mana, endurance = readouts['player.mana'], readouts['player.end']; "
        "return not mana.value and mana.percent == '62%' and not endurance.value and not endurance.percent");
    CHECK(mana_height > default_height);
    choose("Endurance readout", "None", "Value");
    const float both_height = draw(
        "local mana, endurance = readouts['player.mana'], readouts['player.end']; "
        "return not mana.value and mana.percent == '62%' and endurance.value == '1,500 / 2,000' and not endurance.percent");
    CHECK(both_height > mana_height);

    choose("Mana readout", "Percentage", "Both");
    status.mana = 0;
    CHECK(draw("local mana, endurance = readouts['player.mana'], readouts['player.end']; "
               "return mana.value == '0 / 2,000' and mana.percent == '0%' and endurance.value == '1,500 / 2,000'") ==
          both_height);
    r.lua->set_character_settings(r.scratch.path() / "character.txt"); // flush the shared settings before reopening
    {
        ui::lua::LuaUi saved({}, r.scratch.path() / "pack.txt");
        CHECK(saved.setting("player.manaReadout") == "both");
        CHECK(saved.setting("player.enduranceReadout") == "value");
    }

    profile.class_ = player.class_id = 1;
    r.t.conn.set_profile_for_test(profile);
    status.max_mana = 0;
    draw("return not readouts['player.mana'] and readouts['player.end'].value == '1,500 / 2,000'");
    profile.class_ = player.class_id = 2;
    r.t.conn.set_profile_for_test(profile);
    status.max_mana = 2000;
    r.frames(2);
    choose("Mana readout", "Both", "None");
    CHECK(draw("local mana, endurance = readouts['player.mana'], readouts['player.end']; "
               "return not mana.value and not mana.percent and endurance.value == '1,500 / 2,000'") < both_height);

    status.hp = 1235;
    status.max_hp = 5000;
    status.mana = 1250;
    REQUIRE(r.run(kManagedFrameDrawHook) == "true");
    REQUIRE(r.run("return dofile('lib/unit_frames.lua').Apply('Player', 'Value Ledger')") == "true");
    reset_managed_frame_draw(r);
    CHECK(r.run(R"lua(
      local values = {}
      for _, value in ipairs(unitText) do values[value] = true end
      return values['1,235 / 5,000'] and values['1,250 / 2,000'] and values['1,500 / 2,000']
    )lua") == "true");
}

TEST_CASE("Group role UI packs: the modern Player window's name keeps the frame menu when no role menu opens") {
    RolePackRig r("modern", {"player.lua"});
    REQUIRE(r.run(kTextRectHook) == "true");
    net::PlayerProfile pp;
    pp.name = "Soloist";
    r.t.conn.set_profile_for_test(pp);
    r.t.api->show("PlayerWindow", true);
    REQUIRE(r.run("roleTextPrefix='Soloist';return true") == "true");
    auto& io = ImGui::GetIO();
    r.frames(3);
    const auto name = drawn_text_rect(r);
    REQUIRE(name.size() == 4);
    const ImVec2 at(name[0] + name[2] / 2, name[1] + name[3] / 2);
    const auto right_click = [&](bool alt) {
        // (a left click on empty screen first shuts a popup the last click opened)
        io.AddMousePosEvent(1590, 890);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(1);
        r.t.host.menus.clear();
        REQUIRE(r.run("rolePopups={};return true") == "true");
        io.AddKeyEvent(ImGuiMod_Alt, alt);
        io.AddMousePosEvent(at.x, at.y);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
        r.frames(1);
        io.AddKeyEvent(ImGuiMod_Alt, false);
        r.frames(1);
    };

    // Solo there is no role menu: the click is the frame's, and its layout menu opens as anywhere else on it.
    right_click(false);
    CHECK(r.t.host.menus.empty());
    CHECK(r.run("return rolePopups['##hudmenu'] == true") == "true");

    // In a group the name opens the role menu, and the frame menu stays shut.
    r.group("Soloist");
    r.frames(2);
    right_click(false);
    REQUIRE(r.t.host.menus.size() == 1);
    CHECK(r.t.host.menus[0].rows[0].text == "Soloist");
    CHECK(r.run("return rolePopups['##hudmenu'] == true") == "false");

    // Alt with the right click is the frame's menu, in a group too.
    right_click(true);
    CHECK(r.t.host.menus.empty());
    CHECK(r.run("return rolePopups['##hudmenu'] == true") == "true");
}

TEST_CASE("Gamepad vitals: group and pet readouts use separate interface choices") {
    RolePackRig r("gamepad", {"hud.lua"});
    REQUIRE(r.run(R"lua(
      local draw = ui.DrawText
      vitalTexts = {}
      ui.DrawText = function(x, y, red, green, blue, a, text, ...)
        vitalTexts[text] = true
        return draw(x, y, red, green, blue, a, text, ...)
      end
      local vitals = dofile('lib/vitals.lua')
      local rows = {}
      vitals.addOptions(rows)
      assert(rows[1][2] == 'Percentage' and rows[2][2] == 'None' and rows[5][2] == 'Percentage')
      rows[2][3](1)
      rows[5][3](-1)
      assert(ui.GetSetting('group.manaDisplay') == 'percent' and ui.GetSetting('pet.hpDisplay') == 'none')
      return true
    )lua") == "true");

    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    conn.world_for_test().player_id = 10;
    r.group("Leader");
    net::Spawn member;
    member.spawn_id = 20;
    member.name = "Member";
    member.class_ = 2;
    member.hp_percent = 78;
    conn.receive_zone_packet_for_test(net::encode(member));
    net::Spawn pet = member;
    pet.spawn_id = 22;
    pet.name = "OwnPet";
    pet.npc = 1;
    pet.is_pet = true;
    pet.pet_owner_id = conn.world().player_id;
    pet.hp_percent = 90;
    conn.receive_zone_packet_for_test(net::encode(pet));
    conn.receive_zone_packet_for_test(net::encode_mob_percent(net::Op::MobManaUpdate, {20, 0}));
    conn.receive_zone_packet_for_test(net::encode_mob_percent(net::Op::MobEnduranceUpdate, {20, 35}));
    r.t.api->show("GroupWindow", true);
    r.t.api->show("PetInfoWindow", true);
    r.frames(3);
    CHECK(r.run("local t = vitalTexts; return t['78%'] and t['0%'] and not (t['90%'] or t['35%'])") == "true");

    REQUIRE(r.lua->set_setting("pet.hpDisplay", "both"));
    REQUIRE(r.lua->set_setting("group.enduranceDisplay", "value"));
    conn.receive_zone_packet_for_test(net::encode(net::HailstoneSettings{net::kServerGroupVitals}));
    conn.request_group_vitals();
    conn.receive_zone_packet_for_test(net::encode_group_vitals({
        {member.spawn_id, {7800, 10000}, {0, 2000}, {700, 2000}},
        {pet.spawn_id, {1800, 2000}, {}, {}},
    }));
    REQUIRE(r.run("vitalTexts = {}; return true") == "true");
    r.frames(2);
    CHECK(r.run("local t = vitalTexts; return t['1800 / 2000  90%'] and t['700 / 2000'] and not t['35%']") == "true");
}

TEST_CASE("Group role UI packs: the gamepad HUD player panel takes the mouse only on its name row in a group") {
    RolePackRig r("gamepad", {"hud.lua"});
    net::PlayerProfile pp;
    pp.name = "Soloist";
    r.t.conn.set_profile_for_test(pp);
    r.t.api->show("PlayerWindow", true);
    r.frames(3);
    const auto* panel = ImGui::FindWindowByName("HUD Player");
    REQUIRE(panel);
    CHECK((panel->Flags & ImGuiWindowFlags_NoInputs) != 0);
    const auto* row = ImGui::FindWindowByName("HUD Player Name");
    CHECK((row == nullptr || !row->Active)); // solo the name does nothing, so nothing takes the mouse

    r.group("Soloist");
    r.frames(3);
    panel = ImGui::FindWindowByName("HUD Player");
    REQUIRE(panel);
    CHECK((panel->Flags & ImGuiWindowFlags_NoInputs) != 0);
    row = ImGui::FindWindowByName("HUD Player Name");
    REQUIRE(row);
    REQUIRE(row->Active);
    CHECK(row->Size.y < panel->Size.y / 3);
    CHECK(row->Pos.y >= panel->Pos.y);
    CHECK(row->Pos.y + row->Size.y <= panel->Pos.y + panel->Size.y / 2);

    // Over the gauges (the panel's lower half) no window of the UI takes the mouse; over the name the row does.
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(panel->Pos.x + panel->Size.x / 2, panel->Pos.y + panel->Size.y * 0.75f);
    r.frames(2);
    CHECK(ImGui::GetCurrentContext()->HoveredWindow == nullptr);
    CHECK_FALSE(io.WantCaptureMouse);
    const ImVec2 at(row->Pos.x + 4, row->Pos.y + row->Size.y / 2);
    io.AddMousePosEvent(at.x, at.y);
    r.frames(2);
    CHECK(ImGui::GetCurrentContext()->HoveredWindow == ImGui::FindWindowByName("HUD Player Name"));
    r.t.host.menus.clear();
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    r.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    r.frames(1);
    REQUIRE(r.t.host.menus.size() == 1);
    CHECK(r.t.host.menus[0].rows[0].text == "Soloist");
}

TEST_CASE("Group role UI packs: Y on a gamepad Group window row opens that member's role menu with the pad's focus") {
    RolePackRig r("gamepad", {"group.lua", "menus.lua"});
    // A pad in menu mode; padPress is the button that went down this frame.
    REQUIRE(r.run(R"lua(
      padPress = nil
      hs.gamepad = {
        connected = function() return true end,
        type = function() return 'xbox' end,
        mode = function() return 'menu' end,
        set_mode = function() return 'menu' end,
        pressed = function(b) return b == padPress end,
        down = function(b) return b == padPress end,
        released = function() return false end,
        axis = function() return 0 end,
        glyph = function(b) return string.upper(b) end,
        takes_b = function() end,
        request_focus = function(window) ui.SetWindowFocus(window) end,
      }
      return true
    )lua") == "true");
    r.group("Leader");
    r.frames(1);
    REQUIRE(r.run("GPSTATE.groupOpen = true;return true") == "true");
    r.frames(3);
    auto* window = ImGui::FindWindowByName("Group");
    REQUIRE(window);
    const auto press_y_on = [&](const char* id) {
        r.t.host.menus.clear();
        const ImGuiID item = window->GetID(id);
        const auto focus = [&] {
            ImGui::SetWindowFocus("Group");
            ImGui::SetFocusID(item, window);
        };
        r.frames(1, focus);
        REQUIRE(r.run("padPress='y';return true") == "true");
        r.frames(1, focus);
        REQUIRE(r.run("padPress=nil;return true") == "true");
        r.frames(2);
    };

    press_y_on("##m1");
    REQUIRE(r.t.host.menus.size() == 1);
    CHECK(r.t.host.menus[0].rows[0].text == "Member");
    CHECK(r.t.host.menus[0].rows[1].enabled); // the leader may give roles
    CHECK(r.t.conn.world().target_id == 0);   // Y is not A: the member is not targeted
    // menus.lua draws it with the pad's focus, so A and the D-pad work it as any game menu
    const auto* menu = ImGui::FindWindowByName("##gamemenu1");
    REQUIRE(menu);
    CHECK(menu->Active);
    REQUIRE(ImGui::GetCurrentContext()->NavWindow);
    CHECK(ImGui::GetCurrentContext()->NavWindow->RootWindow == menu);

    r.t.host.get_option = [](std::string_view key) { return key == "group_indicators" ? 1 : 0; };
    press_y_on("##m1");
    REQUIRE(r.t.host.menus.size() == 1);
    REQUIRE(r.t.host.menus[0].rows.size() == 6);
    CHECK(r.t.host.menus[0].rows[1].text == "Show offscreen arrow");
    REQUIRE(r.t.api->menu_click(0, 1));
    r.frames(2);
    CHECK(r.t.host.group_indicator_pins.pinned("Member"));
    CHECK(r.t.conn.world().target_id == 0);

    // The player's own row (first in a group) opens the player's role menu.
    press_y_on("##self");
    REQUIRE(r.t.host.menus.size() == 1);
    CHECK(r.t.host.menus[0].rows[0].text == "Leader");
}

TEST_CASE("Group role menus: a server update while open preserves the displayed toggle intent") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    Harness t(rig.game);
    t.host.conn = &rig.conn;
    net::GroupUpdateB group;
    group.leader = "Gennro";
    net::GroupUpdateMember self;
    self.name = "Gennro";
    self.slot = 0;
    group.members.push_back(self);
    net::GroupUpdateMember member;
    member.name = "Tank";
    member.slot = 1;
    group.members.push_back(member);
    rig.server.zone.send_reliable(net::encode(group));
    REQUIRE(rig.until([&] { return rig.conn.group().count() == 2; }));
    auto sent_roles = [&] {
        std::vector<net::GroupRole> roles;
        for (const auto& packet : rig.server.zone_log)
            if (packet.opcode == net::to_wire(net::Op::GroupRoles))
                if (auto role = net::decode_group_role(packet)) roles.push_back(*role);
        return roles;
    };

    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK_FALSE(t.host.menus[0].rows[2].check); // Main Assist was unchecked when the menu opened
    net::GroupRole change;
    change.member = "Tank";
    change.leader = "Gennro";
    change.role = 2;
    change.on = 1;
    rig.server.zone.send_reliable(net::encode_group_role(change));
    REQUIRE(rig.until([&] { return rig.conn.group().slots[1].main_assist; }));
    REQUIRE(t.api->menu_click(0, 2));
    REQUIRE(rig.until([&] { return sent_roles().size() == 1; }));
    CHECK(sent_roles()[0].member == "Tank");
    CHECK(sent_roles()[0].role == 2);
    CHECK(sent_roles()[0].on == 1); // the stale unchecked menu still requests assignment

    REQUIRE(t.api->click_child("GroupWindow", "Gauge1", "right"));
    CHECK(t.host.menus[0].rows[2].check); // this time the menu offers to clear Main Assist
    change.on = 0;
    rig.server.zone.send_reliable(net::encode_group_role(change));
    REQUIRE(rig.until([&] { return !rig.conn.group().slots[1].main_assist; }));
    REQUIRE(t.api->menu_click(0, 2));
    REQUIRE(rig.until([&] { return sent_roles().size() == 2; }));
    CHECK(sent_roles()[1].on == 0);
    CHECK_FALSE(rig.conn.group().slots[1].main_assist);
}

TEST_CASE("Potion Belt visibility survives camping and returning to the same character") {
    test::ScratchDir game_scratch("ui_potion_belt");
    GameDir game(game_scratch.path());
    net::GameConnection next(game, {});
    Harness t(game);
    const auto file = t.api->layout_file();
    CHECK_FALSE(t.api->shown("PotionBeltWnd"));

    t.api->begin_frame();
    t.conn.set_potion_belt_open(true); // the same visibility flag the key bind changes
    t.api->begin_frame();
    t.api->save_layout();

    t.host.conn = &next;
    t.host.in_game = false; // character select has a new connection
    t.api->begin_frame();
    t.api->load_layout(t.dir / "defaults.ini", file, {});
    REQUIRE(t.api->shown("PotionBeltWnd"));

    t.host.in_game = true;
    t.api->show("PotionBeltWnd", false);
    t.api->save_layout(); // camp immediately after closing, before the next UI frame
    IniFile saved;
    REQUIRE(saved.load(file));
    CHECK(saved.get("PotionBeltWnd", "Show") == std::optional<std::string>("0"));
}

TEST_CASE("OP_PotionBelt: the right button held") {
    auto p = net::encode_potion_belt_hold(2, true);
    REQUIRE(p.data.size() == 12);
    std::uint32_t v[3];
    std::memcpy(v, p.data.data(), 12);
    CHECK(v[0] == 3);
    CHECK(v[1] == 2);
    CHECK(v[2] == 2);
}

TEST_CASE("OP_Bandolier: the right button held on a set's slot") {
    auto p = net::encode_bandolier_hold(5, 3, true);
    REQUIRE(p.data.size() == 12);
    std::uint32_t action = 0, flags = 0;
    std::memcpy(&action, p.data.data(), 4);
    std::memcpy(&flags, p.data.data() + 8, 4);
    CHECK(action == 3);
    CHECK(std::to_integer<int>(p.data[4]) == 5);
    CHECK(std::to_integer<int>(p.data[5]) == 3);
    CHECK(flags == 2);
}

TEST_CASE("Respawn window: the options, the default row and Select") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    clock.hold();
    Harness t(rig.game);
    t.host.conn = &rig.conn;
    auto& c = rig.conn;
    CHECK_FALSE(t.api->shown("RespawnWnd"));
    c.receive_zone_packet_for_test(respawn_packet());
    REQUIRE(t.api->shown("RespawnWnd"));
    CHECK(c.respawn_window()->options.size() == 2);
    auto markers = t.api->list_texts("RespawnWnd", "OptionsList");
    REQUIRE(markers.size() == 2);
    CHECK(markers[0] == "*"); // the default option
    CHECK(markers[1] == "r"); // the final byte set (Handle_OP_RespawnWindow's marker); on EQEmu: unavailable
    clock.advance(std::chrono::milliseconds(1)); // Select: older than the delay (0)
    CHECK(c.respawn_ready());
    CHECK(t.api->click_list("RespawnWnd", "OptionsList", 1, 0));
    CHECK(t.api->child_state("RespawnWnd", "SelectButton") == false);
    CHECK(t.api->click_child("RespawnWnd", "SelectButton"));
    CHECK_FALSE(c.respawn_chosen());
    // A server refresh makes the same row available without inventing a kind from the validity flag.
    c.receive_zone_packet_for_test(respawn_packet(0));
    markers = t.api->list_texts("RespawnWnd", "OptionsList");
    REQUIRE(markers.size() == 2);
    CHECK(markers[1].empty());
    clock.advance(std::chrono::milliseconds(1));
    CHECK(t.api->child_state("RespawnWnd", "SelectButton") == true);
    CHECK(t.api->click_child("RespawnWnd", "SelectButton"));
    CHECK(c.respawn_chosen());
    CHECK(t.api->child_state("RespawnWnd", "SelectButton") == false);
    CHECK(t.api->child_state("RespawnWnd", "OptionsList") == false);
}

TEST_CASE("Respawn window: a new session restores the server default without an intervening UI frame") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    clock.hold();
    Harness t(rig.game);
    t.host.conn = &rig.conn;
    auto& c = rig.conn;
    c.receive_zone_packet_for_test(respawn_packet());
    REQUIRE(c.respawn_window());
    const auto first_session = c.respawn_session();
    CHECK(t.api->click_list("RespawnWnd", "OptionsList", 1, 0));
    clock.advance(std::chrono::milliseconds(1));
    CHECK(t.api->child_state("RespawnWnd", "SelectButton") == false); // unavailable choice inspected

    net::ZonePlayerToBind bind;
    bind.zone_id = 2;
    bind.zone_name = "Bind destination";
    c.receive_zone_packet_for_test(net::encode(bind));
    REQUIRE_FALSE(c.respawn_window());
    c.receive_zone_packet_for_test(net::encode(test::make_spawn("Gennro", 60, 0, 1, 0, 0, 0)));
    net::Death death;
    death.spawn_id = death.corpse_id = 60;
    death.damage = 5000;
    c.receive_zone_packet_for_test(net::encode(death));
    // Both packets arrive before the UI can observe the closed window and run its per-frame cleanup.
    c.receive_zone_packet_for_test(respawn_packet());
    REQUIRE(c.respawn_window());
    CHECK(c.respawn_session() != first_session);
    clock.advance(std::chrono::milliseconds(1));
    CHECK(t.api->child_state("RespawnWnd", "SelectButton") == true); // new default is the available bind
    CHECK(t.api->click_child("RespawnWnd", "SelectButton"));
    CHECK(c.respawn_chosen());
}

TEST_CASE("Respawn window: an accepted resurrection enables its line and leaves the selection") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), std::move(options));
    REQUIRE(rig.to_zone());
    clock.hold();
    Harness t(rig.game);
    t.host.conn = &rig.conn; // the live mock connection outlives this UI harness
    auto& c = rig.conn;
    std::unique_ptr<lua_State, decltype(&lua_close)> L(luaL_newstate(), &lua_close);
    REQUIRE(L);
    luaL_openlibs(L.get());
    lua_newtable(L.get());
    t.api->register_functions(L.get());
    lua_setglobal(L.get(), "hs");
    auto selected = [&] {
        t.api->begin_frame();
        lua_settop(L.get(), 0);
        const int status = luaL_dostring(L.get(), "return (select(3, hs.ListInfo('RespawnWnd', 'OptionsList')))");
        CHECK(status == LUA_OK);
        if (status != LUA_OK || !lua_isinteger(L.get(), -1)) return -2;
        return static_cast<int>(lua_tointeger(L.get(), -1));
    };
    // The row's marker cell and its texts.disabled, as a pack reads them.
    auto row = [&](int r) {
        t.api->begin_frame();
        lua_settop(L.get(), 0);
        const std::string code = "local t = hs.ListRow('RespawnWnd', 'OptionsList', " + std::to_string(r) +
                                 ") return t[1] .. (t.disabled and ':disabled' or '')";
        const int status = luaL_dostring(L.get(), code.c_str());
        CHECK(status == LUA_OK);
        return status == LUA_OK && lua_isstring(L.get(), -1) ? std::string(lua_tostring(L.get(), -1)) : std::string("?");
    };
    auto die = [&](std::uint32_t id) {
        net::Death death;
        death.spawn_id = death.corpse_id = id;
        death.killer_id = 101;
        death.damage = 5000;
        c.receive_zone_packet_for_test(net::encode(death));
        c.receive_zone_packet_for_test(respawn_packet());
    };
    auto approve = [&] {
        c.receive_zone_packet_for_test(respawn_rez_offer());
        REQUIRE(c.confirmation());
        c.answer_confirmation(true);
        CHECK_FALSE(c.respawn_chosen());
        CHECK(c.respawn_option_available(1));
    };
    die(c.world().player_id);
    CHECK(selected() == 0);
    CHECK(row(0) == "*");
    CHECK(row(1) == "r:disabled");

    SUBCASE("Yes enables the line, keeps its marker and leaves the server's selection") {
        approve();
        CHECK(selected() == 0); // 0x74e9e0 only enables and recolours lines
        CHECK(row(1) == "r");   // the marker stays; the line is enabled
        clock.advance(std::chrono::milliseconds(10));
        rig.run_for(std::chrono::milliseconds(10));
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::RespawnWindow) == 0);
        CHECK(test::MockEqServer::count(rig.server.zone_log, net::Op::RezzAnswer) == 0);
        c.receive_zone_packet_for_test(respawn_rez_offer(101));
        CHECK(row(1) == "r:disabled"); // a replacement offer needs its own consent
        c.answer_confirmation(true);
        CHECK(selected() == 0);
        CHECK(t.api->click_list("RespawnWnd", "OptionsList", 1, 0));
        CHECK(selected() == 1);
        CHECK(t.api->click_child("RespawnWnd", "SelectButton"));
        CHECK(c.respawn_chosen());
        CHECK_FALSE(c.accepted_hover_rez_option());
        CHECK(selected() == 1); // clearing consent after commit must not move the highlight to bind
        CHECK(t.api->child_state("RespawnWnd", "SelectButton") == false);
        CHECK(t.api->child_state("RespawnWnd", "OptionsList") == false);

        net::ZonePlayerToBind bind;
        bind.zone_id = 2;
        bind.zone_name = "Bind destination";
        c.receive_zone_packet_for_test(net::encode(bind));
        c.receive_zone_packet_for_test(net::encode(test::make_spawn("Gennro", 60, 0, 1, 0, 0, 0)));
        die(60);
        CHECK(selected() == 0); // a new window starts from the server's selection
    }
    SUBCASE("an explicit bind click before Yes keeps bind selected") {
        CHECK(t.api->click_list("RespawnWnd", "OptionsList", 0, 0));
        approve();
        CHECK(selected() == 0);
    }
    SUBCASE("an explicit resurrection click survives replacement but cannot commit without new consent") {
        approve();
        CHECK(t.api->click_list("RespawnWnd", "OptionsList", 1, 0));
        CHECK(selected() == 1);
        c.receive_zone_packet_for_test(respawn_rez_offer(101));
        CHECK(selected() == 1);
        CHECK(t.api->child_state("RespawnWnd", "SelectButton") == false);
        CHECK_FALSE(c.respawn_option_available(1));
        CHECK_FALSE(c.respawn_chosen());
    }
}

TEST_CASE("Tip window: the duel tip, its history and the show options") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game);
    CHECK_FALSE(t.api->shown("TipWindow"));
    CHECK(t.api->activate_tip(26));
    CHECK(t.api->shown("TipWindow"));
    CHECK(t.api->click_child("TipWindow", "CloseButton"));
    CHECK_FALSE(t.api->shown("TipWindow"));
    CHECK(t.api->activate_tip(31));
    CHECK(t.api->click_child("TipWindow", "NoShowThisButton")); // death tip off
    CHECK(t.api->click_child("TipWindow", "CloseButton"));
    CHECK_FALSE(t.api->activate_tip(31));
    CHECK(t.api->activate_tip(26));
    CHECK(t.api->click_child("TipWindow", "NoShowButton")); // no tips at all
    CHECK_FALSE(t.api->activate_tip(26));
    CHECK_FALSE(t.api->activate_tip(0x5b));
}

TEST_CASE("Social editor: 0x758bb0 fills it, a colour button, Clear, Accept writes the social") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game);
    game::HotButtonStore store;
    t.host.hot_buttons = &store;
    game::Social& s = store.social(13); // page 2, button 2
    s.name = "Wave";
    s.color = 2;
    s.lines[0] = "/wave";
    s.cooldown_length = 5000;
    REQUIRE(t.host.open_social_editor);
    t.host.open_social_editor(13);
    REQUIRE(t.api->shown("SocialEditWnd"));
    CHECK(t.api->child_text("SocialEditWnd", "SEW_NameInput") == "Wave");
    CHECK(t.api->child_text("SocialEditWnd", "SEW_Line0Input") == "/wave");
    // Nothing reaches the social before Accept.
    CHECK(t.api->set_child_text("SocialEditWnd", "SEW_NameInput", "A name longer than fifteen"));
    CHECK(t.api->set_child_text("SocialEditWnd", "SEW_Line4Input", "/pause 5, /bow"));
    CHECK(s.name == "Wave");
    CHECK(t.api->click_child("SocialEditWnd", "SEW_TC13Button"));
    CHECK(t.api->click_child("SocialEditWnd", "SEW_Accept_Button"));
    CHECK_FALSE(t.api->shown("SocialEditWnd"));
    CHECK(s.name == "A name longer t");
    CHECK(s.lines[0] == "/wave");
    CHECK(s.lines[4] == "/pause 5, /bow");
    CHECK(s.color == 13);
    CHECK(s.cooldown_length == 0);
    // Clear empties the name and the lines; closing without Accept leaves the social as it was.
    t.host.open_social_editor(13);
    CHECK(t.api->click_child("SocialEditWnd", "SEW_Clear_Button"));
    CHECK(t.api->child_text("SocialEditWnd", "SEW_NameInput") == "");
    CHECK(t.api->child_text("SocialEditWnd", "SEW_Line4Input") == "");
    t.api->show("SocialEditWnd", false);
    CHECK(s.name == "A name longer t");
    // The Actions window's socials page: the name in the social's colour, and a right click opens the editor.
    CHECK(app::social_text_color(13) == app::Rgb{240 / 255.0f, 0, 0});
    CHECK(app::social_text_color(20) == app::Rgb{0x60 / 255.0f, 0x60 / 255.0f, 0x60 / 255.0f});
}

TEST_CASE("Hotbutton menu: 0x5536b0's clicks and the rows CHotButton_UpdateContextMenu shows") {
    using A = game::HotButtonMouseAction;
    using M = game::HotButtonMouse;
    game::HotButton empty, social, item, krono, gem;
    social.type = game::HotButtonType::Social;
    item.type = game::HotButtonType::InventorySlot;
    krono.type = game::HotButtonType::KronoSlot;
    gem.type = game::HotButtonType::SpellGem;
    // an empty button's left or quick right click opens the menu, unless something is on the cursor
    CHECK(game::hot_button_mouse(empty, M::LeftClick, false) == A::Menu);
    CHECK(game::hot_button_mouse(empty, M::RightClick, false) == A::Menu);
    CHECK(game::hot_button_mouse(empty, M::LeftClick, true) == A::Drop);
    CHECK(game::hot_button_mouse(empty, M::RightClick, true) == A::RightClick);
    CHECK(game::hot_button_mouse(social, M::LeftClick, false) == A::Press);
    CHECK(game::hot_button_mouse(social, M::RightClick, false) == A::RightClick);
    CHECK(game::hot_button_mouse(item, M::RightClick, false) == A::None);
    CHECK(game::hot_button_mouse(social, M::RightHeld, false) == A::Menu);
    CHECK(game::hot_button_mouse(empty, M::RightHeld, true) == A::Menu);
    auto rows = game::hot_button_menu_rows(empty, false);
    CHECK_FALSE(rows.activate);
    CHECK_FALSE(rows.clear);
    CHECK_FALSE(rows.assign_label);
    CHECK(rows.assign_social);
    CHECK(rows.change_size);
    rows = game::hot_button_menu_rows(krono, false);
    CHECK_FALSE(rows.activate);
    CHECK(rows.consume);
    CHECK(rows.inspect);
    rows = game::hot_button_menu_rows(gem, false);
    CHECK(rows.memorize);
    CHECK_FALSE(rows.unmemorize);
    CHECK_FALSE(rows.inspect);
    CHECK_FALSE(rows.clear_icon);
    gem.icon_type = 3;
    rows = game::hot_button_menu_rows(gem, true);
    CHECK_FALSE(rows.memorize);
    CHECK(rows.unmemorize);
    CHECK(rows.inspect);
    CHECK(rows.clear_icon);
    CHECK_FALSE(game::hot_button_menu_rows(gem, true, false).unmemorize); // no cast spell window

    const GameDir* g = test::game_dir();
    if (!g) return;
    Harness t(*g);
    game::HotButtonStore store;
    t.host.hot_buttons = &store;
    t.host.set_hot_button = [&](int bar, int button, const game::HotButton& b) { store.current(bar, button) = b; };
    int pressed = -1;
    bool mouse = true;
    t.host.press_hot_button = [&](int, int button, bool m) { pressed = button, mouse = m; };
    t.host.hot_button_label = [&](int bar, int button) { return store.current(bar, button).label; };
    // A right click on an empty button: Change Size and Assign Social only.
    store.social(0).name = "Wave";
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button4", "right"));
    REQUIRE(t.host.menus.size() == 1);
    REQUIRE(t.host.menus[0].rows.size() == 2);
    CHECK(t.host.menus[0].rows[0].text == "Change Size");
    CHECK(t.host.menus[0].rows[1].text == "Assign Social");
    CHECK(t.api->menu_click(0, 1)); // Page 1 .. Page 10
    REQUIRE(t.host.menus.size() == 2);
    REQUIRE(t.host.menus[1].rows.size() == 10);
    CHECK(t.host.menus[1].rows[1].text == "Page 2");
    CHECK(t.api->menu_click(1, 0));
    REQUIRE(t.host.menus.size() == 3);
    REQUIRE(t.host.menus[2].rows.size() == 12);
    CHECK(t.host.menus[2].rows[0].text == "Wave");
    CHECK(t.host.menus[2].rows[1].text == "<New Social>");
    // a new social: the button holds it and the social editor opens on it
    CHECK(t.api->menu_click(2, 1));
    CHECK(store.current(0, 3).type == game::HotButtonType::Social);
    CHECK(store.current(0, 3).slot == 1);
    CHECK(t.api->shown("SocialEditWnd"));
    CHECK(t.api->set_child_text("SocialEditWnd", "SEW_NameInput", "Hail"));
    CHECK(t.api->set_child_text("SocialEditWnd", "SEW_Line0Input", "/say Hail, %T"));
    CHECK(t.api->click_child("SocialEditWnd", "SEW_Accept_Button"));
    CHECK(store.social(1).name == "Hail");
    // a held right button on it: Activate, Clear, Change Size, Assign Icon, Assign Label, Assign Social
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button4", "rightheld"));
    REQUIRE(t.host.menus.size() == 1);
    REQUIRE(t.host.menus[0].rows.size() == 6);
    CHECK(t.host.menus[0].rows[0].text == "Activate");
    CHECK(t.host.menus[0].rows[2].text == "Change Size");
    CHECK(t.host.menus[0].rows[3].text == "Assign Icon");
    CHECK(t.host.menus[0].rows[4].text == "Assign Label");
    CHECK(t.api->menu_click(0, 0));
    CHECK(pressed == 3);
    CHECK_FALSE(mouse); // DoHotButton(n, 0)
    // Assign Label on a social renames the social
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button4", "rightheld"));
    CHECK(t.api->menu_click(0, 4));
    REQUIRE(t.host.text_entry);
    CHECK(t.host.text_entry->prompt == "Enter label:");
    CHECK(t.host.text_entry->max_chars == 15);
    t.host.text_entry->done("Greet");
    CHECK(store.social(1).name == "Greet");
    // a left click on it runs it; a quick right click is 0x54fc10's (the social editor again)
    pressed = -1;
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button4", "left"));
    CHECK(pressed == 3);
    CHECK(mouse);
    // Clear empties it
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button4", "rightheld"));
    CHECK(t.api->menu_click(0, 1));
    CHECK(store.current(0, 3).empty());
    // a label for another kind of button goes on the button
    game::HotButton who;
    who.type = game::HotButtonType::MenuButton;
    store.current(0, 5) = who;
    CHECK(t.api->click_hot_button("HotButtonWnd", "HB_Button6", "rightheld"));
    CHECK(t.api->menu_click(0, 4));
    REQUIRE(t.host.text_entry);
    t.host.text_entry->done("Who all");
    CHECK(store.current(0, 5).label == "Who all");
    CHECK(store.current(0, 5).type == game::HotButtonType::MenuButton);
}

TEST_CASE("Hot bar: Change Size, Assign Icon, the bar's menu, its settings and key map") {
    const GameDir* g = test::game_dir();
    if (!g) return;
    Harness t(*g);
    game::HotButtonStore store;
    t.host.hot_buttons = &store;
    t.host.set_hot_button = [&](int bar, int button, const game::HotButton& b) { store.current(bar, button) = b; };
    game::HotButton who;
    who.type = game::HotButtonType::MenuButton;
    store.current(1, 0) = who;
    // Change Size: the bar's CQuantityWnd 40..175 from PercentSize (100); its answer is the bar's PercentSize
    CHECK(t.api->click_hot_button("HotButtonWnd2", "HB_Button1", "rightheld"));
    REQUIRE(t.host.menus.size() == 1);
    CHECK(t.host.menus[0].rows[2].text == "Change Size");
    CHECK(t.api->menu_click(0, 2));
    REQUIRE(t.host.quantity);
    CHECK(t.host.quantity->min == 40);
    CHECK(t.host.quantity->max == 175);
    CHECK(t.host.quantity->slider == 60);
    auto done = std::move(t.host.quantity->done);
    t.host.quantity.reset();
    done(150);
    CHECK(app::hot_bar_settings(1).percent == 150);
    // Assign Icon: the icon selection window on the button's (-1, -1): type Spell (1), icon 0; Item, then Accept
    CHECK(t.api->click_hot_button("HotButtonWnd2", "HB_Button1", "rightheld"));
    CHECK(t.api->menu_click(0, 3));
    REQUIRE(t.api->shown("IconSelectionWnd"));
    CHECK(t.api->child_text("IconSelectionWnd", "ISW_Slot_EditBox") == "0");
    CHECK(t.api->child_text("IconSelectionWnd", "ISW_PageRange_Label") == "Icons: 0 - 49");
    CHECK(t.api->select_combo("IconSelectionWnd", "ISW_Type_Combobox", 0));
    CHECK(t.api->child_text("IconSelectionWnd", "ISW_Slot_EditBox") == "500");
    CHECK(t.api->click_child("IconSelectionWnd", "ISW_PageRight_Button"));
    CHECK(t.api->child_text("IconSelectionWnd", "ISW_PageIndex_Label") == "2");
    CHECK(t.api->click_child("IconSelectionWnd", "ISW_Icon:560"));
    CHECK(t.api->click_child("IconSelectionWnd", "ISW_Accept_Button"));
    CHECK_FALSE(t.api->shown("IconSelectionWnd"));
    CHECK(store.current(1, 0).icon_type == 0);
    CHECK(store.current(1, 0).icon_slot == 560);
    CHECK(store.current(1, 0).type == game::HotButtonType::MenuButton);
    // the bar's own menu (a right click on the window)
    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    REQUIRE(t.host.menus.size() == 1);
    const auto& rows = t.host.menus[0].rows;
    REQUIRE(rows.size() == 11);
    CHECK(rows[0].text == "Window");
    CHECK(rows[2].text == "Load hotbutton set");
    CHECK_FALSE(rows[2].enabled); // no sets
    CHECK(rows[3].text == "Save hotbutton set");
    CHECK(rows[5].text == "Clear current hotbuttons");
    CHECK(rows[7].text == "Button Size");
    CHECK(rows[8].text == "Show Key Map");
    CHECK(rows[8].check);
    CHECK(rows[9].text == "Show Spinner");
    CHECK(rows[10].text == "Open New Bar");
    CHECK(rows[10].enabled); // bars 2..10 start hidden
    // Show Spinner off hides the page buttons
    CHECK(t.api->menu_click(0, 9));
    CHECK(t.api->child_shown("HotButtonWnd2", "HB_HorizontalBarPageButtons") == false);
    // Save: a text entry of 1..24 characters
    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    CHECK(t.api->menu_click(0, 3));
    REQUIRE(t.host.text_entry);
    CHECK(t.host.text_entry->prompt == "Enter hotbutton set name:");
    CHECK(t.host.text_entry->min_chars == 1);
    CHECK(t.host.text_entry->max_chars == 24);
    t.host.text_entry.reset();
    // Clear current hotbuttons asks first
    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    CHECK(t.api->menu_click(0, 5));
    REQUIRE(t.host.confirm);
    CHECK(t.host.confirm->text.starts_with("Are you sure you want to clear all"));
    t.host.confirm.reset();
    // Open New Bar shows the first hidden bar
    std::string first_hidden;
    for (int b = 1; b <= 10 && first_hidden.empty(); ++b) {
        std::string screen = b == 1 ? "HotButtonWnd" : "HotButtonWnd" + std::to_string(b);
        if (!t.api->shown(screen)) first_hidden = screen;
    }
    REQUIRE_FALSE(first_hidden.empty());
    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    CHECK(t.api->menu_click(0, 10));
    CHECK(t.api->shown(first_hidden));
}

TEST_CASE("Colour picker: a swatch, then Accept answers the caller") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game);
    std::uint32_t got = 0;
    t.host.pick_color(0x123456, [&](std::uint32_t c) { got = c; });
    REQUIRE(t.api->shown("ColorPickerWnd"));
    CHECK(t.api->click_child("ColorPickerWnd", "CPW_TC12Button"));
    CHECK(t.api->click_child("ColorPickerWnd", "CPW_Accept_Button"));
    CHECK(got == 0xfff07f00u);
    CHECK_FALSE(t.api->shown("ColorPickerWnd"));
}


TEST_CASE("Armor dye previews local edits and saves them with the character's other saved tints") {
    using namespace std::chrono_literals;
    test::ScratchDir profile_dir("armor_dye_profile");
    test::ManualClock clock;
    auto options = test::quick_options();
    options.servers_dir = profile_dir.path();
    options.session.clock = clock.source();
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());

    auto& conn = rig.conn;
    REQUIRE(conn.profile());
    auto profile = *conn.profile();
    profile.equipment_tint.assign(9, 0);
    profile.equipment_tint[game::kSlotChest] = 0xff202030u;
    profile.equipment_tint[game::kSlotArms] = 0xff08090au;
    conn.set_profile_for_test(profile);

    auto& inventory = net::GameConnectionTestAccess::inventory(conn);
    for (const auto slot : {net::kSlotHead, net::kSlotChest, net::kSlotLegs}) {
        REQUIRE(inventory.put(net::ItemSlot::possessions(slot), test::make_item(1000u + static_cast<std::uint32_t>(slot), "Armor", slot)));
    }
    auto bag_slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    auto dye_slot = net::ItemSlot::possessions(net::kSlotGeneral1, 0);
    auto bag = test::make_item(1003, "Bag", bag_slot.slot);
    bag.item_class = 1;
    bag.bag_slots = 4;
    REQUIRE(inventory.put(bag_slot, bag));
    auto dye = test::make_item(net::kPrismaticDye, "Prismatic Dye", dye_slot.slot);
    REQUIRE(inventory.put(dye_slot, dye));
    REQUIRE(inventory.put(net::ItemSlot::possessions(net::kSlotCursor),
                          test::make_item(net::kPrismaticDye, "Cursor Dye", net::kSlotCursor, 4)));

    const auto own_id = conn.world().player_id;
    auto wear = [&](std::uint8_t slot, std::uint32_t tint) {
        net::WearChange result;
        result.spawn_id = static_cast<std::uint16_t>(own_id);
        result.slot = slot;
        result.tint = tint;
        conn.receive_zone_packet_for_test(net::encode(result));
    };
    wear(game::kSlotHead, 0x00502010u); // The worn item's intrinsic color.
    wear(game::kSlotChest, profile.equipment_tint[game::kSlotChest]);

    Harness t(rig.game, options);
    t.host.conn = &conn;
    constexpr auto window = "BodyTintWnd";
    REQUIRE(conn.world().player());
    const auto confirmed = conn.world().player()->appearance;
    CHECK_FALSE(t.host.armor_dye_preview());
    t.host.customization_shown = true;
    REQUIRE(t.api->click_child("InventoryWindow", "IW_Tinting"));
    CHECK_FALSE(t.api->shown(window));
    t.host.customization_shown = false;
    REQUIRE(t.api->click_child("InventoryWindow", "IW_Tinting"));
    REQUIRE(t.api->shown(window));

    auto brush = [&](const char* swatch) {
        REQUIRE(t.api->click_child(window, "TINT_CurBrushBtn"));
        REQUIRE(t.api->click_child("ColorPickerWnd", swatch));
        REQUIRE(t.api->click_child("ColorPickerWnd", "CPW_Accept_Button"));
    };
    CHECK(t.host.armor_dye_preview() == confirmed);
    brush("CPW_TC14Button");
    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    auto preview = t.host.armor_dye_preview();
    REQUIRE(preview);
    CHECK(preview->tint[game::kSlotChest] == 0xff000000u);
    CHECK(conn.world().player()->appearance == confirmed);
    CHECK(conn.profile()->equipment_tint == profile.equipment_tint);
    REQUIRE(t.api->click_child(window, "TINT_ResetBodytTint"));
    CHECK(t.host.armor_dye_preview() == confirmed);

    brush("CPW_TC0Button");
    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    t.api->show(window, false);
    CHECK_FALSE(t.host.armor_dye_preview());
    t.api->show(window, true);
    CHECK(t.host.armor_dye_preview() == confirmed);

    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    ++t.host.zone_entry; // A draft cannot follow the player into the next zone.
    CHECK_FALSE(t.host.armor_dye_preview());
    CHECK_FALSE(t.api->shown(window));
    t.api->show(window, true);

    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    const auto chest_slot = net::ItemSlot::possessions(net::kSlotChest);
    REQUIRE(inventory.at(chest_slot));
    const auto worn_chest = *inventory.at(chest_slot);
    auto other_chest = worn_chest;
    other_chest.serial = "different";
    REQUIRE(inventory.put(chest_slot, other_chest));
    CHECK(t.host.armor_dye_preview() == confirmed);
    REQUIRE(inventory.put(chest_slot, worn_chest));
    CHECK(t.api->child_text(window, "TINT_ReagentsNeeded") == "Reagents Needed: 0");

    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    REQUIRE(t.api->click_child(window, "TINT_LegsBtn"));
    REQUIRE(t.api->click_child(window, "TINT_HandsBtn")); // No gloves equipped.
    CHECK(t.api->child_text(window, "TINT_ReagentsNeeded") == "Reagents Needed: 2");
    CHECK(t.api->child_text(window, "TINT_ReagentsLabel") == "Reagents Available: 1");
    REQUIRE(t.api->click_child(window, "TINT_SaveTint"));
    CHECK_FALSE(conn.armor_dye_pending()); // Direct clicks still require enough vials.
    CHECK(t.api->child_text(window, "TINT_ReagentsNeeded") == "Reagents Needed: 2");
    preview = t.host.armor_dye_preview();
    REQUIRE(preview);
    CHECK(preview->tint[game::kSlotChest] == 0xfff00000u);
    CHECK(preview->tint[game::kSlotLegs] == 0xfff00000u);
    CHECK(preview->tint[game::kSlotHands] == confirmed.tint[game::kSlotHands]);
    CHECK(conn.world().player()->appearance == confirmed);

    dye.max_stack = 20;
    dye.stack_count = 2;
    REQUIRE(inventory.put(dye_slot, dye));
    REQUIRE(t.api->click_child(window, "TINT_SaveTint"));
    CHECK(t.host.armor_dye_preview() == confirmed);
    auto expect_packet = [&](int count, const std::vector<std::uint32_t>& colors) {
        const auto& packets = rig.server.zone_log;
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return test::MockEqServer::count(packets, net::Op::Dye) == count;
        }));
        const auto sent = std::find_if(packets.rbegin(), packets.rend(),
                                      [](const net::AppPacket& p) { return p.opcode == net::to_wire(net::Op::Dye); });
        REQUIRE(sent != packets.rend());
        ByteReader data(sent->data);
        for (const auto tint : colors) CHECK(data.le<std::uint32_t>() == tint);
        CHECK(data.remaining() == 0);
    };
    auto expected = profile.equipment_tint;
    expected[game::kSlotChest] = 0xfff00000u;
    expected[game::kSlotLegs] = 0xfff00000u;
    expect_packet(1, expected);

    // One slot succeeded and the server refused the rest. The wear update confirms only that slot.
    wear(game::kSlotChest, expected[game::kSlotChest]);
    CHECK(conn.profile()->equipment_tint[game::kSlotChest] == expected[game::kSlotChest]);
    CHECK(conn.profile()->equipment_tint[game::kSlotLegs] == 0);
    CHECK(conn.armor_dye_pending());
    CHECK(t.host.armor_dye_preview() == conn.world().player()->appearance);
    brush("CPW_TC2Button");
    REQUIRE(t.api->click_child(window, "TINT_LegsBtn"));
    REQUIRE(t.api->click_child(window, "TINT_SaveTint"));
    CHECK(t.api->child_text(window, "TINT_ReagentsNeeded") == "Reagents Needed: 1");

    clock.hold();
    clock.advance(6s);
    REQUIRE_FALSE(conn.armor_dye_pending());
    REQUIRE(t.api->click_child(window, "TINT_SaveTint"));
    expected[game::kSlotLegs] = 0xff0000f0u;
    expect_packet(2, expected);
    wear(game::kSlotLegs, expected[game::kSlotLegs]);
    CHECK_FALSE(conn.armor_dye_pending());
    CHECK(conn.profile()->equipment_tint == expected);

    // EQEmu drops a wear change whose colour folds to the last one's ((rgb * 17) & 0xff: the same blue byte), so a
    // dye can get no wear change at all. Its empty OP_Dye reply, sent only after every slot was dyed, confirms it.
    brush("CPW_TC14Button");
    REQUIRE(t.api->click_child(window, "TINT_ChestBtn"));
    REQUIRE(t.api->click_child(window, "TINT_SaveTint"));
    expected[game::kSlotChest] = 0xff000000u;
    expect_packet(3, expected);
    REQUIRE(conn.armor_dye_pending());
    conn.receive_zone_packet_for_test(net::AppPacket{net::to_wire(net::Op::Dye), {}});
    CHECK_FALSE(conn.armor_dye_pending());
    CHECK(conn.profile()->equipment_tint == expected);
}

TEST_CASE("Options window: the Colors page saves a user colour to the character's chat.ini, not eqclient.ini") {
    const GameDir* real = test::game_dir();
    if (!real) return;
    // A game folder of its own with the real strings and an eqclient.ini, which must stay as it is.
    hailstone::test::ScratchDir root_scratch("ui_windows_game");
    fs::path root = root_scratch.path();
    fs::create_directories(root);
    if (auto s = real->find("eqstr_us.txt")) fs::copy_file(*s, root / "eqstr_us.txt");
    const std::string eqclient = "[TextColors]\nUser_3_Red=1\nUser_3_Green=2\nUser_3_Blue=3\n";
    { std::ofstream(root / "eqclient.ini", std::ios::binary) << eqclient; }
    {
        GameDir game(root);
        test::seed_defaults(game);
        Harness t(game);
        CHECK(app::default_user_color_rgb(1) == 0xbe28beu);
        CHECK(t.api->click_list("OptionsWindow", "ColorChooseList", 1, 0)); // Tell (user colour 1)
        CHECK(t.api->click_child("OptionsWindow", "UserColorChange"));
        REQUIRE(t.api->shown("ColorPickerWnd"));
        CHECK(t.api->click_child("ColorPickerWnd", "CPW_TC0Button"));
        CHECK(t.api->click_child("ColorPickerWnd", "CPW_Accept_Button"));
        CHECK(app::user_color_rgb(1) == 0xf00000u);
        CHECK(app::user_color_rgb(2) == 0x010203u); // eqclient.ini's, as the default
        IniFile ini;
        REQUIRE(ini.load(t.dir / "chat.ini")); // beside the character's UI ini
        CHECK(ini.get_int("TextColors", "User_2_Red", -1) == 0xf0);
        CHECK(ini.get_int("TextColors", "User_2_Green", -1) == 0);
        std::ifstream in(root / "eqclient.ini", std::ios::binary);
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == eqclient);
    }
    fs::remove_all(root);
}

TEST_CASE("Options window: group indicator colours pick independent RGB values and reset just their palette") {
    test::ScratchDir scratch("ui_windows_group_colors");
    GameDir game(scratch.path());
    Harness t(game);
    static constexpr std::pair<const char*, const char*> colors[] = {
        {"GroupIndicatorColorAbove", "group_indicator_color_above"},
        {"GroupIndicatorColorLevel", "group_indicator_color_level"},
        {"GroupIndicatorColorBelow", "group_indicator_color_below"},
        {"GroupIndicatorColorText", "group_indicator_color_text"},
        {"GroupIndicatorColorPanel", "group_indicator_color_panel"}};
    std::map<std::string, int, std::less<>> options{{"qol_color_label", 0x445566}};
    t.host.find_option = [&](std::string_view key) -> std::optional<int> {
        const auto found = options.find(key);
        return found == options.end() ? std::nullopt : std::optional<int>(found->second);
    };
    t.host.set_option = [&](std::string_view key, int value) { options[std::string(key)] = value; };
    CHECK(t.api->click_child("OptionsWindow", "GroupIndicatorColorAbove")); // no such option yet
    CHECK_FALSE(t.host.color_pick);
    for (const auto& [id, key] : colors) {
        options[key] = 0x112233;
        REQUIRE(t.api->click_child("OptionsWindow", id));
        REQUIRE(t.host.color_pick);
        CHECK(t.host.color_pick->rgb == 0x112233u);
        t.host.color_pick->done(0xff00aa55u);
        CHECK(options[key] == 0x00aa55);
        t.host.color_pick.reset();
    }
    CHECK_FALSE(t.api->click_child("OptionsWindow", "GroupIndicatorColorText", "right"));
    CHECK(t.api->click_child("OptionsWindow", "GroupIndicatorColorUnknown"));
    CHECK_FALSE(t.host.color_pick);
    REQUIRE(t.api->click_child("OptionsWindow", "GroupIndicatorColorDefault"));
    for (const auto& color : colors) CHECK(options[color.second] == -1);
    CHECK(options["qol_color_label"] == 0x445566);
    CHECK(options.size() == 6);
}

TEST_CASE("Options window: the target ring's colour buttons pick a con's colour and put them all back") {
    // No game files needed: an empty folder of its own.
    hailstone::test::ScratchDir root_scratch("ui_windows_ring");
    fs::create_directories(root_scratch.path());
    GameDir game(root_scratch.path());
    Harness t(game);
    std::map<std::string, int, std::less<>> options;
    for (int i = 0; i < 7; ++i) options[std::format("target_ring_color_{}", i)] = 0x112233;
    t.host.find_option = [&](std::string_view o) -> std::optional<int> {
        auto it = options.find(o);
        return it == options.end() ? std::nullopt : std::optional<int>(it->second);
    };
    t.host.set_option = [&](std::string_view o, int v) { options[std::string(o)] = v; };

    CHECK(t.api->click_child("OptionsWindow", "TargetRingColor3"));
    REQUIRE(t.host.color_pick);
    CHECK(t.host.color_pick->rgb == 0x112233u); // starts from the con's colour
    t.host.color_pick->done(0xfff07f00u);
    CHECK(options["target_ring_color_3"] == 0xf07f00); // the alpha byte dropped
    CHECK(options["target_ring_color_2"] == 0x112233);

    t.host.color_pick.reset();
    CHECK(t.api->click_child("OptionsWindow", "TargetRingColor7")); // not a con section: nothing to pick
    CHECK_FALSE(t.host.color_pick);

    CHECK(t.api->click_child("OptionsWindow", "TargetRingColorDefault"));
    for (int i = 0; i < 7; ++i) CHECK(options[std::format("target_ring_color_{}", i)] == -1);
}

TEST_CASE("Extended target window: its context menu (rows, a submenu, an option)") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game);
    REQUIRE(t.api->context_menu("ExtendedTargetWnd", 10, 10));
    REQUIRE(t.host.menus.size() == 1);
    const auto& rows = t.host.menus[0].rows;
    REQUIRE(rows.size() == 35); // no Show Player Aggro Percent without expansion bit 0x40000
    CHECK(rows[1].separator);
    CHECK_FALSE(rows[4].enabled); // Current Target: no target
    // the last row opens the target set submenu
    CHECK(t.api->menu_click(0, static_cast<int>(rows.size()) - 1));
    CHECK(t.host.menus.size() == 2);
    CHECK(t.host.menus[1].rows.size() == 3);
    CHECK_FALSE(t.host.menus[1].rows[0].enabled); // Load target set: no sets saved
    CHECK(t.host.menus[1].rows[1].enabled);       // Save target set
    // Mana Display (row 31) toggles the window's option, on by default (the ctor's +0x4c0)
    CHECK(t.api->context_menu("ExtendedTargetWnd", 10, 10));
    CHECK(t.host.menus[0].rows[31].check);
    CHECK(t.api->menu_click(0, 31));
    CHECK(t.host.menus.empty());
    CHECK(t.api->context_menu("ExtendedTargetWnd", 10, 10));
    CHECK_FALSE(t.host.menus[0].rows[31].check);
}

TEST_CASE("Several pets (a server's plugin's list): the pet window's Pet 2 / Pet 3 gauges and its pet") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game, {});
    // Before a server's list (a stock server) the extra gauges stay hidden.
    CHECK(t.conn.pet_window_extra_pets().empty());

    auto& world = t.conn.world_for_test();
    world.player_id = 10;
    game::Spawn a;
    a.id = 21, a.name = "Nuleketh000", a.hp_percent = 80;
    game::Spawn b;
    b.id = 22, b.name = "Xyllor000", b.hp_percent = 55;
    world.spawns[a.id] = a;
    world.spawns[b.id] = b;
    // The third pet's spawn has not arrived: not on a gauge.
    t.conn.set_pet_list({{21, 13}, {22, 11}, {23, 0}});
    CHECK(t.conn.pets().focused == 21); // the first listed, as nothing was focused
    CHECK(t.conn.pet_window_extra_pets() == std::vector<std::uint32_t>{22});
    CHECK(t.api->child_text("PetInfoWindow", "Pet2HPGauge") == "Xyllor");

    // Another pet in the window (the NMS plugin's /petcycle), only on this side; the gauges follow.
    t.conn.set_window_pet(22);
    CHECK(t.conn.pet_window_extra_pets() == std::vector<std::uint32_t>{21});
    CHECK(t.api->child_text("PetInfoWindow", "Pet2HPGauge") == "Nuleketh");
    t.conn.set_window_pet(23);
    CHECK(t.conn.pet_window_extra_pets() == std::vector<std::uint32_t>{21, 22});
    t.conn.set_window_pet(21);

    // A click on a gauge targets the pet it shows.
    CHECK(t.api->click_child("PetInfoWindow", "Pet2HPGauge"));
    CHECK(t.conn.target() == 22);
}

TEST_CASE("Bazaar Trader wares show imported prices with the stock window hidden") {
    auto config = test::MockConfig::standard();
    test::MockZone zone;
    zone.id = static_cast<std::uint16_t>(game::kBazaarZoneId);
    zone.short_name = "bazaar";
    zone.long_name = "The Bazaar";
    config.zones[zone.id] = zone;
    config.characters.front().zone_id = zone.id;
    test::ScratchDir profile("trader_wares_import");
    auto options = test::quick_options();
    options.servers_dir = profile.path();
    test::Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());

    auto& conn = rig.conn;
    auto& inventory = net::GameConnectionTestAccess::inventory(conn);
    auto bag = test::make_item(17000, "Trader's Satchel", 23);
    bag.item_class = 1;
    bag.bag_type = game::kBagTraderSatchel;
    bag.bag_slots = 8;
    REQUIRE(inventory.put(net::ItemSlot::possessions(23), bag));
    REQUIRE(inventory.put(net::ItemSlot::possessions(24), bag));
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 0), test::make_item(5023, "Fine Steel Sword", 24)));
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 1), test::make_item(6024, "Test Arrows", 24, 4)));

    const auto dir = conn.own_files().dir;
    fs::create_directories(dir);
    IniFile prices;
    prices.set("ItemToSell", "5023", "3500");
    REQUIRE(prices.save(conn.own_files().trader_prices()));
    Harness t(rig.game, options);
    t.host.conn = &conn;
    constexpr auto window = "BazaarWnd";
    constexpr auto wares = "BZW_WaresList";
    t.api->show(window, true);
    REQUIRE(t.api->shown(window));
    REQUIRE(t.api->click_child(window, "BZR_BazaarSlot0"));
    REQUIRE(conn.trader_state().entered_price == 3500);
    t.api->show(window, false);

    prices.set("ItemToSell", "5023", "8000");
    prices.set("ItemToSell", "6024", "203");
    REQUIRE(prices.save(conn.own_files().trader_prices()));
    auto& trader = const_cast<game::TraderState&>(conn.trader_state());
    trader.start_pending = true;
    conn.reload_imported_options(false, false, true, false);
    CHECK(trader.entered_price == 3500);
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderAck2, 12));
    CHECK_FALSE(trader.start_pending);

    conn.reload_imported_options(false, false, true, false);
    CHECK_FALSE(t.api->shown(window));
    CHECK(conn.trader_state().selected == 0);
    CHECK(conn.trader_state().entered_price == 8000);
    const auto rows = t.api->list_rows(window, wares);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0] == std::vector<std::string>{"0", "Fine Steel Sword", "1", "8000", "0", "5023", "2", "0000000000005023"});
    CHECK(rows[1] == std::vector<std::string>{"1", "Test Arrows", "4", "203", "0", "6024", "2", "0000000000006024"});
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), &lua_close);
    REQUIRE(lua);
    lua_newtable(lua.get());
    t.api->register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    REQUIRE(luaL_dostring(lua.get(), R"(
        local count, columns = hs.ListInfo("BazaarWnd", "BZW_WaresList")
        local item = hs.ListRow("BazaarWnd", "BZW_WaresList", 1)
        return count == 2 and columns == 8 and item[1] == "1" and item[4] == "203"
            and item[8] == "0000000000006024"
    )") == LUA_OK);
    CHECK(lua_toboolean(lua.get(), -1));

    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderAck2, 0));
    conn.receive_zone_packet_for_test(net::encode_trader_listing({{trader.slots[0].serial, 8000}}));
    const auto live = t.api->list_rows(window, wares);
    REQUIRE(live.size() == 2);
    CHECK(live[0][4] == "1");
    CHECK(live[1][4] == "0");
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderEnd, 0));

    // A slot with a different item can't inherit the former item's price or selection.
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 0), test::make_item(7060, "Test Staff", 24)));
    const auto remaining = t.api->list_rows(window, wares);
    REQUIRE(remaining.size() == 1);
    CHECK(remaining[0] == rows[1]);
    conn.reload_imported_options(false, false, true, false);
    CHECK(conn.trader_state().selected == -1);
    CHECK(conn.trader_state().entered_price == 0);
}

TEST_CASE("Bazaar Trader keeps distinct saved copy prices and refuses unsafe live edits of matching wares") {
    auto config = test::MockConfig::standard();
    test::MockZone zone;
    zone.id = static_cast<std::uint16_t>(game::kBazaarZoneId);
    zone.short_name = "bazaar";
    zone.long_name = "The Bazaar";
    config.zones[zone.id] = zone;
    config.characters.front().zone_id = zone.id;
    test::ScratchDir profile("trader_instances");
    auto options = test::quick_options();
    options.servers_dir = profile.path();
    test::Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& inventory = net::GameConnectionTestAccess::inventory(conn);
    auto bag = test::make_item(17000, "Trader's Satchel", 24);
    bag.item_class = 1;
    bag.bag_type = game::kBagTraderSatchel;
    bag.bag_slots = 8;
    REQUIRE(inventory.put(net::ItemSlot::possessions(24), bag));
    auto first = test::make_item(5023, "Identical Sword", 24);
    auto second = first;
    first.serial = "A000000000000001";
    second.serial = "a000000000000001";
    const auto first_slot = net::ItemSlot::possessions(24, 0);
    const auto second_slot = net::ItemSlot::possessions(24, 1);
    REQUIRE(inventory.put(first_slot, first));
    REQUIRE(inventory.put(second_slot, second));
    fs::create_directories(conn.own_files().dir);
    const auto file = conn.own_files().trader_prices();
    IniFile prices;
    prices.set("ItemToSell", "5023", "3000");
    REQUIRE(prices.save(file));

    Harness t(rig.game, options);
    t.host.conn = &conn;
    constexpr auto window = "BazaarWnd";
    constexpr auto wares = "BZW_WaresList";
    constexpr auto refresh = "BZW_RefreshWares_Button";
    REQUIRE(t.api->child_state(window, refresh) == true);
    REQUIRE(t.api->click_child(window, refresh));
    CHECK_FALSE(t.api->shown(window));
    REQUIRE(t.api->list_rows(window, wares).size() == 2);
    CHECK(t.api->click_child(window, "BZR_BazaarSlot1"));
    CHECK(conn.trader_state().selected == 0); // the legacy click still groups the copies
    CHECK(t.api->click_list(window, wares, 0, 0));
    conn.trader_enter_price(402);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));
    REQUIRE(t.api->click_list(window, wares, 1, 0));
    CHECK(conn.trader_state().selected == 1);
    CHECK(conn.trader_state().entered_price == 3000);
    conn.trader_enter_price(902);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));

    game::TraderPrices saved;
    saved.load(file);
    CHECK(saved.get(first) == 402);
    CHECK(saved.get(second) == 902);
    REQUIRE(prices.load(file));
    CHECK(prices.get_int("ItemToSell", "5023", 0) == 3000);
    CHECK(t.api->click_child(window, "BZW_Clear_Button"));
    saved.load(file);
    CHECK(saved.get(first) == 402);
    CHECK(saved.get(second) == 0); // a cleared copy doesn't inherit the old stock default
    conn.reload_imported_options(false, false, true, false);
    CHECK(conn.trader_state().selected == 1);
    CHECK(conn.trader_state().entered_price == 0);
    conn.trader_enter_price(902);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));

    // Quiet refresh keeps a selected serial and its draft even when inventory order changes.
    const auto log_size = conn.trader_state().log.size();
    conn.trader_enter_price(903);
    REQUIRE(inventory.swap(first_slot, second_slot));
    REQUIRE(t.api->click_child(window, refresh));
    CHECK(conn.trader_state().log.size() == log_size);
    CHECK(conn.trader_state().selected == 0);
    CHECK(conn.trader_state().entered_price == 903);
    // Lua can click a cached list row between reads. It still names the item in its former slot.
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), &lua_close);
    REQUIRE(lua);
    lua_newtable(lua.get());
    t.api->register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    REQUIRE(luaL_dostring(lua.get(), "return hs.ListClick('BazaarWnd', 'BZW_WaresList', 1, 'left', 0)") == LUA_OK);
    CHECK_FALSE(lua_toboolean(lua.get(), -1));
    CHECK(conn.trader_state().selected == 0);
    auto rows = t.api->list_rows(window, wares);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0][3] == "902");
    CHECK(rows[0][7] == second.serial);
    CHECK(rows[1][3] == "402");
    CHECK(rows[1][7] == first.serial);

    auto& doors = net::GameConnectionTestAccess::doors(conn);
    doors.emplace_back();
    doors.back().id = 1;
    doors.back().type = 0x99;
    conn.set_touching_switch(1);
    REQUIRE(conn.trader_start() == 1);
    CHECK(t.api->child_state(window, refresh) == false);
    CHECK_FALSE(t.api->click_child(window, refresh));
    std::optional<net::TraderBegin> begin;
    REQUIRE(rig.until([&] {
        for (const auto& packet : rig.server.zone_log)
            if (packet.opcode == net::to_wire(net::Op::Trader) && packet.data.size() == net::kTraderBeginSize)
                begin = net::decode_trader_begin(packet);
        return begin.has_value();
    }));
    CHECK(begin->serials[0] == second.serial);
    CHECK(begin->prices[0] == 902);
    CHECK(begin->serials[1] == first.serial);
    CHECK(begin->prices[1] == 402);
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderAck2, 0));
    CHECK(t.api->child_state(window, refresh) == false);
    CHECK_FALSE(t.api->click_child(window, refresh));

    auto list_requests = [&] {
        int total = 0;
        for (const auto& packet : rig.server.zone_log) {
            if (packet.opcode != net::to_wire(net::Op::Trader) || packet.data.size() != 12) continue;
            if (auto msg = net::decode_trader_message(packet); msg && msg->action == net::kTraderListItems) ++total;
        }
        return total;
    };
    REQUIRE(rig.until([&] { return list_requests() == 1; }));
    const auto both_listed = net::encode_trader_listing({{second.serial, 902}, {first.serial, 402}});
    conn.receive_zone_packet_for_test(both_listed);
    REQUIRE(t.api->click_list(window, wares, 0, 0));
    conn.trader_enter_price(492);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));
    CHECK(t.api->click_child(window, "BZW_Clear_Button"));
    CHECK(t.api->click_child(window, "BZW_Remove_Button"));
    REQUIRE(rig.until([&] { return list_requests() > 1; }));
    rig.run_for(std::chrono::milliseconds(175));
    CHECK(std::none_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const auto& packet) {
        return packet.opcode == net::to_wire(net::Op::Trader) && net::decode_trader_price(packet).has_value() &&
               packet.data.size() == net::kTraderPriceSize;
    }));
    REQUIRE(conn.trader_state().slots.size() == 2);
    CHECK(conn.trader_state().slots[0].active);
    CHECK(conn.trader_state().slots[1].active);
    CHECK(conn.trader_state().slots[0].price == 902);
    CHECK(conn.trader_state().slots[1].price == 402);
    saved.load(file);
    CHECK(saved.get(first) == 402);
    CHECK(saved.get(second) == 902);

    // On stock EQEmu, adding an absent serial can insert another row for an
    // already-listed copy, at the absent copy's price.
    for (int i = 1; i < list_requests(); ++i)
        conn.receive_zone_packet_for_test(net::encode_trader_listing({{second.serial, 902}}));
    const int before_add = list_requests();
    REQUIRE_FALSE(conn.trader_state().slots[1].active);
    REQUIRE(conn.trader_state().slots[0].active);
    REQUIRE(t.api->click_list(window, wares, 1, 0));
    CHECK(t.api->click_child(window, "BZW_Add_Button"));
    REQUIRE(rig.until([&] { return list_requests() > before_add; }));
    CHECK(std::none_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const auto& packet) {
        return packet.opcode == net::to_wire(net::Op::Trader) && packet.data.size() == net::kTraderPriceSize;
    }));
    CHECK_FALSE(conn.trader_state().slots[1].active);
    CHECK(conn.trader_state().slots[0].price == 902);
    CHECK(std::any_of(conn.trader_state().log.begin(), conn.trader_state().log.end(), [](const auto& line) {
        return line.text.find("matching copies") != std::string::npos && line.text.find("End Trader") != std::string::npos;
    }));
    conn.trader_end();
    CHECK(t.api->child_state(window, refresh) == false);
    CHECK_FALSE(t.api->click_child(window, refresh));
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderEnd, 0));
    CHECK(t.api->child_state(window, refresh) == true);

    CHECK(t.api->click_child(window, "BZR_BazaarSlot1"));
    CHECK(conn.trader_state().selected == 0);
    conn.trader_enter_price(2500);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));
    saved.load(file);
    CHECK(saved.get(first) == 2500);
    CHECK(saved.get(second) == 2500);
}

TEST_CASE("Bazaar Trader price timeout recovers only on its complete ordered listing reply") {
    using namespace std::chrono_literals;
    auto config = test::MockConfig::standard();
    test::MockZone zone;
    zone.id = static_cast<std::uint16_t>(game::kBazaarZoneId);
    zone.short_name = "bazaar";
    zone.long_name = "The Bazaar";
    config.zones[zone.id] = zone;
    config.characters.front().zone_id = zone.id;
    test::ScratchDir profile("trader_timeout");
    test::ManualClock clock;
    auto options = test::quick_options();
    options.servers_dir = profile.path();
    options.session.clock = clock.source();
    test::Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& inventory = net::GameConnectionTestAccess::inventory(conn);
    auto bag = test::make_item(17000, "Trader's Satchel", 24);
    bag.item_class = 1;
    bag.bag_type = game::kBagTraderSatchel;
    bag.bag_slots = 8;
    REQUIRE(inventory.put(net::ItemSlot::possessions(24), bag));
    auto first = test::make_item(5023, "Sword", 24);
    auto second = test::make_item(5024, "Shield", 24);
    auto third = test::make_item(5025, "Dagger", 24);
    first.serial = "0000000000001111";
    second.serial = "0000000000002222";
    third.serial = "0000000000003333";
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 0), first));
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 1), second));
    REQUIRE(inventory.put(net::ItemSlot::possessions(24, 2), third));
    fs::create_directories(conn.own_files().dir);
    IniFile prices;
    prices.set("ItemToSell", "5023", "400");
    prices.set("ItemToSell", "5024", "900");
    prices.set("ItemToSell", "5025", "1100");
    REQUIRE(prices.save(conn.own_files().trader_prices()));

    Harness t(rig.game, options);
    t.host.conn = &conn;
    constexpr auto window = "BazaarWnd";
    constexpr auto wares = "BZW_WaresList";
    REQUIRE(t.api->click_child(window, "BZW_RefreshWares_Button"));
    REQUIRE(t.api->list_rows(window, wares).size() == 3);
    auto& doors = net::GameConnectionTestAccess::doors(conn);
    doors.emplace_back();
    doors.back().id = 1;
    doors.back().type = 0x99;
    conn.set_touching_switch(1);
    REQUIRE(conn.trader_start() == 1);
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderAck2, 0));

    auto changes = [&] {
        std::vector<net::TraderPrice> found;
        for (const auto& packet : rig.server.zone_log) {
            if (packet.opcode != net::to_wire(net::Op::Trader) || packet.data.size() != net::kTraderPriceSize) continue;
            if (auto change = net::decode_trader_price(packet); change && change->action == net::kTraderPriceUpdate)
                found.push_back(*change);
        }
        return found;
    };
    auto list_requests = [&] {
        return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const auto& packet) {
            if (packet.opcode != net::to_wire(net::Op::Trader) || packet.data.size() != 12) return false;
            const auto msg = net::decode_trader_message(packet);
            return msg && msg->action == net::kTraderListItems;
        });
    };
    auto stock_listing = [](std::initializer_list<std::pair<std::string, std::uint32_t>> entries) {
        // Stock EQEmu zero-pads all 200 decimal serials, including unused slots in an empty reply.
        std::vector<std::pair<std::string, std::uint32_t>> listing(net::kTraderSlots, {"0000000000000000", 0});
        std::copy(entries.begin(), entries.end(), listing.begin());
        return net::encode_trader_listing(listing);
    };
    const auto older_listing = stock_listing({{first.serial, 400}, {second.serial, 900}, {third.serial, 1100}});
    const auto successful_price = stock_listing({{first.serial, 802}, {second.serial, 900}, {third.serial, 1100}});
    REQUIRE(rig.until([&] { return list_requests() == 1; }));
    conn.receive_zone_packet_for_test(older_listing);

    conn.trader_list();
    REQUIRE(rig.until([&] { return list_requests() == 2; }));
    REQUIRE(t.api->click_list(window, wares, 0, 0));
    conn.trader_enter_price(802);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));
    REQUIRE(t.api->click_list(window, wares, 1, 0));
    CHECK(t.api->click_child(window, "BZW_Remove_Button"));
    REQUIRE(t.api->click_list(window, wares, 2, 0));
    conn.trader_enter_price(1111);
    CHECK(t.api->click_child(window, "BZW_SetPrice_Button"));
    REQUIRE(rig.until([&] { return changes().size() == 1; }));
    CHECK(changes()[0].serial == first.serial);
    CHECK(changes()[0].price == 802);

    clock.hold();
    rig.on_step = [&] { clock.advance(2ms); };
    clock.advance(5250ms);
    REQUIRE(rig.until([&] { return list_requests() == 3; }));
    const auto short_listing = net::encode_trader_status(net::kTraderListItems, 0);
    conn.receive_zone_packet_for_test(short_listing);
    conn.receive_zone_packet_for_test(older_listing);
    rig.run_for(175ms);
    CHECK(changes().size() == 1);
    CHECK(conn.trader_state().slots[0].active);
    CHECK(conn.trader_state().slots[0].price == 802);

    SUBCASE("A complete state reply settles the timed-out write") {
        conn.receive_zone_packet_for_test(successful_price);
        CHECK(conn.trader_state().slots[0].price == 802);
    }
    SUBCASE("Stock's all-zero listing is a complete empty reply") {
        conn.receive_zone_packet_for_test(stock_listing({}));
        CHECK_FALSE(conn.trader_state().slots[0].active);
        CHECK_FALSE(conn.trader_state().slots[1].active);
    }
    SUBCASE("The original status can settle its write before a later state reply") {
        conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderPriceUpdate, 3));
        REQUIRE(rig.until([&] { return changes().size() == 2; }));
        conn.receive_zone_packet_for_test(successful_price);
        rig.run_for(175ms);
        CHECK(changes().size() == 2); // This List preceded the second write and cannot settle it.
    }

    REQUIRE(rig.until([&] { return changes().size() == 2; }));
    CHECK(changes()[1].serial == second.serial);
    CHECK(changes()[1].price == 0);
    conn.receive_zone_packet_for_test(net::encode_trader_status(net::kTraderPriceUpdate, 2));
    REQUIRE(rig.until([&] { return changes().size() == 3; }));
    CHECK_FALSE(conn.trader_state().slots[1].active);
    CHECK(changes()[2].serial == third.serial);
    CHECK(changes()[2].price == 1111);
}

TEST_CASE("Bazaar purchase window: the voucher cost by To Me (BZC_TokenLabel) from the search replies' u16") {
    hailstone::test::ScratchDir game_scratch("ui_windows_bazaar");
    GameDir game(game_scratch.path());
    Harness t(game);
    // EQEmu's search results: u32 0, u16 (its trader zone id), u32 trader, u32 count, the entries.
    net::BazaarResults r;
    r.zone_id = 151;
    r.trader_id = 789;
    net::BazaarResult e;
    e.trader_id = 789, e.serial = "0000000000004321", e.cost = 900, e.quantity = 1, e.item_id = 5023, e.icon = 592;
    e.name = "Fine Steel Sword";
    r.results.push_back(e);
    t.conn.receive_zone_packet_for_test(net::encode(r));
    CHECK(t.conn.bazaar_search_state().voucher_cost == 151);
    // SendBazaarDeliveryCosts as RoF2 gets it (action 0, u32 vouchers, float parcel rate, u32): the u16 is 2.
    std::vector<std::byte> cost(16);
    float rate = 0.1f;
    cost[4] = std::byte{2};
    std::memcpy(cost.data() + 8, &rate, 4);
    t.conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::BazaarSearch), cost));
    CHECK(t.conn.bazaar_search_state().voucher_cost == 2);
    REQUIRE(t.conn.bazaar_search_state().results.size() == 1);

    // Buying the row: the confirmation shows the price, the parcel fee and "x 2" by the voucher button.
    net::PlayerProfile pp;
    pp.expansions = 0x40000; // a row's Buy needs the RoF expansion (7728)
    t.conn.set_profile_for_test(pp);
    CHECK(t.api->click_list("BazaarSearchWnd", "BZR_ItemList", 0, 0));
    CHECK(t.api->click_child("BazaarSearchWnd", "BZR_BuyButton"));
    REQUIRE(t.api->shown("BazaarConfirmationWnd"));
    CHECK(t.api->child_text("BazaarConfirmationWnd", "BZC_TokenLabel") == "x 2");
    CHECK(t.api->child_text("BazaarConfirmationWnd", "BZC_TotalPrice") == "Item Price: " + game::coin_compact(900));
    CHECK(t.api->click_child("BazaarConfirmationWnd", "BZC_CancelButton"));
    CHECK_FALSE(t.api->shown("BazaarConfirmationWnd"));
}

TEST_CASE("Bazaar purchase: both delivery buttons and the stack picker keep the original search quote") {
    using namespace hailstone::net;
    bool stacked = false, refresh = false, drop = false, parcel = true;
    BazaarResult row{789, "0000000000004321", 900, 1, 5023, 592, "Amber", 0};
    auto next = row;
    SUBCASE("parcel") {}
    SUBCASE("inventory after choosing two") { parcel = false; stacked = true; }
    SUBCASE("cancelled send can be retried") { drop = true; }
    SUBCASE("different listing before delivery") {
        refresh = true;
        next = {790, "0000000000004322", 4900, 1, 5024, 593, "Beryl", 0};
    }
    SUBCASE("only the unit price changed") { refresh = true; parcel = false; next.cost = 901; }
    SUBCASE("same listing in a fresh search") { refresh = true; }
    SUBCASE("new search during quantity") { refresh = stacked = true; next.quantity = 3; }
    if (stacked) row.quantity = 5;
    int drops = 0;
    plugin::Hooks hooks;
    auto options = test::quick_options();
    options.hooks = &hooks;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    Harness t(rig.game);
    t.host.conn = &c;
    PlayerProfile profile;
    profile.expansions = 0x40000;
    c.set_profile_for_test(profile);
    constexpr auto search = "BazaarSearchWnd";
    constexpr auto confirm = "BazaarConfirmationWnd";
    const char* pay = parcel ? "BZC_UsePlatButton" : "BZC_UseTokenButton";
    auto& api = *t.api;
    api.show(search, true);
    auto query = [&](const BazaarResult& listing) {
        REQUIRE(api.click_child(search, "BZR_QueryButton"));
        BazaarResults batch;
        batch.trader_id = listing.trader_id;
        batch.results.push_back(listing);
        c.receive_zone_packet_for_test(encode(batch));
        c.receive_zone_packet_for_test(encode(BazaarResults{}));
        REQUIRE_FALSE(c.bazaar_search_state().searching);
    };
    auto buy = [&] {
        REQUIRE(api.click_list(search, "BZR_ItemList", 0, 0));
        REQUIRE(api.click_child(search, "BZR_BuyButton"));
    };
    query(row);
    buy();
    if (stacked) {
        REQUIRE(api.shown("QuantityWnd"));
        REQUIRE(t.host.quantity);
        if (refresh) {
            auto stale = t.host.quantity->done;
            query(next);
            api.begin_frame();
            CHECK_FALSE(api.shown("QuantityWnd"));
            stale(2);
        } else {
            REQUIRE(api.set_child_text("QuantityWnd", "QTYW_SliderInput", "2"));
            REQUIRE(api.click_child("QuantityWnd", "QTYW_Accept_Button"));
        }
    }
    if (!stacked || !refresh) {
        REQUIRE(api.shown(confirm));
        CHECK(api.child_text(confirm, "BZC_ItemLabel") == (stacked ? "Amber x 2" : "Amber"));
        if (refresh) query(next);
    }
    if (refresh) {
        // Check the click itself before another UI frame has had a chance to hide the dialog.
        CHECK_FALSE(api.click_child(confirm, pay));
        CHECK_FALSE(api.shown(confirm));
    } else {
        if (drop) {
            hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::TraderShop),
                [&](AppPacket& p) {
                    auto shop = decode_trader_shop(p);
                    if (shop && shop->buy && drops == 0) {
                        ++drops;
                        return plugin::Flow::Drop;
                    }
                    return plugin::Flow::Continue;
                });
            REQUIRE(api.click_child(confirm, pay));
            CHECK(drops == 1);
            REQUIRE(c.bazaar_row_buy_allowed());
            buy();
        }
        REQUIRE(api.click_child(confirm, pay));
        CHECK_FALSE(c.bazaar_row_buy_allowed());
    }
    const auto n = test::MockEqServer::count(rig.server.zone_log, Op::RandomReq);
    c.send_zone_packet(encode_random_request(1, 2));
    REQUIRE(rig.until([&] { return test::MockEqServer::count(rig.server.zone_log, Op::RandomReq) > n; }));
    int count = 0;
    for (const auto& packet : rig.server.zone_log) {
        if (!is_op(packet, Op::TraderShop)) continue;
        auto shop = decode_trader_shop(packet);
        if (!shop || !shop->buy) continue;
        ++count;
        const auto& sent = *shop->buy;
        CHECK(sent.trader_id == row.trader_id);
        CHECK(sent.item_id == row.item_id);
        CHECK(sent.serial == row.serial);
        CHECK(sent.price == row.cost);
        CHECK(sent.quantity == (stacked ? 2u : 1u));
        CHECK(sent.method == (parcel ? 1u : 2u));
    }
    CHECK(count == (refresh ? 0 : 1));
}

TEST_CASE("Bazaar purchase: the advertised parcel fee rounds in copper and changes retire a quote") {
    using namespace hailstone::net;
    test::ScratchDir scratch("bazaar_delivery");
    GameDir game(scratch.path());
    Harness t(game);
    PlayerProfile pp;
    pp.expansions = 0x40000;
    t.conn.set_profile_for_test(pp);
    BazaarResults batch;
    batch.zone_id = 151;
    batch.results.push_back({789, "0000000000004321", 100015, 1, 5023, 592, "Amber", 0});
    t.conn.receive_zone_packet_for_test(encode(batch));
    constexpr auto confirm = "BazaarConfirmationWnd";
    auto check = [&](std::int64_t copper) {
        REQUIRE(t.api->click_list("BazaarSearchWnd", "BZR_ItemList", 0, 8));
        REQUIRE(t.api->shown(confirm));
        CHECK(t.api->child_text(confirm, "BZC_PlatLabel") == game::coin_compact(copper));
    };
    check(10000); // no rate: RoF2's FormatConvertedPrice
    for (bool wide : {false, true}) {
        // 100015 * 0.7f rounds to 70010.5f in the server's calculation but falls just short in double.
        for (const auto& price : {std::pair{0.2f, 20003}, std::pair{0.1f, 10002},
                                  std::pair{0.7f, 70011}, std::pair{0.0f, 0}}) {
            const float rate = price.first;
            CAPTURE(wide);
            CAPTURE(rate);
            ByteWriter w;
            w.le<std::uint32_t>(0);
            w.le<std::uint16_t>(2);
            if (wide) w.le<std::uint16_t>(0);
            w.f32(rate);
            w.le<std::uint32_t>(0);
            t.conn.receive_zone_packet_for_test(AppPacket(to_wire(Op::BazaarSearch), w.take()));
            CHECK_FALSE(t.api->shown(confirm));
            t.conn.receive_zone_packet_for_test(encode(batch)); // another batch cannot overwrite the voucher count
            check(price.second);
            CHECK(t.api->child_text(confirm, "BZC_TokenLabel") == "x 2");
        }
    }
    CHECK(t.api->click_child(confirm, "BZC_CancelButton"));
}

TEST_CASE("Bazaar search: the row's own Buy button, Find Trader and Hide Traders (CBazaarSearchWnd @0x635990)") {
    hailstone::test::ScratchDir game_scratch("ui_windows_bazaar_find");
    GameDir game(game_scratch.path());
    Harness t(game);
    const char* W = "BazaarSearchWnd";
    // Two traders: one in this zone (zone 0 here) with a spawn, one in another zone.
    net::BazaarTrader near_t;
    near_t.zone_id = 0, near_t.trader_id = 789, near_t.entity_id = 41, near_t.name = "Nearby";
    net::BazaarTrader far_t;
    far_t.zone_id = 151, far_t.trader_id = 790, far_t.entity_id = 42, far_t.name = "Faraway";
    t.conn.receive_zone_packet_for_test(net::encode_bazaar_add_trader(near_t));
    t.conn.receive_zone_packet_for_test(net::encode_bazaar_add_trader(far_t));
    net::BazaarResults r;
    net::BazaarResult e;
    e.trader_id = 789, e.serial = "0000000000004321", e.cost = 900, e.quantity = 1, e.item_id = 5023, e.icon = 592;
    e.name = "Fine Steel Sword";
    r.results.push_back(e);
    e.trader_id = 790, e.serial = "0000000000004322", e.name = "Rusty Sword";
    r.results.push_back(e);
    t.conn.receive_zone_packet_for_test(net::encode(r));
    REQUIRE(t.conn.bazaar_search_state().results.size() == 2);
    t.api->show(W, true);

    // The rows carry their own Buy button in column 8; the template button is hidden.
    auto rows = t.api->list_rows(W, "BZR_ItemList");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0][8] == "Buy");
    CHECK(t.api->child_shown(W, "BZR_BuyButton") == false);
    // Without the RoF expansion a row's Buy refuses (7728).
    CHECK(t.api->click_list(W, "BZR_ItemList", 0, 8));
    CHECK_FALSE(t.api->shown("BazaarConfirmationWnd"));
    net::PlayerProfile pp;
    pp.expansions = 0x40000;
    t.conn.set_profile_for_test(pp);
    CHECK(t.api->click_list(W, "BZR_ItemList", 0, 8));
    CHECK(t.api->shown("BazaarConfirmationWnd"));
    CHECK(t.api->click_child("BazaarConfirmationWnd", "BZC_CancelButton"));

    // Find Trader: enabled for a row whose trader is in this zone; a find forgets nothing and waits 15 s.
    auto& rows_sorted = t.conn.bazaar_search_state().results;
    int near_row = rows_sorted[0].trader_id == 789 ? 0 : 1;
    CHECK(t.api->click_list(W, "BZR_ItemList", 1 - near_row, 0));
    CHECK(t.api->child_state(W, "BZR_FindTraderButton") == false);
    CHECK(t.api->click_list(W, "BZR_ItemList", near_row, 0));
    CHECK(t.api->child_state(W, "BZR_FindTraderButton") == true);
    CHECK(t.api->click_child(W, "BZR_FindTraderButton"));
    CHECK(t.conn.bazaar_search_state().found_trader == 41);
    CHECK(t.api->child_state(W, "BZR_FindTraderButton") == false); // 15 s apart

    // Hide Traders (IsInvisible): every trader but the found one is hidden; a click forgets the found trader.
    auto& world = t.conn.world_for_test();
    world.player_id = 1;
    world.spawns[1].id = 1;
    world.spawns[41].id = 41, world.spawns[41].trader = true;
    world.spawns[43].id = 43, world.spawns[43].trader = true;
    world.spawns[44].id = 44; // not a trader
    CHECK_FALSE(t.conn.market_hidden(world.spawns[43]));
    CHECK_FALSE(t.conn.market_hides_any()); // (the frame then asks no spawn)
    t.conn.bazaar_set_hide_traders(true, false); // as the UI ini's HideTraders loads it
    CHECK(t.conn.market_hides_any());
    CHECK_FALSE(t.conn.market_hidden(world.spawns[41]));
    CHECK(t.conn.market_hidden(world.spawns[43]));
    CHECK_FALSE(t.conn.market_hidden(world.spawns[44]));
    CHECK_FALSE(t.conn.market_hidden(world.spawns[1]));
    t.conn.bazaar_set_hide_traders(false, false);
    CHECK(t.api->click_child(W, "BZR_HideTradersButton"));
    CHECK(t.api->child_checked(W, "BZR_HideTradersButton") == true);
    CHECK(t.conn.bazaar_search_state().found_trader == 0);
    CHECK(t.conn.market_hidden(world.spawns[41]));
    // A buyer: the barter search's Hide Buyers, the same way.
    world.spawns[45].id = 45, world.spawns[45].buyer = true;
    CHECK_FALSE(t.conn.market_hidden(world.spawns[45]));
    t.conn.barter_search_set_hide(true, true);
    CHECK(t.conn.barter_search_state().found_buyer == 0xffffffffu);
    CHECK(t.conn.market_hidden(world.spawns[45]));
    t.conn.bazaar_set_hide_traders(false, false);
    CHECK(t.conn.market_hides_any()); // Hide Buyers alone
}

TEST_CASE("Bazaar Find Trader guides to a verified local trader while the add-on opts in") {
    struct GuidePolicy final : game::ServerExtension {
        bool enabled = false;
        game::MapPolicy map_policy(const net::GameConnection&) const override {
            return {enabled ? static_cast<std::uint32_t>(game::MapPolicyActorGuides) : 0u, "Fixture"};
        }
    };
    auto extension = std::make_shared<game::ExtensionChain>();
    auto policy = std::make_shared<GuidePolicy>();
    extension->add(policy);
    net::ConnectionOptions opts;
    opts.plugins = extension;
    test::ScratchDir game_scratch("ui_windows_bazaar_guide");
    GameDir game(game_scratch.path());
    Harness t(game, opts);
    using Access = net::GameConnectionTestAccess;
    Access::state(t.conn) = net::ConnectionState::InZone;
    net::NewZone zone;
    zone.zone_id = game::kBazaarZoneId;
    Access::new_zone(t.conn) = zone;
    auto& world = t.conn.world_for_test();
    world.player_id = 1;
    world.spawns[1].id = 1;
    world.spawns[1].incarnation = 10;

    net::BazaarTrader trader;
    trader.zone_id = game::kBazaarZoneId;
    trader.trader_id = 50;
    trader.entity_id = 41;
    trader.name = "Nearby";
    t.conn.receive_zone_packet_for_test(net::encode_bazaar_add_trader(trader));
    net::BazaarResults results;
    net::BazaarResult result;
    result.trader_id = trader.trader_id;
    result.serial = "0000000000004321";
    result.quantity = 1;
    result.name = "Fine Steel Sword";
    results.results.push_back(result);
    t.conn.receive_zone_packet_for_test(net::encode(results));

    constexpr auto W = "BazaarSearchWnd";
    constexpr auto button = "BZR_FindTraderButton";
    t.api->show(W, true);
    REQUIRE(t.api->click_list(W, "BZR_ItemList", 0, 0));
    CHECK(t.api->child_state(W, button) == true); // Stock eligibility only knows the trader list.
    policy->enabled = true;
    CHECK(t.api->child_state(W, button) == false); // The local actor has not arrived yet.

    auto& actor = world.spawns[trader.entity_id];
    actor.id = trader.entity_id;
    actor.incarnation = 20;
    actor.name = "Wrong Trader";
    actor.trader = true;
    actor.is_npc = true; // Offline traders can be sent as NPCs.
    CHECK(t.api->child_state(W, button) == false);
    actor.name = "Nearby00";
    CHECK(t.api->child_state(W, button) == true);
    trader.zone_instance = 23;
    t.conn.receive_zone_packet_for_test(net::encode_bazaar_add_trader(trader));
    CHECK(t.api->child_state(W, button) == false);
    trader.zone_instance = 0;
    t.conn.receive_zone_packet_for_test(net::encode_bazaar_add_trader(trader));

    int guides = 0;
    std::function<bool()> valid;
    t.host.guide_to_actor = [&](std::uint32_t id, std::function<bool()> eligible) {
        CHECK(id == trader.entity_id);
        ++guides;
        valid = std::move(eligible);
        return valid();
    };
    t.conn.bazaar_set_hide_traders(true, false);
    CHECK(t.conn.market_hidden(actor));
    CHECK(t.api->click_child(W, button));
    REQUIRE(guides == 1);
    CHECK_FALSE(t.conn.market_hidden(actor));
    CHECK(t.api->child_state(W, button) == false); // Find Trader's existing cooldown.
    CHECK(valid());
    actor.trader = false;
    CHECK_FALSE(valid());
    actor.trader = true;
    ++actor.incarnation;
    CHECK_FALSE(valid());
}

TEST_CASE("Loot window: Link All, Loot All and Done without a loot session do nothing") {
    // Found live: a click on Link All in the frame after the server ended the session read a null session.
    const GameDir* game = test::game_dir();
    if (!game) return;
    Harness t(*game);
    REQUIRE_FALSE(t.conn.loot_session());
    CHECK_FALSE(t.api->click_child("LootWnd", "BroadcastButton"));
    t.api->click_child("LootWnd", "LootAllButton");
    t.api->click_child("LootWnd", "DoneButton");
    CHECK_FALSE(t.conn.loot_session());
}

TEST_CASE("Tracking window: its controls run the /track commands, auto update kept (CTrackingWnd::WndNotification)") {
    hailstone::test::ScratchDir game_scratch("ui_windows_tracking");
    std::ofstream(game_scratch.path() / "eqstr_us.txt") << "EQST0002\n12946 off\n12947 on\n13148 group\n"
                                                         << "13140 Tracking players on.\n13141 Tracking players off.\n"
                                                         << "13159 red\n13163 You will NOT see %1 NPCs.\n"
                                                         << "13164 You will see %1 NPCs.\n13149 Sorting normal.\n"
                                                         << "13150 Sorting by distance.\n4109 Pets off.\n";
    GameDir game(game_scratch.path());
    net::ConnectionOptions opts;
    opts.servers_dir = game_scratch.path() / "servers";
    Harness t(game, opts);
    const char* W = "TrackingWnd";
    // These controls require current in-zone skill admission, even though this fixture sends no Track request.
    net::GameConnectionTestAccess::state(t.conn) = net::ConnectionState::InZone;
    auto& world = t.conn.world_for_test();
    world.player_id = 1;
    auto& player = world.spawns[1];
    player.id = 1;
    player.incarnation = core::next_process_identity();
    net::PlayerProfile pp;
    pp.level = 1;
    pp.class_ = 1; // a warrior: the con filters and the sort are disabled and read 0
    t.conn.set_profile_for_test(pp);
    REQUIRE_FALSE(t.conn.tracking_admitted());
    CHECK(t.api->child_state(W, "TRW_FilterRedButton") == false);
    CHECK(t.api->child_state(W, "TRW_TrackSortCombobox") == false);
    CHECK(t.api->child_state(W, "TRW_TrackPlayersCombobox") != false);

    pp.class_ = 4; // a ranger
    t.conn.set_profile_for_test(pp);
    net::GameConnectionTestAccess::tracking_skill_fixture(t.conn); // real profile skill and synthetic table cap
    REQUIRE(t.conn.tracking_admitted());
    CHECK(t.api->child_state(W, "TRW_FilterRedButton") == true);
    CHECK(t.api->click_child(W, "TRW_FilterRedButton"));
    CHECK((t.conn.tracking().filter.con_mask & game::kTrackRed) != 0);
    CHECK(t.api->child_checked(W, "TRW_FilterRedButton") == true);
    CHECK(t.api->click_child(W, "TRW_FilterRedButton")); // toggles back
    CHECK((t.conn.tracking().filter.con_mask & game::kTrackRed) == 0);
    // The sort combo: /tracksort with its letters (saved as TrackSortType).
    CHECK(t.api->select_combo(W, "TRW_TrackSortCombobox", 2));
    CHECK(t.conn.tracking().sort_order == 2);
    CHECK(t.conn.client_options().get(game::ClientOption::TrackSortType) == 2);
    // Players: off; pets: off (the check box's new state as /trackpets off).
    CHECK(t.api->select_combo(W, "TRW_TrackPlayersCombobox", 0));
    CHECK(t.conn.tracking().filter.players == 0);
    CHECK(t.conn.client_options().get(game::ClientOption::TrackPlayers) == 0);
    REQUIRE(t.conn.tracking().filter.pets);
    CHECK(t.api->click_child(W, "TRW_TrackPetsCheckbox"));
    CHECK_FALSE(t.conn.tracking().filter.pets);
    CHECK_FALSE(t.conn.client_options().on(game::ClientOption::TrackPets));
    // Auto update: kept and written as TrackAutoUpdate TRUE.
    CHECK_FALSE(t.conn.tracking().auto_update);
    CHECK(t.api->click_child(W, "TRW_AutoUpdateButton"));
    CHECK(t.conn.tracking().auto_update);
    CHECK(t.conn.client_options().on(game::ClientOption::TrackAutoUpdate));
    // As the option is written (the character's options.ini; no character here): TRUE / FALSE.
    IniFile ini;
    t.conn.client_options().store(game::ClientOption::TrackAutoUpdate, ini);
    CHECK(ini.get("Defaults", "TrackAutoUpdate") == std::optional<std::string>("TRUE"));
    // Read back each time the window opens (Activate).
    game::ClientOptions read;
    read.load(ini);
    CHECK(read.on(game::ClientOption::TrackAutoUpdate));
}

TEST_CASE("Hot bar: Lock layout is separate from frame locks") {
    test::ScratchDir scratch("hotbar_layout_lock");
    std::ofstream(scratch.path() / "eqstr_us.txt")
        << "EQST0002\n7661 Activate\n7662 Clear\n7663 Assign Social\n7664 Assign Icon\n"
           "7665 Assign Label\n7671 Change Size\n7674 Button Size\n8028 Clear current hotbuttons\n";
    GameDir game(scratch.path());
    Harness t(game);
    game::HotButtonStore store;
    store.current(1, 0).type = game::HotButtonType::MenuButton;
    t.host.hot_buttons = &store;
    std::map<std::string, std::string, std::less<>> settings{{"hud.lock.HotButtonWnd2", "1"}, {"hud.locked", "1"}};
    t.host.layout_setting = [&](std::string_view key) {
        auto it = settings.find(key);
        return it == settings.end() ? std::string() : it->second;
    };
    t.host.set_layout_setting = [&](std::string_view key, std::string_view value) {
        settings[std::string(key)] = std::string(value);
    };
    auto find_row = [&](std::string_view label) -> const app::UiHost::MenuRow* {
        if (t.host.menus.empty()) return nullptr;
        for (const auto& r : t.host.menus[0].rows)
            if (r.text == label) return &r;
        return nullptr;
    };
    auto enabled = [&](std::string_view label) {
        const auto* r = find_row(label);
        return r && r->enabled;
    };
    auto click_lock = [&] {
        const auto* r = find_row("Lock layout");
        REQUIRE(r);
        CHECK(t.api->menu_click(0, static_cast<int>(r - t.host.menus[0].rows.data())));
    };
    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    REQUIRE(find_row("Lock layout"));
    CHECK_FALSE(find_row("Lock layout")->check);
    CHECK(enabled("Button Size"));
    CHECK(enabled("Clear current hotbuttons"));
    click_lock();
    CHECK(settings["hud.lockLayout.HotButtonWnd2"] == "1");

    t.api->click_hot_button("HotButtonWnd2", "HB_Button2", "left");
    CHECK(t.host.menus.empty());
    t.api->click_hot_button("HotButtonWnd2", "HB_Button1", "rightheld");
    CHECK(enabled("Activate"));
    for (std::string_view label : {"Clear", "Assign Social", "Assign Icon", "Assign Label", "Change Size"})
        CHECK_FALSE(enabled(label));

    CHECK(t.api->context_menu("HotButtonWnd2", 10, 10));
    REQUIRE(find_row("Lock layout"));
    CHECK(find_row("Lock layout")->check);
    CHECK_FALSE(enabled("Button Size"));
    CHECK_FALSE(enabled("Clear current hotbuttons"));
    click_lock();
    CHECK(settings["hud.lockLayout.HotButtonWnd2"] == "0");
    CHECK(settings["hud.lock.HotButtonWnd2"] == "1");
    CHECK(settings["hud.locked"] == "1");

    t.api->click_hot_button("HotButtonWnd2", "HB_Button1", "rightheld");
    for (std::string_view label : {"Clear", "Assign Social", "Assign Icon", "Assign Label", "Change Size"})
        CHECK(enabled(label));

    // hs.HotBarMenu's path (no layout lock): the row is not there
    t.host.menus.clear();
    app::open_hot_bar_menu(t.host, 1, 10, 10);
    REQUIRE_FALSE(t.host.menus.empty());
    CHECK(find_row("Lock layout") == nullptr);
}

TEST_CASE("Hotbar Manager locks: native menu settings, protected actions and temporary drag overrides") {
    test::ScratchDir scratch("hotbar_independent_locks");
    std::ofstream(scratch.path() / "eqstr_us.txt")
        << "EQST0002\n7661 Activate\n7662 Clear\n7664 Assign Icon\n8028 Clear current hotbuttons\n";
    GameDir game(scratch.path());
    Harness t(game);
    game::HotButtonStore store;
    t.host.hot_buttons = &store;
    t.host.set_hot_button = [&](int bar, int slot, const game::HotButton& button) { store.current(bar, slot) = button; };
    std::map<std::string, std::string, std::less<>> settings;
    t.host.layout_setting = [&](std::string_view key) {
        auto it = settings.find(key);
        return it == settings.end() ? std::string() : it->second;
    };
    t.host.set_layout_setting = [&](std::string_view key, std::string_view value) {
        settings[std::string(key)] = std::string(value);
    };
    auto menu_row = [&](std::string_view label) -> const app::UiHost::MenuRow* {
        if (t.host.menus.empty()) return nullptr;
        const auto& rows = t.host.menus[0].rows;
        auto found = std::ranges::find_if(rows, [=](const auto& row) { return row.text == label; });
        return found == rows.end() ? nullptr : &*found;
    };
    for (const auto& [label, saved] : {std::pair{"Lock bar position", "hud.lock.HotButtonWnd2"},
                                      std::pair{"Lock bar buttons", "hud.hotbar.2.buttonsLocked"},
                                      std::pair{"Lock all positions", "hud.hotbar.global.positionsLocked"},
                                      std::pair{"Lock all buttons", "hud.hotbar.global.buttonsLocked"}}) {
        CAPTURE(label);
        REQUIRE(t.api->context_menu("HotButtonWnd2", 10, 10));
        const auto* row = menu_row(label);
        REQUIRE(row);
        CHECK_FALSE(row->check);
        CHECK(t.api->menu_click(0, static_cast<int>(row - t.host.menus[0].rows.data())));
        CHECK(settings[saved] == "1");
        REQUIRE(t.api->context_menu("HotButtonWnd2", 10, 10));
        REQUIRE(menu_row(label));
        CHECK(menu_row(label)->check);
    }
    settings["hud.hotbar.global.buttonsLocked"] = "0";
    CHECK_FALSE(app::hot_bar_buttons_locked(t.host, 0));
    CHECK(app::hot_bar_buttons_locked(t.host, 1));

    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    REQUIRE(lua);
    lua_newtable(lua.get());
    t.api->register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    auto pickup = [&] {
        REQUIRE(luaL_dostring(lua.get(), "return hs.PickUp('HotButtonWnd2', 'HB_Button1')") == LUA_OK);
        const bool picked = lua_toboolean(lua.get(), -1) != 0;
        lua_pop(lua.get(), 1);
        return picked;
    };
    auto& io = ImGui::GetIO();
    game::HotButton action;
    action.type = game::HotButtonType::MenuButton;
    action.label = "Move this action";
    store.current(1, 0) = action;
    io.KeyShift = true;
    CHECK_FALSE(pickup()); // no default override

    for (std::string_view modifier : {"Shift", "Ctrl", "Alt"}) {
        CAPTURE(modifier);
        settings["hud.hotbar.global.buttonLockOverride"] = modifier;
        store.current(1, 0) = action;
        store.current(1, 1) = {};
        io.KeyShift = io.KeyCtrl = io.KeyAlt = false;
        CHECK_FALSE(pickup());
        io.KeyShift = modifier == "Shift";
        io.KeyCtrl = modifier == "Ctrl";
        io.KeyAlt = modifier == "Alt";
        REQUIRE(pickup());
        CHECK(store.current(1, 0).empty());
        REQUIRE(t.api->click_hot_button("HotButtonWnd2", "HB_Button2", "left"));
        CHECK(store.current(1, 1).label == action.label);
        CHECK_FALSE(t.host.cursor_button);
    }

    REQUIRE(t.api->context_menu("HotButtonWnd2", 10, 10));
    REQUIRE(menu_row("Clear current hotbuttons"));
    CHECK_FALSE(menu_row("Clear current hotbuttons")->enabled);
    settings["hud.lockLayout.HotButtonWnd2"] = "1";
    store.current(1, 0) = action;
    CHECK_FALSE(pickup()); // Alt is still held, but a hard layout lock always wins.
}

TEST_CASE("Hot bar: the modern UI only drags buttons when its layout is unlocked") {
    game::HotButtonStore store;
    store.current(0, 0).type = game::HotButtonType::MenuButton;
    RolePackRig r("modern", {"hotbuttons.lua"});
    r.t.host.hot_buttons = &store;
    r.t.host.set_hot_button = [&](int bar, int button, const game::HotButton& b) { store.current(bar, button) = b; };
    r.t.host.layout_setting = [&](std::string_view key) { return r.lua->setting(key); };
    r.t.api->show("HotButtonWnd", true);
    REQUIRE(r.lua->set_setting("test.pos.HotButtonWnd", "100,100"));
    REQUIRE(r.lua->set_setting("hud.lockLayout.HotButtonWnd", "1"));
    REQUIRE(r.run(R"lua(
        hotbarCenters = {}
        local invisible = ui.InvisibleButton
        ui.InvisibleButton = function(id, ...)
            local clicked = invisible(id, ...)
            if id == "##HB_Button1" or id == "##HB_Button2" then
                local x0, y0, x1, y1 = ui.GetItemRect()
                hotbarCenters[id] = {(x0 + x1) / 2, (y0 + y1) / 2}
            end
            return clicked
        end
        return true
    )lua") == "true");
    r.frames(3);
    auto center = [&](const char* id) {
        lua_State* L = r.lua->state();
        lua_getglobal(L, "hotbarCenters");
        lua_getfield(L, -1, id);
        REQUIRE(lua_istable(L, -1));
        lua_rawgeti(L, -1, 1);
        lua_rawgeti(L, -2, 2);
        const ImVec2 p(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 4);
        return p;
    };
    auto drag = [&] {
        auto& io = ImGui::GetIO();
        const ImVec2 from = center("##HB_Button1"), to = center("##HB_Button2");
        io.AddMousePosEvent(from.x, from.y);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMousePosEvent(to.x, to.y);
        r.frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(2);
    };
    drag();
    CHECK(store.current(0, 0).type == game::HotButtonType::MenuButton);
    CHECK(store.current(0, 1).empty());
    CHECK_FALSE(r.t.host.cursor_button);

    REQUIRE(r.lua->set_setting("hud.lockLayout.HotButtonWnd", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.buttonsLocked", "1"));
    drag();
    CHECK(store.current(0, 0).type == game::HotButtonType::MenuButton);
    CHECK(store.current(0, 1).empty());
    CHECK_FALSE(r.t.host.cursor_button);
    REQUIRE(r.lua->set_setting("hud.hotbar.global.buttonsLocked", "0"));
    drag();
    CHECK(store.current(0, 0).empty());
    CHECK(store.current(0, 1).type == game::HotButtonType::MenuButton);
    CHECK_FALSE(r.t.host.cursor_button);

    // The Alt drag belongs to the button on a locked bar, even if its position is unlocked.
    store.current(0, 0) = store.current(0, 1);
    store.current(0, 1) = {};
    REQUIRE(r.lua->set_setting("hud.hotbar.1.buttonsLocked", "1"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.buttonLockOverride", "Alt"));
    const auto original_position = r.lua->setting("hud.pos.HotButtonWnd");
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Alt, true);
    r.frames(2);
    drag();
    io.AddKeyEvent(ImGuiMod_Alt, false);
    r.frames(2);
    CHECK(store.current(0, 0).empty());
    CHECK(store.current(0, 1).type == game::HotButtonType::MenuButton);
    CHECK_FALSE(r.t.host.cursor_button);
    CHECK(r.lua->setting("hud.pos.HotButtonWnd") == original_position);
}

TEST_CASE("Hotbar Manager: an overlapping handle finds and moves the selected hidden bar in a draft") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    game::HotButtonStore store;
    r.t.host.hot_buttons = &store;
    r.t.api->show("HotButtonWnd", true);
    r.t.api->show("HotButtonWnd6", false);
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd", "260,680"));
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd6", "260,710"));
    r.frames(3);
    REQUIRE(r.run(R"lua(
      H = dofile("lib/hotbar_manager_state.lua")
      H.begin()
      H.selected = 6
      H.beginPlacement()
      H.setGlobal("positionsLocked", true)
      H.setGlobal("snap", false)
      return true
    )lua") == "true");
    r.frames(3);
    ImGuiWindow* handle = ImGui::FindWindowByName("###hotbar_placement_6");
    REQUIRE(handle);
    REQUIRE(handle->Active);
    const auto pos = handle->Pos;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(pos.x + handle->Size.x / 2, pos.y + handle->Size.y / 2);
    r.frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    r.frames(1);
    io.AddMousePosEvent(io.MousePos.x + 48, io.MousePos.y + 32);
    r.frames(3);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    r.frames(2);
    CHECK(handle->Pos.x == doctest::Approx(pos.x + 48));
    CHECK(handle->Pos.y == doctest::Approx(pos.y + 32));
    CHECK(r.run("local b = H.bar(6); return H.selected == 6 and b.anchor == 1 and not b.enabled") == "true");
    CHECK(r.lua->setting("hud.pos.HotButtonWnd6") == "260,710");
    REQUIRE(r.run("H.endPlacement(false); return H.bar(6).anchor") == "0");
    r.frames(2);
    CHECK_FALSE(handle->Active);

    store.current(5, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Test"};
    REQUIRE(r.run(R"lua(
      H.open(6)
      H.update(6, 'enabled', true)
      H.update(6, 'opacity', 35)
      local draw = ui.DrawText
      ui.DrawText = function(x, y, r, g, b, a, text, ...)
        if text == 'Hotbar 6' then labelAlpha = ui.GetStyleAlpha() end
        if text == 'Test' then tileAlpha = ui.GetStyleAlpha() end
        return draw(x, y, r, g, b, a, text, ...)
      end
      return true
    )lua") == "true");
    r.frames(2);
    CHECK(r.run("return labelAlpha == 1 and math.abs(tileAlpha - .35) < .001") == "true");
}

TEST_CASE("Hotbar Manager HUD: server combat, target and pet state drive visibility and tooltip policy") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    game::HotButtonStore store;
    store.current(0, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
    r.t.host.hot_buttons = &store;
    int presses = 0;
    r.t.host.press_hot_button = [&](int bar, int button, bool mouse) {
        CHECK(bar == 0);
        CHECK(button == 0);
        CHECK(mouse);
        ++presses;
    };
    auto& conn = r.t.conn;
    net::GameConnectionTestAccess::state(conn) = net::ConnectionState::InZone;
    auto& world = conn.world_for_test();
    world.player_id = 10;
    world.spawns[world.player_id].id = world.player_id;
    r.t.api->show("HotButtonWnd", true);
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd", "100,100"));
    r.frames(2);
    REQUIRE(r.run(R"lua(
      local tooltip, hit = ui.SetTooltip, ui.InvisibleButton
      seenTooltip = ''
      ui.SetTooltip = function(label, ...)
        seenTooltip = label
        return tooltip(label, ...)
      end
      ui.InvisibleButton = function(id, ...)
        local clicked = hit(id, ...)
        if id == '##HB_Button1' then
          local x0, y0, x1, y1 = ui.GetItemRect()
          slotCenter = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        return clicked
      end
      return true
    )lua") == "true");
    r.frames(2);
    auto shown = [&] {
        const auto* window = ImGui::FindWindowByName("Hotbuttons###modern.HotButtonWnd");
        return window && window->Active;
    };
    const auto rest_state = [&](bool combat) {
        ByteWriter packet;
        packet.le<std::uint8_t>(combat ? 1 : 0);
        if (!combat) packet.le<std::uint32_t>(30);
        conn.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::RestState), packet.take()));
        REQUIRE(conn.in_combat() == combat);
    };
    auto& io = ImGui::GetIO();
    REQUIRE(luaL_dostring(r.lua->state(), "return slotCenter[1], slotCenter[2]") == LUA_OK);
    const ImVec2 center(static_cast<float>(lua_tonumber(r.lua->state(), -2)), static_cast<float>(lua_tonumber(r.lua->state(), -1)));
    lua_pop(r.lua->state(), 2);
    const auto hover = [&] {
        REQUIRE(r.run("seenTooltip = ''; return true") == "true");
        io.AddMousePosEvent(center.x, center.y);
        r.frames(3);
        return r.run("return seenTooltip");
    };
    const auto click = [&] {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        r.frames(1);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        r.frames(2);
    };

    REQUIRE(r.lua->set_setting("hud.hotbar.global.tooltipPolicy", "Out of combat"));
    CHECK(hover() == "Sit");
    CHECK(io.WantCaptureMouse);
    click();
    CHECK(presses == 1);
    rest_state(true);
    CHECK(hover().empty());
    REQUIRE(r.lua->set_setting("hud.hotbar.global.tooltipPolicy", "Always"));
    CHECK(hover() == "Sit");
    REQUIRE(r.lua->set_setting("hud.hotbar.1.tooltip", "0"));
    CHECK(hover().empty());
    REQUIRE(r.lua->set_setting("hud.hotbar.1.tooltip", "1"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.clickThrough", "1"));
    CHECK(hover().empty());
    CHECK_FALSE(io.WantCaptureMouse);
    click();
    CHECK(presses == 1);

    REQUIRE(r.lua->set_setting("hud.hotbar.1.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.fadeOpacity", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.fadeDuration", "0"));
    REQUIRE(r.run(R"lua(
      local info = hs.HotButtonInfo
      hs.HotButtonInfo = function(w, ...)
        if w == "HotButtonWnd" then barAlpha = ui.GetStyleAlpha() end
        return info(w, ...)
      end
      return true
    )lua") == "true");
    io.AddMousePosEvent(1, 1);
    r.frames(6);
    CHECK(r.run("return barAlpha < .002") == "true");
    CHECK(hover().empty());
    CHECK(r.run("return barAlpha == 1") == "true");
    CHECK_FALSE(io.WantCaptureMouse);

    REQUIRE(r.lua->set_setting("hud.hotbar.1.showIn", "In combat"));
    r.frames(2);
    CHECK(shown());
    rest_state(false);
    r.frames(2);
    CHECK_FALSE(shown());
    REQUIRE(r.lua->set_setting("hud.hotbar.1.showIn", "Out of combat"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.targetRule", "Has target"));
    r.frames(2);
    CHECK_FALSE(shown());
    world.target_id = 77;
    r.frames(2);
    CHECK_FALSE(shown()); // an id without a known spawn is not a usable target
    world.spawns[world.target_id].id = world.target_id;
    r.frames(2);
    CHECK(shown());
    REQUIRE(r.lua->set_setting("hud.hotbar.1.targetRule", "No target"));
    r.frames(2);
    CHECK_FALSE(shown());
    world.target_id = 0;
    REQUIRE(r.lua->set_setting("hud.hotbar.1.showIn", "Pet present"));
    r.frames(2);
    CHECK_FALSE(shown());
    net::Spawn pet;
    pet.spawn_id = 22;
    pet.name = "TestPet";
    pet.npc = 1;
    pet.is_pet = true;
    pet.pet_owner_id = world.player_id;
    pet.hp_percent = 90;
    conn.receive_zone_packet_for_test(net::encode(pet));
    REQUIRE(conn.pets().focused == pet.spawn_id);
    r.frames(2);
    CHECK(shown());
    REQUIRE(r.lua->set_setting("hud.hotbar.1.showIn", "No pet"));
    r.frames(2);
    CHECK_FALSE(shown());
    conn.receive_zone_packet_for_test(net::encode_delete_spawn(pet.spawn_id));
    r.frames(2);
    CHECK(shown());
    r.t.api->show("HotButtonWnd", false);
    r.frames(2);
    CHECK_FALSE(shown());
}

TEST_CASE("Hotbar Manager HUD: native tile presentation, paging and idle fade follow saved controls") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    Config config;
    app::ActionsUi actions(config, r.scratch.path() / "hailstone.ini");
    auto& store = actions.hot_buttons();
    r.t.host.actions = &actions;
    r.t.host.hot_buttons = &store;
    REQUIRE(actions.keymap().bind(static_cast<int>(game::KeyCommand::HOT1_1), 0, {0x10})); // Q
    net::Item arrows;
    arrows.id = 8005;
    arrows.name = "Arrow";
    arrows.slot = net::ItemSlot::possessions(25);
    arrows.max_stack = 200;
    arrows.stack_count = 37;
    r.t.conn.receive_zone_packet_for_test(net::encode_char_inventory({arrows}));
    store.current(0, 0) = {game::HotButtonType::InventorySlot, 25, -1, -1, "0000000000000000", 0, "Arrow"};
    store.current(0, 1) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
    r.t.api->show("HotButtonWnd", true);
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd", "100,100"));
    const auto bar_setting = [&](std::string_view name, std::string_view value) {
        REQUIRE(r.lua->set_setting("hud.hotbar.1." + std::string(name), value));
    };
    bar_setting("count", "4");
    bar_setting("rows", "2");
    bar_setting("actionText", "1");
    bar_setting("text.1.textSize", "13");
    bar_setting("text.1.textColor", "#ff0000");
    bar_setting("text.1.textAnchor", "Top left");
    bar_setting("text.1.outline", "0");
    bar_setting("text.2.textSize", "12");
    bar_setting("text.2.textColor", "#00ff00");
    bar_setting("text.2.textAnchor", "Bottom left");
    bar_setting("text.3.textSize", "15");
    bar_setting("text.3.textColor", "#0000ff");
    bar_setting("text.3.textAnchor", "Top right");
    r.frames(2);
    // The native slot still supplies all content and the real stack count. Give it a synthetic texture handle so
    // the headless fixture can inspect UVs and the real textured-action label path without loading GPU assets.
    int fixture_texture = 0;
    lua_State* lua = r.lua->state();
    lua_pushlightuserdata(lua, &fixture_texture);
    lua_setglobal(lua, "hotbarFixtureTexture");
    REQUIRE(r.run(R"lua(
local info = hs.HotButtonInfo
hs.HotButtonInfo = function(w, id, ...)
  local v = info(w, id, ...)
  if v.kind == 'item' then
    v.tex, v.u0, v.v0, v.u1, v.v1 = hotbarFixtureTexture, .1, .2, .3, .4
  end
  return v
end
local frame = -1
local function observation()
  local now = ui.GetFrameCount()
  if now ~= frame then
    rendered = { text = {}, filled = {}, borders = {}, hits = {}, triangles = 0 }
    frame = now
  end
  return rendered
end
local text, filled, border = ui.DrawText, ui.DrawRectFilled, ui.DrawRect
local hit, image, triangle = ui.InvisibleButton, ui.DrawImage, ui.DrawTriangleFilled
ui.DrawText = function(x, y, r, g, b, a, word, size)
  local t = observation().text
  t[word] = t[word] or {}
  table.insert(t[word], {x=x, y=y, r=r, g=g, b=b, a=a, size=size, opacity=ui.GetStyleAlpha()})
  return text(x, y, r, g, b, a, word, size)
end
ui.DrawRectFilled = function(x0, y0, x1, y1, ...)
  table.insert(observation().filled, {x0, y0, x1, y1})
  return filled(x0, y0, x1, y1, ...)
end
ui.DrawRect = function(x0, y0, x1, y1, ...)
  table.insert(observation().borders, {x0, y0, x1, y1})
  return border(x0, y0, x1, y1, ...)
end
ui.InvisibleButton = function(id, ...)
  local clicked = hit(id, ...)
  observation().hits[id] = {ui.GetItemRect()}
  return clicked
end
ui.DrawImage = function(tex, x0, y0, x1, y1, u0, v0, u1, v1, ...)
  observation().uv = {u0, v0, u1, v1}
  return image(tex, x0, y0, x1, y1, u0, v0, u1, v1, ...)
end
ui.DrawTriangleFilled = function(...)
  local probe = observation()
  probe.triangles = probe.triangles + 1
  return triangle(...)
end
function bounds(slot) return rendered.hits['##HB_Button' .. slot] end
function exact(rect, list)
  for _, draw in ipairs(list) do
    if math.abs(draw[1]-rect[1]) < .1 and math.abs(draw[2]-rect[2]) < .1 and
        math.abs(draw[3]-rect[3]) < .1 and math.abs(draw[4]-rect[4]) < .1 then return true end
  end
  return false
end
return true
    )lua") == "true");
    r.frames(3);
    CHECK(r.run(R"lua(
local t, a = rendered.text, bounds(1)
local key, name, count = t.Q[1], t.Arrow[2], t['37'][2]
local midX, midY = (a[1]+a[3])/2, (a[2]+a[4])/2
return #t.Q == 1 and key.size == 13 and key.r == 1 and key.x < midX and key.y < midY and
  #t.Arrow == 2 and t.Arrow[1].g == 0 and name.g == 1 and name.size == 12 and name.x < midX and name.y > midY and
  #t['37'] == 2 and count.b == 1 and count.size == 15 and count.x > midX and count.y < midY
    )lua") == "true");
    CHECK(r.run(R"lua(
local a, empty = bounds(1), bounds(3)
local rim = {a[1]+.5, a[2]+.5, a[3]-.5, a[4]-.5}
savedBox, baseUV = a, rendered.uv
return exact(empty, rendered.filled) and exact(rim, rendered.borders) and rendered.triangles == 2 and not bounds(5)
    )lua") == "true");
    REQUIRE(luaL_dostring(lua, "local b=rendered.hits['##hb_page_next']; return (b[1]+b[3])/2, (b[2]+b[4])/2") == LUA_OK);
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(static_cast<float>(lua_tonumber(lua, -2)), static_cast<float>(lua_tonumber(lua, -1)));
    lua_pop(lua, 2);
    r.frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    r.frames(1);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    r.frames(2);
    CHECK(store.base_page(0) == 1);
    store.set_page(0, 0);
    io.AddMousePosEvent(-100, -100);

    bar_setting("zoom", "1");
    bar_setting("borders", "0");
    bar_setting("grid", "0");
    bar_setting("frame", "0");
    REQUIRE(r.run(R"lua(
assert(hs.UI.hotbars.SetSetting(1, 'ShowSpinner', false))
assert(hs.UI.hotbars.SetSetting(1, 'ShowKeyMap', false))
return true
    )lua") == "true");
    bar_setting("actionText", "0");
    bar_setting("counts", "0");
    r.frames(3);
    CHECK(r.run(R"lua(
local a, empty = bounds(1), bounds(3)
local rim = {a[1]+.5, a[2]+.5, a[3]-.5, a[4]-.5}
local uv, text = rendered.uv, rendered.text
return not exact(empty, rendered.filled) and not exact(rim, rendered.borders) and #rendered.borders == 0 and
  uv[1] > baseUV[1] and uv[2] > baseUV[2] and uv[3] < baseUV[3] and uv[4] < baseUV[4] and
  rendered.triangles == 0 and not text.Q and not text.Arrow and not text['37'] and text.Sit ~= nil
    )lua") == "true");

    bar_setting("flipSlots", "1");
    bar_setting("flipRows", "1");
    bar_setting("gap", "12");
    REQUIRE(r.run("return hs.UI.hotbars.SetSetting(1, 'PercentSize', 125)") == "true");
    r.frames(2);
    CHECK(r.run(R"lua(
local a, b, c = bounds(1), bounds(2), bounds(3)
return a[1] > b[1] and a[2] < c[2] and a[3] - a[1] > savedBox[3] - savedBox[1] and a[1] - b[3] == 12
    )lua") == "true");

    bar_setting("opacity", "80");
    bar_setting("fade", "1");
    bar_setting("fadeOpacity", "25");
    bar_setting("fadeDelay", "350");
    REQUIRE(luaL_dostring(lua, "local a=bounds(2); return (a[1]+a[3])/2, (a[2]+a[4])/2") == LUA_OK);
    const ImVec2 center(static_cast<float>(lua_tonumber(lua, -2)), static_cast<float>(lua_tonumber(lua, -1)));
    lua_pop(lua, 2);
    io.AddMousePosEvent(center.x, center.y);
    r.frames(40);
    CHECK(r.run("return math.abs(rendered.text.Sit[1].opacity - .8) < .01") == "true");
    io.AddMousePosEvent(-100, -100);
    r.frames(10);
    CHECK(r.run("return math.abs(rendered.text.Sit[1].opacity - .8) < .01") == "true");
    r.frames(50);
    CHECK(r.run("return math.abs(rendered.text.Sit[1].opacity - .25) < .01") == "true");
    io.AddMousePosEvent(center.x, center.y);
    r.frames(40);
    CHECK(r.run("return math.abs(rendered.text.Sit[1].opacity - .8) < .01") == "true");
}

TEST_CASE("Hotbar Manager HUD: content changes wake only the affected bar and ignore live counts and timers") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    Config config;
    app::ActionsUi actions(config, r.scratch.path() / "hailstone.ini");
    auto& store = actions.hot_buttons();
    r.t.host.actions = &actions;
    r.t.host.hot_buttons = &store;
    for (int bar = 0; bar < 2; ++bar) {
        store.current(bar, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
        r.t.api->show(bar == 0 ? "HotButtonWnd" : "HotButtonWnd2", true);
    }
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Custom"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeHover", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeChange", "1"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeOpacity", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDelay", "350"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDuration", "100"));
    // Old, disabled settings must not prevent a bar from following the group.
    REQUIRE(r.lua->set_setting("hud.hotbar.1.fade", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.1.fadeChange", "0"));
    r.frames(2);
    REQUIRE(r.run(R"lua(
        alpha = {}
        local info = hs.HotButtonInfo
        hs.HotButtonInfo = function(w, id, ...)
            local v = info(w, id, ...)
            if id == "HB_Button1" then
                alpha[w] = ui.GetStyleAlpha()
                if w == "HotButtonWnd" then
                    local x, y = ui.GetWindowPos()
                    local width, height = ui.GetWindowSize()
                    bar1 = { x + width / 2, y + height / 2 }
                end
                v.stackCount = ui.GetFrameCount()
                v.checked = v.stackCount < 32
                if v.checked then
                    v.left, v.cooldown = (32 - v.stackCount) * 16, 1 - v.stackCount / 32
                end
            end
            return v
        end
        return true
    )lua") == "true");
    r.frames(36);
    CHECK(r.run("return alpha.HotButtonWnd < .002 and alpha.HotButtonWnd2 < .002") == "true");
    store.current(0, 1) = store.current(0, 0);
    r.frames(10);
    CHECK(r.run("return alpha.HotButtonWnd == 1 and alpha.HotButtonWnd2 < .002") == "true");
    r.frames(10); // still within the hold after finishing the fade-in
    CHECK(r.run("return alpha.HotButtonWnd == 1") == "true");
    r.frames(20);
    CHECK(r.run("return alpha.HotButtonWnd < .002") == "true");
    // One Lua social in another's place: the same look, another script.
    for (int social = 0; social < 2; ++social) store.social(social).lua = game::LuaSocial{"mq.cmd('/sit')", ""};
    store.current(0, 1) = {game::HotButtonType::Social, 0, -1, -1, "0000000000000000", 0, "Lua"};
    r.frames(60);
    CHECK(r.run("return alpha.HotButtonWnd < .002") == "true");
    store.current(0, 1).slot = 1;
    r.frames(10);
    CHECK(r.run("return alpha.HotButtonWnd == 1 and alpha.HotButtonWnd2 < .002") == "true");
    // Out of sight and not woken by the mouse, it leaves the mouse to the world.
    r.frames(40);
    CHECK(r.run("return alpha.HotButtonWnd < .002") == "true");
    const auto over_bar = [&] {
        REQUIRE(r.run("return bar1 ~= nil") == "true");
        lua_State* L = r.lua->state();
        REQUIRE(luaL_dostring(L, "return bar1[1], bar1[2]") == LUA_OK);
        ImGui::GetIO().AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 2);
        r.frames(3);
        const bool over = ImGui::GetCurrentContext()->HoveredWindow != nullptr;
        ImGui::GetIO().AddMousePosEvent(-100, -100);
        r.frames(2);
        return over;
    };
    CHECK_FALSE(over_bar());
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeHover", "1"));
    r.frames(2);
    CHECK(over_bar());
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeHover", "0"));
    r.frames(60);
    store.at(0, 1, 0) = store.current(0, 0);
    store.at(0, 1, 1) = store.current(0, 1);
    store.set_page(0, 1); // identical visible assignments, different page
    r.frames(10);
    CHECK(r.run("return alpha.HotButtonWnd == 1 and alpha.HotButtonWnd2 < .002") == "true");
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeChange", "0"));
    r.frames(30);
    store.current(0, 1) = {};
    r.frames(10);
    CHECK(r.run("return alpha.HotButtonWnd < .002 and alpha.HotButtonWnd2 < .002") == "true");
}

TEST_CASE("Hotbar Manager HUD: bar overrides and legacy fades survive changes to both defaults") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    game::HotButtonStore store;
    r.t.host.hot_buttons = &store;
    for (const auto* screen : {"HotButtonWnd", "HotButtonWnd2", "HotButtonWnd3", "HotButtonWnd4"})
        r.t.api->show(screen, true);
    REQUIRE(r.lua->set_setting("hud.idleFade.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeOpacity", "20"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDuration", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.2.fade", "1")); // pre-mode Custom
    REQUIRE(r.lua->set_setting("hud.hotbar.2.fadeOpacity", "60"));
    REQUIRE(r.lua->set_setting("hud.hotbar.2.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.2.fadeDuration", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.3.fadeMode", "Off"));
    REQUIRE(r.lua->set_setting("hud.fades.HotButtonWnd3", "1"));
    REQUIRE(r.lua->set_setting("hud.fades.HotButtonWnd4", "1"));
    // From before the manager's own idle opacity: half of the bar's own half opacity.
    r.t.api->show("HotButtonWnd5", true);
    REQUIRE(r.lua->set_setting("hud.hotbar.5.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.hotbar.5.opacity", "50"));
    ImGui::GetIO().AddMousePosEvent(-100, -100);
    r.frames(2);
    REQUIRE(r.run(R"lua(
        local alpha, info = {}, hs.HotButtonInfo
        hs.HotButtonInfo = function(w, ...)
            alpha[w] = ui.GetStyleAlpha()
            return info(w, ...)
        end
        function checkFades(first, second)
            return math.abs(alpha.HotButtonWnd - first) < .01 and math.abs(alpha.HotButtonWnd2 - second) < .01
              and alpha.HotButtonWnd3 == 1 and math.abs(alpha.HotButtonWnd4 - .5) < .01
              and math.abs(alpha.HotButtonWnd5 - .25) < .01
        end
        return true
    )lua") == "true");
    r.frames(165); // includes the original frame-menu delay and fade
    CHECK(r.run("return checkFades(.2, .6)") == "true");
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Custom"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeOpacity", "40"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDuration", "0"));
    r.frames(3);
    CHECK(r.run("return checkFades(.4, .6)") == "true");
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Off"));
    r.frames(35);
    CHECK(r.run("return checkFades(1, .6)") == "true");
    REQUIRE(r.lua->set_setting("hud.hotbar.2.fadeMode", "Use global"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Use global"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeOpacity", "30"));
    r.frames(3);
    CHECK(r.run("return checkFades(.3, .3)") == "true");
}

TEST_CASE("Hotbar Manager HUD: linked bars share hover, changes and transitions while respecting overrides") {
    RolePackRig r("modern", {"hotbuttons.lua"});
    game::HotButtonStore store;
    r.t.host.hot_buttons = &store;
    for (const auto* screen : {"HotButtonWnd", "HotButtonWnd2", "HotButtonWnd3", "HotButtonWnd4"})
        r.t.api->show(screen, true);
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd", "100,100"));
    REQUIRE(r.lua->set_setting("hud.pos.HotButtonWnd2", "100,300"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeTogether", "1"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeOpacity", "0"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDelay", "180"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDuration", "100"));
    REQUIRE(r.lua->set_setting("hud.hotbar.3.fadeMode", "Custom"));
    REQUIRE(r.lua->set_setting("hud.hotbar.3.fadeOpacity", "30"));
    REQUIRE(r.lua->set_setting("hud.hotbar.3.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.3.fadeDuration", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.4.fadeMode", "Off"));
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(-100, -100);
    r.frames(2);
    REQUIRE(r.run(R"lua(
        alpha = {}
        local info = hs.HotButtonInfo
        hs.HotButtonInfo = function(w, ...)
            alpha[w] = ui.GetStyleAlpha()
            return info(w, ...)
        end
        function linked()
            return alpha.HotButtonWnd == alpha.HotButtonWnd2 and math.abs(alpha.HotButtonWnd3 - .3) < .01
                and alpha.HotButtonWnd4 == 1
        end
        return true
    )lua") == "true");
    r.frames(25);
    CHECK(r.run("return linked() and alpha.HotButtonWnd < .002") == "true");
    store.current(1, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
    r.frames(5);
    CHECK(r.run("return linked() and alpha.HotButtonWnd > .1 and alpha.HotButtonWnd < .9") == "true");
    r.frames(6);
    CHECK(r.run("return linked() and alpha.HotButtonWnd == 1") == "true");
    r.frames(20);
    CHECK(r.run("return linked() and alpha.HotButtonWnd < .002") == "true");
    // Replay uses real redraw deadlines. Keep the hold at zero while advancing ImGui's clock.
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDelay", "0"));
    r.lua->set_paint_cache(true, true);
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            r.frames(1);
            r.lua->after_render();
        }
    };
    frames(4);
    io.AddMousePosEvent(112, 112);
    frames(30);
    CHECK(r.run("return linked() and alpha.HotButtonWnd == 1") == "true");
    io.AddMousePosEvent(-100, -100);
    frames(5);
    CHECK(r.run("return linked() and alpha.HotButtonWnd > .1 and alpha.HotButtonWnd < .9") == "true");
    frames(10);
    CHECK(r.run("return linked() and alpha.HotButtonWnd < .002") == "true");
    io.AddMousePosEvent(112, 112);
    frames(12);
    r.t.api->show("HotButtonWnd", false);
    frames(28);
    CHECK(r.run("return alpha.HotButtonWnd2 < .002") == "true");
    r.lua->set_paint_cache(false, false);
    r.t.api->show("HotButtonWnd", true);
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Custom"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeOpacity", "20"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDuration", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeDelay", "0"));
    REQUIRE(r.lua->set_setting("hud.hotbar.2.opacity", "70"));
    r.frames(5);
    CHECK(r.run("return alpha.HotButtonWnd == 1 and math.abs(alpha.HotButtonWnd2 - .7) < .01") == "true");
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeTogether", "0"));
    r.frames(5);
    CHECK(r.run("return alpha.HotButtonWnd == 1 and math.abs(alpha.HotButtonWnd2 - .2) < .01") == "true");
}

TEST_CASE("Hotbar Manager HUD: memorizing, changing a discipline and switching actions each wake their window") {
    RolePackRig r("modern", {"spellgems.lua", "combatability.lua", "actions.lua"});
    net::PlayerProfile profile;
    profile.class_ = 4; // Rangers can open the discipline window and memorize spells.
    r.t.conn.set_profile_for_test(profile);
    for (const auto* screen : {"CastSpellWnd", "CombatAbilityWnd", "ActionsWindow"}) {
        r.t.api->show(screen, true);
        REQUIRE(r.t.api->shown(screen));
    }
    for (const std::string prefix : {"hud.spellBar.", "hud.actionWindow.CombatAbilityWnd.", "hud.actionWindow.ActionsWindow."}) {
        REQUIRE(r.lua->set_setting(prefix + "fade", "1"));
        REQUIRE(r.lua->set_setting(prefix + "fadeHover", "0"));
        REQUIRE(r.lua->set_setting(prefix + "fadeDelay", "250"));
        REQUIRE(r.lua->set_setting(prefix + "fadeDuration", "0"));
    }
    r.frames(2);
    REQUIRE(r.run(R"lua(
        local begin, gem, text, shown = ui.Begin, hs.GemInfo, hs.WindowText, hs.ChildShown
        alpha, spell, discipline, sit = {}, 20, "Defend", false
        ui.Begin = function(name, ...)
            local id = name:match("###modern%.(.+)$")
            if id then alpha[id] = ui.GetStyleAlpha() end
            return begin(name, ...)
        end
        hs.GemInfo = function(w, id, ...)
            local v = gem(w, id, ...)
            if id == "CSPW_Spell0" then v.shown, v.spellId, v.left = true, spell, ui.GetFrameCount() end
            return v
        end
        hs.WindowText = function(w, id)
            if id == "CAW_Button1" then return discipline end
            return text(w, id)
        end
        hs.ChildShown = function(w, id)
            if id == "AMP_SitButton" then return sit end
            return shown(w, id)
        end
        function idle(key) return math.abs(alpha[key] - .2) < .01 end
        return true
    )lua") == "true");
    r.frames(25);
    CHECK(r.run("return idle('CastSpellWnd') and idle('CombatAbilityWnd') and idle('ActionsWindow')") == "true");
    // Only the numbered bars get the hotbar-wide override. The other windows can
    // return to the UI default while retaining their custom values.
    REQUIRE(r.lua->set_setting("hud.hotbar.global.fadeMode", "Off"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fade", "1"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDelay", "250"));
    REQUIRE(r.lua->set_setting("hud.idleFade.fadeDuration", "0"));
    for (const std::string prefix : {"hud.spellBar.", "hud.actionWindow.CombatAbilityWnd.", "hud.actionWindow.ActionsWindow."}) {
        REQUIRE(r.lua->set_setting(prefix + "fadeMode", "Use global"));
        REQUIRE(r.lua->set_setting(prefix + "fadeChange", "0"));
    }
    r.frames(3);
    REQUIRE(r.run("spell = 21; return true") == "true");
    r.frames(3);
    CHECK(r.run("return alpha.CastSpellWnd == 1 and idle('CombatAbilityWnd') and idle('ActionsWindow')") == "true");
    REQUIRE(r.run("discipline, sit = 'Guard', true; return true") == "true");
    r.frames(3);
    CHECK(r.run("return alpha.CombatAbilityWnd == 1 and alpha.ActionsWindow == 1") == "true");
    r.frames(20);
    CHECK(r.run("return idle('CastSpellWnd') and idle('CombatAbilityWnd') and idle('ActionsWindow')") == "true");
}

TEST_CASE("hs.PlaySoundTest: asks the host to play an Individual Sounds option and reports whether it knew it") {
    constexpr int kKnownResult = -2, kUnknownResult = -1; // stack indices of the two returned booleans
    hailstone::test::ScratchDir root_scratch("ui_windows_play_sound_test");
    fs::create_directories(root_scratch.path());
    GameDir game(root_scratch.path());
    Harness t(game);
    std::vector<std::string> played;
    t.host.play_sound_test = [&](std::string_view option) {
        played.emplace_back(option);
        return option == "thunder";
    };
    std::unique_ptr<lua_State, decltype(&lua_close)> L(luaL_newstate(), &lua_close);
    REQUIRE(L);
    luaL_openlibs(L.get());
    lua_newtable(L.get());
    t.api->register_functions(L.get());
    lua_setglobal(L.get(), "hs");
    t.api->begin_frame();
    REQUIRE(luaL_dostring(L.get(), "return hs.PlaySoundTest('thunder'), hs.PlaySoundTest('nothing')") == LUA_OK);
    CHECK(lua_toboolean(L.get(), kKnownResult) == 1);
    CHECK(lua_toboolean(L.get(), kUnknownResult) == 0);
    CHECK(played == std::vector<std::string>{"thunder", "nothing"});
    // The call is also a member of the settings group of hs.UI.
    lua_settop(L.get(), 0);
    REQUIRE(luaL_dostring(L.get(), "return type(hs.UI.settings.PlaySoundTest)") == LUA_OK);
    CHECK(std::string(lua_tostring(L.get(), -1)) == "function");
}

TEST_CASE("Individual Sounds: both packs' volume rules clamp, snap, step, parse typed text and reset") {
    // The values the rules are asked about, and what they must answer (0..100, steps of 5).
    constexpr int kTooHigh = 999, kBelowZero = -20, kOffStep = 37, kOnStep = 35, kNextStepUp = 40, kTopStep = 100;
    constexpr int kFullVolume = 100, kSoundCount = 12;
    for (const char* pack : {"modern", "gamepad"}) {
        CAPTURE(pack);
        const auto file = fs::path(__FILE__).parent_path().parent_path() / "ui" / pack / "lib" / "sound_volumes.lua";
        std::unique_ptr<lua_State, decltype(&lua_close)> L(luaL_newstate(), &lua_close);
        REQUIRE(L);
        luaL_openlibs(L.get());
        REQUIRE(luaL_dofile(L.get(), file.string().c_str()) == LUA_OK);
        lua_setglobal(L.get(), "V");
        // Each expression is run alone and returns one number (or nil).
        auto number = [&](const std::string& expression) -> std::optional<lua_Integer> {
            REQUIRE(luaL_dostring(L.get(), ("return " + expression).c_str()) == LUA_OK);
            std::optional<lua_Integer> value;
            if (lua_isinteger(L.get(), -1)) value = lua_tointeger(L.get(), -1);
            lua_settop(L.get(), 0);
            return value;
        };
        CHECK(number("V.clamp(" + std::to_string(kTooHigh) + ")") == kFullVolume);
        CHECK(number("V.clamp(" + std::to_string(kBelowZero) + ")") == 0);
        CHECK(number("V.snap(" + std::to_string(kOffStep) + ")") == kOnStep);
        CHECK(number("V.step(" + std::to_string(kOnStep) + ", 1)") == kNextStepUp);
        CHECK(number("V.step(" + std::to_string(kTopStep) + ", 1)") == kTopStep);
        CHECK(number("V.step(0, -1)") == 0);
        CHECK(number("V.parse('" + std::to_string(kTooHigh) + "')") == kFullVolume); // typed 999: the box shows 100
        CHECK(number("V.parse('" + std::to_string(kOnStep) + "')") == kOnStep);
        CHECK(number("V.parse('')") == std::nullopt);                          // nothing typed yet: no change
        CHECK(number("#V.SOUNDS") == kSoundCount);

        // Reset: every volume the client has goes to 100, one it lacks is left alone.
        REQUIRE(luaL_dostring(L.get(), R"lua(
            local labels = {}
            for _, entry in ipairs(V.SOUNDS) do labels[entry[1]] = entry[2] end
            assert(labels.aa_gain == "AA gain" and labels.level_up == "Level-up")
            local set = {}
            local function option(name) if name ~= "thunder" then return 0 end end
            V.reset(option, function(name, value) set[name] = value end)
            local count = 0
            for _ in pairs(set) do count = count + 1 end
            return count, set.aa_gain, set.level_up, set.thunder
        )lua") == LUA_OK);
        CHECK(lua_tointeger(L.get(), -4) == kSoundCount - 1);
        CHECK(lua_tointeger(L.get(), -3) == kFullVolume);
        CHECK(lua_tointeger(L.get(), -2) == kFullVolume);
        CHECK(lua_isnil(L.get(), -1));
    }
}

TEST_CASE("Gamepad Sounds page: every click of a row's button does exactly one action") {
    // The geometry of a row as drawn (x positions): the Test chip, the - arrow, the + arrow; and where clicks land.
    constexpr lua_Integer kChipFrom = 100, kChipTo = 180, kLeftArrow = 400, kRightArrow = 520, kArrowReach = 14;
    constexpr lua_Integer kRowRight = 600, kRowBottom = 56, kInsideY = 28, kOutsideY = 500; // the row's rectangle, and mouse heights
    constexpr lua_Integer kOnChip = 140, kOnLeftArrow = 405, kOnRightArrow = 515, kOnBody = 300;
    const auto file = fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad" / "lib" / "sound_volumes.lua";
    std::unique_ptr<lua_State, decltype(&lua_close)> L(luaL_newstate(), &lua_close);
    REQUIRE(L);
    luaL_openlibs(L.get());
    REQUIRE(luaL_dofile(L.get(), file.string().c_str()) == LUA_OK);
    lua_setglobal(L.get(), "V");
    const std::pair<const char*, lua_Integer> globals[] = {{"CHIP_FROM", kChipFrom}, {"CHIP_TO", kChipTo},
        {"LEFT", kLeftArrow}, {"RIGHT", kRightArrow}, {"REACH", kArrowReach}, {"ON_CHIP", kOnChip},
        {"ON_LEFT", kOnLeftArrow}, {"ON_RIGHT", kOnRightArrow}, {"ON_BODY", kOnBody},
        {"ROW_RIGHT", kRowRight}, {"ROW_BOTTOM", kRowBottom}, {"INSIDE_Y", kInsideY}, {"OUTSIDE_Y", kOutsideY}};
    for (const auto& [name, value] : globals) {
        lua_pushinteger(L.get(), value);
        lua_setglobal(L.get(), name);
    }
    // This runs the page's decision path (overRow -> clickTarget -> activation -> perform), not W.list's own click
    // sequence: that the list calls the callback once per press and release is not automated (try it in the game:
    // click a Test chip, an arrow and a row's body; press A on a row with the mouse elsewhere).
    REQUIRE(luaL_dostring(L.get(), R"lua(
        local counts = { test = 0, press = 0, up = 0, down = 0 }
        local function total() return counts.test + counts.press + counts.up + counts.down end
        local volume = { "Thunder", "100 %", function(dir) if dir > 0 then counts.up = counts.up + 1 else counts.down = counts.down + 1 end end,
                         test = "thunder" }
        local reset = { "Reset", "", nil, press = function() counts.press = counts.press + 1 end }
        local plain = { "Plain", "On", volume[3] }
        local geo = { chipX0 = CHIP_FROM, chipX1 = CHIP_TO, leftX = LEFT, rightX = RIGHT }
        local function click(row, source, x, rowGeo, y)
          local before = total()
          rowGeo.rowX0, rowGeo.rowX1, rowGeo.rowY0, rowGeo.rowY1 = 0, ROW_RIGHT, 0, ROW_BOTTOM
          -- a mouse release beside the row is no click on it: it is the pad's A, whatever the mouse did
          if source == "mouse" and not V.overRow(rowGeo, x, y or INSIDE_Y) then source = "pad" end
          local target = source == "mouse" and V.clickTarget(rowGeo, x, REACH) or nil
          V.perform(row, V.activation(row, source, target), function() counts.test = counts.test + 1 end)
          return total() - before
        end
        local out = {}
        -- the volume row: chip tests, arrows step down / up, body and A: nothing / test
        out[#out + 1] = click(volume, "mouse", ON_CHIP, geo) * 100 + counts.test
        out[#out + 1] = click(volume, "mouse", ON_LEFT, geo) * 100 + counts.down
        out[#out + 1] = click(volume, "mouse", ON_RIGHT, geo) * 100 + counts.up
        out[#out + 1] = click(volume, "mouse", ON_BODY, geo)
        out[#out + 1] = click(volume, "pad", ON_BODY, geo) * 100 + counts.test
        -- the reset row presses once however it was clicked; a plain row steps up on its body
        out[#out + 1] = click(reset, "mouse", ON_BODY, {}) * 100 + counts.press
        out[#out + 1] = click(reset, "pad", ON_BODY, {}) * 100 + counts.press
        out[#out + 1] = click(plain, "mouse", ON_BODY, { leftX = LEFT, rightX = RIGHT }) * 100 + counts.up
        -- A on a volume row while a stray mouse release happens beside it: still just a test
        out[#out + 1] = click(volume, "mouse", ON_CHIP, geo, OUTSIDE_Y) * 100 + counts.test
        return table.unpack(out)
    )lua") == LUA_OK);
    // each value: actions done by that click x 100 + the counter that must have moved
    constexpr lua_Integer kOne = 100;
    const lua_Integer expected[] = {kOne + 1, kOne + 1, kOne + 1, 0, kOne + 2, kOne + 1, kOne + 2, kOne + 2, kOne + 3};
    constexpr int kExpectedCount = 9;
    for (int n = 0; n < kExpectedCount; ++n) {
        CAPTURE(n);
        CHECK(lua_tointeger(L.get(), n - kExpectedCount) == expected[n]);
    }
}
