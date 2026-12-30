// A server's plugin puts spawns on the maps (game/server_ext.h map_spawn, app/lua_ui_map.cpp): the minimap, the zone
// map and the map window draw the marks it gives, and nothing more without it.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "ui/text_floor.h"
#include "app/guide_path.h"
#include "app/lua_ui.h"
#include "app/lua_ui_map_clock.h"
#include "core/file_writer.h"
#include "game/map_data.h"
#include "game/server_ext.h"
#include "game/server_ext_chain.h"
#include "mq/map_filter.h"
#include "fuzz_support.h"
#include "mq_test_world.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"
#include "ui/lua/paint_tracking.h"

using namespace hailstone;

namespace {

struct ShowRat final : game::ServerExtension {
    bool on = true;
    mutable int rat_asked = 0;
    std::optional<game::MapSpawnMark> map_spawn(const net::GameConnection&, const game::Spawn& s,
                                                const game::MapSpawnMark& defaults) const override {
        if (s.id == 10) ++rat_asked;
        if (!on || s.id != 10) return std::nullopt;
        CHECK(defaults.label == "a rat"); // the display name
        return game::MapSpawnMark{0x123456, 0, "Rat!"};
    }
};

constexpr ImU32 kMark = IM_COL32(0x12, 0x34, 0x56, 0xff);

// Draws `code` (hs.* calls) in a window and counts the vertices in the mark's colour (or with `rgb`, in that colour
// at any alpha).
int marked_vertices(lua_State* L, const std::string& code, std::optional<ImU32> rgb = std::nullopt,
                    ImVec2* center = nullptr, std::vector<ImVec2>* positions = nullptr,
                    std::string* text_log = nullptr, int* max_alpha = nullptr) {
    ImGui::GetIO().DisplaySize = ImVec2(800, 600);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("map", nullptr, ImGuiWindowFlags_NoTitleBar);
    if (text_log) ImGui::LogToBuffer();
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        FAIL(lua_tostring(L, -1));
        lua_settop(L, 0);
    }
    if (text_log) {
        *text_log = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
    }
    int n = 0;
    ImVec2 sum{};
    if (positions) positions->clear();
    if (max_alpha) *max_alpha = 0;
    for (const ImDrawVert& v : ImGui::GetWindowDrawList()->VtxBuffer)
        if (rgb ? (v.col & 0x00ffffffu) == *rgb : v.col == kMark) {
            ++n;
            sum.x += v.pos.x; sum.y += v.pos.y;
            if (positions) positions->push_back(v.pos);
            if (max_alpha) *max_alpha = std::max(*max_alpha, static_cast<int>(v.col >> IM_COL32_A_SHIFT));
        }
    if (center && n) *center = ImVec2(sum.x / static_cast<float>(n), sum.y / static_cast<float>(n));
    ImGui::End();
    ImGui::Render();
    return n;
}

// Runs an already loaded Lua chunk in one map frame, without scanning its vertices.
void draw_prepared(lua_State* L) {
    ImGui::GetIO().DisplaySize = ImVec2(800, 600);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("map", nullptr, ImGuiWindowFlags_NoTitleBar);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        FAIL(lua_tostring(L, -1));
        lua_settop(L, 0);
    }
    ImGui::End();
    ImGui::Render();
}

struct MarkerFilter final : game::ServerExtension {
    bool deny_group = false, deny_npcs = false, marks = false, deny_find = false, second_mark = false;
    bool hover_labels = false;
    bool no_hooks = false; // says it has no map hooks (map_hooks): the maps then never ask it per spawn
    std::uint32_t flags = 0;
    mutable int self_queries = 0, group_queries = 0;
    mutable std::size_t visible_queries = 0;
    std::uint64_t content = 1, life = 1;
    mutable unsigned policy_queries = 0, lifecycle_queries = 0, mark_queries = 0;
    std::function<void(const game::Spawn&)> on_visible, on_mark;
    std::function<void()> on_policy, on_lifecycle;
    game::MapPolicy map_policy(const net::GameConnection&) const override {
        ++policy_queries;
        const auto callback = on_policy;
        if (callback) callback();
        return {flags, "Map filter", content};
    }
    std::uint64_t lifecycle_revision(const net::GameConnection&) const override {
        ++lifecycle_queries;
        const auto callback = on_lifecycle;
        if (callback) callback();
        return life;
    }
    bool map_hooks(const net::GameConnection&) const override { return !no_hooks; }
    bool map_visible(const net::GameConnection&, const game::Spawn& sp, std::uint32_t purpose) const override {
        if (purpose != 0) return !(deny_find && sp.is_npc); // independent Find admission
        ++visible_queries;
        if (deny_npcs && sp.is_npc) return false;
        if (sp.id == 1) ++self_queries;
        if (sp.id == 12) ++group_queries;
        const auto callback = on_visible;
        if (callback) callback(sp);
        return !(deny_group && sp.id == 12);
    }
    std::optional<game::MapSpawnMark> map_spawn(const net::GameConnection&, const game::Spawn& sp,
                                               const game::MapSpawnMark&) const override {
        ++mark_queries;
        const auto callback = on_mark;
        if (callback) callback(sp);
        const bool hover_label = hover_labels && sp.is_npc && !sp.is_corpse;
        if (second_mark && sp.id == 11) return game::MapSpawnMark{0x654321, 0, "Fippy!", hover_label};
        if (marks && sp.id == 10) return game::MapSpawnMark{0x123456, 0, "Rat!", hover_label};
        return std::nullopt;
    }
};

constexpr ImU32 kGroupRgb = IM_COL32(74, 145, 210, 0), kSelfRgb = IM_COL32(216, 79, 57, 0);
const std::array<std::string, 3> kMapDraws = {
    "hs.UI.map.Draw(0, 0, 600, 500, true)",
    "hs.UI.map.DrawZone(0, 0, 600, 500, 1, 0, 0, true)",
    "hs.UI.map.DrawMinimap(300, 250, 100, 500)"};

struct MarkerRig {
    static net::ConnectionOptions options(std::shared_ptr<game::ServerExtension> extension) {
        net::ConnectionOptions out; out.plugins = std::move(extension); return out;
    }
    mq_test::World world;
    test::ScratchDir scratch{"map_marker_filter"};
    ImGuiContext* context = nullptr;
    // Every draw looks at the spawns anew, unless a test sets the step to 0 and the time itself.
    app::ScopedMapClockForTest clock{std::chrono::seconds(1)};
    app::UiHost host;
    mq::MapFilters filters;
    std::unique_ptr<app::UiApi> api;
    lua_State* L = nullptr;
    explicit MarkerRig(std::shared_ptr<game::ServerExtension> extension = {}, bool map_label = false,
                       bool map_line = false)
        : world("map_marker_filter_world", options(std::move(extension))) {
        context = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().AddMousePosEvent(-1000, -1000);
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        host.in_game = host.ui_ready = host.feet_valid = true;
        host.map_filters = &filters;
        host.game = world.game.get(); host.conn = world.conn.get(); host.zone_short_name = "qeynos2";
        host.maps_dir = scratch.path() / "maps";
        if (map_label || map_line) {
            std::filesystem::create_directories(host.maps_dir);
            std::ofstream(host.maps_dir / "qeynos2.txt")
                << (map_line ? "L -100, 0, 0,  100, 0, 0,  0, 255, 0\n" : "")
                << (map_label ? "P 0, 0, 0,  255, 255, 0,  1,  Test_Label\n" : "");
        }
        std::ofstream(scratch.path() / "UI.ini") << "[MapViewWnd]\nShowGroup=true\n"
            "GroupColor.red=74\nGroupColor.green=145\nGroupColor.blue=210\n"
            "MyColor.red=216\nMyColor.green=79\nMyColor.blue=57\n";
        api = std::make_unique<app::UiApi>(host);
        api->load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI.ini", {});
        api->begin_frame();
        if (map_label || map_line) {
            core::file_writer().read([] {}).get();
            api->begin_frame();
        }
        L = luaL_newstate(); luaL_openlibs(L); lua_newtable(L);
        api->register_functions(L); lua_setglobal(L, "hs");
    }
    ~MarkerRig() {
        lua_close(L); api.reset(); ImGui::DestroyContext(context);
    }
    int group(const std::string& draw, ImVec2* center = nullptr) {
        api->begin_frame(); return marked_vertices(L, draw, kGroupRgb, center);
    }
    std::string policy(const std::string& field) {
        const auto code = "return hs.UI.map.Policy()." + field;
        if (luaL_dostring(L, code.c_str()) != LUA_OK) {
            FAIL(lua_tostring(L, -1)); lua_settop(L, 0); return {};
        }
        const auto* text = lua_tostring(L, -1);
        std::string result = text ? text : "";
        lua_settop(L, 0); return result;
    }
};

} // namespace

TEST_CASE("Minimap: window opacity scales native lines and spawn marks independently of the zone map") {
    MarkerRig r(std::make_shared<ShowRat>(), false, true);
    ImGui::GetStyle().Alpha = 0.5f;
    const auto alpha = [&](const std::string& draw, ImU32 rgb) {
        int peak = 0;
        CHECK(marked_vertices(r.L, draw, rgb, nullptr, nullptr, nullptr, &peak) > 0);
        return peak;
    };
    CHECK(alpha(kMapDraws[2], IM_COL32(0, 255, 0, 0)) == 115); // Map ink starts at 230.
    CHECK(alpha(kMapDraws[2], kMark & ~IM_COL32_A_MASK) == 128);
    CHECK(alpha(kMapDraws[1], kMark & ~IM_COL32_A_MASK) == 255);
}

TEST_CASE("Map breadcrumbs: one history while closed, fading in each view until the last dot expires") {
    MarkerRig r;
    r.clock.step = {};
    r.host.conn = nullptr; // no spawn refresh deadline
    constexpr ImU32 blue = IM_COL32(102, 214, 255, 0);
    r.host.feet[1] = -80;
    r.api->begin_frame();
    r.host.feet[1] = 0;
    r.clock.now += std::chrono::seconds(1);
    r.api->begin_frame();
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, blue) == 0);

    REQUIRE(luaL_dostring(r.L, "hs.UI.map.BreadcrumbTrail(true)") == LUA_OK);
    r.api->begin_frame();
    r.host.feet[1] = 80;
    r.clock.now += std::chrono::seconds(1);
    r.api->begin_frame();
    auto alpha = [&](const std::string& draw, bool fading) {
        ui::lua::paint::Recording recording;
        int a = 0;
        marked_vertices(r.L, draw, blue, nullptr, nullptr, nullptr, &a);
        CHECK((recording.redraw_at() != std::chrono::steady_clock::time_point::max()) == fading);
        return a;
    };
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        CHECK(alpha(draw, true) > 180);
    }
    r.clock.now += std::chrono::seconds(14);
    r.api->begin_frame();
    for (const auto& draw : kMapDraws) {
        const int a = alpha(draw, true);
        CHECK(a > 0);
        CHECK(a < 128);
    }
    r.clock.now += std::chrono::seconds(15);
    r.api->begin_frame();
    for (const auto& draw : kMapDraws) CHECK(alpha(draw, false) == 0);
}

