#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"

using namespace hailstone;

TEST_CASE("Nameplate Manager: Modern previews and profile changes use the native settings and keep stable frames") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    test::ScratchDir scratch("nameplate_manager_ui");
    const auto scripts = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = {1440, 900};
    io.DeltaTime = 1.0f / 60.0f;
    app::UiHost host;
    host.game = &rig.game;
    host.conn = &rig.conn;
    host.in_game = host.ui_ready = true;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scripts, scratch.path() / "ui.txt");
    lua.set_entry_scripts({"nameplate_manager.lua"});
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
    constexpr int draws = 32;
    const auto sample = [&](std::string_view label, std::size_t budget) {
        const auto bytes = lua.allocated_bytes();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < draws; ++i) frame();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto allocated = lua.allocated_bytes() - bytes;
        MESSAGE("Nameplate Manager " << label << ": " << allocated / draws << " Lua bytes/draw, "
                << std::chrono::duration<double, std::micro>(elapsed).count() / draws << " us/draw");
        CHECK(allocated < budget * draws);
    };

    for (int i = 0; i < 5; ++i) frame();
    sample("closed", 256);
    REQUIRE(api.replaces("NameplateManagerWindow"));
    REQUIRE_FALSE(host.nameplate_settings.settings().boolean("enabled"));
    api.show("NameplateManagerWindow", true);
    for (int i = 0; i < 5; ++i) frame();
    const auto* manager = ImGui::FindWindowByName("Nameplate Manager");
    REQUIRE(manager);
    REQUIRE(manager->Active);
    for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
    REQUIRE(lua.load_status().errors.empty());
    sample("design", 4096);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);

    // Selecting the same presets the window uses round-trips every shipped preset through the native parser.
    const auto run = [&](const char* code) {
        auto* L = lua.state();
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };
    run(R"lua(
        local c = dofile('lib/nameplate_manager_config.lua')
        local plates = hs.UI.nameplates
        local initial = assert(c.import(plates.Read()))
        assert(not initial.enabled and initial.plate_layout == 'classic' and initial.pet_custom_color == -1)
        assert(c.DEFAULT_PRESET == 'Classic' and c.presets[1] == c.DEFAULT_PRESET)
        local classic = c.preset(c.DEFAULT_PRESET)
        assert(classic.enabled and classic.plate_layout == 'classic' and classic.frame_style == 'solid')
        assert(#c.presets == 14 and #c.new_presets == 12)
        local iron = c.preset('Iron Vanguard')
        assert(iron.npc_override and iron.npc_plate_layout == 'vanguard' and iron.plate_layout == 'classic')
        assert(iron.con_name_color and iron.low_health == 30 and not iron.npc_cast)
        local beacon = c.preset('Beacon')
        assert(beacon.group_override and beacon.group_plate_layout == 'beacon' and not beacon.npc_override)
        assert(beacon.low_health == 40 and beacon.resource == 'mana')
        local glass = c.preset('Blackglass')
        assert(glass.npc_override and glass.npc_plate_layout == 'blackglass' and glass.show_aggro)
        assert(glass.highlight_aggro and glass.aggro_threshold == 85 and glass.npc_cast)
        assert(glass.npc_custom_color == 0xb691ee and glass.border_color == 0x956dc6 and glass.target_color == 0xd3adf5)
        for _, list in ipairs({c.presets, c.new_presets}) do
          for _, name in ipairs(list) do
            local preset = c.preset(name)
            assert(plates.SaveProfile('Round trip', c.export(preset)), name)
            assert(c.export(assert(c.import(plates.Profiles()['Round trip']))) == c.export(preset), name)
          end
        end
        assert(plates.RenameProfile('Round trip', 'Saved example'))
        assert(plates.Profiles()['Round trip'] == nil)
        assert(plates.SaveProfile('Saved example', c.export(c.preset('Crowd Control'))))
        assert(plates.Apply(plates.Profiles()['Saved example']))
        assert(plates.DeleteProfile('Saved example'))
    )lua");
    CHECK(host.nameplate_settings.settings().boolean("enabled"));
    CHECK(host.nameplate_settings.settings().text("plate_layout") == "trails");

    api.show("NameplateManagerWindow", false);
    frame();
    lua.set_setting("test.nameplateManager.view", "presets");
    lua.set_setting("test.nameplateManager.preset", "Spellwatch");
    api.show("NameplateManagerWindow", true);
    for (int i = 0; i < 5; ++i) frame();
    const auto& children = manager->DC.ChildWindows;
    bool gallery_visible = false;
    bool preview_visible = false;
    for (const auto* window : children) {
        const std::string_view name = window->Name;
        gallery_visible |= window->Active && name.find("##np-gallery") != std::string_view::npos;
        preview_visible |= window->Active && name.find("##np-preset-workspace") != std::string_view::npos;
    }
    CHECK(gallery_visible);
    CHECK(preview_visible);
    for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
    REQUIRE(lua.load_status().errors.empty());
    sample("presets", 8192);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);
}
