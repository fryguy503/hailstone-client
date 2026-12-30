// The gamepad pack's Options window (ui/gamepad/options.lua) and login screen (login.lua) over Dear ImGui with no
// renderer: the rows Modern's Options has that the pad's pages gained (the General page's switches and its Mail page,
// the frame caps, resolution, field of view, particles, picture, graphics, the target ring's colours, reverb, the asset
// folder, the mouse and the key bindings), and Forget an account on the login screen.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

namespace {

// forcedKey: the W.list row under that ID (its rowKey, or "<list id>:<n>") reports one click; forcedId: the button
// with that ID does. padPress: the pad button that went down this frame (a connected pad in menu mode).
constexpr const char* kHooks = R"lua(
forcedKey, forcedId, idStack, padPress, drawn = nil, nil, {}, nil, {}
local push, pop, button, drawText = ui.PushID, ui.PopID, ui.InvisibleButton, ui.DrawText
ui.PushID = function(id, ...) idStack[#idStack + 1] = id return push(id, ...) end
ui.PopID = function(...) idStack[#idStack] = nil return pop(...) end
ui.InvisibleButton = function(id, ...)
  if id == "##row" and focusKey and idStack[#idStack] == focusKey then
    ui.SetKeyboardFocusHere()
    focusKey = nil
  end
  local hit = button(id, ...)
  if forcedId == id then forcedId = nil return true end
  if id == "##row" and forcedKey ~= nil and idStack[#idStack] == forcedKey then forcedKey = nil return true end
  return hit
end
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  if type(text) == "string" then drawn[text] = ui.GetFrameCount() end
  return drawText(x, y, r, g, b, a, text, ...)
end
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
function drewRecently(text) return drawn[text] ~= nil and ui.GetFrameCount() - drawn[text] <= 2 end
)lua";

struct PackFixture {
    test::ScratchDir scratch{"gamepad_options_test"};
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{nullptr, ImGui::DestroyContext};
    std::unique_ptr<Session> s;
    Config config;
    std::unique_ptr<app::ActionsUi> actions;
    // The client options the rows read and set (hs.Option / hs.SetOption), and the lists some of them choose from.
    std::map<std::string, int, std::less<>> options;
    std::map<std::string, std::vector<std::string>, std::less<>> choices;

    explicit PackFixture(std::initializer_list<std::pair<const char*, const char*>> settings = {}) {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ctx.reset(ImGui::CreateContext());
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        s = std::make_unique<Session>(dir, "gamepad");
        actions = std::make_unique<app::ActionsUi>(config, dir / "hailstone.ini");
        s->host.actions = actions.get();
        s->host.layout_setting = [this](std::string_view key) { return s->lua.setting(key); };
        s->host.set_layout_setting = [this](std::string_view key, std::string_view value) {
            s->lua.set_setting(key, value);
        };
        s->host.find_option = [this](std::string_view name) -> std::optional<int> {
            auto it = options.find(name);
            if (it == options.end()) return std::nullopt;
            return it->second;
        };
        s->host.set_option = [this](std::string_view name, int value) {
            if (auto it = options.find(name); it != options.end()) it->second = value;
        };
        s->host.option_choices = [this](std::string_view name) {
            auto it = choices.find(name);
            return it == choices.end() ? std::vector<std::string>{} : it->second;
        };
        for (const auto& [key, value] : settings) REQUIRE(s->lua.set_setting(key, value));
        s->frames(2); // (the pack's state exists)
        run(kHooks);
    }
    ~PackFixture() {
        s.reset();
        actions.reset();
    }

    std::string run(const std::string& code) {
        lua_State* L = s->lua.state();
        const int rc = luaL_dostring(L, code.c_str());
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_settop(L, 0);
        return result;
    }
    void press(const char* button) {
        run(std::string("padPress = '") + button + "'");
        s->frames(1);
        run("padPress = nil");
        s->frames(2);
    }
    void click_row(const std::string& key) {
        run("forcedKey = '" + key + "'");
        s->frames(2);
    }
    void click(const std::string& id) {
        run("forcedId = '" + id + "'");
        s->frames(2);
    }
    // The mouse wheel over the middle of the screen (the centred window's list): its rows scroll by three a notch.
    void wheel(float notches) {
        ImGui::GetIO().AddMousePosEvent(s->display_size.x / 2, s->display_size.y / 2);
        s->frames(1);
        ImGui::GetIO().AddMouseWheelEvent(0, notches);
        s->frames(2);
    }
    // An Interface section can extend below the visible rows. Only a real row, once visible, takes the press.
    void scroll_click(const std::string& key) {
        INFO(key);
        click_row(key);
        if (run("return forcedKey") == "") return;
        wheel(20);
        for (int i = 0; i < 10 && run("return forcedKey") != ""; ++i) wheel(-1);
        REQUIRE(run("return forcedKey") == "");
    }
    // ImGui's own navigation one row down (the pad's D-pad down, as the backend sends it).
    void nav_down() {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadDpadDown, true);
        s->frames(1);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
        s->frames(1);
    }
    bool drew(const std::string& text) { return run("return tostring(drewRecently('" + text + "'))") == "true"; }
    bool no_errors() const { return ImGui::FindWindowByName("UI errors") == nullptr; }
};

} // namespace

TEST_CASE("UI packs (gamepad): More scrolls to the final plugin entry") {
    plugin::UiBridge bridge;
    PackFixture f;
    auto& s = *f.s;
    s.host.plugin_ui = &bridge;
    std::string sent;
    s.host.submit_chat = [&](const std::string& line) { sent = line; };
    for (int i = 1; i <= 32; ++i)
        REQUIRE(bridge.add_menu({"P", "Extra " + std::to_string(i), "/entry " + std::to_string(i)}));
    auto& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    auto tap = [&](ImGuiKey key) {
        io.AddKeyEvent(key, true);
        s.frames(1);
        io.AddKeyEvent(key, false);
        s.frames(2);
    };
    // Start in the first cell. ImGui must move, scroll the child and activate the last cell itself.
    f.run(R"lua(
        local button = ui.InvisibleButton
        ui.InvisibleButton = function(id, ...)
            if focusMore and id == "##more1" then
                ui.SetKeyboardFocusHere()
                focusMore = false
            end
            return button(id, ...)
        end
    )lua");
    const auto last = "##moreentry" + std::to_string(bridge.menu().back().token);
    for (ImVec2 size : {ImVec2(1600, 900), ImVec2(1024, 720)}) {
        INFO(size.x);
        sent.clear();
        f.run("GPSTATE.moreOpen, focusMore = true, true");
        s.display_size = size;
        s.frames(4);
        REQUIRE(f.no_errors());
        ImGuiWindow* grid = nullptr;
        for (auto* w : GImGui->Windows)
            if (w->Active && std::string_view(w->Name).find("##moregrid") != std::string_view::npos) grid = w;
        REQUIRE(grid);
        REQUIRE(grid->ScrollMax.y > 0);
        REQUIRE(GImGui->NavId == grid->GetID("##more1"));
        const auto final_id = grid->GetID(last.c_str());
        for (int i = 0; i < 24 && GImGui->NavId != final_id; ++i) f.nav_down();
        for (int i = 0; i < 2 && GImGui->NavId != final_id; ++i) tap(ImGuiKey_GamepadDpadRight);
        REQUIRE(GImGui->NavId == final_id);
        CHECK(grid->Scroll.y > 0);
        CHECK(f.drew("Extra 32"));
        tap(ImGuiKey_GamepadFaceDown);
        CHECK(sent == "/entry 32");
        CHECK(f.no_errors());
    }
}

TEST_CASE("UI packs (gamepad): Options > Game has the General page's switches and the Mail page") {
    PackFixture f({{"options.section", "Game"}});
    f.options = {{"trade_with", 2}, {"raid_invite_confirm", 1}, {"auto_consent_group", 0}, {"fast_drop", 0},
                 {"tradeskill_ctrl_click", 1}, {"aa_no_confirm", 0}, {"emu_stacking", 1}, {"click_through", 0},
                 {"mail_forwarding", 0}, {"address_book_confirm_delete", 1}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    CHECK(f.drew("Allow trading with"));
    CHECK(f.drew("Everyone"));
    f.click_row("setting:trade_with"); // A steps to the next: Party members only (1)
    CHECK(f.options["trade_with"] == 1);
    f.click_row("setting:fast_drop");
    CHECK(f.options["fast_drop"] == 1); // Without confirmation
    f.click_row("setting:fast_drop");
    CHECK(f.options["fast_drop"] == -1); // Never
    // Ctrl right click is On while the option is 0 (the original's inverted box)
    f.click_row("setting:tradeskill_ctrl_click");
    CHECK(f.options["tradeskill_ctrl_click"] == 0);
    // each click-through bit on its own row
    f.click_row("setting:click_through:2");
    CHECK(f.options["click_through"] == 2);
    f.click_row("setting:click_through:4");
    CHECK(f.options["click_through"] == 6);
    f.click_row("setting:click_through:2");
    CHECK(f.options["click_through"] == 4);
    f.click_row("setting:raid_invite_confirm");
    CHECK(f.options["raid_invite_confirm"] == 0);
    f.wheel(-20); // (the last rows)
    f.click_row("setting:address_book_confirm_delete");
    CHECK(f.options["address_book_confirm_delete"] == 0);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Camera adjusts, disables and resets the shoulder offset") {
    PackFixture f({{"options.section", "Camera"}});
    f.options = {{"shoulder_offset", 5}, {"iso_camera", 0}};
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
    f.s->api.show("OptionsWindow", true);
    f.s->frames(20); // The pad ignores A for a quarter second after the window gains focus.
    REQUIRE(f.no_errors());
    CHECK(f.drew("Shoulder offset"));
    f.press("left");
    CHECK(f.options["shoulder_offset"] == 0);
    f.press("right");
    CHECK(f.options["shoulder_offset"] == 5);
    f.click_row("setting:shoulder_offset");
    CHECK(f.options["shoulder_offset"] == 25);
    CHECK(f.options["iso_camera"] == 0);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Game switches the temporary item warning off and on") {
    PackFixture f({{"options.section", "Game"}});
    f.options = {{"temporary_item_warning", 1}, {"loot_all_confirm", 1}};
    f.s->api.show("OptionsWindow", true);
    f.s->frames(3);
    REQUIRE(f.drew("Temporary item warning"));
    CHECK(f.drew("Hailstone"));
    f.click_row("setting:temporary_item_warning");
    CHECK(f.options["temporary_item_warning"] == 0);
    f.click_row("setting:temporary_item_warning");
    CHECK(f.options["temporary_item_warning"] == 1);
    CHECK(f.options["loot_all_confirm"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display edits the particle sets, opening on the set in use") {
    PackFixture f({{"options.section", "Display"}});
    // In a raid: the particle rows edit the Raid set; its Other Players' entry is "Same as solo" (0).
    f.options = {{"particle_set", 2}, {"spell_particles_players", 3}, {"group.spell_particles_players", 0},
                 {"raid.spell_particles_players", 0}, {"spell_particles_npcs", 3}, {"raid.spell_particles_npcs", 0}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the last rows)
    CHECK(f.drew("Raid (in use)"));
    CHECK(f.drew("NPC spell particles (Raid)")); // (drew's text cannot hold an apostrophe)
    CHECK(f.drew("Same as solo"));
    f.click_row("setting:raid.spell_particles_players");
    CHECK(f.options["raid.spell_particles_players"] == 1); // Off
    CHECK(f.options["spell_particles_players"] == 3);      // solo's untouched
    // The set row steps on to Solo (past Raid): the rows edit the solo values, the raid set still in use.
    f.click_row("setting:particle_set");
    CHECK(f.options["particle_set"] == 2);
    CHECK(f.drew("Solo"));
    CHECK(f.drew("NPC spell particles"));
    f.click_row("setting:spell_particles_players");
    CHECK(f.options["spell_particles_players"] == 0); // (High wraps to Off)
    CHECK(f.options["raid.spell_particles_players"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display turns crowded spell effects on and off") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"spell_crowd_limit", 1}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the last rows)
    CHECK(f.drew("Thin crowded spell effects"));
    f.click_row("setting:spell_crowd_limit");
    CHECK(f.options["spell_crowd_limit"] == 0);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display has the frame caps, resolution, field of view, picture and graphics") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"window_mode", 0}, {"resolution", 0}, {"renderer", 0}, {"max_fps", 0}, {"background_fps", 0}, {"fov", 63},
                 {"font_face", 0}, {"font_size", 100}, {"spell_particles_self", 3}, {"brightness", 14}, {"contrast", 10}, {"gamma", 8},
                 {"distance_blur", 1}, {"bloom", 10}, {"tonemap", 0}, {"exposure", 10}, {"upscaler", 0},
                 {"texture_studio", 1}};
    f.choices = {{"renderer", {"Vulkan", "OpenGL"}}, {"resolution", {"1280x720", "1920x1080"}}, {"font_face", {"Default", "Sans"}}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    CHECK(f.drew("1280x720"));
    CHECK(f.drew("Vulkan"));
    f.click_row("setting:renderer");
    CHECK(f.options["renderer"] == 1);
    // left / right steps the resolution; A opens Video Modes (system.lua) for the refresh rates too
    f.click_row("setting:resolution");
    CHECK(s.api.shown("VideoModesWindow"));
    CHECK(f.options["resolution"] == 0);
    s.api.show("VideoModesWindow", false);
    s.frames(2);
    f.click_row("setting:max_fps");
    CHECK(f.options["max_fps"] == -1); // Auto
    f.click_row("setting:background_fps");
    CHECK(f.options["background_fps"] == -1); // draw nothing
    f.click_row("setting:fov"); // A puts back the original's
    CHECK(f.options["fov"] == -1);
    f.click_row("setting:font_face");
    CHECK(f.options["font_face"] == 1);
    f.click_row("setting:font_size"); // A steps to the next size
    CHECK(f.options["font_size"] == 110);
    f.wheel(-20); // (the last rows)
    f.click_row("setting:spell_particles_self");
    CHECK(f.options["spell_particles_self"] == 0); // (High wraps to Off)
    f.click_row("setting:bloom");
    CHECK(f.options["bloom"] == 11);
    f.click_row("setting:tonemap");
    CHECK(f.options["tonemap"] == 1);
    // the picture's reset puts the three back to the middle
    f.click_row("picture_reset");
    CHECK(f.options["brightness"] == 10);
    CHECK(f.options["gamma"] == 10);
    // no upscaler: no sharpening row
    CHECK_FALSE(f.drew("Upscale sharpening"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display lists Fast upscale between Off and FSR 1") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"upscaler", 0}, {"fast_upscale", 1}, {"render_scale", 100}, {"sharpness", 10}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    for (int i = 0; i < 12 && !f.drew("Upscaler (next start)"); ++i) f.wheel(-1);
    REQUIRE(f.drew("Upscaler (next start)"));
    CHECK_FALSE(f.drew("Upscale sharpening")); // Off
    f.click_row("setting:upscaler");
    CHECK(f.options["upscaler"] == -1); // Fast, right after Off
    CHECK(f.drew("Fast"));
    // Fast at 100%: no sharpening row; below 100%: one.
    s.frames(1);
    CHECK_FALSE(f.drew("Upscale sharpening"));
    f.options["render_scale"] = 50;
    s.frames(3);
    CHECK(f.drew("Upscale sharpening"));
    f.click_row("setting:upscaler");
    CHECK(f.options["upscaler"] == 1);
    CHECK(f.drew("FSR 1"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display leaves Fast upscale out where it cannot run") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"upscaler", 0}, {"render_scale", 100}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    for (int i = 0; i < 12 && !f.drew("Upscaler (next start)"); ++i) f.wheel(-1);
    REQUIRE(f.drew("Upscaler (next start)"));
    f.click_row("setting:upscaler");
    CHECK(f.options["upscaler"] == 1); // Off goes straight to FSR 1
    CHECK(f.drew("FSR 1"));
    CHECK_FALSE(f.drew("Fast"));
    CHECK(f.no_errors());
}

TEST_CASE("Streamer mode: Gamepad changes the frame limit and resolution and opens the output at login") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"streamer_supported", 1}, {"streamer_mode", 0}, {"streamer_fps", 1},
                 {"streamer_resolution", 0}, {"window_mode", 0}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    f.click_row("setting:streamer_fps");
    CHECK(f.options["streamer_fps"] == 2);
    f.click_row("setting:streamer_fps");
    CHECK(f.options["streamer_fps"] == 0);
    CHECK(f.drew("720p"));
    f.click_row("setting:streamer_resolution");
    CHECK(f.options["streamer_resolution"] == 1);
    CHECK(f.drew("1080p"));
    f.click_row("setting:streamer_resolution");
    CHECK(f.options["streamer_resolution"] == 2);
    CHECK(f.drew("Native"));
    f.click_row("setting:streamer_resolution");
    CHECK(f.options["streamer_resolution"] == 0);
    s.api.show("OptionsWindow", false);
    s.host.in_game = s.host.ui_ready = false;
    f.run("hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame; ui.SetSetting('test.login', 'more')");
    ui::LoginView login;
    login.game_folders = {{"/games/rof2", false, true}};
    s.host.login = &login;
    s.frames(3);
    f.click("##streamer_mode");
    CHECK(f.options["streamer_mode"] == 0); // Show the capture warning before turning it on.
    f.click_row("pick:2");
    CHECK(f.options["streamer_mode"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display says Texture Studio is switched off in Add-ons") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"window_mode", 0}, {"resolution", 0}, {"renderer", 0}, {"max_fps", 0}, {"background_fps", 0}, {"fov", 63},
                 {"font_face", 0}, {"spell_particles_self", 3}, {"brightness", 14}, {"contrast", 10}, {"gamma", 8},
                 {"distance_blur", 1}, {"bloom", 10}, {"tonemap", 0}, {"exposure", 10}, {"upscaler", 0},
                 {"texture_studio", 2}};
    f.choices = {{"renderer", {"Vulkan", "OpenGL"}}, {"resolution", {"1280x720", "1920x1080"}}, {"font_face", {"Default", "Sans"}}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the last rows, the Texture Studio row among them)
    s.frames(2);
    CHECK(f.drew("Switched off in Add-ons: switch it on there"));
    CHECK_FALSE(f.drew("Press A to start it"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display steps the animation pack, from hailstone.ini's own list too") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"animation_pack", -1}};
    f.choices = {{"animation_pack", {"Off", "animation_test", "mine"}}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the last rows)
    CHECK(f.drew("Animation pack"));
    CHECK(f.drew("Set in hailstone.ini")); // several packs, or a path: not one of the list
    f.click_row("setting:animation_pack");
    CHECK(f.options["animation_pack"] == 1); // the list's first pack
    s.frames(2);
    CHECK(f.drew("animation_test"));
    f.click_row("setting:animation_pack");
    CHECK(f.options["animation_pack"] == 2);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Display steps the character select scene") {
    PackFixture f({{"options.section", "Display"}});
    f.options = {{"select_scene", -1}};
    f.choices = {{"select_scene", {"Hailstone", "Original", "harbour"}}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the last rows)
    CHECK(f.drew("Character select scene"));
    CHECK(f.drew("Missing: Hailstone")); // an add-on's, removed since
    f.click_row("setting:select_scene");
    CHECK(f.options["select_scene"] == 1);
    s.frames(2);
    CHECK(f.drew("Original"));
    CHECK(f.no_errors());
}

TEST_CASE("Find my cursor: Gamepad shares the controls between Interface and More options at login") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"find_cursor", 0}, {"cursor_size", 150}, {"cursor_outline", 1}, {"cursor_hotkey_capture", 0}};
    f.choices["cursor_hotkey"] = {"Alt+F7"};
    auto& s = *f.s;
    const auto set = s.host.set_option;
    int renewals = 0;
    s.host.set_option = [&](std::string_view name, int value) {
        if (name == "cursor_hotkey_capture" && value == 2) ++renewals;
        else if (name == "cursor_hotkey" && value == 0) f.choices["cursor_hotkey"] = {"Ctrl+Shift+L"};
        else set(name, value);
    };
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.drew("Find my cursor"));
    CHECK_FALSE(f.drew("Cursor size"));
    f.click_row("setting:find_cursor");
    REQUIRE(f.options["find_cursor"] == 1);
    f.click_row("setting:cursor_size");
    f.click_row("setting:cursor_outline");
    CHECK(f.options["cursor_size"] == 175);
    CHECK(f.options["cursor_outline"] == 0);
    CHECK(f.drew("Alt+F7"));
    f.click_row("setting:cursor_hotkey");
    REQUIRE(f.options["cursor_hotkey_capture"] == 1);
    CHECK(renewals > 0);
    f.options["cursor_hotkey_capture"] = 2;
    s.frames(2);
    CHECK(f.drew("Key unavailable. Try another or press Esc."));
    f.press("b");
    CHECK(f.options["cursor_hotkey_capture"] == 0);
    REQUIRE(s.api.shown("OptionsWindow"));
    f.wheel(-1); // The reset row is just below the hotkey at the bottom of the visible list.
    REQUIRE(f.drew("Reset cursor hotkey"));
    f.click_row("cursor_hotkey_reset");
    CHECK(f.choices.at("cursor_hotkey").front() == "Ctrl+Shift+L");
    CHECK(f.drew("Ctrl+Shift+L"));

    s.api.show("OptionsWindow", false);
    s.host.in_game = s.host.ui_ready = false;
    f.run("hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame; ui.SetSetting('test.login', 'more')");
    ui::LoginView login;
    login.game_folders = {{"/games/rof2", false, true}};
    s.host.login = &login;
    s.frames(3);
    f.click("##cursor");
    REQUIRE(f.drew("175 %"));
    renewals = 0;
    f.click("##cursor_hotkey_capture");
    REQUIRE(f.options["cursor_hotkey_capture"] == 1);
    CHECK(renewals > 0);
    f.press("b");
    CHECK(f.options["cursor_hotkey_capture"] == 0);
    f.choices["cursor_hotkey"] = {"Shift+F8"};
    s.frames(2);
    CHECK(f.drew("Shift+F8"));
    f.click("##cursor_hotkey_reset");
    CHECK(f.drew("Ctrl+Shift+L"));
    f.click("##cursor_size");
    f.click("##cursor_outline");
    f.click("##find_cursor");
    REQUIRE(f.options["find_cursor"] == 0);
    f.click("##cursor_size");
    f.click("##cursor_outline");
    CHECK(f.options["cursor_size"] == 200);
    CHECK(f.options["cursor_outline"] == 1);
    f.press("b");
    CHECK(f.drew("More options"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Interface opens the colour picker on a target ring colour") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"target_ring_color_0", 0x808080}, {"target_ring_color_6", 0xff0000}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.click_row("setting:target_ring_color_6");
    CHECK(s.api.shown("ColorPickerWnd"));
    s.api.show("ColorPickerWnd", false);
    s.frames(2);
    f.click_row("target_ring_color_default"); // every section back to the ini's (-1)
    CHECK(f.options["target_ring_color_0"] == -1);
    CHECK(f.options["target_ring_color_6"] == -1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Interface changes group indicator arrows, members and labels") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"group_indicators", 0}, {"group_indicator_all", 0}, {"group_indicator_placement", 0},
                 {"group_indicator_shape", 0}, {"group_indicator_size", 100}, {"group_indicator_inset", 10},
                 {"group_indicator_background", 1}, {"group_indicator_name", 1}, {"group_indicator_compact", 0},
                 {"group_indicator_rear", 1}, {"group_indicator_distance", 0}, {"group_indicator_health", 0},
                 {"group_indicator_elevation", 1}, {"group_indicator_numbers", 1}, {"group_indicator_height", 4}};
    f.s->api.show("OptionsWindow", true);
    f.s->frames(3);
    REQUIRE(f.no_errors());
    REQUIRE(f.drew("Offscreen group indicators"));
    CHECK_FALSE(f.drew("Customize indicators"));
    CHECK(f.options["group_indicators"] == 0);
    f.scroll_click("setting:group_indicators");
    REQUIRE(f.options["group_indicators"] == 1);
    f.scroll_click("setting:group_indicator_all");
    f.scroll_click("setting:group_indicator_placement");
    f.scroll_click("setting:group_indicator_shape");
    f.scroll_click("setting:group_indicator_size");
    f.scroll_click("setting:group_indicator_inset");
    f.scroll_click("setting:group_indicator_background");
    CHECK(f.options["group_indicator_all"] == 1);
    CHECK(f.options["group_indicator_placement"] == 1);
    CHECK(f.options["group_indicator_shape"] == 1);
    CHECK(f.options["group_indicator_size"] == 105);
    CHECK(f.options["group_indicator_inset"] == 11);
    CHECK(f.options["group_indicator_background"] == 0);

    f.scroll_click("group_indicator_view");
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
    f.run("focusKey = 'group_indicator_view'");
    f.s->frames(3);
    REQUIRE(f.drew("Labels"));
    f.press("left");
    REQUIRE(f.drew("Arrows"));
    f.press("right");
    REQUIRE(f.drew("Labels"));
    f.scroll_click("setting:group_indicator_compact");
    f.scroll_click("setting:group_indicator_name");
    f.scroll_click("setting:group_indicator_rear");
    f.scroll_click("setting:group_indicator_distance");
    f.scroll_click("setting:group_indicator_health");
    f.scroll_click("setting:group_indicator_numbers");
    f.scroll_click("setting:group_indicator_elevation");
    f.scroll_click("setting:group_indicator_height");
    CHECK(f.options["group_indicator_name"] == 0);
    CHECK(f.options["group_indicator_rear"] == 0);
    CHECK(f.options["group_indicator_distance"] == 1);
    CHECK(f.options["group_indicator_health"] == 1);
    CHECK(f.options["group_indicator_elevation"] == 0);
    CHECK(f.options["group_indicator_numbers"] == 0);
    CHECK(f.options["group_indicator_compact"] == 1);
    CHECK(f.options["group_indicator_height"] == 5);
    f.scroll_click("setting:group_indicators");
    CHECK(f.options["group_indicators"] == 0);
    f.s->frames(3);
    CHECK_FALSE(f.drew("Customize indicators"));
    CHECK(f.options["group_indicator_all"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): group indicator scale supports dragging and D-pad steps on one row") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"group_indicators", 1}, {"group_indicator_size", 100}};
    auto& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    f.s->api.show("OptionsWindow", true);
    f.run(R"lua(
        local circle = ui.DrawCircleFilled
        ui.DrawCircleFilled = function(x, y, ...)
            if idStack[#idStack] == "setting:group_indicator_size" then scaleX, scaleY = x, y end
            return circle(x, y, ...)
        end
    )lua");
    f.s->frames(3);
    for (int i = 0; i < 12 && !f.drew("Indicator scale"); ++i) f.wheel(-1);
    f.run("focusKey = 'setting:group_indicator_size'");
    f.s->frames(3);
    REQUIRE(f.drew("Indicator scale"));
    REQUIRE(f.options["group_indicator_size"] == 100);
    f.press("left");
    CHECK(f.options["group_indicator_size"] == 95);
    f.press("right");
    CHECK(f.options["group_indicator_size"] == 100);
    REQUIRE(f.run("return scaleX") != "");
    const float x = std::stof(f.run("return scaleX"));
    const float y = std::stof(f.run("return scaleY"));
    io.AddMousePosEvent(x, y);
    f.s->frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    f.s->frames(2);
    io.AddMousePosEvent(x + 400, y);
    f.s->frames(2);
    CHECK(f.options["group_indicator_size"] == 180);
    io.AddMousePosEvent(x - 400, y);
    f.s->frames(2);
    CHECK(f.options["group_indicator_size"] == 60);
    io.AddMousePosEvent(x, y);
    f.s->frames(2);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    f.s->frames(2);
    CHECK(f.options["group_indicator_size"] == 100);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): group indicator fading and colours use their own controls and reset") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"group_indicators", 1}, {"group_indicator_opacity", 80}, {"group_indicator_fade", 0},
                 {"group_indicator_fade_span", 100}, {"group_indicator_fade_min", 25},
                 {"group_indicator_color_above", 0x445566}, {"group_indicator_color_panel", 0x223344},
                 {"target_ring_color_0", 0x808080}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    f.scroll_click("group_indicator_view");
    f.scroll_click("group_indicator_view");
    f.scroll_click("setting:group_indicator_opacity");
    CHECK_FALSE(f.drew("Fade distance"));
    f.scroll_click("setting:group_indicator_fade");
    f.scroll_click("setting:group_indicator_fade_span");
    f.scroll_click("setting:group_indicator_fade_min");
    CHECK(f.options["group_indicator_opacity"] == 85);
    CHECK(f.options["group_indicator_fade"] == 10);
    CHECK(f.options["group_indicator_fade_span"] == 110);
    CHECK(f.options["group_indicator_fade_min"] == 30);
    f.scroll_click("group_indicator_view");
    f.scroll_click("setting:group_indicator_color_panel");
    REQUIRE(s.api.shown("ColorPickerWnd"));
    REQUIRE(s.host.color_pick);
    CHECK(s.host.color_pick->rgb == 0x223344u);
    REQUIRE(s.api.click_child("ColorPickerWnd", "CPW_TC14Button"));
    REQUIRE(s.api.click_child("ColorPickerWnd", "CPW_Accept_Button"));
    CHECK(f.options["group_indicator_color_panel"] == 0);
    CHECK(f.options["group_indicator_color_above"] == 0x445566);
    s.frames(3);
    f.scroll_click("group_indicator_color_default");
    CHECK(f.options["group_indicator_color_above"] == -1);
    CHECK(f.options["group_indicator_color_panel"] == -1);
    CHECK(f.options["target_ring_color_0"] == 0x808080);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Interface toggles full nameplates") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"plate_full_names", 0}};
    f.s->api.show("OptionsWindow", true);
    f.s->frames(3);
    REQUIRE(f.no_errors());
    CHECK(f.drew("Show full names"));
    f.click_row("setting:plate_full_names");
    CHECK(f.options["plate_full_names"] == 1);
    f.click_row("setting:plate_full_names");
    CHECK(f.options["plate_full_names"] == 0);
}

TEST_CASE("UI packs (gamepad): Interface configures chat speech and uses the pad keyboard for presets") {
    PackFixture f({{"options.section", "Interface"}});
    f.options = {{"speech_enabled", 0}, {"speech_preset", 0}, {"speech_voice", 255}, {"speech_test", 0},
                 {"speech_stop", 0}, {"speech_speed", 100}, {"speech_volume", 75}};
    f.choices["speech_preset"] = {"Tells only", "Raid focus", "Group play", "Social", "Custom"};
    for (int i = 0; i < 256; ++i) f.choices["speech_voice"].push_back("Voice " + std::to_string(i));
    std::string saved;
    f.s->host.set_speech_text = [&](std::string_view key, std::string_view text) {
        if (key != "speech_save") return;
        saved = text;
        f.choices["speech_preset"].push_back(saved);
        f.options["speech_preset"] = 5;
    };
    f.s->api.show("OptionsWindow", true);
    f.s->frames(3);
    REQUIRE(f.no_errors());
    CHECK(f.drew("Chat text-to-speech"));
    CHECK_FALSE(f.drew("Reading preset"));
    f.click_row("speech-settings");
    REQUIRE(f.drew("Reading preset"));
    f.click_row("setting:speech_preset");
    CHECK(f.options["speech_preset"] == 1);
    f.wheel(-1); // W.list draws only the visible rows. Bring the voice and playback controls into view.
    REQUIRE(f.drew("Stop speech"));
    REQUIRE(f.drew("Voice 255"));
    f.click_row("setting:speech_voice");
    CHECK(f.options["speech_voice"] == 0);
    CHECK(f.drew("Voice 0"));
    f.click_row("setting:speech_voice");
    CHECK(f.options["speech_voice"] == 1);
    f.click_row("setting:speech_test");
    CHECK(f.options["speech_test"] == 1);
    f.click_row("setting:speech_stop");
    CHECK(f.options["speech_stop"] == 1);
    f.wheel(1);
    f.click_row("setting:speech_save");
    f.click("##kb2_1"); // q
    f.click("##kbcancel");
    CHECK(saved.empty());
    f.click_row("setting:speech_save");
    f.click("##kb2_2"); // w
    f.click("##kbok");
    CHECK(saved == "w");
    CHECK(f.options["speech_enabled"] == 0);
    f.click_row("setting:speech_enabled");
    CHECK(f.options["speech_enabled"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Audio has reverb, Advanced the asset folder") {
    PackFixture f({{"options.section", "Audio"}});
    f.options = {{"reverb", 1}, {"realism", 50}, {"asset_folder_pick", 0}};
    f.choices = {{"asset_folder", {"/games/rof2"}}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    f.click_row("setting:reverb");
    CHECK(f.options["reverb"] == 0);
    f.click_row("setting:realism");
    CHECK(f.options["realism"] == 55);
    f.run("ui.SetSetting('options.section', 'Advanced')");
    // (the page saved is read as the pack loads: go there with the pages' buttons instead)
    for (int i = 0; i < 20 && !f.drew("Asset folder"); ++i) f.press("rb");
    REQUIRE(f.drew("Asset folder"));
    CHECK(f.drew("/games/rof2"));
    f.click_row("setting:asset_folder_pick");
    CHECK(f.options["asset_folder_pick"] == 1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): the Beacon shortcut opens Pings and edits settings and bindings") {
    PackFixture f;
    f.options = {{"ping_enabled", 1}, {"ping_audience", 0}, {"ping_mute", 0}, {"ping_hide_bar", 0}, {"ping_radius", 82}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.api.set_tab_page("OptionsWindow", "OPTW_OptionsSubwindows", 100);
    s.frames(3);
    REQUIRE(f.no_errors());
    CHECK(s.lua.setting("options.section") == "Pings");
    for (auto key : {"ping_enabled", "ping_audience", "ping_mute", "ping_hide_bar", "ping_radius"})
        f.click_row(std::string("setting:") + key);
    CHECK(f.options["ping_enabled"] == 0);
    CHECK(f.options["ping_audience"] == 1);
    CHECK(f.options["ping_mute"] == 1);
    CHECK(f.options["ping_hide_bar"] == 1);
    CHECK(f.options["ping_radius"] == 83);
    f.click_row("key:0");
    CHECK(s.host.actions->key_capture().first == static_cast<int>(game::KeyCommand::PING_WHEEL));
    CHECK(s.host.actions->key_capture().second == 0);
    f.press("b");
    CHECK_FALSE(s.api.shown("OptionsWindow"));
    CHECK(s.host.actions->key_capture().first == -1);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Controls has the mouse and rebinds keys from the keyboard") {
    PackFixture f({{"options.section", "Controls"}});
    f.options = {{"mouse_invert_y", 0}, {"mouse_sensitivity", 4}};
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.click_row("setting:mouse_invert_y");
    CHECK(f.options["mouse_invert_y"] == 1);
    f.click_row("setting:mouse_sensitivity");
    CHECK(f.options["mouse_sensitivity"] == 5);
    // the Show filter steps the commands shown (the window's combo box)
    const auto filter = [&] { return f.run("return tostring(select(2, hs.UI.windows.ComboInfo('OptionsWindow', 'OKP_KeyboardFilterCombobox')))"); };
    CHECK(filter() == "0");
    f.click_row("keys-filter");
    CHECK(filter() == "1");
    // A on a command waits for the keyboard's next key for its first key
    CHECK(s.host.actions->key_capture().first == -1);
    f.click_row("key:0");
    CHECK(s.host.actions->key_capture().first >= 0);
    CHECK(s.host.actions->key_capture().second == 0);
    // X on the focused command: its alternate key (the focus walked down to the first command's row)
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad; // (ImGui reads the pad's D-pad from here on)
    for (int i = 0; i < 6; ++i) f.nav_down();
    f.press("x");
    CHECK(s.host.actions->key_capture().first >= 0);
    CHECK(s.host.actions->key_capture().second == 1);
    // closing the window lets the key go back to the game
    f.press("b");
    CHECK_FALSE(s.api.shown("OptionsWindow"));
    CHECK(s.host.actions->key_capture().first == -1);
    // Default Keys asks first (the game's own question)
    s.api.show("OptionsWindow", true);
    s.frames(3);
    f.click_row("keys-default");
    CHECK(s.host.confirm.has_value());
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Controls opens Keybinding Diagnostics with the current issue count") {
    PackFixture f({{"options.section", "Controls"}});
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    const auto count = f.run("return hs.UI.settings.KeyDiagnosticCount()");
    REQUIRE(f.drew("Diagnostics (" + count + ")"));
    f.click_row("keys-diagnostics");
    CHECK(s.api.shown("KeyDiagnosticsWindow"));
    CHECK_FALSE(s.api.shown("OptionsWindow"));
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): the login screen forgets a saved account after a question") {
    hailstone::test::ScratchDir scratch("gamepad_options_login");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(), ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "gamepad");
        s.host.in_game = s.host.ui_ready = false;
        REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui_packs = {{"gamepad", "Gamepad", "", "gamepad", false, {}}};
        login.ui = login.default_ui = "gamepad";
        ServerProfile p;
        p.id = "alpha";
        p.name = "Alpha";
        p.host = "127.0.0.1";
        p.username = "first";
        p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR"}}, false, false},
                      {"second", "", "", {{"Cid", "World Two", 50, "SHD/CLR"}}, false, false}};
        login.profiles = {p};
        ui::select_profile(login, 0);
        login.game_folders = {{"/games/rof2", false, true}};
        s.host.login = &login;
        login.show_character = true;
        REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', 'account')") == LUA_OK);
        s.frames(3);
        CHECK_FALSE(login.plays_behind_loading()); // this pack shows no character scene: Play keeps its screens
        REQUIRE(luaL_dostring(s.lua.state(), kHooks) == LUA_OK);
        auto run = [&](const std::string& code) {
            REQUIRE(luaL_dostring(s.lua.state(), code.c_str()) == LUA_OK);
            s.frames(2);
        };
        run("forcedId = '##accounts'"); // Saved accounts
        run("forcedKey = 'pick:3'");    // (first, second, then) Forget an account
        run("forcedKey = 'pick:2'");    // second
        CHECK_FALSE(s.host.login_action.has_value());
        run("forcedId = '##confirmyes'");
        REQUIRE(s.host.login_action.has_value());
        CHECK(*s.host.login_action == static_cast<int>(ui::LoginAction::ForgetAccount));
        CHECK(login.account_choice == "second");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs (gamepad): a hand-placed add-on's Remove shows its whole warning, and Delete removes it") {
    hailstone::test::ScratchDir scratch("gamepad_remove_manual");
    const fs::path dir = scratch.path();
    fs::create_directories(dir / "game");
    fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
             fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{ImGui::CreateContext(), ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        Session s(dir, "gamepad");
        s.host.in_game = s.host.ui_ready = false;
        REQUIRE(luaL_dostring(s.lua.state(), "hs.InGame = function() return false end; hs.UI.session.InGame = hs.InGame") == LUA_OK);
        ui::LoginView login;
        login.servers_dir = dir / "servers";
        login.ui_packs = {{"gamepad", "Gamepad", "", "gamepad", false, {}}};
        login.ui = login.default_ui = "gamepad";
        ServerProfile p;
        p.id = "alpha";
        p.name = "Alpha";
        p.host = "127.0.0.1";
        p.username = "first";
        p.accounts = {{"first", "Bob", "World One", {{"Bob", "World One", 12, "WAR"}}, false, false}};
        login.profiles = {p};
        ui::select_profile(login, 0);
        login.game_folders = {{"/games/rof2", false, true}};
        // A hand-placed script with a long path: its question must show all of it, line by line.
        ui::AddonRowView byhand;
        byhand.name = "byhand";
        byhand.kind = "script";
        byhand.group = "manual";
        byhand.can_remove = true;
        byhand.remove_warning = "/home/player/Games/Hailstone/scripts/lua/a-folder-with-a-long-name/byhand.lua is deleted "
                                "for good. This cannot be undone.";
        login.addons.rows = {byhand};
        login.addons.open = true;
        s.host.login = &login;
        REQUIRE(luaL_dostring(s.lua.state(), "ui.SetSetting('test.login', 'account')") == LUA_OK);
        s.frames(3);
        REQUIRE(luaL_dostring(s.lua.state(), kHooks) == LUA_OK);
        // Every text drawn, in order (seq), and whether a text was drawn at all (drawnText). T.textIn draws a shadow
        // and then the text itself: an immediate repeat is the same draw, so it is not recorded twice.
        REQUIRE(luaL_dostring(s.lua.state(), R"lua(
          seq = {}
          local dt = ui.DrawText
          ui.DrawText = function(x, y, r, g, b, a, text, ...)
            if type(text) == "string" and text ~= seq[#seq] then seq[#seq + 1] = text end
            return dt(x, y, r, g, b, a, text, ...)
          end
          function drawnText(part)
            for k in pairs(drawn) do if string.find(k, part, 1, true) then return true end end
            return false
          end
          function wholeText(want)
            local joined = (table.concat(seq, ""):gsub(" ", ""))
            return string.find(joined, (want:gsub(" ", "")), 1, true) ~= nil
          end
        )lua") == LUA_OK);
        auto run = [&](const std::string& code) {
            REQUIRE(luaL_dostring(s.lua.state(), code.c_str()) == LUA_OK);
            s.frames(2);
        };
        auto ask = [&](const std::string& code) {
            REQUIRE(luaL_dostring(s.lua.state(), ("return " + code).c_str()) == LUA_OK);
            const bool ok = lua_toboolean(s.lua.state(), -1) != 0;
            lua_pop(s.lua.state(), 1);
            return ok;
        };
        run("forcedKey = 'addons:1'"); // the row: its actions open
        CHECK(ask("drawnText('Remove')"));
        run("forcedKey = 'pick:1'");   // Remove: asks first, nothing is removed yet
        CHECK_FALSE(s.host.login_action.has_value());
        CHECK(ask("drawnText('Delete')"));
        CHECK(ask("drawnText('undone.')"));
        CHECK(ask("wholeText('Remove byhand? " + byhand.remove_warning + "')"));
        run("forcedId = '##confirmyes'");
        REQUIRE(s.host.login_action.has_value());
        CHECK(*s.host.login_action == static_cast<int>(ui::LoginAction::AddonRemove));
        CHECK(login.addons.choice == "manual:script:byhand");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs (gamepad): Old Models preserves individual player model choices") {
    PackFixture f({{"options.section", "Models (restart)"}});
    f.options = {{"AllLuclinPcModelsOff", 0}, {"UseLuclinElementals", 1}, {"UseLuclinWoodElfFemale", 1}};
    f.s->api.show("OptionsWindow", true);
    f.s->frames(3);
    REQUIRE(f.no_errors());
    REQUIRE(f.drew("Wood Elf female"));
    CHECK(f.drew("New Models"));
    f.click_row("setting:UseLuclinWoodElfFemale");
    CHECK(f.options["UseLuclinWoodElfFemale"] == 0);
    CHECK(f.drew("Old Models"));
    f.click_row("setting:AllLuclinPcModelsOff");
    CHECK(f.options["AllLuclinPcModelsOff"] == 1);
    CHECK(f.options["UseLuclinWoodElfFemale"] == 0);
    CHECK(f.options["UseLuclinElementals"] == 1);
}