TEST_CASE("Map breadcrumbs: rotation, clipping, floor filters and resets") {
    MarkerRig r;
    r.clock.step = {};
    constexpr ImU32 blue = IM_COL32(102, 214, 255, 0);
    const std::string mini = "hs.DrawMinimap(300, 250, 100, 100, true)";
    REQUIRE(luaL_dostring(r.L, "hs.MapBreadcrumbTrail(true)") == LUA_OK);
    r.api->begin_frame();
    r.host.feet[1] = 50;
    r.clock.now += std::chrono::seconds(1);
    r.api->begin_frame();
    ImVec2 dot;
    REQUIRE(marked_vertices(r.L, mini, blue, &dot) > 0);
    CHECK(dot.x == doctest::Approx(350).epsilon(0.005));
    CHECK(dot.y == doctest::Approx(250).epsilon(0.005));
    r.host.heading = 128;
    REQUIRE(marked_vertices(r.L, mini, blue, &dot) > 0);
    CHECK(dot.x == doctest::Approx(300).epsilon(0.005));
    CHECK(dot.y == doctest::Approx(300).epsilon(0.005));
    CHECK(marked_vertices(r.L, "hs.DrawMinimap(300, 250, 100, 50)", blue) == 0);

    SUBCASE("Auto Z hides other floors without losing the path") {
        r.host.feet[2] = 50;
        REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(true, 10) hs.MapAutoZHide(true)") == LUA_OK);
        CHECK(marked_vertices(r.L, mini, blue) == 0);
        REQUIRE(luaL_dostring(r.L, "hs.MapAutoZHide(false)") == LUA_OK);
        CHECK(marked_vertices(r.L, mini, blue) > 0);
        return;
    }
    SUBCASE("another zone's map") {
        REQUIRE(luaL_dostring(r.L, "hs.ShowZoneMap('qeynos')") == LUA_OK);
    }
    SUBCASE("entering the same zone again") { ++r.host.zone_entry; }
    SUBCASE("turning off and on") {
        REQUIRE(luaL_dostring(r.L, "hs.MapBreadcrumbTrail(false) hs.MapBreadcrumbTrail(true)") == LUA_OK);
    }
    SUBCASE("vanilla lock discards history") {
        r.filters.set_vanilla_locked(true);
        r.api->begin_frame();
        r.filters.set_vanilla_locked(false);
    }
    SUBCASE("lost player position") {
        r.host.feet_valid = false;
        r.api->begin_frame();
        r.host.feet_valid = true;
    }
    r.api->begin_frame();
    CHECK(marked_vertices(r.L, mini, blue) == 0);
}

TEST_CASE("Map spawns: a plugin's marks on the minimap, the zone map and the map window") {
    app::ScopedMapClockForTest clock{std::chrono::seconds(1)}; // every draw is a new look
    auto ext = std::make_shared<ShowRat>();
    net::ConnectionOptions opts;
    opts.plugins = ext;
    mq_test::World world("hailstone_map_spawns_test", opts);
    test::ScratchDir scratch("map_spawns_test");
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = world.game.get();
        host.conn = world.conn.get();
        host.zone_short_name = "qeynos2";
        host.maps_dir = scratch.path() / "maps";
        host.feet_valid = true; // the player at the origin; the rat (spawn 10) 50 away
        app::UiApi api(host);
        api.begin_frame();
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");

        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 500)") > 0);
        CHECK(marked_vertices(L, "hs.DrawZoneMap(0, 0, 600, 500, 1, 0, 0, true)") > 0);
        CHECK(marked_vertices(L, "hs.DrawMap(0, 0, 600, 500)") > 0); // the map window
        // Outside the minimap's reach: not drawn.
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 20)") == 0);
        // ... nor is the plugin asked about it there; the zone map, a rectangle, still asks.
        ext->rat_asked = 0;
        marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 20)");
        CHECK(ext->rat_asked == 0);
        marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 500)");
        CHECK(ext->rat_asked == 1);
        marked_vertices(L, "hs.DrawZoneMap(0, 0, 600, 500, 1, 0, 0, true)");
        CHECK(ext->rat_asked == 2);
        ext->on = false;
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 500)") == 0);
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map lines: the minimap draws the lines that cross its circle, however far their ends") {
    mq_test::World world("hailstone_map_lines_test");
    test::ScratchDir scratch("map_lines_test");
    std::filesystem::create_directories(scratch.path() / "maps");
    {
        // Two crossing lines through the player (at the origin) and one in a distant part of a dense map.
        std::ofstream f(scratch.path() / "maps" / "qeynos2.txt");
        f << "L -1000, 0, 0,  1000, 0, 0,  0, 255, 0\n";
        f << "L 0, -1000, 0,  0, 1000, 0,  0, 255, 255\n";
        f << "L 5000, 5000, 0,  5100, 5000, 0,  255, 255, 0\n";
        for (int x = 10000; x < 12048; ++x) f << "L " << x << ", 20000, 0,  " << x << ", 20010, 0,  255, 0, 0\n";
        std::ofstream other(scratch.path() / "maps" / "qeynos.txt");
        other << "L -100, 0, 0,  100, 0, 0,  255, 128, 255\n";
    }
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = world.game.get();
        host.conn = world.conn.get();
        host.zone_short_name = "qeynos2";
        host.global_maps_dir = scratch.path() / "maps"; // read by the map state (the server's comes with the ini)
        host.feet_valid = true;
        app::UiApi api(host);
        api.begin_frame();
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        core::file_writer().read([] {}).get();
        api.begin_frame();
        constexpr ImU32 kNear = IM_COL32(0, 255, 0, 0), kCross = IM_COL32(0, 255, 255, 0);
        constexpr ImU32 kFar = IM_COL32(255, 255, 0, 0), kOther = IM_COL32(255, 128, 255, 0);
        std::vector<ImVec2> vertices;
        const auto by_y = [](const ImVec2& a, const ImVec2& b) { return a.y < b.y; };
        REQUIRE(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50)", kNear, nullptr, &vertices) > 0);
        CHECK(std::max_element(vertices.begin(), vertices.end(), by_y)->y < 255.0f);
        host.heading = 64.0f;
        REQUIRE(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50, true)", kNear, nullptr, &vertices) > 0);
        CHECK(std::max_element(vertices.begin(), vertices.end(), by_y)->y > 310.0f); // tilted with the heading
        std::vector<ImU32> order;
        for (const auto* dl : ImGui::GetDrawData()->CmdLists)
            for (const auto& vertex : dl->VtxBuffer) {
                const ImU32 rgb = vertex.col & 0x00ffffffu;
                if ((rgb == kNear || rgb == kCross) && (order.empty() || order.back() != rgb)) order.push_back(rgb);
            }
        CHECK(order == std::vector<ImU32>{kCross, kNear}); // loaded newest first, before and after culling
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50)", kFar) == 0);
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 8000)", kFar) > 0); // zoom out of the cached square
        host.feet[0] = host.feet[1] = -5050.0f;
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 100)", kFar) > 0); // moved to a new region
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 100)", kNear) == 0);
        host.feet[0] = host.feet[1] = 0.0f;
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50)", kNear) > 0);
        CHECK(marked_vertices(L, "hs.DrawZoneMap(0, 0, 600, 500, 1)", kFar) > 0); // the whole zone: both
        // Numbers past any screen or map (a float cast of them is undefined): nothing drawn, nothing returned; a
        // centre that is not finite falls back to the zone's middle.
        CHECK(marked_vertices(L, "hs.DrawMinimap(1e300, 250, 100, 50)", kNear) == 0);
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 0/0)", kNear) == 0);
        CHECK(marked_vertices(L, "hs.DrawZoneMap(0, 0, math.huge, 500, 1)", kFar) == 0);
        CHECK(marked_vertices(L, "hs.DrawZoneMap(0, 0, 600, 500, 1e300)", kFar) == 0);
        CHECK(marked_vertices(L, "hs.DrawZoneMap(0, 0, 600, 500, 1, 0/0, 1e300)", kFar) > 0);
        REQUIRE(luaL_dostring(L, "return select('#', hs.DrawMinimap(1e300, 0, 1, 1))") == LUA_OK);
        CHECK(lua_tointeger(L, -1) == 0);
        lua_settop(L, 0);
        REQUIRE(luaL_dostring(L, "hs.ShowZoneMap('qeynos')") == LUA_OK);
        core::file_writer().read([] {}).get();
        api.begin_frame();
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50)", kOther) > 0);
        CHECK(marked_vertices(L, "hs.DrawMinimap(300, 250, 100, 50)", kNear) == 0);
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Map filters: command state draws spawn marks on every map view") {
    MarkerRig r;
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kNpc) > 0);

    r.filters.set_enabled(mq::MapFilter::All, false);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kNpc) == 0);
    r.filters.set_enabled(mq::MapFilter::All, true);
    r.filters.set_enabled(mq::MapFilter::Npc, false);
    r.filters.set_enabled(mq::MapFilter::Target, true);
    constexpr ImU32 kTarget = IM_COL32(0xc0, 0, 0, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kTarget) > 0);
}

TEST_CASE("Map filters: NPC marks follow the server's NPC map policy; the target and other spawns stay") {
    auto filter = std::make_shared<MarkerFilter>();
    MarkerRig r(filter);
    auto& conn = *r.world.conn;
    auto& world = net::GameConnectionTestAccess::world(conn);
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0), kTarget = IM_COL32(0xc0, 0, 0, 0);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    world.target_id = 0;
    auto npc_marks = [&] {
        int n = 0;
        for (const auto& draw : kMapDraws) n += marked_vertices(r.L, draw, kNpc) > 0 ? 1 : 0;
        return n;
    };
    REQUIRE(npc_marks() == 3);
    const std::array<std::uint32_t, 4> restrictive{game::MapPolicyHideStockNpcs, game::MapPolicyDisableNpcFind,
                                                   game::MapPolicyCustomSpawns,
                                                   game::MapPolicyServerNpcFindOnly | game::MapPolicyDisableNpcFind};
    for (const std::uint32_t flags : restrictive) {
        CAPTURE(flags);
        filter->flags = flags;
        CHECK(npc_marks() == 0);
        // A custom search for NPCs takes the same path.
        r.filters.set_custom("npc");
        CHECK(npc_marks() == 0);
        r.filters.clear_custom();
    }
    filter->flags = 0;
    filter->deny_find = true; // the Find visibility hook hides them as it hides Find's own rows
    CHECK(npc_marks() == 0);
    filter->deny_find = false;

    // Server-only Find: only the NPCs the server lists.
    filter->flags = game::MapPolicyServerNpcFindOnly;
    CHECK(npc_marks() == 0);
    net::FindableNpc listed;
    listed.spawn_id = 11;
    conn.receive_zone_packet_for_test(net::encode_findable_npc(listed));
    CHECK(npc_marks() == 3);
    filter->deny_find = true; // listed, but the Find hook still has the last word
    CHECK(npc_marks() == 0);
    filter->deny_find = false;
    listed.remove = true;
    conn.receive_zone_packet_for_test(net::encode_findable_npc(listed));
    CHECK(npc_marks() == 0);

    // The current target keeps its mark and lines; the player's own group mark is not an NPC's.
    filter->flags = game::MapPolicyHideStockNpcs | game::MapPolicyDisableNpcFind;
    world.target_id = 10;
    r.filters.set_enabled(mq::MapFilter::Target, true);
    for (const auto& draw : kMapDraws) {
        CHECK(marked_vertices(r.L, draw, kTarget) > 0);
        CHECK(r.group(draw) > 0);
    }
    filter->flags = 0;
    CHECK(npc_marks() == 3); // removing the flags restores the marks
}

