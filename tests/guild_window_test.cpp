// The guild window's roster over the hs API (app/lua_ui_social.cpp GuildWindow).
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/byte_io.h"
#include "core/game_dir.h"
#include "mock_server/harness.h"
#include "mq/commands.h"
#include "mq/tlo.h"
#include "net/game_connection.h"
#include "net/social_packets.h"
#include "plugin/hooks.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

std::string run(lua_State* L, const std::string& code) {
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        std::string e = lua_tostring(L, -1);
        lua_settop(L, 0);
        return "error: " + e;
    }
    std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
    lua_settop(L, 0);
    return out;
}

net::AppPacket roster(std::initializer_list<const char*> names) {
    net::GuildMemberList l;
    l.player_name = "Tester";
    l.guild_id = 3;
    for (const char* n : names) {
        net::GuildMember m;
        m.name = n;
        m.level = 50;
        m.rank = 5;
        m.zone_id = 2;
        l.members.push_back(m);
    }
    return net::encode(l);
}

net::AppPacket guild_directory() {
    ByteWriter w;
    w.zeros(64);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(3);
    w.fixed_string("Home Guild", 11);
    w.le<std::uint32_t>(7);
    w.fixed_string("Other Guild", 12);
    return {0x507a, w.take()};
}

} // namespace

TEST_CASE("mock server: guild directory and roster changes reconcile current guild state") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    conn.receive_zone_packet_for_test(guild_directory());
    conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 22, 3}));
    conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 23, 1}));
    conn.receive_zone_packet_for_test(roster({"Gennro", "Alice"}));
    REQUIRE(conn.guild().members.size() == 2);

    ByteWriter details;
    details.le<std::uint32_t>(3);
    details.fixed_string("Alice", 64);
    details.le<std::uint32_t>(20);
    details.le<std::uint32_t>(120);
    details.le<std::uint32_t>(1);
    conn.receive_zone_packet_for_test({0x69b9, details.take()});
    CHECK(conn.guild().members[1].zone_id == 20);
    CHECK(conn.guild().members[1].last_on == 120);
    CHECK(conn.guild().members[1].offline_mode);
    CHECK(game::guild_member_zone(conn.guild().members[1], conn.strings()) == conn.strings().format(13338, {}));

    ByteWriter presence;
    presence.le<std::uint32_t>(3);
    presence.fixed_string("Alice", 64);
    presence.le<std::uint16_t>(22);
    presence.le<std::uint16_t>(513);
    presence.le<std::uint32_t>(121);
    presence.le<std::uint32_t>(0);
    net::AppPacket presence_packet(0x69b9, presence.take());
    const auto decoded = net::decode_guild_member_update(presence_packet);
    REQUIRE(decoded);
    CHECK(decoded->instance_id == 513);
    conn.receive_zone_packet_for_test(presence_packet);
    CHECK(conn.guild().members[1].zone_id == 22);
    CHECK(conn.guild().members[1].last_on == 121);
    CHECK_FALSE(conn.guild().members[1].offline_mode);

    const auto rename_member = [&](std::uint32_t guild) {
        ByteWriter w;
        w.le(guild);
        w.fixed_string("alice", 64);
        w.fixed_string("Althea", 64);
        conn.receive_zone_packet_for_test({0x3b26, w.take()});
    };
    rename_member(7);
    CHECK(conn.guild().members[1].name == "Alice");
    rename_member(3);
    CHECK(conn.guild().members[1].name == "Althea");
    CHECK(conn.guild().members[1].zone_id == 22);
    CHECK(conn.guild().members[1].level == 50);

    ByteWriter directory_update;
    directory_update.le<std::uint32_t>(3);
    directory_update.fixed_string("Renamed Guild", 14);
    conn.receive_zone_packet_for_test({0x2dcb, directory_update.take()});
    CHECK(conn.guild().name_of(3) == "Renamed Guild");
    ByteWriter rename_guild;
    rename_guild.le<std::uint32_t>(7);
    rename_guild.fixed_string("Different Guild", 64);
    conn.receive_zone_packet_for_test({0x61db, rename_guild.take()});
    CHECK(conn.guild().name_of(7) == "Different Guild");
    conn.receive_zone_packet_for_test({0x2dcb, {std::byte{7}, std::byte{}, std::byte{}, std::byte{}, std::byte{'x'}}});
    CHECK(conn.guild().name_of(7) == "Different Guild");

    ByteWriter move;
    move.le<std::uint32_t>(3);
    move.le<std::uint32_t>(11);
    conn.receive_zone_packet_for_test({0x5e04, move.take()});
    CHECK(conn.guild().guild_id == 11);
    CHECK(conn.guild().name_of(3).empty());
    CHECK(conn.guild().name_of(11) == "Renamed Guild");
    REQUIRE(conn.world().player());
    CHECK(conn.world().player()->guild_id == 11);
    CHECK(conn.guild().members.size() == 2);

    conn.receive_zone_packet_for_test({0x6dab, {std::byte{11}, std::byte{}, std::byte{}, std::byte{}}});
    CHECK_FALSE(conn.guild().in_guild());
    CHECK(conn.guild().members.empty());
    CHECK(conn.guild().name_of(11).empty());
    CHECK(conn.guild().name_of(7) == "Different Guild");
    CHECK(conn.world().player()->guild_id == 0xffffffff);
}

