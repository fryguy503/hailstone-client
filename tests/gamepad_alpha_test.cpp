// The gamepad pack's windows under the Options window's window sliders (the UI ini's [Main] GlobalAlpha,
// GlobalFadeToAlpha, GlobalFadeDelay, GlobalFadeDuration, as Modern reads them) over Dear ImGui with no renderer:
// the HUD panels and the menu-mode windows drawn at the Window Transparency, the HUD's fades with the mouse away,
// the menu windows' fades without the focus, nothing read from the clock at the defaults, and the Options rows.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

namespace {

// forcedKey: the W.list row under that ID (its rowKey, or "<list id>:<n>") reports one click. clockReads counts
// ui.Clock and ui.RedrawIn calls (the fades' only clock).
constexpr const char* kHooks = R"lua(
forcedKey, idStack, padPress, clockReads = nil, {}, nil, 0
local push, pop, button, clock, redraw = ui.PushID, ui.PopID, ui.InvisibleButton, ui.Clock, ui.RedrawIn
ui.PushID = function(id, ...) idStack[#idStack + 1] = id return push(id, ...) end
ui.PopID = function(...) idStack[#idStack] = nil return pop(...) end
ui.InvisibleButton = function(id, ...)
  local hit = button(id, ...)
  if id == "##row" and forcedKey ~= nil and idStack[#idStack] == forcedKey then forcedKey = nil return true end
  return hit
end
ui.Clock = function(...) clockReads = clockReads + 1 return clock(...) end
ui.RedrawIn = function(...) clockReads = clockReads + 1 return redraw(...) end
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
)lua";

// The most opaque vertex a window drew last frame (0..255), or -1 when the window is not there.
int max_alpha(const char* name) {
    ImGuiWindow* w = ImGui::FindWindowByName(name);
    if (!w || !w->WasActive) return -1;
    int out = 0;
    for (const ImDrawVert& v : w->DrawList->VtxBuffer)
        out = std::max(out, static_cast<int>((v.col >> IM_COL32_A_SHIFT) & 0xff));
    return out;
}

struct PackFixture {
    test::ScratchDir scratch{"gamepad_alpha_test"};
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx{nullptr, ImGui::DestroyContext};
    std::unique_ptr<Session> s;
    Config config;
    std::unique_ptr<app::ActionsUi> actions;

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
        s->display_size = ImVec2(1920.0f, 1080.0f);
        actions = std::make_unique<app::ActionsUi>(config, dir / "hailstone.ini");
        s->host.actions = actions.get();
        s->host.layout_setting = [this](std::string_view key) { return s->lua.setting(key); };
        s->host.set_layout_setting = [this](std::string_view key, std::string_view value) {
            s->lua.set_setting(key, value);
        };
        for (const auto& [key, value] : settings) REQUIRE(s->lua.set_setting(key, value));
        ImGui::GetIO().MousePos = ImVec2(-1000, -1000); // away from every window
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
    void click_row(const std::string& key) {
        run("forcedKey = '" + key + "'");
        s->frames(2);
    }
    // The mouse wheel over the middle of the screen (the centred window's list): its rows scroll by three a notch.
    void wheel(float notches) {
        ImGui::GetIO().AddMousePosEvent(s->display_size.x / 2, s->display_size.y / 2);
        s->frames(1);
        ImGui::GetIO().AddMouseWheelEvent(0, notches);
        s->frames(2);
    }
    bool no_errors() const { return ImGui::FindWindowByName("UI errors") == nullptr; }
};

constexpr const char* kPlayer = "HUD Player";
constexpr const char* kCompass = "HUD Compass";
constexpr const char* kOptions = "Options";

} // namespace

TEST_CASE("UI packs (gamepad): the HUD and the menu windows are drawn at the Options window's Window Transparency") {
    PackFixture f;
    auto& s = *f.s;
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    const int player = max_alpha(kPlayer);
    const int options = max_alpha(kOptions);
    REQUIRE(player > 200);
    REQUIRE(options > 200);
    // the defaults read no clock and keep no fade
    f.run("clockReads = 0");
    s.frames(10);
    CHECK(f.run("return tostring(clockReads)") == "0");
    CHECK(max_alpha(kPlayer) == player);

    f.run("hs.SetUiIni('Main', 'GlobalAlpha', '128')");
    s.frames(40); // (eased over the fade's half second)
    CHECK(max_alpha(kPlayer) <= player * 128 / 255 + 1);
    CHECK(max_alpha(kPlayer) >= player * 128 / 255 - 8);
    CHECK(max_alpha(kOptions) <= options * 128 / 255 + 1);
    CHECK(max_alpha(kOptions) >= options * 128 / 255 - 8);
    // settled: the clock is no longer read
    f.run("clockReads = 0");
    s.frames(5);
    CHECK(f.run("return tostring(clockReads)") == "0");

    f.run("hs.SetUiIni('Main', 'GlobalAlpha', '255')");
    s.frames(40);
    CHECK(max_alpha(kPlayer) == player);
    CHECK(max_alpha(kOptions) == options);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): with the HUD's fades on, a panel fades once the mouse has left it") {
    PackFixture f({{"fades.hud", "1"}});
    auto& s = *f.s;
    f.run("hs.SetUiIni('Main', 'GlobalFadeToAlpha', '64')");
    s.frames(3);
    const int full = max_alpha(kCompass);
    REQUIRE(full > 200);
    s.frames(60); // within the delay (2 s)
    CHECK(max_alpha(kCompass) == full);
    s.frames(150); // past the delay and the fade (0.5 s)
    CHECK(max_alpha(kCompass) <= full * 64 / 255 + 1);
    // the mouse over it: full again after the fade; the player panel, away from it, stays faded
    ImGuiWindow* win = ImGui::FindWindowByName(kCompass);
    REQUIRE(win);
    ImGui::GetIO().MousePos = ImVec2(win->Pos.x + 5, win->Pos.y + 5);
    s.frames(40);
    CHECK(max_alpha(kCompass) == full);
    CHECK(max_alpha(kPlayer) <= 64);
    // fades off: every panel back at the Window Transparency
    f.run("ui.SetSetting('fades.hud', '0')");
    s.frames(40);
    CHECK(max_alpha(kPlayer) > 200);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): with the menu windows' fades on, a window fades while it has neither focus nor mouse") {
    PackFixture f({{"fades.menus", "1"}});
    auto& s = *f.s;
    f.run("hs.SetUiIni('Main', 'GlobalFadeToAlpha', '64') hs.SetUiIni('Main', 'GlobalFadeDuration', '1000')");
    s.api.show("OptionsWindow", true);
    s.frames(3);
    ImGuiWindow* win = ImGui::FindWindowByName(kOptions);
    REQUIRE(win);
    REQUIRE(ImGui::GetCurrentContext()->NavWindow == win);
    const int full = max_alpha(kOptions);
    REQUIRE(full > 200);
    s.frames(200); // focused: never fades
    CHECK(max_alpha(kOptions) == full);
    // the focus taken from it (the pad back in the game, another window over it)
    f.run("ui.SetWindowFocus(nil)");
    s.frames(60);
    CHECK(max_alpha(kOptions) == full); // within the delay
    s.frames(150); // past the delay (2 s) and the fade (1 s)
    CHECK(max_alpha(kOptions) <= full * 64 / 255 + 1);
    // the mouse over it brings it back
    ImGui::GetIO().MousePos = ImVec2(win->Pos.x + win->Size.x / 2, win->Pos.y + 10);
    s.frames(80);
    CHECK(max_alpha(kOptions) == full);
    CHECK(f.no_errors());
}