TEST_CASE("Map filters: suspended filters draw nothing until the server allows /mapfilter again") {
    MarkerRig r;
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0), kTargetLine = IM_COL32(0x80, 0, 0, 0);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_enabled(mq::MapFilter::TargetLine, true);
    r.filters.set_suspended(true);
    for (const auto& draw : kMapDraws) {
        CHECK(marked_vertices(r.L, draw, kNpc) == 0);
        CHECK(marked_vertices(r.L, draw, kTargetLine) == 0);
        CHECK(r.group(draw) > 0); // the game's own group marks are not /mapfilter's
    }
    r.filters.set_suspended(false);
    for (const auto& draw : kMapDraws) {
        CHECK(marked_vertices(r.L, draw, kNpc) > 0);
        CHECK(marked_vertices(r.L, draw, kTargetLine) > 0);
    }
}

TEST_CASE("Map filters: vanilla keeps map lines and navigation but no marks or provider calls") {
    auto filter = std::make_shared<MarkerFilter>();
    filter->marks = true;
    MarkerRig r(filter, true, true);
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0);
    constexpr ImU32 kTargetLine = IM_COL32(0x80, 0, 0, 0);
    constexpr ImU32 kRadius = IM_COL32(0x80, 0x80, 0x80, 0);
    constexpr ImU32 kLabel = IM_COL32(255, 255, 0, 0);
    constexpr ImU32 kLine = IM_COL32(0, 255, 0, 0);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_enabled(mq::MapFilter::TargetLine, true);
    r.filters.set_radius(mq::MapFilter::TargetRadius, 30.0f);
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) {
        CAPTURE(i);
        CHECK(marked_vertices(r.L, kMapDraws[i], kNpc) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kMark & 0x00ffffffu) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kGroupRgb) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], i == 0 ? kSelfRgb : IM_COL32(255, 255, 255, 0)) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kTargetLine) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kRadius) > 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kLine) > 0);
    }
    CHECK(marked_vertices(r.L, kMapDraws[0], kLabel) > 0);
    CHECK(marked_vertices(r.L, kMapDraws[1], kLabel) > 0);

    filter->policy_queries = filter->lifecycle_queries = filter->mark_queries = 0;
    filter->visible_queries = filter->self_queries = filter->group_queries = 0;
    r.filters.set_vanilla_enabled(true);
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) {
        CAPTURE(i);
        CHECK(marked_vertices(r.L, kMapDraws[i], kNpc) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kMark & 0x00ffffffu) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kGroupRgb) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], i == 0 ? kSelfRgb : IM_COL32(255, 255, 255, 0)) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kTargetLine) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kRadius) == 0);
        CHECK(marked_vertices(r.L, kMapDraws[i], kLine) > 0); // the background is still drawn
    }
    CHECK(marked_vertices(r.L, kMapDraws[0], kLabel) == 0);
    CHECK(marked_vertices(r.L, kMapDraws[1], kLabel) == 0);
    CHECK(filter->policy_queries == 0); // vanilla does not ask map_visible, map_policy or map_spawn
    CHECK(filter->lifecycle_queries == 0);
    CHECK(filter->mark_queries == 0);
    CHECK(filter->visible_queries == 0);
    CHECK(filter->self_queries == 0);
    CHECK(filter->group_queries == 0);

    marked_vertices(r.L, "local nx, ny, px, py, k = hs.DrawMinimap(300, 250, 100, 500); "
                        "nav_minimap = type(nx) == 'number' and type(ny) == 'number' and px ~= nil and k > 0", kLine);
    marked_vertices(r.L, "local k, mx, my, px, py = hs.DrawZoneMap(0, 0, 600, 500, 1); "
                        "nav_zone = k > 0 and mx ~= nil and my ~= nil and px ~= nil", kLine);
    for (const char* name : {"nav_minimap", "nav_zone"}) {
        lua_getglobal(r.L, name);
        CHECK(lua_toboolean(r.L, -1));
        lua_pop(r.L, 1);
    }
}

TEST_CASE("Map filters: vanilla tells the packs and leaves their own drawing to them") {
    MarkerRig r({}, false, true);
    ui::lua::register_ui_api(r.L);
    auto vanilla = [&] {
        REQUIRE(luaL_dostring(r.L, "return hs.UI.map.Vanilla()") == LUA_OK);
        const bool on = lua_toboolean(r.L, -1) != 0;
        lua_settop(r.L, 0);
        return on;
    };
    CHECK_FALSE(vanilla());
    r.filters.set_vanilla_enabled(true);
    CHECK(vanilla());
    r.filters.set_vanilla_enabled(false);
    r.filters.set_vanilla_locked(true); // the server's rule
    CHECK(vanilla());
    r.filters.set_vanilla_locked(false);
    r.filters.set_vanilla_enabled(true);

    // ui.Draw* is the packs' own: text, bars and marks over a vanilla map all draw (a pack asks hs.UI.map.Vanilla
    // to leave its marks out), and the map's lines still draw.
    constexpr ImU32 kPack = IM_COL32(1, 2, 3, 0), kLine = IM_COL32(0, 255, 0, 0);
    const std::string pack =
        "local hr,hg,hb=1/255,2/255,3/255; ui.DrawCircleFilled(300,250,5,hr,hg,hb,1); "
        "ui.DrawText(280,220,hr,hg,hb,1,'x2 (panned)'); ui.DrawRectFilled(260,120,300,160,hr,hg,hb,1)";
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        CHECK(marked_vertices(r.L, draw + "; " + pack, kPack) > 0);
        CHECK(marked_vertices(r.L, draw, kLine) > 0);
    }
}

TEST_CASE("Map filters: on and off commands add and remove NPC marks") {
    MarkerRig r;
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0);
    std::vector<std::string> lines;
    auto command = [&](std::string_view text) {
        lines.clear();
        run_map_filter_command(r.filters, text, {}, [&](std::string_view line) { lines.emplace_back(line); });
    };
    command("npc off");
    REQUIRE(lines.size() == 1);
    CHECK(lines.back() == "NPC is now set to: hide");
    CHECK(marked_vertices(r.L, kMapDraws[0], kNpc) == 0);
    command("npc on");
    CHECK(lines.back() == "NPC is now set to: show");
    CHECK(marked_vertices(r.L, kMapDraws[0], kNpc) > 0);
    command("npc off");
    CHECK(marked_vertices(r.L, kMapDraws[0], kNpc) == 0);
    command("npc"); // no value still toggles, as MQ2Map does
    CHECK(marked_vertices(r.L, kMapDraws[0], kNpc) > 0);
}

TEST_CASE("Map filters: ground objects draw without a full item database") {
    MarkerRig r;
    game::GroundObject object;
    object.drop_id = 99;
    object.name = "IT63_ACTORDEF";
    object.position = game::server_to_world({10.0f, 0.0f, 0.0f});
    net::GameConnectionTestAccess::ground_objects(*r.world.conn).push_back(object);
    r.filters.set_enabled(mq::MapFilter::Ground, true);
    constexpr ImU32 kGround = IM_COL32(0xc0, 0xc0, 0xc0, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kGround) > 0);
}

TEST_CASE("Map filters: a ground object gone by the end of collection is not drawn") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        MarkerRig r(filter);
        auto& ground = net::GameConnectionTestAccess::ground_objects(*r.world.conn);
        for (const std::uint32_t id : {98u, 99u}) {
            game::GroundObject object;
            object.drop_id = id;
            object.name = "IT63_ACTORDEF";
            object.position = game::server_to_world({id == 98u ? 20.0f : -20.0f, 0.0f, 0.0f});
            ground.push_back(object);
        }
        r.filters.set_enabled(mq::MapFilter::Ground, true);
        constexpr ImU32 kGround = IM_COL32(0xc0, 0xc0, 0xc0, 0);
        filter->policy_queries = 0;
        const int both = marked_vertices(r.L, draw, kGround);
        REQUIRE(both > 0);
        const auto final_query = filter->policy_queries;
        filter->policy_queries = 0;
        filter->on_policy = [&] {
            if (filter->policy_queries != final_query) return; // the final source query, after the collection
            std::erase_if(ground, [](const game::GroundObject& o) { return o.drop_id == 99; });
        };
        const int one = marked_vertices(r.L, draw, kGround);
        filter->on_policy = {};
        CHECK(one > 0);
        CHECK(one < both);
        CHECK(marked_vertices(r.L, draw, kGround) == one); // and stays gone
    }
}

TEST_CASE("Map filters: vectors, markers and target overlays draw on every map view") {
    MarkerRig r;
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_color(mq::MapFilter::Npc, 0x123456);
    constexpr ImU32 kNpc = IM_COL32(0x12, 0x34, 0x56, 0);
    std::array<int, kMapDraws.size()> baseline_counts{};
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) baseline_counts[i] = marked_vertices(r.L, kMapDraws[i], kNpc);
    for (int count : baseline_counts) REQUIRE(count > 0);

    r.filters.set_enabled(mq::MapFilter::Vector, true);
    std::array<int, kMapDraws.size()> vector_counts{};
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) vector_counts[i] = marked_vertices(r.L, kMapDraws[i], kNpc);
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) REQUIRE(vector_counts[i] > baseline_counts[i]);
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Square, 20);
    for (std::size_t i = 0; i < kMapDraws.size(); ++i)
        CHECK(marked_vertices(r.L, kMapDraws[i], kNpc) > vector_counts[i]);

    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_enabled(mq::MapFilter::TargetLine, true);
    constexpr ImU32 kTargetLine = IM_COL32(0x80, 0, 0, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kTargetLine) > 0);
    r.filters.set_radius(mq::MapFilter::TargetRadius, 30.0f);
    constexpr ImU32 kRadius = IM_COL32(0x80, 0x80, 0x80, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kRadius) > 0);
    r.filters.set_radius(mq::MapFilter::TargetRadius, 0.0f);
    r.filters.set_enabled(mq::MapFilter::TargetMelee, true);
    constexpr ImU32 kMelee = IM_COL32(0xff, 0x80, 0x80, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kMelee) > 0);
    r.filters.set_enabled(mq::MapFilter::TargetMelee, false);
    r.filters.set_radius(mq::MapFilter::CastRadius, 40.0f);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kRadius) > 0);
}

