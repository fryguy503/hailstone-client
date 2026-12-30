#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/nameplate_manager_observation.h"
#include "app/nameplate_manager_personal.h"
#include "core/ui_revision.h"
#include "game/server_ext.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "plugin/policy.h"
#include "plugin/ui_bridge.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"
#include "ui/settings_revision.h"

using namespace hailstone;

TEST_CASE("Nameplate Manager: Modern previews and profile changes use the native settings and keep stable frames") {
    struct Provider final : game::ServerExtension {
        std::uint32_t supported = 0;
        mutable int queries = 0;
        std::uint32_t nameplate_status(const net::GameConnection&, std::uint32_t id,
                                       std::uint64_t incarnation) const override {
            CHECK(id == 0);
            CHECK(incarnation == 0);
            ++queries;
            return supported;
        }
    };
    auto provider = std::make_shared<Provider>();
    auto options = test::quick_options();
    options.plugins = provider;
    test::Rig rig(test::MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    test::ScratchDir scratch("nameplate_manager_ui");
    const auto scripts = std::filesystem::path(__FILE__).parent_path().parent_path() / "ui" / "modern";
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.DisplaySize = {1440, 900};
    io.DeltaTime = 1.0f / 60.0f;
    plugin::UiBridge bridge;
    std::map<std::string_view, int> settings{
        {"show_invis_undead", 0}, {"plate_font_face", 0}, {"plate_font_size", 15}, {"plate_font_bold", 0},
        {"plate_edge", 0}, {"plate_far_scale", 100}, {"plate_tag_scale", 100}, {"plate_full_names", 0},
        {"pet_owner_names", 0}, {"pc_names", 1}, {"own_name", 0}, {"npc_names", 1}, {"con_name_colour", 1},
        {"target_plate_highlight", 1}, {"target_plate_through_walls", 0}, {"plate_overlap_fade", 1},
    };
    std::vector<std::pair<std::string, std::string>> actions;
    app::UiHost host;
    host.find_option = [&](std::string_view name) -> std::optional<int> {
        if (auto it = settings.find(name); it != settings.end()) return it->second;
        return std::nullopt;
    };
    host.set_option = [&](std::string_view name, int value) { settings.at(name) = value; };
    host.option_choices = [](std::string_view name) {
        if (name == "plate_font_face") return std::vector<std::string>{"Same as UI", "Fixture Sans"};
        return std::vector<std::string>{};
    };
    host.plugin_ui = &bridge;
    host.plugin_caps = [](std::string_view owner) {
        return owner == "plugin:captions" ? plugin::kCapUi | plugin::kCapExtend : 0u;
    };
    host.submit_chat = [&](const std::string& line) { actions.emplace_back(plugin::caller_name(), line); };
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
    CHECK(provider->queries == 0);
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

    const auto run = [&](const char* code) {
        auto* L = lua.state();
        const int status = luaL_dostring(L, code);
        REQUIRE_MESSAGE(status == LUA_OK, (status == LUA_OK ? "" : lua_tostring(L, -1)));
    };

    // Follow the real widgets. Standard visibility and text controls save immediately.
    run(R"lua(
        widgets, ranges = {}, {}
        local button, checkbox, combo, selectable, slider, sliderFloat, wrapped =
            ui.Button, ui.Checkbox, ui.BeginCombo, ui.Selectable, ui.SliderInt, ui.SliderFloat, ui.TextWrapped
        local function record(name)
            local x0, y0, x1, y1 = ui.GetItemRect()
            widgets[name] = {(x0 + x1) / 2, (y0 + y1) / 2}
        end
        ui.Button = function(label, ...)
            local clicked = button(label, ...)
            if label == "Standard Names" or label == "Open caption settings" or label == "Design"
                or label == "Visibility" or label == "Indicators" or label == "Apply draft" then record(label) end
            return clicked
        end
        ui.Checkbox = function(label, ...)
            local value, changed = checkbox(label, ...)
            local key = label:match("##(.*)$")
            if key then record(key) end
            return value, changed
        end
        ui.BeginCombo = function(label, ...)
            local opened = combo(label, ...)
            if label == "##plate_font_face" or label == "##plate_edge" or label == "##np-fade-mode" then record(label) end
            if label == "##np-fade-mode" then fadeMode = ... end
            return opened
        end
        ui.Selectable = function(label, ...)
            local clicked = selectable(label, ...)
            if label:match("^Fixture Sans") then record("Fixture Sans") end
            if label == "Custom" or label == "Off" or label == "Use global" then record(label) end
            return clicked
        end
        ui.SliderInt = function(label, value, minimum, maximum, ...)
            local next, changed = slider(label, value, minimum, maximum, ...)
            if label == "##plate_font_size" or label == "##plate_far_scale" or label == "##plate_tag_scale" then
                ranges[label] = {minimum, maximum}
            end
            return next, changed
        end
        ui.SliderFloat = function(label, value, minimum, maximum, ...)
            local next, changed = sliderFloat(label, value, minimum, maximum, ...)
            if label == "##np-badge_scale" then
                ranges[label] = {minimum, maximum, value}
                record(label)
            end
            return next, changed
        end
        ui.TextWrapped = function(label, ...)
            wrapped(label, ...)
            if label == "captions: Caption controls are available." then record("section notice") end
        end
        function restoreWidgets()
            ui.Button, ui.Checkbox, ui.BeginCombo, ui.Selectable, ui.SliderInt, ui.SliderFloat, ui.TextWrapped =
                button, checkbox, combo, selectable, slider, sliderFloat, wrapped
        end
    )lua");
    const auto point = [&](const char* name) {
        auto* L = lua.state();
        lua_getglobal(L, "widgets");
        lua_getfield(L, -1, name);
        REQUIRE_MESSAGE(lua_istable(L, -1), name);
        lua_rawgeti(L, -1, 1);
        const auto x = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 2);
        const auto y = static_cast<float>(lua_tonumber(L, -1));
        lua_pop(L, 3);
        return ImVec2(x, y);
    };
    const auto click = [&](const char* name) {
        const auto at = point(name);
        io.AddMousePosEvent(at.x, at.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        for (int i = 0; i < 3; ++i) frame();
    };
    frame();
    const auto draft_revision = host.nameplate_settings.revision();
    click("plate_full_names");
    CHECK(settings.at("plate_full_names") == 1);
    click("Standard Names");
    run(R"lua(
        assert(widgets.show_invis_undead and widgets.plate_font_bold)
        for _, key in ipairs({"pet_owner_names", "pc_names", "own_name", "npc_names", "con_name_colour",
                              "target_plate_highlight", "target_plate_through_walls", "plate_overlap_fade"}) do
            assert(widgets[key], key)
        end
        assert(widgets["##plate_font_face"] and widgets["##plate_edge"])
        assert(ranges["##plate_font_size"][1] == 8 and ranges["##plate_font_size"][2] == 48)
        assert(ranges["##plate_far_scale"][1] == 25 and ranges["##plate_far_scale"][2] == 100)
        assert(ranges["##plate_tag_scale"][1] == 50 and ranges["##plate_tag_scale"][2] == 100)
    )lua");
    click("plate_full_names");
    CHECK(settings.at("plate_full_names") == 0);
    click("show_invis_undead");
    CHECK(settings.at("show_invis_undead") == 1);
    click("plate_font_bold");
    CHECK(settings.at("plate_font_bold") == 1);
    click("##plate_font_face");
    click("Fixture Sans");
    CHECK(settings.at("plate_font_face") == 1);

    REQUIRE(bridge.set_contribution({"captions", "status", "OptionsWindow", "section:nameplates",
                                     "Caption controls are available.", {}, {}}));
    REQUIRE(bridge.set_contribution({"captions", "brackets", "OptionsWindow", "setting:show_invis_undead",
                                     "Captions own the brackets.", "Open caption settings", "/captions", true}));
    // A registry change invalidates the Standard Names page during ordinary HUD replay.
    frame(true);
    CHECK(point("section notice").y < point("show_invis_undead").y);
    click("show_invis_undead");
    CHECK(settings.at("show_invis_undead") == 1);
    click("Open caption settings");
    CHECK(actions == std::vector<std::pair<std::string, std::string>>{{"plugin:captions", "/captions"}});
    REQUIRE(bridge.remove_contribution("captions", "brackets"));
    REQUIRE(bridge.remove_contribution("captions", "status"));
    frame(true);
    click("show_invis_undead");
    CHECK(settings.at("show_invis_undead") == 0);
    CHECK(host.nameplate_settings.revision() == draft_revision);
    CHECK_FALSE(host.nameplate_settings.settings().boolean("enabled"));

    // Standard Names shares the fade draft with Design while the custom renderer is off.
    run("assert(fadeMode == 'Use global' and not widgets['np-fade_hover'])");
    click("##np-fade-mode");
    click("Custom");
    click("np-fade_hover");
    CHECK(host.nameplate_settings.revision() == draft_revision);
    click("Apply draft");
    CHECK_FALSE(host.nameplate_settings.settings().boolean("enabled"));
    CHECK(host.nameplate_settings.settings().text("plate_layout") == "classic");
    CHECK(host.nameplate_settings.settings().boolean("idle_fade"));
    CHECK(app::nameplates::observe_fade(host, rig.conn).settings == &host.nameplate_settings.settings());
    CHECK_FALSE(host.nameplate_settings.settings().boolean("fade_hover"));
    click("##np-fade-mode");
    click("Off");
    click("Apply draft");
    CHECK(host.nameplate_settings.settings().boolean("fade_off"));
    CHECK_FALSE(host.nameplate_settings.settings().boolean("idle_fade"));
    CHECK_FALSE(host.nameplate_settings.settings().boolean("enabled"));

    api.show("NameplateManagerWindow", false);
    frame();
    api.show("NameplateManagerWindow", true);
    frame();
    click("Design");
    run("widgets = {}; fadeMode = nil");
    frame();
    click("Visibility");
    CHECK(point("##np-fade-mode").y < point("np-clickable").y);
    run("assert(fadeMode == 'Off' and not widgets['np-fade_hover'])");
    click("##np-fade-mode");
    click("Custom");
    run("assert(widgets['np-fade_hover'] and widgets['np-fade_combat'])");
    click("Apply draft");
    CHECK(host.nameplate_settings.settings().boolean("idle_fade"));
    CHECK_FALSE(host.nameplate_settings.settings().boolean("fade_hover"));
    click("##np-fade-mode");
    click("Off");
    click("Apply draft");
    CHECK(host.nameplate_settings.settings().boolean("fade_off"));
    click("##np-fade-mode");
    click("Use global");
    click("Apply draft");
    CHECK_FALSE(host.nameplate_settings.settings().boolean("idle_fade"));
    CHECK_FALSE(host.nameplate_settings.settings().boolean("fade_off"));

    // Indicator scale needs fractional bounds even when the starting value is a whole number.
    click("Indicators");
    for (const auto& error : lua.load_status().errors) { MESSAGE(error); }
    REQUIRE(lua.load_status().errors.empty());
    run(R"lua(
        local scale = assert(ranges["##np-badge_scale"])
        assert(scale[1] == 0.5 and scale[2] == 2.5 and scale[3] == 1)
        assert(widgets["np-stock_marks"])
        assert(not widgets["np-server_indicators_awareness"] and not widgets["np-server_indicators_status"])
    )lua");
    click("##np-badge_scale");
    CHECK(host.nameplate_settings.settings().number("badge_scale") == 1);
    click("Apply draft");
    CHECK(host.nameplate_settings.settings().number("badge_scale") == doctest::Approx(1.5).epsilon(0.01));

    // Support can change independently of settings and packets, even while the HUD replays this window.
    io.AddMousePosEvent(0, 0);
    for (int i = 0; i < 3; ++i) frame();
    frame(true);
    CHECK(lua.paint_stats().kept == 1);
    provider->supported = game::kNameplateMezzed;
    frame(true);
    run(R"lua(
        local detects, pacified, mezzed = hs.UI.nameplates.ServerIndicators()
        assert(not detects and not pacified and mezzed)
        assert(not widgets["np-server_indicators_awareness"] and widgets["np-server_indicators_status"])
    )lua");
    provider->supported |= game::kNameplateDetectsInvis | game::kNameplatePacified;
    frame(true);
    run(R"lua(
        local detects, pacified, mezzed = hs.UI.nameplates.ServerIndicators()
        assert(detects and pacified and mezzed)
        assert(widgets["np-server_indicators_awareness"] and widgets["np-server_indicators_status"])
    )lua");
    click("np-server_indicators_awareness");
    CHECK(host.nameplate_settings.settings().boolean("server_indicators_awareness"));
    click("Apply draft");
    CHECK_FALSE(host.nameplate_settings.settings().boolean("server_indicators_awareness"));
    CHECK(host.nameplate_settings.settings().boolean("server_indicators_status"));
    click("np-server_indicators_status");
    click("Apply draft");
    CHECK_FALSE(host.nameplate_settings.settings().boolean("server_indicators_status"));
    run("widgets = {}");
    provider->supported = 0;
    frame(true);
    run(R"lua(
        assert(widgets["np-stock_marks"])
        assert(not widgets["np-server_indicators_awareness"] and not widgets["np-server_indicators_status"])
    )lua");
    CHECK_FALSE(host.nameplate_settings.settings().boolean("server_indicators_awareness"));
    CHECK_FALSE(host.nameplate_settings.settings().boolean("server_indicators_status"));

    run("restoreWidgets()");
    io.AddMousePosEvent(0, 0);
    for (int i = 0; i < 3; ++i) frame();
    sample("indicators", 4096);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);

    click("Standard Names");
    io.AddMousePosEvent(0, 0);
    for (int i = 0; i < 3; ++i) frame();
    sample("standard names", 4096);
    frame(true);
    CHECK(lua.volatile_windows().empty());
    CHECK(lua.paint_stats().kept == 1);

    // Selecting the same presets the window uses round-trips every shipped preset through the native parser.
    run(R"lua(
        local c = dofile('lib/nameplate_manager_config.lua')
        local plates = hs.UI.nameplates
        local initial = assert(c.import(plates.Read()))
        assert(not initial.enabled and initial.plate_layout == 'classic' and initial.pet_custom_color == -1)
        assert(c.DEFAULT_PRESET == 'Classic' and c.presets[1] == c.DEFAULT_PRESET)
        local classic = c.preset(c.DEFAULT_PRESET)
        assert(classic.enabled and classic.plate_layout == 'classic' and classic.frame_style == 'solid')
        assert(#c.presets == 14 and #c.new_presets == 13)
        assert(c.new_presets[1] == 'Classic + Health')
        assert(c.preview_scenario['Classic + Health'] == 'standard')
        local classicHealth = c.preset('Classic + Health')
        assert(classicHealth.enabled and classicHealth.plate_layout == 'classic_health' and classicHealth.show_health)
        assert(not classicHealth.short_names and classicHealth.stock_marks and classicHealth.health_text == 'none')
        assert(classicHealth.resource == 'off' and not classicHealth.show_cast)
        classicHealth.npc_override, classicHealth.npc_plate_layout = true, classicHealth.plate_layout
        assert(plates.SaveProfile('Classic Health NPC', c.export(classicHealth)))
        local healthProfile = assert(c.import(plates.Profiles()['Classic Health NPC']))
        assert(healthProfile.npc_override and healthProfile.npc_plate_layout == 'classic_health')
        assert(plates.DeleteProfile('Classic Health NPC'))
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
    lua.set_setting("test.nameplateManager.preset", "Classic + Health");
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

    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=true\npersonal_bar=true\nidle_fade=true\n"
                                          "fade_duration=50\nfade_delay=100\nfade_opacity=0\nfade_combat=true"));
    app::PersonalFade personal;
    using namespace std::chrono_literals;
    test::ManualClock clock;
    clock.hold();
    const auto now = clock.source();
    core::ui_revision::refresh_done(now() + 1h);
    const auto draw_personal = [&](std::chrono::milliseconds elapsed) {
        // A cached frame between every pair of paints must not reset the reveal.
        app::draw_nameplate_personal(host, personal, false, true, now());
        clock.advance(elapsed);
        core::ui_revision::refresh_done(now());
        ImGui::NewFrame();
        app::draw_nameplate_personal(host, personal, true, true, now());
        ImGui::Render();
    };
    io.AddMousePosEvent(1, 1);
    draw_personal(0ms);
    CHECK_FALSE(core::ui_revision::refresh_due(now() + 99ms));
    CHECK(core::ui_revision::refresh_due(now() + 100ms));
    draw_personal(101ms);
    CHECK(core::ui_revision::refresh_due(now()));
    draw_personal(51ms);
    CHECK(personal.fade.to == 0);
    CHECK_FALSE(core::ui_revision::refresh_due(now() + 1h));
    const auto* resources = ImGui::FindWindowByName("Personal Resources");
    REQUIRE(resources);
    io.AddMousePosEvent(resources->Pos.x + 10, resources->Pos.y + 10);
    draw_personal(16ms);
    CHECK(core::ui_revision::refresh_due(now())); // Hover is consumed by the next paint.
    draw_personal(16ms);
    CHECK(personal.fade.to == 1);
    io.AddMousePosEvent(1, 1);
    draw_personal(60ms);
    draw_personal(16ms);
    draw_personal(101ms);
    draw_personal(51ms);
    CHECK(personal.fade.to == 0);

    REQUIRE_FALSE(rig.conn.in_combat());
    rig.conn.set_auto_attack(true);
    draw_personal(16ms);
    CHECK(personal.fade.held);
    CHECK(personal.fade.to == 1);
    rig.conn.set_auto_attack(false);
    draw_personal(16ms);
    draw_personal(200ms);
    draw_personal(51ms);
    CHECK(personal.fade.to == 0);
    rig.conn.set_auto_fire(true);
    REQUIRE_FALSE(rig.conn.auto_attack());
    REQUIRE_FALSE(rig.conn.in_combat());
    draw_personal(16ms);
    draw_personal(200ms);
    CHECK(personal.fade.held);
    CHECK(personal.fade.to == 1);
    rig.conn.set_auto_fire(false);
    draw_personal(16ms);
    CHECK_FALSE(personal.fade.held);
    draw_personal(101ms);
    CHECK(personal.fade.to == 0);
    app::draw_nameplate_personal(host, personal, false, false, now());
    CHECK_FALSE(personal.fade.started);

    // A pre-existing local fade wins over global defaults. Off suppresses them.
    host.layout_setting = [](std::string_view key) -> std::string {
        if (key == "hud.idleFade.fade") return "1";
        if (key == "hud.idleFade.fadeOpacity") return "40";
        if (key == "hud.idleFade.fadeDuration" || key == "hud.idleFade.fadeDelay") return "0";
        return {};
    };
    ui::bump_settings_revision();
    draw_personal(16ms);
    draw_personal(151ms);
    CHECK(personal.fade.to == 0);
    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=true\npersonal_bar=true\nfade_off=true"));
    draw_personal(16ms);
    CHECK_FALSE(personal.fade.started);
    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=true\npersonal_bar=true"));
    draw_personal(16ms);
    draw_personal(16ms);
    CHECK(personal.fade.to == doctest::Approx(0.4));
    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=false"));
    CHECK(app::nameplates::observe_fade(host, rig.conn).settings == &host.global_idle_fade());
    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=false\nfade_off=true"));
    CHECK_FALSE(app::nameplates::observe_fade(host, rig.conn).settings);
    REQUIRE(host.nameplate_settings.apply("NAMEPLATES1\nenabled=true\npersonal_bar=true"));
    host.layout_setting = {};
    ui::bump_settings_revision();
    draw_personal(16ms);
    CHECK_FALSE(personal.fade.started);
}
