// The gamepad pack's extended targets (the Extended Target window, ui/gamepad/xtarget.lua, and the HUD's panel in
// ui/gamepad/hud.lua), the hot bars' out-of-range tint (crossbar.lua, hotbars.lua), Options > Hot Bars (the paging
// rules and the key bindings, options.lua) and the Raid window's member search (raid.lua), driven with a stand-in pad
// in menu mode over the shared Session.
#include <doctest/doctest.h>

#include "app/actions_ui.h"
#include "ui_pack_session.h"

namespace {

// The pad as hs.gamepad gives it: menu mode, `padPress` the button down this frame, the cross hotbar's slots bars 1..3,
// buttons 1..8. Text the pack draws is kept in `drawn`; buttons a test wants focused are focused as they are drawn
// (`focusId`, the focusNth-th of that id in a frame).
constexpr const char* kPadStub = R"lua(
padPress, drawn, focusId, focusNth = nil, {}, nil, nil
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
  cross_slot = function(set, n) return set, n end,
  cross_set = function() return nil end,
}
local drawText = ui.DrawText
ui.DrawText = function(...)
  local n = select('#', ...)
  drawn[#drawn + 1] = tostring(select(n, ...))
  return drawText(...)
end
local button = ui.InvisibleButton
local seen, seenFrame = 0, -1
ui.InvisibleButton = function(id, ...)
  if focusId and id == focusId then
    local frame = ui.GetFrameCount()
    if frame ~= seenFrame then seen, seenFrame = 0, frame end
    seen = seen + 1
    if seen == (focusNth or 1) then
      ui.SetKeyboardFocusHere()
      focusId, focusNth = nil, nil
    end
  end
  return button(id, ...)
end
function wasDrawn(text)
  for _, t in ipairs(drawn) do
    if t:find(text, 1, true) then return 'yes' end
  end
  return 'no'
end
)lua";

struct GamepadFixture {
    test::ScratchDir scratch;
    ImGuiContext* ctx = nullptr;
    std::unique_ptr<Session> s;

    explicit GamepadFixture(const char* name) : scratch(name) {
        const auto dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad", dir / "gamepad",
                 fs::copy_options::recursive);
        ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        s = std::make_unique<Session>(dir, "gamepad");
        s->display_size = ImVec2(1920.0f, 1080.0f);
        run(kPadStub);
    }
    ~GamepadFixture() {
        s.reset();
        ImGui::DestroyContext(ctx);
    }
    std::string run(const char* code) {
        auto* L = s->lua.state();
        const int rc = luaL_dostring(L, code);
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        const std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_settop(L, 0);
        return result;
    }
    void press(const char* button) {
        run((std::string("padPress = '") + button + "'").c_str());
        s->frames(1);
        run("padPress = nil");
        s->frames(2);
    }
    // A, as ImGui's navigation takes it (the focused item's activation)
    void press_a() {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
        s->frames(1);
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
        s->frames(2);
    }
    // One frame's text, drawn afresh.
    std::string drawn_now(const char* text) {
        run("drawn = {}");
        s->frames(1);
        return run((std::string("return wasDrawn([[") + text + "]])").c_str());
    }
};

// A stock ExtendedTargetWnd with six slots shown: slot 0 a gnoll with aggro and mana shown, slot 1 empty, slot 2 an
// orc with a role, slot 3 empty but keeping a name, slots 4 and 5 empty. Clicks and window shows are recorded.
constexpr const char* kXTargetStub = R"lua(
xtClicks, xtShown, xtShows = {}, true, {}
local childShown, gauge, color, tooltip, text, click, shown, show =
  hs.ChildShown, hs.Gauge, hs.ChildColor, hs.ChildTooltip, hs.WindowText, hs.ClickChild, hs.WindowShown, hs.ShowWindow