TEST_CASE("Map filters: marker sizes, shapes and vector direction use the MQ geometry") {
    MarkerRig r;
    auto& world = net::GameConnectionTestAccess::world(*r.world.conn);
    world.spawns.at(11).is_npc = false;
    world.spawns.at(13).is_npc = false;
    auto& rat = world.spawns.at(10);
    rat.heading = 0.0f;
    rat.speed_run = 0.0f;
    rat.velocity = {0.0f, 0.0f, 0.0f};
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_color(mq::MapFilter::Npc, 0x123456);
    constexpr ImU32 kNpc = IM_COL32(0x12, 0x34, 0x56, 0);
    const std::string minimap = "hs.DrawMinimap(300, 250, 100, 100)";
    ImVec2 center{};
    std::vector<ImVec2> points;
    REQUIRE(marked_vertices(r.L, minimap, kNpc, &center, &points) == 8); // two 1.5-pixel cross lines

    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Square, 20);
    REQUIRE(marked_vertices(r.L, minimap, kNpc, nullptr, &points) == 24);
    auto width = [&] {
        const auto [lo, hi] = std::minmax_element(points.begin(), points.end(), [](ImVec2 a, ImVec2 b) { return a.x < b.x; });
        return hi->x - lo->x;
    };
    CHECK(width() == doctest::Approx(22.5f).epsilon(0.02)); // 20 units plus the 1.5-pixel stroke and its AA fringe
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Square, 10);
    CHECK(marked_vertices(r.L, minimap, kNpc, nullptr, &points) == 24);
    CHECK(width() == doctest::Approx(12.5f).epsilon(0.02));
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Diamond, 10);
    CHECK(marked_vertices(r.L, minimap, kNpc) == 24);
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Triangle, 10);
    CHECK(marked_vertices(r.L, minimap, kNpc) == 20);
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Ring, 10);
    CHECK(marked_vertices(r.L, minimap, kNpc) == 40);

    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::None, 0);
    std::vector<ImVec2> cross_points;
    REQUIRE(marked_vertices(r.L, minimap, kNpc, &center, &cross_points) == 8);
    r.filters.set_enabled(mq::MapFilter::Vector, true);
    REQUIRE(marked_vertices(r.L, minimap, kNpc, nullptr, &points) == 12);
    std::vector<ImVec2> vector_points;
    auto refresh_vector_points = [&] {
        vector_points.clear();
        for (const auto& point : points)
            if (std::none_of(cross_points.begin(), cross_points.end(), [&](ImVec2 old) {
                    const float dx = point.x - old.x, dy = point.y - old.y;
                    return dx * dx + dy * dy < 0.01f;
                }))
                vector_points.push_back(point);
    };
    refresh_vector_points();
    REQUIRE(vector_points.size() == 4);
    const auto farthest = [&] {
        return *std::max_element(vector_points.begin(), vector_points.end(), [&](ImVec2 a, ImVec2 b) {
            const auto ax = a.x - center.x, ay = a.y - center.y, bx = b.x - center.x, by = b.y - center.y;
            return ax * ax + ay * ay < bx * bx + by * by;
        });
    };
    auto tip = farthest(); // heading 0 points north on the map
    CHECK(tip.y < center.y - 2.0f);
    CHECK(std::abs(tip.x - center.x) < 2.0f);
    rat.heading = 128.0f; // a quarter turn points left
    REQUIRE(marked_vertices(r.L, minimap, kNpc, nullptr, &points) == 12);
    refresh_vector_points();
    REQUIRE(vector_points.size() == 4);
    tip = farthest();
    CHECK(tip.x < center.x - 2.0f);
    CHECK(std::abs(tip.y - center.y) < 2.0f);

    r.filters.set_enabled(mq::MapFilter::Vector, false);
    r.filters.set_color(mq::MapFilter::CastRadius, 0x654321);
    r.filters.set_radius(mq::MapFilter::CastRadius, 40.0f);
    constexpr ImU32 kCircle = IM_COL32(0x65, 0x43, 0x21, 0);
    REQUIRE(marked_vertices(r.L, minimap, kCircle, nullptr, &points) == 144); // 36 thick line segments
    CHECK(width() == doctest::Approx(82.5f).epsilon(0.02));
}

TEST_CASE("Map filters: minimap target geometry reaches in from outside the circle") {
    MarkerRig r;
    auto& world = net::GameConnectionTestAccess::world(*r.world.conn);
    auto& target = world.spawns.at(10);
    target.position = game::server_to_world({600.0f, 0.0f, 0.0f});
    target.display_valid = false;
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_enabled(mq::MapFilter::TargetLine, true);
    constexpr ImU32 kTarget = IM_COL32(0xc0, 0, 0, 0);
    constexpr ImU32 kLine = IM_COL32(0x80, 0, 0, 0);
    constexpr ImU32 kRadius = IM_COL32(0x80, 0x80, 0x80, 0);
    const std::string minimap = "hs.DrawMinimap(300, 250, 100, 500)";
    CHECK(marked_vertices(r.L, minimap, kTarget) == 0); // the target's own dot stays outside
    CHECK(marked_vertices(r.L, minimap, kLine) > 0);   // but the line crosses the visible circle
    r.filters.set_radius(mq::MapFilter::TargetRadius, 150.0f);
    CHECK(marked_vertices(r.L, minimap, kRadius) > 0); // and so does the near arc of its circle

    auto filter = std::make_shared<MarkerFilter>();
    filter->deny_npcs = true;
    MarkerRig denied(filter);
    auto& denied_world = net::GameConnectionTestAccess::world(*denied.world.conn);
    auto& denied_target = denied_world.spawns.at(10);
    denied_target.position = game::server_to_world({600.0f, 0.0f, 0.0f});
    denied_target.display_valid = false;
    denied.filters.set_enabled(mq::MapFilter::Target, true);
    denied.filters.set_enabled(mq::MapFilter::TargetLine, true);
    denied.filters.set_radius(mq::MapFilter::TargetRadius, 150.0f);
    CHECK(marked_vertices(denied.L, minimap, kLine) == 0);
    CHECK(marked_vertices(denied.L, minimap, kRadius) == 0);
}

TEST_CASE("Map filters: server marker denial wins over command filters") {
    auto filter = std::make_shared<MarkerFilter>();
    MarkerRig r(filter);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0);
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kNpc) > 0);
    filter->deny_npcs = true;
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kNpc) == 0);
    filter->deny_npcs = false;
    for (const auto& draw : kMapDraws) CHECK(marked_vertices(r.L, draw, kNpc) > 0);
}

TEST_CASE("Map labels: minimum text size increases the drawn zone label at different zooms") {
    MarkerRig r({}, true);
    struct Restore {
        float before = ui::text_floor_px();
        ~Restore() { ui::set_text_floor_px(before); }
    } restore;
    auto width = [&](const char* draw, float floor) {
        ui::set_text_floor_px(floor);
        std::vector<ImVec2> points;
        marked_vertices(r.L, draw, IM_COL32(255, 255, 0, 0), nullptr, &points);
        REQUIRE_FALSE(points.empty());
        const auto bounds = std::minmax_element(points.begin(), points.end(),
            [](const auto& a, const auto& b) { return a.x < b.x; });
        return bounds.second->x - bounds.first->x;
    };
    for (auto* draw : {"hs.DrawZoneMap(0,0,600,500,1)", "hs.DrawZoneMap(0,0,600,500,2)"}) {
        const float normal = width(draw, 0.0f);
        const float enlarged = width(draw, 24.0f);
        CHECK(enlarged > normal);
        CHECK(width(draw, 0.0f) == doctest::Approx(normal));
    }
}

TEST_CASE("Map filters: NormalLabels hides only the game's map labels") {
    MarkerRig r({}, true);
    constexpr ImU32 kLabel = IM_COL32(255, 255, 0, 0);
    CHECK(marked_vertices(r.L, kMapDraws[0], kLabel) > 0);
    CHECK(marked_vertices(r.L, kMapDraws[1], kLabel) > 0);
    r.filters.set_enabled(mq::MapFilter::NormalLabels, false);
    CHECK(marked_vertices(r.L, kMapDraws[0], kLabel) == 0);
    CHECK(marked_vertices(r.L, kMapDraws[1], kLabel) == 0);

    r.api->begin_frame();
    REQUIRE(luaL_dostring(r.L, "hs.ShowWindow('MapToolbarWnd', true)") == LUA_OK);
    CHECK(marked_vertices(r.L, kMapDraws[0], kLabel) > 0); // the editor still needs its labels
    CHECK(marked_vertices(r.L, kMapDraws[1], kLabel) == 0); // the minimap has no editor
}

TEST_CASE("test support: scoped allocation count measures global new requests") {
    fuzz::start_allocation_count();
    void* memory = ::operator new(256);
    static_cast<volatile unsigned char*>(memory)[0] = 1;
    const auto count = fuzz::stop_allocation_count();
    ::operator delete(memory);
    CHECK(count.calls >= 1);
    CHECK(count.bytes >= 256);
}

