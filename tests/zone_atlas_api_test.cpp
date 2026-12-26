// The modern map's World view and zone finder (docs/navigation.md "Zone atlas", app/lua_ui_map.cpp): the atlas as
// data, the zone links kept per server (learned from zone points, the server's list), routes, the current zone's
// exits and the walk through one, another zone's map.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <imgui.h>
#include <lua.hpp>
#include <zlib.h>

#include "app/lua_ui.h"
#include "app/lua_ui_map_io.h"
#include "core/byte_io.h"
#include "core/game_dir.h"
#include "core/file_writer.h"
#include "game/zone_names.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/movement_packets.h"
#include "net/packet_io.h"
#include "net/zone_guide_packets.h"
#include "net/zone_link_packets.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

// Runs `code` in a frame (inside a window, as the pack calls it) and returns what it returns as a string.
std::string run(lua_State* L, const std::string& code) {
    ImGui::GetIO().DisplaySize = ImVec2(800, 600);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::Begin("map");
    std::string out;
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        FAIL(lua_tostring(L, -1));
    } else if (lua_gettop(L) > 0 && !lua_isnil(L, -1)) {
        out = luaL_tolstring(L, -1, nullptr);
        lua_pop(L, 1);
    }
    lua_settop(L, 0);
    ImGui::End();
    ImGui::Render();
    return out;
}

std::string links_file_text(const fs::path& p) {
    app::ScopedMapFilesForTest::current().settle(p);
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

net::AppPacket find_catalog() {
    ByteWriter w;
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(541);
    net::detail::write_cstring(w, "Ferry Landing");
    net::detail::write_cstring(w, "Outbound ferry");
    return {net::kOpFindLocationCatalog, w.take()};
}

net::AppPacket find_connections() {
    ByteWriter w;
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(7);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(0x10203040);
    w.le<std::uint32_t>(2);
    w.le<std::uint32_t>(1);
    w.f32(12);
    w.f32(54);
    w.f32(3);
    return {net::kOpFindZoneConnections, w.take()};
}

net::AppPacket fixture_guide() {
    ByteWriter body;
    const auto string = [&](std::string_view text) {
        body.le(static_cast<std::uint32_t>(text.size()));
        body.fixed_string(text, text.size());
    };
    body.zeros(8); // the first two label tables
    body.le<std::uint32_t>(1);
    body.le<std::int32_t>(3);
    string("Boat");
    body.le<std::uint32_t>(3);
    const auto write = [&](std::uint32_t id, std::string_view name, std::initializer_list<net::ZoneGuideExit> exits) {
        body.le(id);
        string(name);
        body.zeros(12);
        body.le<std::uint32_t>(16);
        body.le<std::uint32_t>(1);
        body.le<std::uint16_t>(0);
        body.le(static_cast<std::uint32_t>(exits.size()));
        for (const auto& exit : exits) {
            body.le(exit.destination);
            body.le(exit.transfer);
            body.le(exit.expansions);
        }
    };
    write(3, "Port", {});
    write(1, "Town", {{2, 3, 0}, {3, 3, 8}});
    write(2, "Island", {{3, -1, 0}});
    auto compressed_size = compressBound(static_cast<uLong>(body.size()));
    std::vector<std::byte> compressed(compressed_size);
    REQUIRE(compress(reinterpret_cast<Bytef*>(compressed.data()), &compressed_size,
                     reinterpret_cast<const Bytef*>(body.data().data()), static_cast<uLong>(body.size())) == Z_OK);
    compressed.resize(compressed_size);
    ByteWriter packet;
    packet.le(static_cast<std::uint32_t>(body.size()));
    packet.bytes(compressed);
    return {net::kOpZoneGuideData, packet.take()};
}

} // namespace