local FILLED = { [0] = true, [2] = true }
hs.ChildShown = function(w, c, ...)
  if w ~= "ExtendedTargetWnd" then return childShown(w, c, ...) end
  local kind, n = c:match("^ETW_(%a+)(%d+)$")
  n = tonumber(n)
  if not n then return false end
  if kind == "Gauge" or kind == "Role" then return n <= 5 end
  if kind == "HPLabel" then return FILLED[n] == true end
  if kind == "ManaGauge" or kind == "AggroPct" then return n == 0 end
  return false
end
hs.Gauge = function(k, ...)
  if k == 42 then return 0.75, "a gnoll", 75 end
  if k == 44 then return 0.4, "an orc", 40 end
  if k == 45 then return 0, "Kept Name", 0 end
  if k == 62 then return 0.5, "", 50 end
  if k >= 42 and k < 102 then return 0, "", 0 end
  return gauge(k, ...)
end
hs.ChildColor = function(w, c, ...)
  if w == "ExtendedTargetWnd" then return 1, 0, 0 end
  return color(w, c, ...)
end
hs.ChildTooltip = function(w, c, ...)
  if w == "ExtendedTargetWnd" then return c == "ETW_Role2" and "Main Assist Target" or "Auto Hater" end
  return tooltip(w, c, ...)
end
hs.WindowText = function(w, c, ...)
  if w == "ExtendedTargetWnd" and c == "ETW_AggroPct0" then return "85%" end
  return text(w, c, ...)
