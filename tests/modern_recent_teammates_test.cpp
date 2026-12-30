#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/window_commands.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "mock_server/harness.h"
#include "net/group_packets.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"

using namespace hailstone;

TEST_CASE("Modern recent teammates: switch views, edit a private note and invite selected players") {
    test::ScratchDir scratch("modern_recent");
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& history = rig.conn.recent_teammates();
    const auto file = scratch.path() / "recent.ini";
    IniFile saved;
    saved.set("Group0", "When", "1000");
    saved.set("Group0", "Zone", "North Tower");
    saved.set("Group0", "Name0", "Aster");
    saved.set("Group0", "Guild0", "Silver Dawn");
    saved.set("Group0", "Level0", "60");
    saved.set("Group0", "Class0", "2");
    saved.set("Group0", "Race0", "5");
    saved.set("Group0", "Gender0", "1");
    saved.set("Group0", "Name1", "Brenna");
    saved.set("Group1", "When", "900");
    saved.set("Group1", "Zone", "West Gate");
    saved.set("Group1", "Name0", "Aster");
    REQUIRE(saved.save(file));
    history.load(file);

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = ImVec2(1600, 900);
    io.DeltaTime = 1.0f / 60.0f;
    ui::ChatView chat;
    app::UiHost host;
    host.game = &rig.game;
    host.conn = &rig.conn;
    host.chat = &chat;
    host.in_game = host.ui_ready = true;
    host.unix_time = [] { return std::int64_t{1010}; };
    app::UiApi api(host);
    const auto scripts = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
    lua.set_entry_scripts({"friends.lua"});
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});
    const auto frame = [&](bool replay = false) {
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame();
        ImGui::Render();
        lua.after_render();
    };
    const auto run = [&](const char* code) {
        auto* L = lua.state();
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    const auto sample = [&] {
        for (int i = 0; i < 5; ++i) frame();
        constexpr int n = 32;
        const auto bytes = lua.allocated_bytes();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) frame();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        return std::pair{(lua.allocated_bytes() - bytes) / n,
                         std::chrono::duration<double, std::micro>(elapsed).count() / n};
    };
    const auto closed = sample();
    api.show("FriendsWindow", true);
    const auto friends = sample();
    api.show("FriendsWindow", false);
    frame();
    app::WindowCommandContext ctx{rig.conn, &api, host, nullptr, {}, nullptr};
    rig.conn.set_client_commands([&](std::string_view head, const std::string& args) {
        return app::run_window_command(ctx, head, args);
    });
    rig.conn.send_command("/recent");
    rig.conn.set_client_commands({});
    REQUIRE(api.shown("FriendsWindow"));
    const auto recent = sample();
    MESSAGE("Modern Friends, Lua bytes/draw and microseconds/draw (closed " << closed.first << ", " << closed.second
            << ", friends " << friends.first << ", " << friends.second << ", recent groups " << recent.first << ", "
            << recent.second << ")");
    CHECK(recent.first < 2048);
    frame(true);
    for (const auto& [window, call] : lua.volatile_windows()) {
        MESSAGE(window << " reads " << call);
    }
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);

    // Record the real control rectangles, leaving ImGui to handle every click and the edit field.
    run(R"lua(
        W = hs.UI.windows
        assert(W.TabPage("FriendsWindow", "Subwindows") == 2)
        local function watch(original)
          return function(id, ...)
            local a, b = original(id, ...)
            if id == wanted and not px then
              local x, y, right, bottom = ui.GetItemRect()
              px, py = (x + right) / 2, (y + bottom) / 2
            end
            return a, b
          end
        end
        ui.InvisibleButton = watch(ui.InvisibleButton)
        ui.Checkbox = watch(ui.Checkbox)
        ui.InputTextWithHint = watch(ui.InputTextWithHint)
        local draw = ui.DrawText
        seen = {}
        ui.DrawText = function(x, y, r, g, b, a, label, ...)
          seen[label] = true
          return draw(x, y, r, g, b, a, label, ...)
        end
    )lua");
    const auto click = [&](const char* id) {
        INFO(id);
        auto* L = lua.state();
        lua_pushstring(L, id);
        lua_setglobal(L, "wanted");
        run("px, py = nil, nil");
        frame();
        lua_getglobal(L, "px");
        lua_getglobal(L, "py");
        REQUIRE(lua_isnumber(L, -2));
        REQUIRE(lua_isnumber(L, -1));
        io.AddMousePosEvent(static_cast<float>(lua_tonumber(L, -2)), static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 2);
        frame();
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        run("seen = {}");
        frame();
    };
    frame();
    run("assert(seen['By Group'] and seen['North Tower'] and seen['West Gate'] and seen['<Silver Dawn>'])");
    click("##section");
    run("assert(not seen.Brenna and seen.Aster)");
    click("##section");
    run("assert(seen.Brenna)");
    click("RecentPlayers");
    run("assert(seen.Aster and seen.Brenna and seen['North Tower'] and not seen['West Gate'])");
    click("RecentGuilds");
    run("assert(seen['Silver Dawn'] and seen['Guild unknown'])");
    click("RecentGroups");
    click("##person");
    run("assert(W.Text('FriendsWindow', 'RecentTitle') == 'Aster')");
    click("##note");
    io.AddInputCharactersUTF8("Great healer");
    frame();
    click("##confirm");
    CHECK(history.note("Aster") == "Great healer");
    click("RecentPlayers");
    run("assert(seen['Great healer'])");
    click("##person");
    click("##note");
    io.AddInputCharactersUTF8(std::string(181, 'a').c_str());
    frame();
    click("##confirm");
    run("assert(W.Text('FriendsWindow', 'RecentDialog') == 'note')");
    click("##clear");
    click("##cancel");
    CHECK(history.note("Aster") == "Great healer");
    click("RecentGroups");
    click("##regroup");
    run("assert(W.Text('FriendsWindow', 'RecentDialog') == 'regroup')");
    click("##pick"); // leave only Brenna selected
    click("##confirm");
    const auto sent = [&] {
        const auto& packets = rig.server.zone_log;
        return std::count_if(packets.begin(), packets.end(), [](const auto& p) {
            return p.opcode == net::to_wire(net::Op::GroupInvite);
        });
    };
    REQUIRE(rig.until([&] { return sent() >= 1; }));
    CHECK(sent() == 1);
    click("##invite"); // invite Aster individually
    REQUIRE(rig.until([&] { return sent() >= 2; }));
    int count = 0;
    for (const auto& packet : rig.server.zone_log) {
        if (packet.opcode != net::to_wire(net::Op::GroupInvite)) continue;
        const auto invite = net::decode_group_invite(packet);
        REQUIRE(invite);
        CHECK(invite->invitee == (count == 0 ? "Brenna" : "Aster"));
        ++count;
    }
    CHECK(count == 2);
    REQUIRE(core::file_writer().flush(file));

    // Two rows per person in this view. A page-sized read alone would lose the last 144 rows.
    IniFile large;
    for (int i = 0; i < 200; ++i) {
        const auto group = "Group" + std::to_string(i / 5);
        const auto slot = std::to_string(i % 5);
        const auto name = std::to_string(100 + i);
        large.set_int(group, "When", 1000 - i / 5);
        large.set(group, "Name" + slot, "Member" + name);
        large.set(group, "Guild" + slot, "Guild" + name);
    }
    REQUIRE(large.save(file));
    history.load(file);
    click("RecentGuilds");
    run(R"lua(
        assert(seen.Member100 and not seen.Member299)
        local begin = ui.BeginChild
        ui.BeginChild = function(id, ...)
          local visible = begin(id, ...)
          if id == "RecentGuilds" then ui.SetScrollY(ui.GetScrollMaxY()) end
          return visible
        end
    )lua");
    for (int i = 0; i < 3; ++i) frame();
    run("seen = {}");
    frame();
    run("assert(seen.Member299 and not seen.Member100)");
    for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
    CHECK(lua.load_status().errors.empty());
}