TEST_CASE("Zone atlas: the atlas, routes, exits and another zone's map through hs.*") {
    mq_test::World world("hailstone_zone_atlas_test");
    test::ScratchDir scratch("zone_atlas_api_test");
    app::ScopedMapFilesForTest map_files;
    // A two-page atlas in the game folder.
    const fs::path atlas = world.dir / "Atlas" / "Default";
    fs::create_directories(atlas);
    std::ofstream(atlas / "Default.xml")
        << "<Image File = \"a.tga\"><Rect X = 0 Y = 0 CX = 256 CY = 128/></Image>"
           "<Label Text = \"Antonica\" X = 5 Y = 6/>"
           "<Link ClickAction = 1 FileToOpen = \"Qeynos.xml\" ToolTip = \"Qeynos Hills\"><Rect X = 0 Y = 0 CX = 50 CY = 50/></Link>";
    std::ofstream(atlas / "Qeynos.xml")
        << "<Link ClickAction = 2 FileToOpen = \"qeynos2\" ToolTip = \"North Qeynos\"><Rect X = 10 Y = 10 CX = 20 CY = 20/></Link>"
           "<Link ClickAction = 2 FileToOpen = \"QEYTOQRG\"><Rect X = 40 Y = 10 CX = 20 CY = 20/></Link>"
           "<Link ClickAction = 2 FileToOpen = \"nowhere_zone\" ToolTip = \"Nowhere\"><Rect X = 70 Y = 10 CX = 20 CY = 20/></Link>";

    const std::uint32_t qeynos2 = game::zone_id_by_short_name("qeynos2");
    const std::uint32_t hills = game::zone_id_by_short_name("qeytoqrg");
    const std::uint32_t surefall = game::zone_id_by_short_name("qrg");
    REQUIRE(qeynos2 != 0);
    REQUIRE(hills != 0);
    REQUIRE(surefall != 0);
    using A = net::GameConnectionTestAccess;
    net::NewZone nz;
    nz.zone_short_name = "qeynos2";
    nz.zone_id = static_cast<std::uint16_t>(qeynos2);
    A::new_zone(*world.conn) = nz;

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        // The game folder read again: GameDir lists its files when it is made.
        GameDir game(world.dir);
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &game;
        host.conn = world.conn.get();
        host.zone_short_name = "qeynos2";
        host.zone_long_name = "North Qeynos";
        host.maps_dir = scratch.path() / "server" / "maps";
        host.server_dir = scratch.path() / "server";
        host.feet_valid = true; // the player at the origin
        std::vector<std::string> submitted;
        host.submit_chat = [&](const std::string& line) { submitted.push_back(line); };
        // A link learned on an earlier visit, kept in the server's file.
        fs::create_directories(host.server_dir);
        std::ofstream(host.server_dir / "zone_links.txt")
            << "l " << hills << " " << surefall << "\n";
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        auto frame = [&] { api.begin_frame(); };

        SUBCASE("the game clock: not told on Luclin or in the Plane of Time") {
            frame();
            CHECK(run(L, "return tostring((hs.GameTime()))") == "nil"); // no time from the server yet
            host.game_hour = 14.5f;
            CHECK(run(L, "local h, m = hs.GameTime() return h .. ':' .. m") == "13:30");
            for (const int id : {152, 219, 223}) { // the Nexus, the Plane of Time
                nz.zone_id = static_cast<std::uint16_t>(id);
                A::new_zone(*world.conn) = nz;
                CHECK(run(L, "return tostring((hs.GameTime()))") == "nil");
            }
            nz.zone_id = static_cast<std::uint16_t>(qeynos2);
            A::new_zone(*world.conn) = nz;
            CHECK(run(L, "return (hs.GameTime())") == "13");
        }

        SUBCASE("the atlas as data") {
            frame();
            CHECK(run(L, "local i = hs.AtlasIndex() return #i.pages .. ' ' .. #i.zones") == "2 3");
            CHECK(run(L, "local i = hs.AtlasIndex() return i.pages[2].title .. '|' .. i.pages[2].parent") == "Qeynos Hills|Default.xml");
            // The zone table's spelling of a short name; an unknown zone keeps the atlas' and has id 0.
            CHECK(run(L, "local z = hs.AtlasIndex().zones return z[2].zone .. '|' .. z[2].name .. '|' .. z[3].id") ==
                  "qeytoqrg|QEYTOQRG|0");
            CHECK(run(L, "local p = hs.AtlasPageData('Default.xml') return p.width .. 'x' .. p.height .. ' ' .. #p.images .. ' ' .. p.labels[1].text .. ' ' .. p.links[1].action") ==
                  "256x128 1 Antonica 1");
            CHECK(run(L, "return tostring(hs.AtlasPageData('Missing.xml'))") == "nil");
        }

        SUBCASE("routes: the file, learned zone points, the server's list") {
            frame();
            app::ScopedMapFilesForTest::current().read([] {}).get();
            frame(); // the file is published
            CHECK(run(L, "local s, n = hs.ZoneLinks() return tostring(s) .. ' ' .. n") == "false 2");
            CHECK(run(L, "return tostring(hs.ZoneRoute('qrg'))") == "nil"); // nothing leads from North Qeynos yet
            // Zone-in: North Qeynos' zone points lead to the hills.
            net::ZonePoint zp;
            zp.number = 1;
            zp.zone_id = static_cast<std::uint16_t>(hills);
            A::zone_points(*world.conn) = {zp};
            frame();
            CHECK(run(L, "local r = hs.ZoneRoute('qrg') return #r .. ' ' .. r[1].zone .. '>' .. r[2].zone .. '>' .. r[3].zone .. ' ' .. tostring(r.assumed)") ==
                  "3 qeynos2>qeytoqrg>qrg false");
            CHECK(links_file_text(host.server_dir / "zone_links.txt").find("l " + std::to_string(qeynos2) + " " + std::to_string(hills)) !=
                  std::string::npos);
            // Backwards over learned links: assumed.
            CHECK(run(L, "local r = hs.ZoneRoute('qeynos2', 'qrg') return #r .. ' ' .. tostring(r.assumed)") == "3 true");
            // The server's list: asked only once the script answered the settings request.
            net::HailstoneSettings hs;
            A::handle_zone(*world.conn, net::encode(hs));
            net::ZoneLinks links;
            links.links = {{static_cast<std::uint16_t>(surefall), static_cast<std::uint16_t>(qeynos2)}};
            A::handle_zone(*world.conn, net::encode(links));
            frame();
            CHECK(run(L, "local s, n = hs.ZoneLinks() return tostring(s) .. ' ' .. n") == "true 3");
            CHECK(run(L, "local r = hs.ZoneRoute('qeynos2', 'qrg') return #r .. ' ' .. tostring(r.assumed)") == "2 false");
            CHECK(links_file_text(host.server_dir / "zone_links.txt").find("s " + std::to_string(surefall)) != std::string::npos);
        }

        SUBCASE("only the zones the server has: its list, else the account's expansions") {
            frame();
            app::ScopedMapFilesForTest::current().read([] {}).get();
            frame();
            // No list, every expansion bit: nothing left out.
            CHECK(run(L, "local s, n, limit = hs.ZoneLinks() return tostring(limit)") == "nil");
            // The account's bits: Kunark only (bit 0). Classic zones stay; a Velious one (expansion 2) goes.
            auto& prof = *A::profile(*world.conn);
            prof.expansions = 0x1;
            const std::uint32_t velious = game::zone_id_by_short_name("thurgadina");
            REQUIRE(game::zone_expansion(velious) == 2);
            CHECK(run(L, "local s, n, limit = hs.ZoneLinks() return tostring(limit)") == "account");
            CHECK(run(L, "return tostring(hs.ZoneRoute('thurgadina'))") == "nil");
            CHECK(run(L, "return tostring(hs.AtlasIndex().zones[1].allowed)") == "true"); // qeynos2, Classic
            // The server's list of zones wins: North Qeynos and the hills, not Surefall Glade.
            net::HailstoneSettings hs;
            A::handle_zone(*world.conn, net::encode(hs));
            net::ZoneLinks links;
            links.links = {{static_cast<std::uint16_t>(qeynos2), static_cast<std::uint16_t>(hills)}};
            links.has_zones = true;
            links.expansion = 1;
            links.zones = {static_cast<std::uint16_t>(qeynos2), static_cast<std::uint16_t>(hills)};
            A::handle_zone(*world.conn, net::encode(links));
            frame();
            CHECK(run(L, "local s, n, limit, e = hs.ZoneLinks() return limit .. ' ' .. e") == "server 1");
            CHECK(run(L, "return #hs.ZoneRoute('qeytoqrg')") == "2");
            CHECK(run(L, "return tostring(hs.ZoneRoute('qrg'))") == "nil"); // the server lacks it
            CHECK(links_file_text(host.server_dir / "zone_links.txt").find("e 1\n") != std::string::npos);
        }

        SUBCASE("zone points learned during the file read are combined with the old links") {
            std::promise<void> release;
            app::ScopedMapFilesForTest::current().post_read([gate = release.get_future().share()] { gate.wait(); });
            net::ZonePoint zp;
            zp.zone_id = static_cast<std::uint16_t>(hills);
            A::zone_points(*world.conn) = {zp};
            frame();
            A::zone_points(*world.conn).clear();
            release.set_value();
            app::ScopedMapFilesForTest::current().read([] {}).get();
            frame();
            CHECK(run(L, "local r = hs.ZoneRoute('qrg') return #r") == "3");
            app::ScopedMapFilesForTest::current().settle(host.server_dir / "zone_links.txt");
        }

        SUBCASE("the exits, and the walk through one") {
            frame();
            CHECK(run(L, "return #hs.ZoneExits()") == "0"); // not worked out for this zone yet
            app::UiHost::ZoneExit e;
            e.zone_id = hills;
            e.lo[0] = 100; e.lo[1] = -20; e.lo[2] = -10;
            e.hi[0] = 110; e.hi[1] = 20; e.hi[2] = 40;
            e.cells.push_back({100, -20, -10, 110, 20, 40});
            host.zone_exits = {e};
            host.zone_exits_zone = qeynos2;
            CHECK(run(L, "local x = hs.ZoneExits()[1] return x.zone .. ' ' .. x.x .. ' ' .. x.y") == "qeytoqrg 0.0 -105.0");
            CHECK(run(L, "return tostring(hs.ZoneExitWalk('qrg'))") == "nil"); // no line there
            CHECK(submitted.empty());
            // The nearest point 2 inside the line: world (102, 0, 0), the server's (0, 102, 0).
            CHECK(run(L, "local x, y = hs.ZoneExitWalk('qeytoqrg') return x .. ',' .. y") == "-0.0,-102.0");
            REQUIRE(submitted.size() == 1);
            CHECK(submitted[0] == "/nav locxyz 0.0 102.0 0.0");
        }

        SUBCASE("another zone's map, then your own again") {
            frame();
            CHECK(run(L, "local l, s, own = hs.MapZoneShown() return s .. ' ' .. tostring(own)") == "qeynos2 true");
            run(L, "hs.ShowZoneMap('qeytoqrg')");
            CHECK(run(L, "local l, s, own = hs.MapZoneShown() return s .. ' ' .. tostring(own)") == "qeytoqrg false");
            // No player on another zone's map.
            CHECK(run(L, "local k, mx, my, px = hs.DrawZoneMap(0, 0, 600, 500, 1) return tostring(px)") == "nil");
            run(L, "hs.ShowZoneMap()");
            frame();
            CHECK(run(L, "local l, s, own = hs.MapZoneShown() return s .. ' ' .. tostring(own)") == "qeynos2 true");
        }
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Zone atlas: outstanding visits and server lists survive switching profiles and closing the UI") {
    test::ScratchDir scratch("map_profile_switch");
    app::ScopedMapFilesForTest map_files;
    const auto first = scratch.path() / "one";
    const auto second = scratch.path() / "two";
    fs::create_directories(first);
    std::ofstream(first / "zone_links.txt") << "s 7 9\nl 7 8\n";
    mq_test::World one("map_first_profile"), two("map_second_profile");
    using A = net::GameConnectionTestAccess;
    A::new_zone(*one.conn).emplace().zone_id = 2;
    A::new_zone(*two.conn).emplace().zone_id = 3;
    net::ZonePoint point;
    point.zone_id = 4;
    A::zone_points(*one.conn) = {point};
    point.zone_id = 5;
    A::zone_points(*two.conn) = {point};

    auto* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    std::promise<void> release;
    app::ScopedMapFilesForTest::current().post_read([gate = release.get_future().share()] { gate.wait(); });
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.server_dir = first;
        host.zone_short_name = "qeynos2";
        host.conn = one.conn.get();
        app::UiApi api(host);
        api.begin_frame();
        A::zone_points(*one.conn).clear();
        A::handle_zone(*one.conn, net::encode(net::HailstoneSettings{}));
        net::ZoneLinks links;
        links.links = {{4, 2}};
        links.has_zones = true;
        links.expansion = 1;
        links.zones = {2, 4};
        A::handle_zone(*one.conn, net::encode(links));
        api.begin_frame();
        host.server_dir = second;
        host.zone_short_name = "qrg";
        host.conn = two.conn.get();
        ++host.zone_entry;
        api.begin_frame();
    }
    ImGui::DestroyContext(ctx);
    release.set_value();
    app::ScopedMapFilesForTest::current().read([] {}).get();
    const auto a = links_file_text(first / "zone_links.txt");
    const auto b = links_file_text(second / "zone_links.txt");
    CHECK(a.find("l 7 8\n") != std::string::npos);
    CHECK(a.find("l 2 4\n") != std::string::npos);
    CHECK(a.find("s 4 2\n") != std::string::npos);
    CHECK(a.find("e 1\nz 2\nz 4\n") != std::string::npos);
    CHECK(a.find("s 7 9\n") == std::string::npos);
    CHECK(a.find("l 3 5\n") == std::string::npos);
    CHECK(b.find("l 3 5\n") != std::string::npos);
    CHECK(b.find("l 2 4\n") == std::string::npos);
    CHECK(b.find("s 4 2\n") == std::string::npos);
}

