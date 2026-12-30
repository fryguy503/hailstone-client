// The map windows over the hs API (app/lua_ui_map.cpp): the toolbar's lines and labels, saved as SaveEx writes
// them, and the map window's settings in the character's UI ini.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_map_io.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "ui/dev_screens.h"
#include "game_files.h"
#include "scratch_dir.h"

using namespace hailstone;
namespace fs = std::filesystem;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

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

// Let the reader finish work already queued, then publish its result on the next frame.
void finish_reads(app::UiApi& api) {
    app::ScopedMapFilesForTest::current().read([] {}).get();
    api.begin_frame();
}

// hs.ComboInfo and hs.ComboSelect on the map window's maps directory combo.
struct MapLua {
    app::UiHost host;
    app::UiApi api{host};
    lua_State* L = nullptr;
    MapLua(const fs::path& global_maps, const fs::path& ui_ini) {
        host.in_game = host.ui_ready = true;
        host.zone_short_name = "qeynos";
        host.global_maps_dir = global_maps;
        api.load_layout(ui_ini.parent_path() / "defaults.ini", ui_ini, {});
        L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~MapLua() { lua_close(L); }
    MapLua(const MapLua&) = delete;
    MapLua& operator=(const MapLua&) = delete;
    std::string operator()(const std::string& code) { return run(L, code); }
    std::string refreshed_packs() {
        (void)packs(); // first request after opening Options starts the scan
        finish_reads(api);
        return packs();
    }
    // The choices and the chosen one, as "Default,a,b|1".
    std::string packs() {
        return (*this)("local c, s = hs.ComboInfo('MapViewWnd', 'MVW_MapsDirCombobox') "
                       "return table.concat(c, ',') .. '|' .. s");
    }
};

} // namespace