end
hs.ClickChild = function(w, c, b)
  if w == "ExtendedTargetWnd" then
    xtClicks[#xtClicks + 1] = c .. ":" .. tostring(b)
    return true
  end
  return click(w, c, b)
end
hs.WindowShown = function(w)
  if w == "ExtendedTargetWnd" then
    shown(w)
    return xtShown
  end
  return shown(w)
end
hs.ShowWindow = function(w, on)
  if w == "ExtendedTargetWnd" then
    xtShows[#xtShows + 1] = tostring(on)
    xtShown = on
    return
  end
  return show(w, on)
end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): the HUD's extended targets show aggro and mana, and leave empty slots out") {
    GamepadFixture f("ui_gamepad_xt_hud_test");
    f.run(kXTargetStub);
    f.s->frames(3);
    REQUIRE(ImGui::FindWindowByName("HUD Extended Target") != nullptr);
    CHECK(f.drawn_now("a gnoll") == "yes");
    CHECK(f.drawn_now("85%") == "yes");                 // the aggro beside the health
    CHECK(f.drawn_now("Main Assist Target") == "yes");  // a role that is not an auto hater
    CHECK(f.drawn_now("(empty)") == "no");              // the HUD lists the filled slots only
    CHECK(f.drawn_now("2 / 6") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the Extended Target window targets a slot, opens its menu and shows the HUD panel") {
    GamepadFixture f("ui_gamepad_xt_window_test");
    f.run(kXTargetStub);
    f.s->frames(240); // the pack takes the pad's focus for a window only from 3 seconds after zoning in
    // the main menu has the tile
    f.run("GPSTATE.menuOpen = true");
    CHECK(f.drawn_now("Targets") == "yes");
    f.run("GPSTATE.menuOpen = false GPSTATE.xtOpen = true");
    f.s->frames(10);
    REQUIRE(ImGui::FindWindowByName("Extended Target Slots") != nullptr);
    CHECK(f.drawn_now("2 of 6 slots hold a target") == "yes");
    CHECK(f.drawn_now("a gnoll") == "yes");
    CHECK(f.drawn_now("(empty)") == "yes");   // the empty slots are listed
    CHECK(f.drawn_now("Kept Name") == "yes"); // an empty slot that keeps a name shows it
    CHECK(f.drawn_now("85%") == "yes");
    CHECK(f.drawn_now("Main Assist Target") == "yes");

    // A on the first slot (the focus starts there) targets it; X opens its menu
    f.press_a();
    CHECK(f.run("return table.concat(xtClicks, '|')") == "ETW_Gauge0:left");
    f.press("x");
    CHECK(f.run("return table.concat(xtClicks, '|')") == "ETW_Gauge0:left|ETW_Role0:rightup");

    // an empty slot: A does nothing, X opens its menu (to give it a type)
    f.run("xtClicks = {} focusId, focusNth = '##row', 2");
    f.s->frames(3);
    f.press_a();
    CHECK(f.run("return table.concat(xtClicks, '|')") == "");
    f.press("x");
    CHECK(f.run("return table.concat(xtClicks, '|')") == "ETW_Role1:rightup");

    // Y hides and shows the HUD's panel (the stock window)
    f.press("y");
    CHECK(f.run("return table.concat(xtShows, '|')") == "false");
    CHECK(f.drawn_now("hidden on the HUD") == "yes");
    f.press("y");
    CHECK(f.run("return table.concat(xtShows, '|')") == "false|true");

    // B closes it
    f.press("b");
    CHECK(f.run("return tostring(GPSTATE.xtOpen)") == "false");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the cross hotbar and hot bars tint an out-of-range spell and ask for the range check") {
    for (const auto& [screen, window] : {std::pair{"HotButtonWnd", "Cross Hotbar"}, std::pair{"HotButtonWnd2", "Hot Bar 2"}}) {
        CAPTURE(std::string_view(window));
        GamepadFixture f("ui_gamepad_hotbar_range_test");
        f.s->api.show(screen, true);
        auto* L = f.s->lua.state();
        lua_pushstring(L, screen);
        lua_setglobal(L, "rangeScreen");
        f.run(R"lua(
rangeChecks, tints = {}, 0
local info, check, rect = hs.HotButtonInfo, hs.HotBarCheckRange, ui.DrawRectFilled
hs.HotButtonInfo = function(window, id, ...)
  local value = info(window, id, ...)
  if window == rangeScreen and id == 'HB_Button1' then
    value.kind, value.label, value.outOfRange = 'spell', 'Nuke', true
  end
  return value
end
hs.HotBarCheckRange = function(on)
  rangeChecks[#rangeChecks + 1] = tostring(on)
  return check(on)
end
ui.DrawRectFilled = function(x0, y0, x1, y1, r, g, b, a, ...)
  if math.abs(a - 0.42) < 1e-6 then tints = tints + 1 end
  return rect(x0, y0, x1, y1, r, g, b, a, ...)
end
)lua");
        f.s->frames(3);
        REQUIRE(ImGui::FindWindowByName(window) != nullptr);
        CHECK(f.run("return rangeChecks[#rangeChecks]") == "true");
        CHECK(f.run("return tostring(tints > 0)") == "true");
        // the cue off: no check asked and no tint
        f.run("ui.SetSetting('hotbar.rangeCue', 'None')");
        f.s->frames(2);
        f.run("tints = 0");
        f.s->frames(2);
        CHECK(f.run("return rangeChecks[#rangeChecks]") == "false");
        CHECK(f.run("return tostring(tints)") == "0");
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
}

TEST_CASE("UI packs (gamepad): Options > Hot Bars edits a bar's paging rules and shows its keys") {
    GamepadFixture f("ui_gamepad_hotbar_paging_test");
    Config config;
    app::ActionsUi actions(config, f.scratch.path() / "hailstone.ini");
    auto& store = actions.hot_buttons();
    f.s->host.actions = &actions;
    f.s->host.hot_buttons = &store;
    f.s->frames(240);
    f.s->api.show("OptionsWindow", true);
    f.s->frames(10);
    REQUIRE(ImGui::FindWindowByName("Options") != nullptr);
    f.press("lb"); // from the first page back to the last, Hot Bars
    CHECK(f.drawn_now("Starting page") == "yes");
    CHECK(f.drawn_now("Pet present") == "yes");
    CHECK(f.drawn_now("Out-of-range cue") == "yes");
    CHECK(f.drawn_now("Button 1 key") == "yes"); // the key bindings view
    const std::string key = f.run(R"lua(
local primary = hs.UI.hotbars.Bindings('read', 1, 1)
return primary ~= '' and primary or '-'
)lua");
    CHECK(f.drawn_now(key.c_str()) == "yes");

    // Shift held (the third row): right sets page 1, left twice wraps through Off to 10
    f.run("focusId, focusNth = '##row', 3");
    f.s->frames(3);
    f.press("right");
    CHECK(f.run("return tostring(hs.UI.hotbars.Paging(1).shiftPage)") == "1");
    CHECK(store.paging_rules(0).overrides[0] == 0);
    f.press("left");
    f.press("left");
    CHECK(f.run("return tostring(hs.UI.hotbars.Paging(1).shiftPage)") == "10");
    // the starting page (the second row): 1 back wraps to 10
    f.run("focusId, focusNth = '##row', 2");
    f.s->frames(3);
    f.press("left");
    CHECK(f.run("return tostring(hs.UI.hotbars.Paging(1).defaultPage)") == "10");
    CHECK(store.paging_rules(0).start == 9);

    // the first row picks the bar: bar 2's rules are its own
    f.run("focusId, focusNth = '##row', 1");
    f.s->frames(3);
    f.press("right");
    CHECK(f.drawn_now("Hot bar 2") == "yes");
    f.run("focusId, focusNth = '##row', 5");
    f.s->frames(3);
    f.press("right"); // Alt held
    CHECK(f.run("return tostring(hs.UI.hotbars.Paging(2).altPage)") == "1");
    CHECK(f.run("return tostring(hs.UI.hotbars.Paging(1).altPage)") == "0");

    // the out-of-range cue row (a setting of the pack)
    f.run("focusId, focusNth = '##row', 8");
    f.s->frames(3);
    f.press("right");
    CHECK(f.run("return ui.GetSetting('hotbar.rangeCue', 'Tint button')") == "None");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the Raid window searches its members by name on the keys") {
    GamepadFixture f("ui_gamepad_raid_search_test");
    f.run(R"lua(
local info, row, shown = hs.ListInfo, hs.ListRow, hs.WindowShown
local MEMBERS = { { "1", "Aldric", "60", "Warrior" }, { "1", "Brenna", "60", "Cleric" }, { "2", "Caldor", "59", "Wizard" } }
hs.WindowShown = function(w) if w == "RaidWindow" then shown(w) return true end return shown(w) end
hs.ListInfo = function(w, l, ...)
  if w == "RaidWindow" then return l == "RAID_PlayerList" and #MEMBERS or 0, 0, -1 end
  return info(w, l, ...)
end
hs.ListRow = function(w, l, r, ...)
  if w == "RaidWindow" then return l == "RAID_PlayerList" and MEMBERS[r + 1] or nil end
  return row(w, l, r, ...)
end
)lua");
    f.s->frames(240);
    f.s->frames(10);
    REQUIRE(ImGui::FindWindowByName("Raid") != nullptr);
    CHECK(f.drawn_now("Caldor") == "yes");
    f.press("x");
    CHECK(f.drawn_now("Find a raid member") == "yes");
    // type "al" on its keys (it opens with shift on: "Al"; the search ignores case)
    for (const char* key : {"##kb3_1", "##kb3_9"}) {
        f.run((std::string("focusId = '") + key + "'").c_str());
        f.s->frames(3);
        f.press_a();
    }
    f.run("focusId = '##kbok'");
    f.s->frames(3);
    f.press_a();
    CHECK(f.drawn_now("Aldric") == "yes");
    CHECK(f.drawn_now("Caldor") == "yes"); // "al" is in Caldor too
    CHECK(f.drawn_now("Brenna") == "no");
    CHECK(f.drawn_now("2 found") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