TEST_CASE("Zone atlas: a failed Find opens the map with all installed packs") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    const auto replies = rig.conn.find_replies();
    REQUIRE(rig.conn.find_spawn(101));
    auto failed = net::encode_find_person_reply({{100, 0, 0}});
    failed.data.resize(12); // just the destination, without a path
    rig.server.zone.send_reliable(failed);
    REQUIRE(rig.until([&] { return rig.conn.find_replies() == replies + 1; }));

    test::ScratchDir scratch("map_failed_find");
    fs::create_directories(scratch.path() / "maps" / "pack");
    auto* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.zone_short_name = "qeynos2";
        host.global_maps_dir = scratch.path() / "maps";
        host.conn = &rig.conn;
        app::UiApi api(host);
        CHECK_FALSE(api.shown("MapViewWnd"));
        api.begin_frame();
        CHECK(api.shown("MapViewWnd"));
        app::ScopedMapFilesForTest::current().read([] {}).get();
        api.begin_frame();
        CHECK(api.select_combo("MapViewWnd", "MVW_MapsDirCombobox", 1));
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Find location and Zone Guide decoders preserve records and reject malformed replacements") {
    auto catalog = find_catalog();
    auto loc = net::decode_find_location_catalog(catalog);
    REQUIRE(loc);
    REQUIRE(loc->size() == 1);
    CHECK(loc->front().id == 541);
    CHECK(loc->front().description == "Outbound ferry");
    catalog.data.pop_back();
    CHECK_FALSE(net::decode_find_location_catalog(catalog));

    auto connections = find_connections();
    auto exits = net::decode_find_zone_connections(connections);
    REQUIRE(exits);
    REQUIRE(exits->size() == 1);
    CHECK(exits->front().destination == 2);
    CHECK(exits->front().point.y == doctest::Approx(54));
    connections.data.front() = std::byte{2};
    CHECK_FALSE(net::decode_find_zone_connections(connections));

    auto guide = fixture_guide();
    auto decoded = net::decode_zone_guide_data(guide);
    REQUIRE(decoded);
    REQUIRE(decoded->find(1));
    CHECK(decoded->find(1)->name == "Town");
    REQUIRE(decoded->find(1)->exits.size() == 2);
    CHECK(decoded->find(1)->exits[1].expansions == 8);
    REQUIRE(decoded->transfers.size() == 1);
    CHECK(decoded->transfers.front().name == "Boat");
    auto trailing = guide;
    trailing.data.push_back(std::byte{0});
    CHECK_FALSE(net::decode_zone_guide_data(trailing));
    auto wrong_size = guide;
    wrong_size.data[0] ^= std::byte{1};
    CHECK_FALSE(net::decode_zone_guide_data(wrong_size));
    guide.data.pop_back();
    CHECK_FALSE(net::decode_zone_guide_data(guide));
    ByteWriter oversized;
    oversized.le<std::uint32_t>(0x7fffffffu);
    oversized.le<std::uint8_t>(0);
    CHECK_FALSE(net::decode_zone_guide_data({net::kOpZoneGuideData, oversized.take()}));
}