TEST_CASE("mock server: guild notices and diplomacy replies use the received guild data") {
    test::MockEqServer server;
    test::EmptyGameDir dir;
    std::ofstream(dir.path() / "eqstr_us.txt", std::ios::app)
        << "637 Banner planted by %1 in %2.\n638 Banner removed for %1.\n"
        << "1396 Guild created.\n1397 Guild creation failed.\n5320 %1 created %2 for %3.\n"
        << "6702 %1 refused war.\n6703 War failed.\n6704 %1 refused peace.\n6705 Peace failed.\n"
        << "9048 %1 from %2 offers %3 days of war.\n9049 %1 from %2 offers peace.\n";
    GameDir game(dir.path());
    net::GameConnection conn(game, test::quick_options());
    const auto until = [&](const std::function<bool()>& done) {
        return test::pump([&] { conn.update(); server.poll(); }, done);
    };
    conn.start(server.ticket());
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::CharacterSelect; }));
    conn.enter_world("Gennro");
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::InZone && conn.player_status().max_hp; }));
    conn.receive_zone_packet_for_test(guild_directory());
    conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 22, 3}));
    conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 23, 1}));
    const auto notice = [&](const std::string& expected) {
        while (auto line = conn.poll_chat()) {
            if (line->text == expected) return true;
        }
        return false;
    };

    ByteWriter planted;
    planted.le<std::uint32_t>(0);
    planted.le<std::uint32_t>(0x8002);
    planted.le<std::uint32_t>(7);
    conn.receive_zone_packet_for_test({0x72d3, planted.take()});
    CHECK(notice("Banner planted by Other Guild in North Qeynos."));
    conn.receive_zone_packet_for_test({0x3651, {std::byte{}, std::byte{}, std::byte{}, std::byte{},
                                               std::byte{7}, std::byte{}, std::byte{}, std::byte{}}});
    CHECK(notice("Banner removed for Other Guild."));
    CHECK_FALSE(conn.guild_banner().status);

    const auto create = [&](const std::string& name, int result) {
        ByteWriter w;
        w.zeros(68);
        w.fixed_string(name, 64);
        w.zeros(64);
        w.le<std::int32_t>(result);
        conn.receive_zone_packet_for_test({0x6f22, w.take()});
    };
    create("Gennro", 1);
    CHECK_FALSE(notice("Guild created."));
    create("Alice", 1);
    CHECK(notice("Guild created."));
    create("Gennro", 0);
    CHECK(notice("Guild creation failed."));

    ByteWriter neighborhood;
    neighborhood.le<std::uint32_t>(3);
    neighborhood.fixed_string("Alice", 64);
    neighborhood.fixed_string("Willow Lane", 12);
    conn.receive_zone_packet_for_test({0x1d3c, neighborhood.take()});
    CHECK(notice("Alice created Willow Lane for Home Guild."));

    const auto diplomacy = [&](std::uint16_t wire, int days, int status) {
        ByteWriter w;
        w.fixed_string("Gennro", 64);
        w.fixed_string("Alice", 64);
        w.le<std::uint32_t>(7);
        w.le<std::int32_t>(days);
        w.le<std::int32_t>(status);
        conn.receive_zone_packet_for_test({wire, w.take()});
    };
    diplomacy(0x1ffb, 3, 1);
    REQUIRE(conn.confirmation());
    CHECK(conn.confirmation()->text == "Alice from Other Guild offers 3 days of war.");
    CHECK(conn.confirmation()->timeout_ms == 10000);
    conn.answer_confirmation(true);
    REQUIRE(until([&] { return test::MockEqServer::count(server.zone_log, net::Op::GuildWarResult) == 1; }));
    diplomacy(0x67e3, 0, 1);
    REQUIRE(conn.confirmation());
    CHECK(conn.confirmation()->text == "Alice from Other Guild offers peace.");
    conn.answer_confirmation(false);
    REQUIRE(until([&] { return test::MockEqServer::count(server.zone_log, net::Op::GuildPeaceResult) == 1; }));
    for (const auto wire : {0x6718, 0x2f3e}) {
        const auto reply = std::find_if(server.zone_log.begin(), server.zone_log.end(),
                                         [wire](const net::AppPacket& p) { return p.opcode == wire; });
        REQUIRE(reply != server.zone_log.end());
        REQUIRE(reply->data.size() == 140);
        ByteReader r(reply->data);
        CHECK(r.fixed_string(64) == "Gennro");
        CHECK(r.fixed_string(64) == "Gennro");
        CHECK(r.le<std::uint32_t>() == 7);
        CHECK(r.le<std::int32_t>() == (wire == 0x6718 ? 3 : 0));
        CHECK(r.le<std::int32_t>() == (wire == 0x6718 ? 0 : -2));
    }

    diplomacy(0x6718, 3, -2);
    CHECK(notice("Alice refused war."));
    diplomacy(0x6718, 3, -5);
    CHECK(notice("War failed."));
    diplomacy(0x2f3e, 0, -2);
    CHECK(notice("Alice refused peace."));
    diplomacy(0x2f3e, 0, -5);
    CHECK(notice("Peace failed."));
}