TEST_CASE("UI packs (gamepad): Options > Interface sets the window transparency, the fades and their times") {
    PackFixture f({{"options.section", "Interface"}});
    auto& s = *f.s;
    f.run("hs.SetUiIni('Main', 'GlobalAlpha', '128')");
    s.api.show("OptionsWindow", true);
    s.frames(3);
    REQUIRE(f.no_errors());
    f.wheel(-20); // (the page's last rows)
    auto ini = [&](const char* key) { return f.run(std::string("return hs.UiIni('Main', '") + key + "') or ''"); };
    f.click_row("fade:GlobalAlpha"); // A: the next 5 % (50 % -> 55 %)
    CHECK(ini("GlobalAlpha") == "140");
    f.click_row("fade:fades.hud");
    CHECK(f.run("return ui.GetSetting('fades.hud')") == "1");
    f.click_row("fade:fades.menus");
    CHECK(f.run("return ui.GetSetting('fades.menus')") == "1");
    f.click_row("fade:GlobalFadeToAlpha"); // 128 (50 %) -> 55 %
    CHECK(ini("GlobalFadeToAlpha") == "140");
    f.click_row("fade:GlobalFadeDelay"); // 2.0 s -> 2.5 s
    CHECK(ini("GlobalFadeDelay") == "2500");
    f.click_row("fade:GlobalFadeDuration"); // 0.5 s -> 1.0 s
    CHECK(ini("GlobalFadeDuration") == "1000");
    f.click_row("fade:fades.hud");
    CHECK(f.run("return ui.GetSetting('fades.hud')") == "0");
    CHECK(f.no_errors());
}
