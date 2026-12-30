#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>

#include "app/lua_ui.h"
#include "app/lua_ui_menu.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "mock_server/harness.h"
#include "net/group_packets.h"
#include "scratch_dir.h"

using namespace hailstone;

TEST_CASE("recent teammates: Players menu keeps both Friends destinations together") {
    app::CascadeMenu menu;
    menu.load_text(app::CascadeMenu::hailstone_layout(), 0xffffffffu, 1, {}, {.recent_teammates = true});
    const auto players = menu.row_texts(5);
    const auto friends = std::find(players.begin(), players.end(), "Friends/Ignore");
    REQUIRE(friends != players.end());
    REQUIRE(std::next(friends) != players.end());
    CHECK(*std::next(friends) == "Recent Teammates");
    CHECK(std::count(players.begin(), players.end(), "Recent Teammates") == 1);
    menu.load_text("0^1^-1^Friends^TOGGLE_FRIENDSWIN\n", 0, 0);
    const auto fallback = menu.row_texts(0);
    CHECK(std::find(fallback.begin(), fallback.end(), "Recent Teammates") == fallback.end());
}

TEST_CASE("recent teammates: a private note follows a player through all views and stays with its owner") {
    test::ScratchDir scratch("recent_views");
    const auto path = scratch.path() / "history.ini";
    IniFile saved;
    saved.set_int("Group0", "When", 950);
    saved.set("Group0", "Zone", "The Gorge");
    saved.set("Group0", "Name0", "Linn");
    saved.set("Group0", "Guild0", "Moonlit");
    saved.set_int("Group0", "Race0", 5);
    saved.set_int("Group0", "Gender0", 1);
    saved.set("Group0", "Name1", "Torn");
    saved.set_int("Group1", "When", 100);
    saved.set("Group1", "Name0", "LINN");
    saved.set("Group1", "Guild0", "Former guild");
    REQUIRE(saved.save(path));
    test::Rig rig;
    auto& history = rig.conn.recent_teammates();
    history.load(path);
    app::UiHost host;
    host.conn = &rig.conn;
    std::int64_t now = 1000;
    host.unix_time = [&] { return now; };
    app::UiApi api(host);
    constexpr auto screen = "FriendsWindow";
    api.set_tab_page(screen, "Subwindows", 2);
    api.show(screen, true);
    const auto players = api.list_rows(screen, "RecentPlayers");
    REQUIRE(players.size() == 2);
    CHECK(players[0][5] == "High ElfIcon");
    CHECK(players[0][8] == "Just now");
    CHECK(players[1][5].empty());
    now += 11;
    const auto guilds = api.list_rows(screen, "RecentGuilds");
    REQUIRE(guilds.size() == 4);
    CHECK(guilds[0][1] == "Moonlit");
    CHECK(guilds[1][8] == "1m ago");
    CHECK(guilds[2][1] == "Guild unknown");
    CHECK(api.child_text(screen, "RecentGuilds") == "1");
    REQUIRE(api.click_list(screen, "RecentGuilds", 0, 0));
    CHECK(api.list_rows(screen, "RecentGuilds").size() == 3);
    REQUIRE(api.click_list(screen, "RecentPlayers", 0, 0));
    CHECK_FALSE(api.set_child_text(screen, "RecentNote", std::string(181, 'a')));
    REQUIRE(api.set_child_text(screen, "RecentNote", "/say do not send this"));
    REQUIRE(api.click_child(screen, "RecentSave"));
    const auto groups = api.list_rows(screen, "RecentGroups");
    REQUIRE(groups.size() == 5);
    CHECK(groups[1][9] == "/say do not send this");
    CHECK(groups[4][9] == groups[1][9]);
    REQUIRE(api.click_list(screen, "RecentGroups", 1, 0));
    api.set_tab_page(screen, "Subwindows", 0);
    CHECK(api.child_text(screen, "RecentDialog") == "");
    api.set_tab_page(screen, "Subwindows", 2);
    REQUIRE(api.click_list(screen, "RecentPlayers", 0, 0));
    history.load({});
    CHECK(api.child_text(screen, "RecentNote") == "");
    CHECK_FALSE(api.click_child(screen, "RecentSave"));
    CHECK(api.list_rows(screen, "RecentGroups").empty());
    CHECK(core::file_writer().flush(path));
}

TEST_CASE("recent teammates: regroup rechecks leadership, membership and remaining places") {
    test::ScratchDir scratch("recent_capacity");
    auto options = test::quick_options();
    options.servers_dir = scratch.path();
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    app::UiHost host;
    host.conn = &rig.conn;
    std::int64_t now = 1000;
    host.unix_time = [&] { return now; };
    app::UiApi api(host);
    constexpr auto screen = "FriendsWindow";
    const auto roster = [&](const char* leader, std::initializer_list<const char*> names) {
        net::GroupUpdateB packet;
        packet.leader = leader;
        for (const auto* name : names) {
            auto& slot = packet.members.emplace_back();
            slot.name = name;
            slot.slot = static_cast<std::uint32_t>(packet.members.size() - 1);
        }
        rig.server.zone.send_reliable(net::encode(packet));
        REQUIRE(rig.until([&] {
            return rig.conn.group().leader == leader && rig.conn.group().count() == static_cast<int>(names.size());
        }));
    };
    roster("Gennro", {"Gennro", "Aster", "Bryn", "Colm"});
    REQUIRE(api.list_rows(screen, "RecentGroups").size() == 4);
    roster("Gennro", {"Gennro", "Aster", "Dax", "Eli", "Fenn"});
    REQUIRE(api.click_list(screen, "RecentGroups", 5, 1));
    const auto picks = api.list_rows(screen, "RecentPicks");
    REQUIRE(picks.size() == 3);
    CHECK(picks[0][10] == "Grouped");
    CHECK(picks[1][12] == "1");
    CHECK(picks[2][12] == "0");
    CHECK_FALSE(api.click_list(screen, "RecentPicks", 2, 0));
    REQUIRE(api.click_list(screen, "RecentPicks", 1, 0));
    REQUIRE(api.click_list(screen, "RecentPicks", 2, 0));
    roster("Aster", {"Gennro", "Aster", "Dax", "Eli", "Fenn"});
    CHECK_FALSE(api.click_child(screen, "RecentSend"));
    CHECK(api.child_text(screen, "RecentSlots") == "0");
    REQUIRE(api.click_child(screen, "RecentCancel"));
    roster("Gennro", {"Gennro", "Aster", "Dax", "Eli", "Fenn"});
    REQUIRE(api.click_list(screen, "RecentGroups", 5, 1));
    REQUIRE(api.click_child(screen, "RecentSend"));
    CHECK(api.child_text(screen, "RecentSlots") == "0");
    CHECK_FALSE(api.click_list(screen, "RecentGroups", 7, 1));
    now += 30;
    CHECK(api.child_text(screen, "RecentSlots") == "1");
    CHECK(core::file_writer().flush(rig.conn.own_files().recent_teammates()));
}