TEST_CASE("Map windows: a fresh entry to the same zone restores its map") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("map_zone_entry_test");
    {
        MapLua lua({}, scratch.path() / "UI.ini");
        lua.host.zone_entry = 1;
        lua.api.begin_frame();
        CHECK(lua("return select('#', hs.ZoneName())") == "2");
        CHECK(lua("return select(3, hs.ZoneName(true))") == "1");

        lua("hs.ShowZoneMap('qeynos2')");
        const auto shown_zone = "local _, short = hs.MapZoneShown(); return short";
        CHECK(lua(shown_zone) == "qeynos2");
        lua.api.begin_frame();
        CHECK(lua(shown_zone) == "qeynos2");

        lua.host.in_game = false;
        lua.api.begin_frame();
        CHECK(lua("return select(3, hs.ZoneName(true))") == "nil");
        lua.host.in_game = true;
        ++lua.host.zone_entry;
        lua.api.begin_frame();
        CHECK(lua("return select(3, hs.ZoneName(true))") == "2");
        CHECK(lua(shown_zone) == "qeynos");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: the toolbar walks a line, adds a label and saves the four layers") {
    const GameDir* game = test::game_dir();
    if (!game) return;
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir dir_scratch("map_windows_test");
    fs::path dir = dir_scratch.path();
    fs::create_directories(dir);
    // The server's maps folder (servers/<profile>/maps) takes the edits.
    fs::path maps = dir / "server" / "maps";
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = game;
        host.zone_short_name = "qeynos";
        host.maps_dir = maps;
        host.feet_valid = true;
        host.feet[0] = 100, host.feet[1] = 50, host.feet[2] = 3; // world: map (-50, -100, 3)
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        api.begin_frame();
        finish_reads(api);

        CHECK_FALSE(api.shown("MapToolbarWnd"));
        CHECK(api.click_child("MapViewWnd", "MVW_ToolbarButton"));
        CHECK(api.shown("MapToolbarWnd"));
        CHECK(api.click_child("MapToolbarWnd", "MTW_StartLineButton"));
        host.feet[0] = 120; // map (-50, -120)
        CHECK(api.click_child("MapToolbarWnd", "MTW_AddPointButton"));
        CHECK(api.click_child("MapToolbarWnd", "MTW_EndLineButton"));
        CHECK(api.click_child("MapToolbarWnd", "MTW_AddLabelButton"));
        CHECK(api.shown("EditLabelWnd"));
        CHECK(api.set_child_text("EditLabelWnd", "ELW_LabelTextEditbox", "Toolbar marker"));
        CHECK(api.click_child("EditLabelWnd", "ELW_LabelLargeButton"));
        CHECK(api.click_child("EditLabelWnd", "ELW_DoneButton"));
        CHECK_FALSE(api.shown("EditLabelWnd"));
        CHECK(api.click_child("MapToolbarWnd", "MTW_SaveMapButton"));
        CHECK(api.click_child("MapViewWnd", "MVW_ShowGroupButton")); // off, stored
        api.save_layout();
    }
    // Layer 1 (the active layer): newest first; the end point repeats (0x6cab70's test is against the zone
    // box's max plus the point, so a point where the line already is still adds a line).
    // (After the game's own layer 1, read with the zone.)
    std::string layer1 = slurp(maps / "qeynos_1.txt");
    std::erase(layer1, '\r');
    CHECK(layer1.rfind("L -50.0000, -120.0000, 3.0000,  -50.0000, -120.0000, 3.0000,  0, 0, 0\n"
                       "L -50.0000, -100.0000, 3.0000,  -50.0000, -120.0000, 3.0000,  0, 0, 0\n",
                       0) == 0);
    CHECK(layer1.find("\nP -50.0000, -120.0000, 3.0000,  0, 0, 0,  3,  Toolbar_marker\n") != std::string::npos);
    // The other layers are written too: the stock base map as read, the empty ones empty.
    std::string base = slurp(maps / "qeynos.txt");
    auto stock = game->read("maps/qeynos.txt");
    REQUIRE(stock);
    auto count = [](std::string_view t) { return std::count(t.begin(), t.end(), '\n'); };
    CHECK(count(base) == count(std::string_view(reinterpret_cast<const char*>(stock->data()), stock->size())));
    CHECK(fs::exists(maps / "qeynos_3.txt"));
    CHECK_FALSE(fs::exists(dir / "maps")); // not beside the UI ini
    // StoreIniInfo's keys.
    std::string ini = slurp(dir / "UI_Test_Server.ini");
    CHECK(ini.find("[MapViewWnd]") != std::string::npos);
    CHECK(ini.find("ShowGroup=false") != std::string::npos);
    CHECK(ini.find("LayersVisible=1111") != std::string::npos);
    CHECK(ini.find("ActiveLayer=1") != std::string::npos);

    // Read back: the player's saved layer comes before the game's.
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = game;
        host.zone_short_name = "qeynos";
        host.maps_dir = maps;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        api.begin_frame();
        finish_reads(api);
        api.click_child("MapViewWnd", "MVW_ToolbarButton");
        api.click_child("MapToolbarWnd", "MTW_SaveMapButton");
    }
    std::string reloaded = slurp(maps / "qeynos_1.txt");
    std::erase(reloaded, '\r');
    CHECK(reloaded.find("P -50.0000, -120.0000, 3.0000,  0, 0, 0,  3,  Toolbar_marker\n") != std::string::npos);
    fs::remove_all(dir);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: the maps directory is listed with the map closed and kept per character") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("map_pack_option_test");
    const fs::path dir = scratch.path();
    const fs::path maps = dir / "maps";
    fs::create_directories(maps / "brewall");
    std::ofstream(maps / "brewall" / "qeynos.txt") << "L 0, 0, 0,  10, 10, 0,  0, 0, 0\n";
    fs::create_directories(dir / "a");
    fs::create_directories(dir / "b");
    {
        MapLua lua(maps, dir / "a" / "UI.ini");
        lua.api.begin_frame();
        CHECK_FALSE(lua.api.shown("MapViewWnd"));
        CHECK(lua.refreshed_packs() == "Default,brewall|0");
        // A pack added while the list is asked for every frame shows once the asking stops and starts again (the
        // Options window opened again), not by reading the folders each frame.
        fs::create_directories(maps / "later");
        lua.api.begin_frame();
        CHECK(lua.packs() == "Default,brewall|0");
        lua.api.begin_frame();
        lua.api.begin_frame();
        CHECK(lua.refreshed_packs() == "Default,brewall,later|0");
        CHECK(lua("return hs.ComboSelect('MapViewWnd', 'MVW_MapsDirCombobox', 1)") == "true");
        CHECK(lua.packs() == "Default,brewall,later|1");
        CHECK(lua("return hs.UiIni('Main', 'MapSkin')") == "brewall");
        lua.api.begin_frame(); // the map is read again from the pack
        finish_reads(lua.api);
        lua.api.save_layout();
    }
    CHECK(slurp(dir / "a" / "UI.ini").find("MapSkin=brewall") != std::string::npos);
    {
        MapLua lua(maps, dir / "a" / "UI.ini"); // the same character: its pack
        lua.api.begin_frame();
        CHECK(lua.refreshed_packs() == "Default,brewall,later|1");
    }
    {
        MapLua lua(maps, dir / "b" / "UI.ini"); // another character: the default
        lua.api.begin_frame();
        CHECK(lua.refreshed_packs() == "Default,brewall,later|0");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: a delayed read publishes only the latest zone and a late box keeps those layers") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("map_delayed_zone");
    app::ScopedMapFilesForTest map_files;
    const auto maps = scratch.path() / "maps";
    fs::create_directories(maps);
    std::ofstream(maps / "qeynos.txt") << "P 0, 0, 0, 0, 0, 0, 1, Old\n";
    std::ofstream(maps / "qeynos2.txt") << "P 0, 0, 0, 0, 0, 0, 1, North\r\n";
    {
        MapLua lua(maps, scratch.path() / "character" / "UI.ini");
        auto& api = lua.api;
        auto labels = [&] { return api.list_texts("MapViewWnd", "MVW_SearchList"); };
        std::promise<void> release;
        app::ScopedMapFilesForTest::current().post_read([gate = release.get_future().share()] { gate.wait(); });
        api.begin_frame();
        CHECK_FALSE(api.shown("MapViewWnd"));
        lua("hs.ShowZoneMap('freporte')");
        lua.host.zone_short_name = "qeynos2";
        ++lua.host.zone_entry;
        api.begin_frame();
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(labels().empty());
        CHECK_FALSE(api.click_child("MapToolbarWnd", "MTW_SaveMapButton"));
        release.set_value();
        finish_reads(api);
        CHECK(labels() == std::vector<std::string>{"North"}); // the search ran while the file was pending
        CHECK_FALSE(fs::exists(scratch.path() / "character" / "maps" / "qeynos2.txt"));

        // A different file would be visible after a second read. Only a fresh entry should pick it up.
        std::ofstream(maps / "qeynos2.txt") << "P 0, 0, 0, 0, 0, 0, 1, New\n";
        lua.host.zone_box_valid = true;
        api.begin_frame();
        finish_reads(api);
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(labels() == std::vector<std::string>{"North"});
        ++lua.host.zone_entry;
        api.begin_frame();
        finish_reads(api);
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(labels() == std::vector<std::string>{"New"});
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: a missing indexed layer keeps the rest read-only until reopening succeeds") {
    auto* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("map_incomplete_read");
    app::ScopedMapFilesForTest map_files;
    const auto assets = scratch.path() / "game";
    const auto extra = assets / "maps" / "qeynos_1.txt";
    fs::create_directories(extra.parent_path());
    std::ofstream(assets / "maps" / "qeynos.txt") << "P 0, 0, 0, 0, 0, 0, 1, Base\n";
    std::ofstream(extra) << "P 0, 0, 0, 0, 0, 0, 1, Extra\n";
    {
        GameDir game(assets);
        REQUIRE(game.find("maps/qeynos_1.txt"));
        ui::ChatView chat;
        MapLua lua({}, scratch.path() / "character" / "UI.ini");
        lua.host.game = &game;
        lua.host.chat = &chat;
        auto& api = lua.api;
        std::promise<void> release;
        app::ScopedMapFilesForTest::current().post_read([gate = release.get_future().share()] { gate.wait(); });
        api.begin_frame();
        fs::rename(extra, assets / "held.txt");
        release.set_value();
        finish_reads(api);
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(api.list_texts("MapViewWnd", "MVW_SearchList") == std::vector<std::string>{"Base"});
        CHECK_FALSE(api.click_child("MapToolbarWnd", "MTW_SaveMapButton"));
        CHECK_FALSE(fs::exists(scratch.path() / "character" / "maps" / "qeynos.txt"));
        CHECK(std::any_of(chat.lines.begin(), chat.lines.end(), [](const auto& line) {
            return line.text.find("Reopen the map") != std::string::npos;
        }));

        fs::rename(assets / "held.txt", extra);
        CHECK(api.show_window("MapViewWnd", true));
        finish_reads(api);
        CHECK(api.list_texts("MapViewWnd", "MVW_SearchList") == std::vector<std::string>{"Extra", "Base"});
        CHECK(api.click_child("MapToolbarWnd", "MTW_SaveMapButton"));
        app::ScopedMapFilesForTest::current().flush();
        CHECK(slurp(scratch.path() / "character" / "maps" / "qeynos_1.txt").find("Extra") != std::string::npos);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: switching packs preserves edits and retires a previous clear question") {
    ImGuiContext* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("map_delayed_pack");
    app::ScopedMapFilesForTest map_files;
    const auto maps = scratch.path() / "global";
    const auto user = scratch.path() / "character";
    fs::create_directories(maps / "pack");
    fs::create_directories(user);
    std::ofstream(maps / "qeynos.txt") << "P 0, 0, 0, 0, 0, 0, 1, Original\n";
    std::ofstream(maps / "pack" / "qeynos.txt") << "P 0, 0, 0, 0, 0, 0, 1, Alternative\n";
    {
        MapLua lua(maps, user / "UI.ini");
        lua.host.feet_valid = true;
        auto& api = lua.api;
        api.begin_frame();
        REQUIRE(lua.refreshed_packs() == "Default,pack|0");
        REQUIRE(api.click_child("MapViewWnd", "MVW_ToolbarButton"));
        REQUIRE(api.click_child("MapToolbarWnd", "MTW_AddLabelButton"));
        REQUIRE(api.set_child_text("EditLabelWnd", "ELW_LabelTextEditbox", "Mine"));
        REQUIRE(api.click_child("EditLabelWnd", "ELW_DoneButton"));
        REQUIRE(api.click_child("MapToolbarWnd", "MTW_ClearMapButton"));
        REQUIRE(lua.host.confirm);
        auto clear_old_map = std::move(lua.host.confirm->done);
        lua.host.confirm.reset();
        std::promise<void> release;
        app::ScopedMapFilesForTest::current().post_read([gate = release.get_future().share()] { gate.wait(); });
        REQUIRE(api.select_combo("MapViewWnd", "MVW_MapsDirCombobox", 1));
        api.begin_frame();
        CHECK_FALSE(api.click_child("MapToolbarWnd", "MTW_SaveMapButton"));
        release.set_value();
        finish_reads(api);
        clear_old_map(true);
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(api.list_texts("MapViewWnd", "MVW_SearchList") == std::vector<std::string>{"Alternative"});
        REQUIRE(api.select_combo("MapViewWnd", "MVW_MapsDirCombobox", 0));
        api.begin_frame();
        finish_reads(api);
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(api.list_texts("MapViewWnd", "MVW_SearchList") == std::vector<std::string>{"Mine", "Original"});
        app::ScopedMapFilesForTest::current().flush();
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: a pack missing this zone falls back to the first queued Default save") {
    auto* ctx = ImGui::CreateContext();
    test::ScratchDir scratch("map_default_fallback");
    app::ScopedMapFilesForTest map_files;
    const auto maps = scratch.path() / "global";
    const auto user = scratch.path() / "character";
    fs::create_directories(maps / "pack");
    fs::create_directories(user);
    std::ofstream(maps / "qeynos.txt") << "P 0, 0, 0, 0, 0, 0, 1, Original\n";
    {
        MapLua lua(maps, user / "UI.ini");
        lua.host.feet_valid = true;
        auto& api = lua.api;
        api.begin_frame();
        REQUIRE(lua.refreshed_packs() == "Default,pack|0");
        REQUIRE(api.click_child("MapViewWnd", "MVW_ToolbarButton"));
        REQUIRE(api.click_child("MapToolbarWnd", "MTW_AddLabelButton"));
        REQUIRE(api.set_child_text("EditLabelWnd", "ELW_LabelTextEditbox", "Mine"));
        REQUIRE(api.click_child("EditLabelWnd", "ELW_DoneButton"));
        auto& writer = app::ScopedMapFilesForTest::current();
        std::promise<void> release;
        writer.post([gate = release.get_future().share()] { gate.wait(); });
        REQUIRE(api.select_combo("MapViewWnd", "MVW_MapsDirCombobox", 1));
        api.begin_frame();
        // The reader must still be waiting for Default, without holding up the frame.
        auto barrier = writer.read([] {});
        CHECK(barrier.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
        CHECK_FALSE(fs::exists(user / "maps" / "qeynos.txt"));
        release.set_value();
        barrier.get();
        api.begin_frame();
        CHECK(api.click_child("MapViewWnd", "MVW_SearchButton"));
        CHECK(api.list_texts("MapViewWnd", "MVW_SearchList") == std::vector<std::string>{"Mine", "Original"});
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: Auto Z is set over hs.MapAutoZ and kept in the UI ini") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("map_auto_z_test");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "maps");
    auto get = "local on, a, b = hs.MapAutoZ() return tostring(on) .. ',' .. a .. ',' .. b";
    {
        MapLua lua(dir / "maps", dir / "UI.ini");
        lua.api.begin_frame();
        CHECK(lua(get) == "false,30,30");
        CHECK(lua("return tostring(hs.UI.map.AutoZHide())") == "false");
        CHECK(lua("return tostring(hs.UI.map.AutoZHide(true))") == "true");
        CHECK(lua("local on, a, b = hs.MapAutoZ(true, 45) return tostring(on) .. ',' .. a .. ',' .. b") == "true,45,45");
        CHECK(lua("local _, a, b = hs.MapAutoZ(true, 99999, 0) return a .. ',' .. b") == "1000,1"); // clamped
        CHECK(lua("local _, a, b = hs.MapAutoZ(true, 45, 80) return a .. ',' .. b") == "45,80");
        lua.api.save_layout();
    }
    std::string ini = slurp(dir / "UI.ini");
    CHECK(ini.find("AutoZ=true") != std::string::npos);
    CHECK(ini.find("AutoZHide=true") != std::string::npos);
    CHECK(ini.find("AutoZAbove=45") != std::string::npos);
    CHECK(ini.find("AutoZBelow=80") != std::string::npos);
    {
        MapLua lua(dir / "maps", dir / "UI.ini");
        lua.api.begin_frame();
        CHECK(lua(get) == "true,45,80");
        CHECK(lua("return tostring(hs.MapAutoZHide())") == "true");
        CHECK(lua("return tostring(hs.MapAutoZHide(false))") == "false");
        CHECK(lua(get) == "true,45,80");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: breadcrumb trails default off and the character keeps the choice") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("map_breadcrumb_test");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "maps");
    {
        MapLua lua(dir / "maps", dir / "UI.ini");
        lua.api.begin_frame();
        CHECK(lua("return tostring(hs.UI.map.BreadcrumbTrail())") == "false");
        CHECK(lua("return tostring(hs.UI.map.BreadcrumbTrail(true))") == "true");
        lua.api.save_layout();
    }
    CHECK(slurp(dir / "UI.ini").find("BreadcrumbTrail=true") != std::string::npos);
    {
        MapLua lua(dir / "maps", dir / "UI.ini");
        lua.api.begin_frame();
        CHECK(lua("return tostring(hs.MapBreadcrumbTrail())") == "true");
        CHECK(lua("return tostring(hs.MapBreadcrumbTrail(false))") == "false");
        lua.api.save_layout();
    }
    CHECK(slurp(dir / "UI.ini").find("BreadcrumbTrail=false") != std::string::npos);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map windows: an earlier version's AutoZRange sets both Auto Z ranges") {
    ImGuiContext* ctx = ImGui::CreateContext();
    hailstone::test::ScratchDir scratch("map_auto_z_old_test");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "maps");
    {
        std::ofstream f(dir / "UI.ini");
        f << "[MapViewWnd]\nAutoZ=true\nAutoZRange=60\n";
    }
    {
        MapLua lua(dir / "maps", dir / "UI.ini");
        lua.api.begin_frame();
        CHECK(lua("local on, a, b = hs.MapAutoZ() return tostring(on) .. ',' .. a .. ',' .. b") == "true,60,60");
        CHECK(lua("return tostring(hs.MapAutoZHide())") == "false");
    }
    ImGui::DestroyContext(ctx);
}

// The map window's hover points into the view's labels: another zone's map loaded between the draw and the press
// (hs.ShowZoneMap) frees them, and the press must not keep the freed label as the marked one (the toolbar's Edit
// Label and Move Label to Me then write through it).
TEST_CASE("Map windows: a press after another zone's map is loaded marks nothing") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    hailstone::test::ScratchDir dir_scratch("map_windows_hover_test");
    const fs::path dir = dir_scratch.path();
    fs::create_directories(dir / "maps");
    std::ofstream(dir / "maps" / "qeynos.txt") << "L -100, 0, 0,  100, 0, 0,  0, 0, 0\nP 0, 0, 0,  0, 0, 0,  3,  Here\n";
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.zone_short_name = "qeynos";
        host.maps_dir = dir / "maps";
        host.feet_valid = true;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        api.begin_frame();
        finish_reads(api);
        REQUIRE(api.click_child("MapViewWnd", "MVW_ToolbarButton")); // editing: a press marks the hovered label
        // One frame of the map window with the mouse at (x, y): the draw, `between`, then the press.
        auto press = [&](float x, float y, const std::string& between) {
            ImGui::GetIO().DisplaySize = ImVec2(800, 600);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::GetIO().AddMousePosEvent(x, y);
            api.begin_frame();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImVec2(600, 500));
            ImGui::Begin("map");
            CHECK(run(L, "hs.DrawMap(0, 0, 600, 500, true) " + between + " hs.MapMouseDown() return 1") == "1");
            ImGui::End();
            ImGui::Render();
            const bool marked = api.click_child("MapToolbarWnd", "MTW_EditLabelButton") && api.shown("EditLabelWnd");
            if (api.shown("EditLabelWnd")) api.click_child("EditLabelWnd", "ELW_CancelButton");
            return marked;
        };
        // Where the label is on screen: the first spot whose press marks it.
        std::optional<ImVec2> at;
        for (float y = 10; y < 500 && !at; y += 10)
            for (float x = 10; x < 600 && !at; x += 10)
                if (press(x, y, "")) at = ImVec2(x, y);
        REQUIRE(at);
        CHECK(press(at->x, at->y, ""));                              // the label is there
        CHECK_FALSE(press(at->x, at->y, "hs.ShowZoneMap('freporte')")); // freed before the press: nothing marked
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}