TEST_CASE("Find locations: initialize once per zone and find through the ordinary path reply") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    const auto requests = [&](std::uint16_t opcode) {
        return std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(),
                             [&](const auto& p) { return p.opcode == opcode && p.data.empty(); });
    };
    c.request_find_locations();
    c.request_find_locations();
    REQUIRE(rig.until([&] { return requests(net::kOpFindConnectionsInit) == 1; }));
    CHECK(requests(net::kOpFindLocationInit) == 1);
    rig.server.zone.send_reliable(find_catalog());
    rig.server.zone.send_reliable(find_connections());
    REQUIRE(rig.until([&] { return c.find_locations().size() == 1 && c.find_zone_connections().size() == 1; }));
    const auto revision = c.find_locations_revision();
    auto broken = find_catalog();
    broken.data.pop_back();
    c.receive_zone_packet_for_test(broken);
    CHECK(c.find_locations_revision() == revision);
    CHECK_FALSE(c.find_server_location(true, 1, revision));
    REQUIRE(c.find_server_location(true, 0, revision));
    REQUIRE(c.find_server_location(true, 0, revision));
    const auto is_find = [](const auto& p) { return net::is_op(p, net::Op::FindPersonRequest); };
    REQUIRE(rig.until([&] { return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), is_find); }));
    CHECK(std::count_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), is_find) == 1);
    const auto packet = std::find_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), is_find);
    ByteReader r(packet->data);
    CHECK(r.le<std::uint32_t>() == 7);
    r.skip(24);
    CHECK(r.f32() == doctest::Approx(12));
    CHECK(r.f32() == doctest::Approx(54));
    CHECK(r.f32() == doctest::Approx(3));
    rig.server.zone.send_reliable(net::encode_find_person_reply({{0, 0, 0}, {100, 0, 0}}));
    REQUIRE(rig.until([&] { return !c.find_path().empty(); }));
    CHECK(c.find_path().front().x == doctest::Approx(100));

    rig.server.zone.send_reliable(find_connections());
    REQUIRE(rig.until([&] { return c.find_locations_revision() != revision; }));
    CHECK_FALSE(c.find_server_location(true, 0, revision));
    CHECK(c.find_path().empty());

    rig.server.request_zone_change(2, 10, 20, 30);
    REQUIRE(rig.until([&] { return c.state() == net::ConnectionState::Zoning; }));
    const auto during_departure = c.find_locations_revision();
    c.receive_zone_packet_for_test(find_catalog());
    CHECK(c.find_locations_revision() == during_departure);
    REQUIRE(rig.until_state(net::ConnectionState::InZone));
    CHECK(c.find_locations().empty());
    CHECK(c.find_zone_connections().empty());
    const auto before_reopen = requests(net::kOpFindLocationInit);
    c.request_find_locations();
    c.request_find_locations();
    REQUIRE(rig.until([&] { return requests(net::kOpFindLocationInit) == before_reopen + 1; }));
}