TEST_CASE("Map filters: benchmark collection cost when requested") {
    if (!std::getenv("HAILSTONE_MAPFILTER_BENCH")) return;
    std::printf("MAPFILTER_BENCH,sizeof_spawn=%zu\n", sizeof(game::Spawn));
    constexpr std::array<std::string_view, 4> cases{"none", "target", "npc", "custom"};
    constexpr std::array<std::pair<std::string_view, std::string_view>, 2> views{
        std::pair{"map", "hs.UI.map.Draw(0, 0, 600, 500, true)"},
        std::pair{"minimap", "hs.DrawMinimap(300, 250, 100, 500)"}};

    for (const std::size_t count : {std::size_t{1000}, std::size_t{3000}}) {
        for (const bool provider : {false, true}) {
            auto filter = provider ? std::make_shared<MarkerFilter>() : std::shared_ptr<MarkerFilter>{};
            MarkerRig r(filter);
            auto& world = net::GameConnectionTestAccess::world(*r.world.conn);
            constexpr int kSide = 61;
            const int rows = static_cast<int>((count + kSide - 1) / kSide);
            for (std::size_t i = 0; i < count; ++i) {
                const int x = static_cast<int>(i % kSide) - kSide / 2;
                const int y = static_cast<int>(i / kSide) - rows / 2;
                r.world.add(static_cast<std::uint32_t>(1000 + i), "Bench_NPC_" + std::to_string(i), true, 10,
                            game::server_to_world({static_cast<float>(x * 100), static_cast<float>(y * 100), 0.0f}));
            }
            world.target_id = static_cast<std::uint32_t>(1000 + count / 2);
            auto configure = [&](std::string_view name) {
                for (const auto& spec : mq::map_filter_specs()) {
                    r.filters.set_enabled(spec.filter, false);
                    r.filters.set_radius(spec.filter, 0.0f);
                    r.filters.set_marker(spec.filter, mq::MapMarker::None, 0);
                }
                r.filters.set_enabled(mq::MapFilter::All, true);
                r.filters.set_enabled(mq::MapFilter::NormalLabels, true);
                r.filters.set_custom({});
                if (name == "target") r.filters.set_enabled(mq::MapFilter::Target, true);
                else if (name == "npc") r.filters.set_enabled(mq::MapFilter::Npc, true);
                else if (name == "custom") r.filters.set_custom("npc radius 500");
            };
            const int iterations = count == 1000 ? 120 : 60;
            for (const auto& name : cases) {
                configure(name);
                for (const auto& [view, code] : views) {
                    const std::string draw_code(code);
                    REQUIRE(luaL_loadstring(r.L, draw_code.c_str()) == LUA_OK);
                    for (int i = 0; i < 5; ++i) {
                        lua_pushvalue(r.L, -1);
                        draw_prepared(r.L);
                    }
                    if (filter) filter->visible_queries = 0;
                    fuzz::start_allocation_count();
                    const auto start = std::chrono::steady_clock::now();
                    for (int i = 0; i < iterations; ++i) {
                        lua_pushvalue(r.L, -1);
                        draw_prepared(r.L);
                    }
                    const double ms =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                    const auto allocations = fuzz::stop_allocation_count();
                    lua_pop(r.L, 1); // the prepared chunk
                    const auto queries = filter ? filter->visible_queries : 0;
                    std::printf("MAPFILTER_BENCH,provider=%d,n=%zu,case=%.*s,view=%.*s,iterations=%d,ms=%.6f,"
                                "allocs=%zu,bytes=%zu,visible_queries=%zu\n",
                                provider ? 1 : 0, count, static_cast<int>(name.size()), name.data(),
                                static_cast<int>(view.size()), view.data(), iterations, ms, allocations.calls,
                                allocations.bytes, queries);
                }
            }
        }
    }
}

TEST_CASE("Map spawns: group marker admission is deny-wins on every map and independent of self and Find") {
    auto chain = std::make_shared<game::ExtensionChain>();
    auto allow = std::make_shared<MarkerFilter>(), deny = std::make_shared<MarkerFilter>();
    bool active = true;
    chain->add(allow);
    const auto denied = chain->add(deny, [&](const auto&) { return active; });
    MarkerRig r(chain);
    for (std::size_t i = 0; i < kMapDraws.size(); ++i) {
        CAPTURE(i);
        const auto& draw = kMapDraws[i];
        deny->deny_group = false;
        CHECK(r.group(draw) > 0);
        deny->deny_group = true;
        CHECK(r.group(draw) == 0);
        // Neither a provider's MARKER denial nor a roster filter applies to the local player or NPC Find.
        CHECK(marked_vertices(r.L, draw, i == 0 ? kSelfRgb : IM_COL32(255, 255, 255, 0)) > 0);
        CHECK(r.world.conn->npc_find_allowed(10));
        CHECK(app::guide_spawn_position(*r.world.conn, 12)); // group PC navigation remains independently eligible
        CHECK(allow->self_queries == 0); CHECK(deny->self_queries == 0);
        active = false;
        CHECK(r.group(draw) > 0);
        active = true;
        CHECK(r.group(draw) == 0);
    }
    chain->remove(denied); // removal restores the remaining provider's stock allowance immediately
    for (const auto& draw : kMapDraws) CHECK(r.group(draw) > 0);
}

TEST_CASE("Map spawns: no provider retains stock group markers and a denied group has no hover text") {
    {
        MarkerRig stock;
        for (const auto& draw : kMapDraws) CHECK(stock.group(draw) > 0);
    }
    auto filter = std::make_shared<MarkerFilter>();
    MarkerRig r(filter);
    ImVec2 center;
    const auto ordinary = r.group(kMapDraws[0], &center);
    REQUIRE(ordinary > 0);
    ImGui::GetIO().AddMousePosEvent(center.x, center.y);
    CHECK(r.group(kMapDraws[0]) > ordinary); // the admitted group's name is painted in its own colour
    filter->deny_group = true;
    CHECK(r.group(kMapDraws[0]) == 0); // no X, highlight or name at the same mouse position
    filter->deny_group = false;
    CHECK(r.group(kMapDraws[0]) > ordinary);
}

TEST_CASE("Map spawns: an extension without map hooks is not asked per spawn, and the stock marks stay") {
    auto filter = std::make_shared<MarkerFilter>();
    filter->deny_group = true; // would hide the group, if it were asked
    filter->marks = true;      // would mark the rat, if it were asked
    filter->no_hooks = true;
    MarkerRig r(filter);
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    constexpr ImU32 kNpc = IM_COL32(0x40, 0x40, 0x40, 0);
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        CHECK(r.group(draw) > 0);
        CHECK(marked_vertices(r.L, draw, kNpc) > 0);
        CHECK(marked_vertices(r.L, draw) == 0); // no custom mark
    }
    CHECK(filter->visible_queries == 0);
    CHECK(filter->mark_queries == 0);
    // With hooks it is asked again, and its answers count.
    filter->no_hooks = false;
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        CHECK(r.group(draw) == 0);
    }
    CHECK(filter->visible_queries > 0);
}

TEST_CASE("Map spawns: the minimap's marker collection does not copy every spawn in view") {
    // Stock, nothing to mark but the group: the spawns in the circle are read in place. Each used to be copied a few
    // times a frame (allocating its strings and lists), which made the minimap hitch in a busy zone.
    auto allocations = [](std::size_t count) {
        MarkerRig r;
        for (std::size_t i = 0; i < count; ++i) {
            const float x = static_cast<float>(static_cast<int>(i % 20) * 10 - 100);
            const float y = static_cast<float>(static_cast<int>(i / 20) * 10 - 100);
            r.world.add(static_cast<std::uint32_t>(2000 + i), "Busy_NPC_" + std::to_string(i), true, 10,
                        game::server_to_world({x, y, 0.0f}));
        }
        const std::string draw = "hs.UI.map.DrawMinimap(300, 250, 100, 500)";
        REQUIRE(luaL_loadstring(r.L, draw.c_str()) == LUA_OK);
        for (int i = 0; i < 3; ++i) {
            lua_pushvalue(r.L, -1);
            draw_prepared(r.L);
        }
        fuzz::start_allocation_count();
        lua_pushvalue(r.L, -1);
        draw_prepared(r.L);
        const auto counted = fuzz::stop_allocation_count();
        lua_pop(r.L, 1);
        return counted.calls;
    };
    const auto few = allocations(20), many = allocations(400);
    CAPTURE(few);
    CAPTURE(many);
    // 380 more spawns in view: a few more for the actor list's growth, nothing per spawn.
    CHECK(many < few + 60);
}

TEST_CASE("Map spawns: a zone map with labels off shows the nearest eligible NPC name on hover") {
    auto filter = std::make_shared<MarkerFilter>();
    filter->marks = true;
    filter->flags = game::MapPolicyCustomSpawns;
    filter->hover_labels = true;
    MarkerRig r(filter);
    const std::string_view zone_map = "hs.UI.map.DrawZone(0, 0, 600, 500, 1, 0, 0, ";
    auto draw = [&](std::string_view options, ImVec2* center = nullptr, ImU32 mark = kMark) {
        r.api->begin_frame();
        return marked_vertices(r.L, std::string(zone_map) + std::string(options) + ')',
                               mark & 0x00ffffffu, center);
    };
    auto tooltip = [&](std::string_view options) {
        std::string log;
        r.api->begin_frame();
        marked_vertices(r.L, std::string(zone_map) + std::string(options) + ')', {}, nullptr, nullptr, &log);
        return log;
    };

    ImVec2 rat;
    const int dot = draw("false, false", &rat);
    REQUIRE(dot > 0);
    ImGui::GetIO().AddMousePosEvent(rat.x, rat.y);
    CHECK(tooltip("false, true") == "Rat!");
    // Not while a button is held (the canvas pans or drags).
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    CHECK(tooltip("false, true").empty());
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    CHECK(tooltip("false, true") == "Rat!");
    CHECK(tooltip("false, false").empty());
    CHECK(tooltip("false").empty());
    CHECK(tooltip("true, true").empty());
    CHECK(draw("true, true") > dot);

    auto& actors = net::GameConnectionTestAccess::world(*r.world.conn).spawns;
    r.world.add(11, "Fippy_Darkpaw000", true, 8, actors.at(10).position + glm::vec3(6.0f, 0.0f, 0.0f));
    filter->second_mark = true;
    ImVec2 fippy;
    REQUIRE(draw("false, false", &fippy, IM_COL32(0x65, 0x43, 0x21, 0xff)) > 0);
    CHECK(std::hypot(fippy.x - rat.x, fippy.y - rat.y) < 5.0f);
    CHECK(tooltip("false, true") == "Rat!");
    ImGui::GetIO().AddMousePosEvent(fippy.x, fippy.y);
    CHECK(tooltip("false, true") == "Fippy!");
    filter->second_mark = false;

    ImGui::GetIO().AddMousePosEvent(rat.x, rat.y);
    filter->hover_labels = false;
    CHECK(tooltip("false, true").empty());
    filter->hover_labels = true;
    filter->deny_npcs = true;
    CHECK(tooltip("false, true").empty());
    CHECK(draw("false, true") == 0);
    filter->deny_npcs = false;
    actors.at(10).is_corpse = true;
    CHECK(tooltip("false, true").empty());
    CHECK(draw("false, true") == dot);
    actors.at(10).is_corpse = false;
    actors.at(10).is_npc = false;
    CHECK(tooltip("false, true").empty());
    CHECK(draw("false, true") == dot);
    actors.at(10).is_npc = true;
    ImGui::GetIO().AddMousePosEvent(rat.x + 20.0f, rat.y);
    CHECK(tooltip("false, true").empty());

    auto& moving_rat = actors.at(10);
    moving_rat.display_position = moving_rat.position + glm::vec3(50.0f, 0.0f, 0.0f);
    moving_rat.display_valid = true;
    ImVec2 rendered;
    REQUIRE(draw("false, false", &rendered) == dot);
    ImGui::GetIO().AddMousePosEvent(rat.x, rat.y);
    CHECK(tooltip("false, true").empty());
    ImGui::GetIO().AddMousePosEvent(rendered.x, rendered.y);
    CHECK(tooltip("false, true") == "Rat!");
}