TEST_CASE("guild window: counts skip row formatting and requested rows survive unchanged frames") {
    struct Classes : game::ServerExtension {
        mutable int calls = 0;
        std::uint32_t guild_member_classes(const net::GameConnection&, std::uint32_t) const override {
            ++calls;
            return 0;
        }
    };
    auto classes = std::make_shared<Classes>();
    net::ConnectionOptions options;
    options.plugins = classes;
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        hailstone::test::ScratchDir scratch("guild_window");
        GameDir game(scratch.path());
        net::GameConnection conn(game, options);
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");

        const std::string list = "'GuildManagementWnd', 'MemberList'";
        auto& world = conn.world_for_test();
        world.player_id = 10;
        world.spawns[10].id = 10;
        conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 22, 3}));
        REQUIRE(conn.guild().guild_id == 3);
        conn.receive_zone_packet_for_test(roster({"Alice", "Bob", "Carl"}));
        api.begin_frame();
        auto summary = [&] {
            return api.child_text("GuildManagementWnd", "Hailstone_GuildRoster").value_or("");
        };
        const auto initial = summary();
        CHECK(initial.starts_with("3,3,"));
        CHECK(run(L, "return (hs.ListInfo(" + list + "))") == "3");
        CHECK(classes->calls == 0);
        CHECK(run(L, "return hs.ListRow(" + list + ", 1)[1]") == "Bob");
        const int formatted = classes->calls;
        CHECK(formatted > 0);
        api.begin_frame();
        CHECK(summary() == initial);
        CHECK(run(L, "return hs.ListRow(" + list + ", 1)[1]") == "Bob");
        CHECK(classes->calls == formatted);
        CHECK(run(L, "return hs.WindowList(" + list + ")[3][1]") == "Carl");
        CHECK(classes->calls == formatted * 3);
        CHECK(run(L, "return (select(3, hs.ListInfo(" + list + ")))") == "-1");
        // A click selects at once, in the same frame.
        CHECK(run(L, "return hs.ListClick(" + list + ", 2, 'left')") == "true");
        CHECK(run(L, "return (select(3, hs.ListInfo(" + list + ")))") == "2");
        // A new roster shows from the next frame, the selection kept by name.
        conn.receive_zone_packet_for_test(roster({"Aaron", "Alice", "Bob", "Carl"}));
        api.begin_frame();
        CHECK(run(L, "return (hs.ListInfo(" + list + "))") == "4");
        CHECK(run(L, "return hs.ListRow(" + list + ", 0)[1]") == "Aaron");
        CHECK(run(L, "return (select(3, hs.ListInfo(" + list + ")))") == "3");
        const auto before = summary();
        conn.receive_zone_packet_for_test(roster({"Carl", "Alice", "Bob", "Dora"}));
        api.begin_frame();
        CHECK(summary() != before);
        CHECK(run(L, "return (select(3, hs.ListInfo(" + list + ")))") == "0");
        CHECK(api.list_texts("GuildManagementWnd", "MemberList").at(3) == "Dora");
        conn.receive_zone_packet_for_test(net::encode_guild_rank_name(5, "Officer"));
        api.begin_frame();
        CHECK(run(L, "return hs.ListRow(" + list + ", 1)[4]") == "Officer");
        ByteWriter presence;
        presence.le<std::uint32_t>(3);
        presence.fixed_string("Alice", 64);
        presence.le<std::uint32_t>(0);
        presence.le<std::uint32_t>(120);
        presence.le<std::uint32_t>(0);
        conn.receive_zone_packet_for_test({0x69b9, presence.take()});
        api.begin_frame();
        CHECK(summary().starts_with("4,3,"));
        CHECK(api.list_rows("GuildManagementWnd", "MemberList").at(1).at(6).empty());
        CHECK(api.click_child("GuildManagementWnd", "ShowOfflineButton", "left"));
        CHECK(summary().starts_with("3,3,"));
        CHECK(run(L, "return hs.ListRow(" + list + ", 1)[1]") == "Bob");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("guild window: Go to URL and Join Channel send the guild's text as it is; only an http(s) page opens") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        hailstone::test::ScratchDir scratch("guild_window_links");
        GameDir game(scratch.path());
        plugin::Hooks hooks;
        net::ConnectionOptions opts;
        opts.hooks = &hooks;
        net::GameConnection conn(game, opts);
        // MQ's command filter (${...} with the player's read permission), then what reaches the interpreter.
        mq::Registry reg;
        mq::register_game_tlos(reg);
        mq::Context mctx;
        mctx.registry = &reg;
        mctx.conn = &conn;
        mq::CommandEnv ce;
        ce.hooks = &hooks;
        ce.registry = &reg;
        ce.context = [&]() -> const mq::Context& { return mctx; };
        mq::Commands commands(ce);
        std::vector<std::string> lines;
        const auto capture = hooks.new_owner("capture");
        hooks.on_command_line(capture, [&](std::string& line) {
            lines.push_back(line);
            return plugin::Flow::Drop;
        });

        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        auto click = [&](const char* button) {
            api.begin_frame();
            return run(L, std::string("return hs.ClickChild('GuildManagementWnd', '") + button + "', 'left')");
        };
        auto set = [&](std::uint32_t action, const std::string& text) {
            net::AppPacket p = net::encode_guild_update_text(action, text);
            conn.receive_zone_packet_for_test(p);
        };

        // An officer's text holding ${...}: sent as it is, not filled in with the clicker's state.
        set(0, "https://guild.example.org/?who=${Me.Name}");
        set(1, "chan${Me.Name}");
        CHECK(click("GotoURL") == "true");
        CHECK(click("JoinChannel") == "true");
        REQUIRE(lines.size() == 2);
        CHECK(lines[0] == "/url https://guild.example.org/?who=${Me.Name}");
        CHECK(lines[1] == "/join chan${Me.Name}");

        // Only web pages: another scheme is not opened; one without a scheme gets http://, as /www.
        lines.clear();
        set(0, "javascript:alert(1)");
        CHECK(click("GotoURL") == "true");
        set(0, "file:///etc/passwd");
        CHECK(click("GotoURL") == "true");
        CHECK(lines.empty());
        set(0, "www.guild.example.org");
        CHECK(click("GotoURL") == "true");
        REQUIRE(lines.size() == 1);
        CHECK(lines[0] == "/url http://www.guild.example.org");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("mock server: guild banner page selects kits, edits a draft, and saves the chosen appearance") {
    using namespace hailstone::test;
    auto config = MockConfig::standard();
    auto& zone = config.zones.at(2);
    zone.start_x = 40.0f;
    zone.start_y = -15.0f;
    zone.start_z = 4.0f;
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(std::move(config), std::move(options));
    REQUIRE(rig.to_zone());
    constexpr std::uint32_t guild_id = 3, rank = 5;
    rig.conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 22, guild_id}));
    rig.conn.receive_zone_packet_for_test(net::encode(net::SpawnAppearance{0, 23, rank}));
    for (std::uint32_t permission : {1u, 2u, 3u})
        rig.conn.receive_zone_packet_for_test(net::encode_guild_rank_permission(rank, permission, true, guild_id));

    SUBCASE("while the camp countdown runs") {
        rig.conn.camp();
        REQUIRE(rig.conn.state() == net::ConnectionState::Camping);
    }
    SUBCASE("while standing") {}

    ScratchDir scratch("guild_banner_categories");
    std::filesystem::create_directories(scratch.path() / "Resources");
    std::ofstream(scratch.path() / "Resources" / "BannerCategories.txt") << "7^Fixture category\n";
    GameDir game(scratch.path());
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &rig.conn;
        host.game = &game;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        REQUIRE(run(L, "g = 'GuildManagementWnd'; list = 'BannerKitList'; "
                       "function click(child) return hs.ClickChild(g, child, 'left') end; "
                       "function enabled(child) return (hs.ChildState(g, child)) end; "
                       "function value(child) return (hs.WindowText(g, child)) end; "
                       "hs.ShowWindow(g, true); hs.SetTabPage(g, 'Subwindows', 4); return true") == "true");
        CHECK(run(L, "return hs.ChildShown(g, 'BannerData')") == "false");
        CHECK(run(L, "return (hs.ComboInfo(g, 'BannerFilter'))[2]") == "Fixture category");
        CHECK(run(L, "return hs.ComboSelect(g, 'BannerFilter', 1)") == "true");
        const auto filtered = [&] {
            return std::ranges::any_of(rig.server.zone_log, [](const auto& packet) {
                if (packet.opcode != net::to_wire(net::Op::GuildBannerKitRequest) || packet.data.size() != 141) return false;
                ByteReader reader(packet.data);
                reader.seek(137);
                return reader.le<std::uint32_t>() == (1u << 7);
            });
        };
        REQUIRE(rig.until(filtered));
        clock.hold();

        ByteWriter kits;
        kits.zeros(4);
        kits.le<std::uint32_t>(2);
        kits.le<std::uint32_t>(5);
        kits.le<std::uint32_t>(3);
        kits.le<std::uint32_t>(50);
        kits.fixed_string("Fixture available kit", 128);
        kits.le<std::uint8_t>(1);
        kits.le<std::uint32_t>(100);
        kits.le<std::uint32_t>(60);
        kits.fixed_string("Fixture unavailable kit", 128);
        kits.le<std::uint8_t>(0);
        kits.le<std::uint32_t>(101);
        rig.conn.receive_zone_packet_for_test({net::to_wire(net::Op::GuildBannerKitList), kits.take()});
        const auto status_packet = [](std::uint32_t mode) {
            ByteWriter status;
            status.zeros(4);
            status.le(mode);
            status.zeros(4);
            status.le<std::uint32_t>(40);
            status.le<std::uint32_t>(102);
            status.le<std::int32_t>(3661000);
            status.fixed_string("Fixture active banner", 128);
            status.zeros(16);
            status.le<std::uint32_t>(40);
            status.le<std::uint32_t>(4);
            status.le<std::uint32_t>(1);
            status.le<std::uint32_t>(0x102030);
            status.le<std::uint32_t>(0xabcdef);
            return net::AppPacket{net::to_wire(net::Op::GuildBannerStatus), status.take()};
        };
        rig.conn.receive_zone_packet_for_test(status_packet(0));
        api.begin_frame();

        CHECK(run(L, "return hs.ChildShown(g, 'BannerData')") == "true");
        CHECK(run(L, "return (hs.ListInfo(g, list))") == "3");
        CHECK(run(L, "return hs.ListRow(g, list, 0)[2]") == "Fixture active banner");
        CHECK(run(L, "return value('TimeRemainingValueLabel')") == "01:01:01");
        CHECK(run(L, "return enabled('RemoveBannerButton')") == "false");
        CHECK(run(L, "return hs.ListClick(g, list, 0, 'left')") == "true");
        CHECK(run(L, "return enabled('RemoveBannerButton')") == "true");
        CHECK(run(L, "return hs.ListClick(g, list, 1, 'left')") == "true");
        CHECK(run(L, "return enabled('PlantBannerButton')") == "true");
        CHECK(run(L, "return enabled('RemoveBannerButton')") == "false");
        CHECK(run(L, "return click('PlantBannerButton')") == "true");
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerPlant) == 1;
        }));
        const auto plant = std::ranges::find_if(rig.server.zone_log, [](const auto& packet) {
            return packet.opcode == net::to_wire(net::Op::GuildBannerPlant);
        });
        REQUIRE(plant != rig.server.zone_log.end());
        ByteReader placement(plant->data);
        CHECK(placement.le<std::uint32_t>() == 50);
        placement.seek(68);
        CHECK(placement.f32() == -15.0f); // native plant puts server Y first, unlike ordinary spawn positions
        CHECK(placement.f32() == 40.0f);
        CHECK(placement.f32() == 4.0f);
        CHECK(placement.le<std::uint8_t>() == 1);

        REQUIRE(rig.conn.zone_info());
        const auto allowed = *rig.conn.zone_info();
        auto prohibited = allowed;
        prohibited.banner_placement = net::BannerPlacement::CannotPlace;
        rig.conn.receive_zone_packet_for_test(net::encode(prohibited));
        CHECK(run(L, "return enabled('PlantBannerButton')") == "false");
        rig.conn.receive_zone_packet_for_test(net::encode(allowed));
        CHECK(run(L, "return enabled('PlantBannerButton')") == "true");
        CHECK(run(L, "return hs.ListClick(g, list, 2, 'left')") == "true");
        CHECK(run(L, "return enabled('PlantBannerButton')") == "false");

        // The status handler @0x685670 asks again (RequestBannerKitList @0x684ad0: kit list and status requests)
        // after a mode 2 reply only while the editor is open.
        const auto requests = [&] {
            return std::pair{MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerKitRequest),
                             MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerStatusRequest)};
        };
        const auto settle = [&] {
            int frames = 0;
            rig.until([&] {
                clock.advance(2ms);
                return ++frames > 25;
            });
        };
        settle();
        const auto before = requests();
        rig.conn.receive_zone_packet_for_test(status_packet(2));
        settle();
        CHECK(requests() == before);
        CHECK(run(L, "return click('EditBannerButton')") == "true");
        rig.conn.receive_zone_packet_for_test(status_packet(2));
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return requests() == std::pair{before.first + 1, before.second + 1};
        }));
        settle();
        CHECK(requests() == std::pair{before.first + 1, before.second + 1});
        CHECK(run(L, "return hs.ChildShown(g, 'SaveBannerSettings')") == "true");
        CHECK(run(L, "click('Layer1TextureNext'); return value('BannerBackgroundPattern')") == "0");
        CHECK(run(L, "click('CancelEditBanner'); return value('BannerBackgroundPattern')") == "4");
        CHECK(run(L, "click('EditBannerButton'); click('Layer2TextureNext'); return value('BannerEmblemPattern')") == "2");
        CHECK(run(L, "return click('Layer1ColorBtn')") == "true");
        REQUIRE(host.color_pick);
        CHECK(host.color_pick->rgb == 0x102030u);
        auto choose = std::move(host.color_pick->done);
        host.color_pick.reset();
        choose(0xff304050u);
        CHECK(run(L, "click('SaveBannerSettings'); return hs.ChildShown(g, 'SaveBannerSettings')") == "true");
        REQUIRE(rig.conn.confirmation());
        CHECK(rig.conn.confirmation()->text ==
              "You must have a: guild banner modification item to save change to banner settings.");
        const auto token_packet = [](std::uint32_t id) {
            ByteWriter token;
            token.zeros(8);
            token.le(id);
            token.zeros(4);
            token.fixed_string("Fixture modification token", 64);
            return net::AppPacket{net::to_wire(net::Op::GuildBannerModificationToken), token.take()};
        };
        // SaveBannerSettings @0x6833a0 refuses only item ID -1, naming the item; ID 0 is sent like any other.
        rig.conn.receive_zone_packet_for_test(token_packet(net::kNoBannerKit));
        CHECK(run(L, "click('SaveBannerSettings'); return hs.ChildShown(g, 'SaveBannerSettings')") == "true");
        REQUIRE(rig.conn.confirmation());
        CHECK(rig.conn.confirmation()->text ==
              "You must have a: Fixture modification token to save change to banner settings.");
        rig.conn.receive_zone_packet_for_test(token_packet(0));
        CHECK(run(L, "click('SaveBannerSettings'); return hs.ChildShown(g, 'SaveBannerSettings')") == "false");
        CHECK(run(L, "return value('BannerEmblemPattern')") == "1"); // saved draft yields to server-authoritative preview
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerSave) == 1;
        }));
        const auto save = std::ranges::find_if(rig.server.zone_log, [](const auto& packet) {
            return packet.opcode == net::to_wire(net::Op::GuildBannerSave);
        });
        REQUIRE(save != rig.server.zone_log.end());
        ByteReader style(save->data);
        style.skip(4);
        CHECK(style.le<std::uint32_t>() == 4);
        CHECK(style.le<std::uint32_t>() == 2);
        CHECK(style.le<std::uint32_t>() == 0x304050u);
        CHECK(style.le<std::uint32_t>() == 0xabcdefu);
        CHECK(style.le<std::uint32_t>() == 0);
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerPlant) == 2;
        }));
        const auto reapply = std::ranges::find_if(rig.server.zone_log.rbegin(), rig.server.zone_log.rend(),
            [](const auto& packet) { return packet.opcode == net::to_wire(net::Op::GuildBannerPlant); });
        REQUIRE(reapply != rig.server.zone_log.rend());
        ByteReader reapply_request(reapply->data);
        CHECK(reapply_request.le<std::uint32_t>() == 40);
        reapply_request.seek(80);
        CHECK(reapply_request.le<std::uint8_t>() == 0);
        CHECK(reapply_request.le<std::uint8_t>() == 1);

        CHECK(run(L, "hs.ListClick(g, list, 0, 'left'); return click('RemoveBannerButton')") == "true");
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerRemove) == 1;
        }));
        CHECK(run(L, "return (hs.ListInfo(g, list))") == "3"); // server still owns the active banner
        const auto status_requests = MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerStatusRequest);
        CHECK(run(L, "hs.ShowWindow(g, false); return hs.ChildShown(g, 'BannerData')") == "false");
        CHECK(run(L, "hs.ShowWindow(g, true); return hs.ChildShown(g, 'BannerData')") == "false");
        REQUIRE(rig.until([&] {
            clock.advance(2ms);
            return MockEqServer::count(rig.server.zone_log, net::Op::GuildBannerStatusRequest) > status_requests;
        }));
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}
