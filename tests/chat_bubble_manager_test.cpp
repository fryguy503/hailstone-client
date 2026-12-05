#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"
#include "ui/ui_textures.h"

using namespace hailstone;

TEST_CASE("Chat bubbles manager: the Modern preview is interactive while off and keeps its settled draw") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    test::ScratchDir scratch("chat_bubbles_manager");
    const auto scripts = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    constexpr auto scene = "assets/7d7d142a4934744c61a9f57891c19ecd1074b69719a5835517d70135aa906171.png";
    const auto decoded_scene = ui::read_interface_content(scene, scripts / scene);
    REQUIRE(decoded_scene.has_value());
    CHECK(decoded_scene->width == 900);
    CHECK(decoded_scene->height == 492);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGuiIO& io = ImGui::GetIO();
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
    app::UiApi api(host);
    ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
    lua.set_entry_scripts({"chat_window_manager.lua"});
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    lua.set_paint_listener([&](std::string_view window, bool kept) { api.window_painted(window, kept); });
    lua.set_setting("test.page.ChatWindowManagerWindow", "Chat-wide settings");
    api.load_layout(scratch.path() / "defaults.ini", scratch.path() / "UI_Test_Server.ini", {});

    const auto frame = [&](bool replay = false) {
        api.begin_frame();
        ImGui::NewFrame();
        lua.set_paint_cache(true, replay);
        lua.frame();
        ImGui::Render();
        lua.after_render();
    };
    const auto click = [&](float x, float y) {
        io.AddMousePosEvent(x, y);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frame();
        frame();
    };
    const auto read_enabled = [&] {
        auto* L = lua.state();
        const int status = luaL_dostring(L, "local _, settings = hs.UI.chat.BubbleSettings(); return settings.enabled");
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
        const bool enabled = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        return enabled;
    };
    const auto find_child = [](const ImGuiWindow& manager, std::string_view name) {
        const auto& children = manager.DC.ChildWindows;
        const auto it = std::find_if(children.begin(), children.end(), [&](const ImGuiWindow* window) {
            return std::string_view(window->Name).find(name) != std::string_view::npos;
        });
        return it == children.end() ? nullptr : *it;
    };
    constexpr int samples = 32;
    const auto sample = [&] {
        const auto bytes = lua.allocated_bytes();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < samples; ++i) frame();
        const auto draw = std::chrono::steady_clock::now() - start;
        return std::pair{(lua.allocated_bytes() - bytes) / samples,
                        std::chrono::duration<double, std::micro>(draw).count() / samples};
    };

    for (int i = 0; i < 5; ++i) frame();
    const auto closed = sample();
    REQUIRE_FALSE(read_enabled());
    api.show("ChatWindowManagerWindow", true);
    for (int i = 0; i < 5; ++i) frame();
    const auto* manager = ImGui::FindWindowByName("Chat Window Manager###chat-window-manager");
    REQUIRE(manager);
    REQUIRE(manager->Active);
    const auto normal = sample();
    const auto* settings = find_child(*manager, "##chat manager details");
    REQUIRE(settings);
    click(settings->Pos.x + settings->Size.x - 70, settings->Pos.y + 26);
    const auto* bubble_page = find_child(*manager, "##chat bubble settings");
    REQUIRE(bubble_page);
    REQUIRE(bubble_page->Active);
    CHECK(manager->Size.x >= 1000);
    CHECK_FALSE(read_enabled());
    CHECK_FALSE(host.chat_bubble_settings.options().npcs);

    // The default Town conversation includes a compact speech bubble for Brannoc, even while disabled.
    io.AddMousePosEvent(manager->Pos.x + 396, manager->Pos.y + 213);
    frame();
    const int expanded_vertices = bubble_page->DrawList->VtxBuffer.Size;
    io.AddMousePosEvent(0, 0);
    for (int i = 0; i < 5; ++i) frame();
    const int compact_vertices = bubble_page->DrawList->VtxBuffer.Size;
    CHECK(expanded_vertices > compact_vertices);
    const auto open = sample();
    MESSAGE("Chat bubbles editor, Lua bytes/draw and microseconds/draw (manager closed " << closed.first << ", "
            << closed.second << "; chat-wide settings " << normal.first << ", " << normal.second
            << "; bubbles page " << open.first << ", " << open.second << ")");
    CHECK(closed.first < 128);
    CHECK(open.first < 512);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);
    CHECK(manager->SkipRefresh);
    CHECK(bubble_page->SkipRefresh);

    click(manager->Pos.x + 978, manager->Pos.y + 91);
    CHECK(read_enabled());
    click(manager->Pos.x + 978, manager->Pos.y + 91);
    CHECK_FALSE(read_enabled());

    click(manager->Pos.x + 758, manager->Pos.y + 139);
    click(manager->Pos.x + 622, manager->Pos.y + 344);
    CHECK(host.chat_bubble_settings.options().npcs);
    CHECK_FALSE(read_enabled());
    click(manager->Pos.x + 622, manager->Pos.y + 344);
    CHECK_FALSE(host.chat_bubble_settings.options().npcs);
    for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
    CHECK(lua.load_status().errors.empty());
}