TEST_CASE("Map spawns: reentrant roster, actor and player replacement cannot admit old group snapshots") {
    for (const auto& draw : kMapDraws) for (int change = 0; change < 3; ++change) {
        CAPTURE(draw);
        CAPTURE(change);
        auto filter = std::make_shared<MarkerFilter>();
        MarkerRig r(filter);
        REQUIRE(r.group(draw) > 0);
        bool fired = false;
        filter->on_visible = [&](const game::Spawn& sp) {
            if (sp.id != 12 || fired) return;
            fired = true;
            if (change == 0) { // roster removed during admission
                net::GameConnectionTestAccess::group(*r.world.conn).slots[0].name.clear();
            } else if (change == 1) { // same id and name are a new actor
                net::GameConnectionTestAccess::world(*r.world.conn).spawns.erase(12);
                r.world.add(12, "Groupie", false, 48, {0, 20, 0});
            } else { // player reincarnation changes the interaction context
                ++net::GameConnectionTestAccess::world(*r.world.conn).spawns.at(1).incarnation;
            }
            CHECK(sp.name == "Groupie"); // the callback's input remains owned even after erasure/rehash
        };
        CHECK(r.group(draw) == 0);
        CHECK(fired);
        filter->on_visible = {};
        net::GameConnectionTestAccess::group(*r.world.conn).slots[0].name = "Groupie";
        CHECK(r.group(draw) > 0); // a fresh observation of the replacement is valid
    }
}

TEST_CASE("Map spawns: later provider callbacks retire earlier actor snapshots and fail closed on exceptions") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        filter->marks = true;
        MarkerRig r(filter);
        REQUIRE(r.group(draw) > 0);
        const auto final_query = filter->policy_queries;
        REQUIRE(final_query > 0);
        filter->policy_queries = 0;
        filter->on_policy = [&] {
            if (filter->policy_queries != final_query) return; // final source query, after both collections
            auto& world = net::GameConnectionTestAccess::world(*r.world.conn);
            world.spawns.erase(12);
            for (std::uint32_t id = 20; id < 100; ++id) r.world.add(id, "Other", true, 1, {0, 0, 0});
            r.world.add(12, "Groupie", false, 48, {0, 20, 0});
        };
        CHECK(r.group(draw) == 0);
        filter->on_policy = {};
        CHECK(r.group(draw) > 0);
        filter->on_visible = [](const auto&) { throw std::runtime_error("filter failed"); };
        CHECK(r.group(draw) == 0);
        CHECK(marked_vertices(r.L, draw) == 0); // no custom marker on a failed provider query
        filter->on_visible = {};
        CHECK(r.group(draw) > 0);
    }
}

TEST_CASE("Map spawns: source retirement during a callback rejects marks until a fresh draw") {
    auto filter = std::make_shared<MarkerFilter>();
    MarkerRig r(filter);
    bool retired = false;
    filter->on_visible = [&](const game::Spawn& sp) {
        if (sp.id == 12 && !retired) { retired = true; ++filter->life; }
    };
    CHECK(r.group(kMapDraws[0]) == 0);
    CHECK(retired);
    CHECK(r.group(kMapDraws[0]) > 0);
}

TEST_CASE("Map spawns: a custom marker callback cannot return a removed or reused actor") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        filter->marks = true;
        MarkerRig r(filter);
        bool replaced = false;
        filter->on_mark = [&](const game::Spawn& sp) {
            if (sp.id != 10 || replaced) return;
            replaced = true;
            net::GameConnectionTestAccess::world(*r.world.conn).spawns.erase(10);
            for (std::uint32_t id = 20; id < 100; ++id) r.world.add(id, "Other", true, 1, {0, 0, 0});
            r.world.add(10, "a_rat01", true, 2, {30, 40, 0});
            CHECK(sp.name == "a_rat01");
        };
        CHECK(marked_vertices(r.L, draw) == 0);
        CHECK(replaced);
        filter->on_mark = {};
        CHECK(marked_vertices(r.L, draw) > 0);
        CHECK(r.group(draw) > 0);
    }
}

TEST_CASE("Map spawns: nested map drawing cannot recursively borrow the outer marker collection") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        MarkerRig r(filter);
        REQUIRE(r.group(draw) > 0);
        const auto queries = filter->group_queries;
        filter->group_queries = 0;
        bool nested = false;
        filter->on_visible = [&](const game::Spawn& sp) {
            if (sp.id != 12 || nested) return;
            nested = true;
            CHECK(luaL_dostring(r.L, draw.c_str()) == LUA_OK);
        };
        CHECK(r.group(draw) > 0);
        CHECK(nested);
        CHECK(filter->group_queries == queries); // only the outer collection invokes the provider
    }
}

TEST_CASE("Map policy: source is an opaque lifecycle identity independent of map content") {
    MarkerRig r;
    auto& chain = static_cast<game::ExtensionChain&>(r.world.conn->server_ext());
    CHECK(r.policy("source") == "0");
    auto filter = std::make_shared<MarkerFilter>();
    const auto member = chain.add(filter);
    const auto source = r.policy("source"), revision = r.policy("revision"), context = r.policy("context");
    CHECK(source != "0");
    ++filter->content;
    CHECK(r.policy("source") == source);
    CHECK(r.policy("revision") != revision);
    CHECK(r.policy("context") == context);
    ++filter->life;
    const auto replacement = r.policy("source");
    CHECK(replacement != source);
    chain.remove(member); chain.add(std::make_shared<MarkerFilter>());
    CHECK(r.policy("source") != replacement);
    r.host.conn = nullptr;
    CHECK(r.policy("source") == "0"); CHECK(r.policy("context") == "0");
}

TEST_CASE("Map policy: a reentrant connection transition never labels the old policy with the new source") {
    auto filter = std::make_shared<MarkerFilter>();
    MarkerRig r(filter);
    mq_test::World replacement("map_policy_replacement");
    filter->lifecycle_queries = 0;
    filter->on_lifecycle = [&] {
        // ExtensionChain first reads provider lifecycle with the policy, then the API reads the source field.
        if (filter->lifecycle_queries == 2) r.host.conn = replacement.conn.get();
    };
    CHECK(r.policy("source") == "0");
    CHECK(r.host.conn == replacement.conn.get());
    CHECK(r.policy("context") == std::to_string(replacement.conn->interaction_context()));
    CHECK(r.policy("name").empty());
    r.host.conn = nullptr;
}

namespace {

// Runs `code` in one map frame (the draw and the calls after it, as a pack makes them); results go in globals.
void map_frame(lua_State* L, const std::string& code) {
    ImGui::GetIO().DisplaySize = ImVec2(800, 600);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("map", nullptr, ImGuiWindowFlags_NoTitleBar);
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        FAIL(lua_tostring(L, -1));
        lua_settop(L, 0);
    }
    ImGui::End();
    ImGui::Render();
}

lua_Number global_number(lua_State* L, const char* name) {
    lua_getglobal(L, name);
    const lua_Number n = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : -1;
    lua_pop(L, 1);
    return n;
}

bool global_true(lua_State* L, const char* name) {
    lua_getglobal(L, name);
    const bool b = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return b;
}

} // namespace

TEST_CASE("Map Auto Z: hidden floors lose their lines, labels, marks and NPC clicks on every view") {
    auto filter = std::make_shared<MarkerFilter>();
    filter->marks = true;
    MarkerRig r(filter, true, true);
    r.host.feet[2] = 45.0f; // the map and its NPCs are just beyond the lower range
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_enabled(mq::MapFilter::Vector, true);
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_radius(mq::MapFilter::TargetRadius, 30.0f);

    auto check_floor = [&](bool shown) {
        CAPTURE(shown);
        // Count each colour at any alpha so a faint mark cannot pass as hidden.
        constexpr ImU32 kLine = IM_COL32(0, 255, 0, 0), kLabel = IM_COL32(255, 255, 0, 0);
        constexpr ImU32 kNpc = IM_COL32(64, 64, 64, 0), kRadius = IM_COL32(128, 128, 128, 0);
        for (const auto& draw : kMapDraws) {
            CAPTURE(draw);
            for (const auto rgb : {kLine, kNpc, kRadius, kMark & 0x00ffffffu}) {
                CAPTURE(rgb);
                CHECK((marked_vertices(r.L, draw, rgb) > 0) == shown);
            }
            if (draw != kMapDraws[2]) CHECK((marked_vertices(r.L, draw, kLabel) > 0) == shown);
        }
        // Only the rat is within 15 pixels of the minimap centre.
        map_frame(r.L, kMapDraws[2] + "; npc = hs.MapNpcAt(300, 250, true, 15)");
        CHECK(global_number(r.L, "npc") == (shown ? 10 : -1));
    };
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(true, 30, 30)") == LUA_OK);
    check_floor(true);
    map_frame(r.L, "scale = " + kMapDraws[1]);
    const auto scale = global_number(r.L, "scale");
    CHECK(marked_vertices(r.L, kMapDraws[2]) == 0); // no fully opaque rat mark while faded
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZHide(true)") == LUA_OK);
    check_floor(false);
    map_frame(r.L, "scale = " + kMapDraws[1]);
    CHECK(global_number(r.L, "scale") == scale); // hiding the only line must not zoom out
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(false)") == LUA_OK);
    check_floor(true);
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(true)") == LUA_OK);
    check_floor(false);
    r.host.feet[2] = 0.0f;
    check_floor(true); // back on the same floor
}

TEST_CASE("Map Auto Z: changing floors protects a hidden selection from the editing toolbar") {
    MarkerRig r({}, true, true);
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_ToolbarButton"));
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_Layer0ActiveButton"));
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(true); hs.MapAutoZHide(true)") == LUA_OK);
    for (const bool label : {true, false}) {
        CAPTURE(label);
        const auto pick = label ? "hs.DrawZoneMap(0,0,600,500,1,0,0,true,false,false,true)"
                                : "hs.DrawZoneMap(0,0,600,500,1,0,0,false,false,false,true)";
        const auto remove = label ? "MTW_RemoveLabelButton" : "MTW_RemoveLineButton";
        const auto rgb = label ? IM_COL32(255, 255, 0, 0) : IM_COL32(0, 255, 0, 0);
        map_frame(r.L, pick);
        r.host.feet[2] = 50;
        REQUIRE(r.api->click_child("MapToolbarWnd", remove));
        r.host.feet[2] = 0;
        CHECK(marked_vertices(r.L, kMapDraws[1], rgb) > 0);
        map_frame(r.L, pick);
        REQUIRE(r.api->click_child("MapToolbarWnd", remove));
        CHECK(marked_vertices(r.L, kMapDraws[1], rgb) == 0);
    }
}