TEST_CASE("Zone Guide window: selected routes follow directed links and refresh with the current zone") {
    mq_test::World world("zone_guide_ui");
    auto& c = *world.conn;
    using Access = net::GameConnectionTestAccess;
    Access::new_zone(c).emplace().zone_id = 1;
    Access::profile(c).emplace().expansions = 0;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.game = world.game.get();
    auto* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        app::UiApi api(host);
        auto* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        api.begin_frame();
        CHECK(run(L, "hs.ShowWindow('ZoneGuideWnd',true); return (hs.ListInfo('ZoneGuideWnd','ZGW_Zones_ListBox'))") == "0");
        c.receive_zone_packet_for_test(fixture_guide());
        api.begin_frame();
        CHECK(run(L, "return (hs.ListInfo('ZoneGuideWnd','ZGW_Zones_ListBox'))") == "2");
        CHECK(run(L, "hs.ListClick('ZoneGuideWnd','ZGW_Zones_ListBox',1,'left');"
                     "hs.ClickChild('ZoneGuideWnd','ZGW_FindPath_Btn','left');"
                     "return (hs.ListInfo('ZonePathWnd','ZPW_ZoneList'))") == "3");
        CHECK(run(L, "return hs.ListRow('ZonePathWnd','ZPW_ZoneList',1)[1]") == "Island");
        Access::new_zone(c)->zone_id = 2;
        api.begin_frame();
        CHECK(run(L, "return (hs.ListInfo('ZonePathWnd','ZPW_ZoneList'))") == "2");
        Access::new_zone(c)->zone_id = 3;
        api.begin_frame();
        CHECK(run(L, "return hs.WindowShown('ZonePathWnd')") == "false");
        CHECK(run(L, "return (hs.WindowText('ZoneGuideWnd','ZGW_RouteStatus'))") == "You have arrived.");
        CHECK(run(L, "hs.ListInfo('ZoneGuideWnd','ZGW_Zones_ListBox');"
                     "hs.ListClick('ZoneGuideWnd','ZGW_Zones_ListBox',0,'left');"
                     "hs.ClickChild('ZoneGuideWnd','ZGW_FindPath_Btn','left');"
                     "return (hs.WindowText('ZoneGuideWnd','ZGW_RouteStatus'))") == "No route from your current zone.");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}