TEST_CASE("Map Auto Z: accepting an open editor cannot change a floor that became hidden") {
    MarkerRig r({}, true, true);
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_ToolbarButton"));
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_Layer0ActiveButton"));
    REQUIRE(luaL_dostring(r.L, "hs.MapAutoZ(true, 30); hs.MapAutoZHide(true)") == LUA_OK);
    for (const bool hidden : {true, false}) {
        CAPTURE(hidden);
        r.host.feet[2] = 0;
        map_frame(r.L, "hs.DrawZoneMap(0,0,600,500,1,0,0,true,false,false,true)");
        REQUIRE(r.api->click_child("MapToolbarWnd", "MTW_EditLabelButton"));
        REQUIRE(r.api->shown("EditLabelWnd"));
        REQUIRE(r.api->set_child_text("EditLabelWnd", "ELW_LabelTextEditbox", ""));
        r.host.feet[2] = hidden ? 50.0f : 0.0f;
        REQUIRE(r.api->click_child("EditLabelWnd", "ELW_DoneButton"));
        r.host.feet[2] = 0;
        CHECK((marked_vertices(r.L, kMapDraws[1], IM_COL32(255, 255, 0, 0)) > 0) == hidden);

        map_frame(r.L, "hs.DrawZoneMap(0,0,600,500,1,0,0,false,false,false,true)");
        REQUIRE(r.api->click_child("MapToolbarWnd", "MTW_ChangeLineColorButton"));
        REQUIRE(r.host.color_pick.has_value());
        r.host.feet[2] = hidden ? 50.0f : 0.0f;
        r.host.color_pick->done(0xffcc3311u);
        r.host.color_pick.reset();
        r.host.feet[2] = 0;
        CHECK((marked_vertices(r.L, kMapDraws[1], IM_COL32(0, 255, 0, 0)) > 0) == hidden);
    }
}

TEST_CASE("Map clicks: the QoL tab's click targets the NPC under it, Shift + click walks there") {
    MarkerRig r;
    r.filters.set_enabled(mq::MapFilter::Npc, true);
    r.filters.set_color(mq::MapFilter::Npc, 0x123456); // kMark
    std::map<std::string, int, std::less<>> options{{"qol_map_click_target", 1}, {"qol_map_shift_nav", 1}};
    r.host.get_option = [&](std::string_view o) {
        const auto it = options.find(o);
        return it == options.end() ? 0 : it->second;
    };
    std::vector<std::uint32_t> walked_to;
    std::vector<glm::vec3> walked_points;
    r.host.walk_to = [&](std::uint32_t id) { walked_to.push_back(id); return std::string(); };
    r.host.walk_to_point = [&](const glm::vec3& w) { walked_points.push_back(w); return std::string(); };
    r.world.conn->set_target(0);

    // The rat (spawn 10) is 50 units away: 10 pixels from the minimap's centre at range 500. Its mark is the cross
    // whose vertices lie nearest the centre (Fippy, the other NPC, is twice as far).
    const std::string draw = "hs.DrawMinimap(300, 250, 100, 500)";
    std::vector<ImVec2> vertices;
    r.api->begin_frame();
    REQUIRE(marked_vertices(r.L, draw, std::nullopt, nullptr, &vertices) > 0);
    ImVec2 nearest = vertices.front();
    for (const auto& p : vertices)
        if (std::hypot(p.x - 300, p.y - 250) < std::hypot(nearest.x - 300, nearest.y - 250)) nearest = p;
    ImVec2 rat{};
    int count = 0;
    for (const auto& p : vertices)
        if (std::hypot(p.x - nearest.x, p.y - nearest.y) < 8.0f) {
            rat.x += p.x; rat.y += p.y; ++count;
        }
    rat.x /= static_cast<float>(count);
    rat.y /= static_cast<float>(count);
    const std::string at = std::to_string(rat.x) + ", " + std::to_string(rat.y);

    r.api->begin_frame();
    map_frame(r.L, draw + "; npc = hs.MapNpcAt(" + at + ", true); none = hs.MapNpcAt(300, 160, true)"
                   "; zoneNpc = hs.MapNpcAt(" + at + ", false)");
    CHECK(global_number(r.L, "npc") == 10);
    CHECK(global_number(r.L, "none") == -1);    // open ground
    CHECK(global_number(r.L, "zoneNpc") == -1); // the zone map was not drawn this frame

    // Click to target.
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapClickTarget(" + at + ", true)");
    CHECK(global_true(r.L, "ok"));
    CHECK(r.world.conn->world().target_id == 10u);
    r.world.conn->set_target(0);
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapClickTarget(300, 160, true)");
    CHECK_FALSE(global_true(r.L, "ok")); // nothing there
    options["qol_map_click_target"] = 0;  // switched off, or the server's [qol] turns it off
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapClickTarget(" + at + ", true)");
    CHECK_FALSE(global_true(r.L, "ok"));
    CHECK(r.world.conn->world().target_id == 0u);

    // Shift + click: to the NPC, else the spot.
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapWalkTo(" + at + ", true)");
    CHECK(global_true(r.L, "ok"));
    CHECK(walked_to == std::vector<std::uint32_t>{10});
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapWalkTo(300, 200, true)");
    CHECK(global_true(r.L, "ok"));
    REQUIRE(walked_points.size() == 1);
    // 50 pixels above the centre, at range 500 (k 0.2), north up: 250 map units north of the player at the origin.
    const glm::vec3 north = game::map_to_world(glm::vec3(0, -250, 0));
    CHECK(walked_points[0].x == doctest::Approx(north.x).epsilon(1e-3));
    CHECK(walked_points[0].y == doctest::Approx(north.y).epsilon(1e-3));
    options["qol_map_shift_nav"] = 0;
    r.api->begin_frame();
    map_frame(r.L, draw + "; ok, why = hs.MapWalkTo(300, 200, true)");
    CHECK_FALSE(global_true(r.L, "ok"));
    CHECK(walked_points.size() == 1);
}

namespace {

// One NPC, the rat, in the mark colour's /mapfilter colour, on a clock that stands still between the test's steps.
struct PacedRig : MarkerRig {
    static constexpr ImU32 kRat = IM_COL32(0x12, 0x34, 0x56, 0);
    game::WorldState& state;

    explicit PacedRig(std::shared_ptr<game::ServerExtension> extension = {})
        : MarkerRig(std::move(extension)), state(net::GameConnectionTestAccess::world(*world.conn)) {
        clock.step = {};
        state.target_id = 0;
        state.spawns.at(11).is_npc = state.spawns.at(13).is_npc = false;
        filters.set_enabled(mq::MapFilter::Npc, true);
        filters.set_color(mq::MapFilter::Npc, 0x123456);
        put(10, {0.0f, 100.0f, 0.0f});
    }
    void put(std::uint32_t id, glm::vec3 server) {
        auto& spawn = state.spawns.at(id);
        spawn.position = game::server_to_world(server);
        spawn.display_valid = false;
    }
    void pass(int ms) { clock.now += std::chrono::milliseconds(ms); }
    int count(const std::string& draw, ImU32 rgb = kRat) { return marked_vertices(L, draw, rgb); }
    ImVec2 at(const std::string& draw, ImU32 rgb = kRat) {
        ImVec2 center{};
        REQUIRE(marked_vertices(L, draw, rgb, &center) > 0);
        return center;
    }
};

float apart(ImVec2 a, ImVec2 b) { return std::hypot(a.x - b.x, a.y - b.y); }

} // namespace

TEST_CASE("Map pace: a mob's mark keeps its place for a quarter of a second on every view") {
    for (const bool plugin : {false, true}) for (const auto& draw : kMapDraws) {
        CAPTURE(plugin);
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        filter->marks = plugin; // the plugin's own mark, else /mapfilter's
        PacedRig r(filter);
        if (plugin) r.filters.set_enabled(mq::MapFilter::Npc, false);
        else r.filters.set_enabled(mq::MapFilter::Vector, true);
        const ImVec2 first = r.at(draw);
        r.put(10, {0.0f, 200.0f, 0.0f});
        r.pass(249);
        CHECK(apart(r.at(draw), first) < 0.01f);
        r.pass(1);
        const ImVec2 second = r.at(draw);
        CHECK(apart(second, first) > 5.0f);
        // A mob that is gone goes at the next look.
        r.state.spawns.erase(10);
        r.pass(250);
        CHECK(r.count(draw) == 0);
    }
}

TEST_CASE("Map pace: ground marks keep the same pace") {
    PacedRig r;
    auto& ground = net::GameConnectionTestAccess::ground_objects(*r.world.conn);
    game::GroundObject object;
    object.drop_id = 99;
    object.name = "IT63_ACTORDEF";
    object.position = game::server_to_world({10.0f, 0.0f, 0.0f});
    ground.push_back(object);
    r.filters.set_enabled(mq::MapFilter::Ground, true);
    constexpr ImU32 kGround = IM_COL32(0xc0, 0xc0, 0xc0, 0);
    for (const auto& draw : kMapDraws) CHECK(r.count(draw, kGround) > 0);
    ground.clear();
    r.pass(249);
    for (const auto& draw : kMapDraws) CHECK(r.count(draw, kGround) > 0);
    r.pass(1);
    for (const auto& draw : kMapDraws) CHECK(r.count(draw, kGround) == 0);
}

TEST_CASE("Map pace: the map, the player and the group move at every draw") {
    PacedRig r;
    const std::string minimap = "hs.DrawMinimap(300, 250, 100, 500)"; // 0.2 pixels a map unit
    const ImVec2 rat = r.at(minimap), member = r.at(minimap, kGroupRgb);
    // The player walks: the kept mark moves with the map. The member stands still, and so moves on it as far.
    r.host.feet[0] += 10.0f;
    const ImVec2 rat_after = r.at(minimap), member_after = r.at(minimap, kGroupRgb);
    CHECK(apart(rat_after, rat) == doctest::Approx(2.0f).epsilon(0.05));
    CHECK(apart(member_after, member) == doctest::Approx(2.0f).epsilon(0.05));
    // The member walks: at once, also when /mapfilter draws its mark.
    for (const bool filtered : {false, true}) {
        CAPTURE(filtered);
        r.filters.set_enabled(mq::MapFilter::Pc, filtered);
        r.filters.set_enabled(mq::MapFilter::Group, filtered);
        r.filters.set_color(mq::MapFilter::Group, 0x4a91d2); // kGroupRgb
        for (const auto& draw : kMapDraws) {
            CAPTURE(draw);
            r.put(12, {0.0f, -20.0f, 0.0f});
            const ImVec2 before = r.at(draw, kGroupRgb);
            r.put(12, {0.0f, -220.0f, 0.0f});
            CHECK(apart(r.at(draw, kGroupRgb), before) > 5.0f);
        }
    }

    // The target line runs from the player as they are now to the target's kept mark.
    r.state.target_id = 10;
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_enabled(mq::MapFilter::TargetLine, true);
    constexpr ImU32 kLine = IM_COL32(0x80, 0, 0, 0);
    const std::string zone_map = kMapDraws[1];
    const ImVec2 line = r.at(zone_map, kLine);
    r.put(10, {0.0f, 400.0f, 0.0f});
    CHECK(apart(r.at(zone_map, kLine), line) < 0.01f);
    r.state.spawns.at(1).position = game::server_to_world({100.0f, 0.0f, 0.0f});
    CHECK(apart(r.at(zone_map, kLine), line) > 5.0f);
}

TEST_CASE("Map pace: a new target, filter, colour, zone and vanilla mode show at once") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        PacedRig r;
        constexpr ImU32 kTarget = IM_COL32(0xc0, 0, 0, 0), kNew = IM_COL32(0x65, 0x43, 0x21, 0);
        r.filters.set_enabled(mq::MapFilter::Target, true);
        REQUIRE(r.count(draw) > 0);
        CHECK(r.count(draw, kTarget) == 0);
        r.state.target_id = 10;
        CHECK(r.count(draw, kTarget) > 0);
        CHECK(r.count(draw) == 0);
        r.state.target_id = 0;
        CHECK(r.count(draw) > 0);
        r.filters.set_color(mq::MapFilter::Npc, 0x654321);
        CHECK(r.count(draw) == 0);
        CHECK(r.count(draw, kNew) > 0);
        r.filters.set_enabled(mq::MapFilter::Npc, false);
        CHECK(r.count(draw, kNew) == 0);
        r.filters.set_enabled(mq::MapFilter::Npc, true);
        CHECK(r.count(draw, kNew) > 0);
        r.filters.set_held(mq::MapFilter::Npc, true); // the server's [qol]
        CHECK(r.count(draw, kNew) == 0);
        r.filters.set_held(mq::MapFilter::Npc, false);
        r.filters.set_vanilla_locked(true);
        CHECK(r.count(draw, kNew) == 0);
        r.filters.set_vanilla_locked(false);
        CHECK(r.count(draw, kNew) > 0);
        // Another zone entry: no mark of the last one, even by the same id.
        ++r.state.spawns.at(1).incarnation;
        r.put(10, {5000.0f, 5000.0f, 0.0f});
        r.state.spawns.at(10).is_npc = false;
        CHECK(r.count(draw, kNew) == 0);
    }
}

TEST_CASE("Map pace: another layer, another map and the labels show at once") {
    PacedRig r;
    const std::string zone_map = kMapDraws[1], unlabelled = "hs.UI.map.DrawZone(0, 0, 600, 500, 1, 0, 0, false)";
    const int with_label = r.count(zone_map);
    CHECK(r.count(unlabelled) < with_label);
    CHECK(r.count(zone_map) == with_label);
    // The marks are on the active layer: hidden with it, back with a shown one.
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_Layer1ActiveButton"));
    CHECK(r.count(zone_map) > 0);
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_Layer1Button"));
    CHECK(r.count(zone_map) == 0);
    REQUIRE(r.api->click_child("MapViewWnd", "MVW_Layer0ActiveButton"));
    CHECK(r.count(zone_map) > 0);
    REQUIRE(luaL_dostring(r.L, "hs.ShowZoneMap('qeynos')") == LUA_OK);
    for (const auto& draw : kMapDraws) CHECK(r.count(draw) == 0);
}

TEST_CASE("Map pace: what the server hides goes at once") {
    for (const auto& draw : kMapDraws) {
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        PacedRig r(filter);
        auto restore = [&] { // what it shows again may wait for the next look
            r.pass(250);
            REQUIRE(r.count(draw) > 0);
        };
        restore();
        for (const std::uint32_t flags : {std::uint32_t{game::MapPolicyHideStockNpcs},
                                          std::uint32_t{game::MapPolicyDisableNpcFind},
                                          std::uint32_t{game::MapPolicyCustomSpawns},
                                          std::uint32_t{game::MapPolicyServerNpcFindOnly}}) {
            CAPTURE(flags);
            filter->flags = flags;
            CHECK(r.count(draw) == 0);
            filter->flags = 0;
            restore();
        }
        // The hooks' answers change without a word from the policy.
        filter->deny_npcs = true;
        CHECK(r.count(draw) == 0);
        filter->deny_npcs = false;
        restore();
        filter->deny_find = true;
        CHECK(r.count(draw) == 0);
        filter->deny_find = false;
        restore();
        // The group's marks are asked about at every draw too.
        CHECK(r.count(draw, kGroupRgb) > 0);
        filter->deny_group = true;
        CHECK(r.count(draw, kGroupRgb) == 0);
        filter->deny_group = false;

        // A plugin's own mark, withdrawn or denied.
        r.filters.set_enabled(mq::MapFilter::Npc, false);
        filter->marks = true;
        restore();
        filter->marks = false;
        CHECK(r.count(draw) == 0);
        filter->marks = true;
        restore();
        filter->deny_npcs = true;
        CHECK(r.count(draw) == 0);
        filter->deny_npcs = false;
        restore();
        filter->on_visible = [](const auto&) { throw std::runtime_error("filter failed"); };
        CHECK(r.count(draw) == 0);
    }
}

TEST_CASE("Map pace: an NPC the server takes off its Find list goes at once, hooks or not") {
    for (const bool hooks : {false, true}) for (const auto& draw : kMapDraws) {
        CAPTURE(hooks);
        CAPTURE(draw);
        auto filter = std::make_shared<MarkerFilter>();
        filter->no_hooks = !hooks;
        filter->flags = game::MapPolicyServerNpcFindOnly;
        PacedRig r(filter);
        net::FindableNpc listed;
        listed.spawn_id = 10;
        r.world.conn->receive_zone_packet_for_test(net::encode_findable_npc(listed));
        REQUIRE(r.count(draw) > 0);
        listed.remove = true;
        r.world.conn->receive_zone_packet_for_test(net::encode_findable_npc(listed));
        CHECK(r.count(draw) == 0);
    }
}

TEST_CASE("Map pace: between two looks only the marked spawns are asked about") {
    auto filter = std::make_shared<MarkerFilter>();
    filter->marks = true;
    PacedRig r(filter);
    r.filters.set_enabled(mq::MapFilter::Npc, false);
    const std::string zone_map = kMapDraws[1];
    filter->mark_queries = 0;
    REQUIRE(r.count(zone_map) > 0);
    CHECK(filter->mark_queries == 4); // every spawn but the player
    filter->mark_queries = 0;
    CHECK(r.count(zone_map) > 0);
    CHECK(filter->mark_queries == 2); // the rat and the group member
}

TEST_CASE("Map pace: the minimap's marks come and go at its ring while the player walks") {
    for (const bool plugin : {false, true}) {
        CAPTURE(plugin);
        auto filter = std::make_shared<MarkerFilter>();
        filter->marks = plugin;
        PacedRig r(filter);
        if (plugin) r.filters.set_enabled(mq::MapFilter::Npc, false);
        else r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Square, 40); // its near side reaches in
        const std::string minimap = "hs.DrawMinimap(300, 250, 100, 100)"; // a pixel a map unit
        const glm::vec3 feet = game::server_to_world({0.0f, 0.0f, 0.0f});
        auto walk = [&](float x) {
            const glm::vec3 to = feet + game::server_to_world({0.0f, x, 0.0f});
            r.host.feet[0] = to.x; r.host.feet[1] = to.y; r.host.feet[2] = to.z;
        };
        r.put(10, {0.0f, 110.0f, 0.0f});
        CHECK(r.count(minimap) == 0); // 10 units past the ring: known, not shown
        walk(15.0f);
        CHECK(r.count(minimap) > 0); // no look was due
        walk(5.0f);
        CHECK(r.count(minimap) == 0);
        // Farther than the margin in one go (a teleport), or a wider range: a look at once.
        r.put(10, {0.0f, 400.0f, 0.0f});
        walk(350.0f);
        CHECK(r.count(minimap) > 0);
        walk(0.0f);
        CHECK(r.count(minimap) == 0);
        CHECK(r.count("hs.DrawMinimap(300, 250, 100, 500)") > 0);
    }
}

TEST_CASE("Map pace: the target's marker still reaches into the minimap from just outside its ring") {
    PacedRig r;
    constexpr ImU32 kTarget = IM_COL32(0xc0, 0, 0, 0);
    r.filters.set_enabled(mq::MapFilter::Target, true);
    r.filters.set_marker(mq::MapFilter::Npc, mq::MapMarker::Square, 40);
    r.put(10, {0.0f, 110.0f, 0.0f});
    const std::string minimap = "hs.DrawMinimap(300, 250, 100, 100)";
    CHECK(r.count(minimap) == 0); // another mob's marker goes with its mark
    r.state.target_id = 10;
    CHECK(r.count(minimap, kTarget) > 0);
}

TEST_CASE("Map pace: each map keeps its own marks, and one opened again shows the present") {
    PacedRig r;
    const std::string minimap = kMapDraws[2], zone_map = kMapDraws[1];
    const ImVec2 mini = r.at(minimap);
    r.pass(100);
    const ImVec2 zone = r.at(zone_map);
    r.put(10, {0.0f, 200.0f, 0.0f});
    r.pass(150);
    CHECK(apart(r.at(minimap), mini) > 5.0f);
    CHECK(apart(r.at(zone_map), zone) < 0.01f);
    r.pass(100);
    CHECK(apart(r.at(zone_map), zone) > 5.0f);
    r.state.spawns.erase(10); // while the zone map is closed
    r.pass(5000);
    CHECK(r.count(zone_map) == 0);
}

TEST_CASE("Map pace: a mob that is gone cannot be clicked at its kept mark") {
    PacedRig r;
    r.put(10, {0.0f, 0.0f, 0.0f}); // the minimap's centre
    const std::string pick = kMapDraws[2] + "; npc = hs.MapNpcAt(300, 250, true)";
    map_frame(r.L, pick);
    CHECK(global_number(r.L, "npc") == 10);
    r.state.spawns.erase(10);
    map_frame(r.L, pick);
    CHECK(global_number(r.L, "npc") == -1);
}

TEST_CASE("Map pace: a draw with kept places asks a cached HUD for the look that is due") {
    using Clock = std::chrono::steady_clock;
    PacedRig r;
    auto redraw_at = [&] {
        ui::lua::paint::Recording recording;
        r.count(kMapDraws[2]);
        return recording.redraw_at();
    };
    CHECK(redraw_at() == Clock::time_point::max()); // a look: what it shows is the present
    r.pass(100);
    const auto before = Clock::now();
    const auto at = redraw_at();
    CHECK(at >= before + std::chrono::milliseconds(150));
    CHECK(at <= Clock::now() + std::chrono::milliseconds(150));
}
