// The gamepad pack's Buffs window (ui/gamepad/buffs.lua), Spell Info from the spell book (ui/gamepad/spells.lua),
// and the HUD's pulsing song (ui/gamepad/hud.lua), driven with a stand-in pad in menu mode over the shared Session.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

namespace {

// The pad as hs.gamepad gives it: menu mode, `padPress` the button down this frame. Text the pack draws is kept in
// `drawn` (as one string per call), and buttons a test wants focused are focused as they are drawn (`focusId`).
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
  if focusId and id == focusId then -- (the focusNth-th button of that id this frame)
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

// The effects the stand-in game has, and what the window did with them.
constexpr const char* kBuffStub = R"lua(
shownSpell, removals, blocked, auraClicks, auraShown, auraShows = nil, {}, {}, {}, false, {}
slotLinesOn = true
local buffSlot, showSpell, button, setText, click, shown, show, gauge, listInfo, listRow, listClick, slotLines =
  hs.BuffSlot, hs.ShowSpell, hs.WindowButton, hs.SetWindowText, hs.ClickChild, hs.WindowShown, hs.ShowWindow,
  hs.Gauge, hs.ListInfo, hs.ListRow, hs.ListClick, hs.SpellSlotLines
-- spellId, msLeft, name, beneficial, fade, counter, cr, cg, cb, limit, lr, lg, lb, petId, slot, nominalMs, counterType
hs.BuffSlot = function(win, id, ...)
  if win == "BuffWindow" and id == "Buff0" then
    return 11, 185000, "Holy Armor", true, 1, nil, nil, nil, nil, "3", 1, 1, 1, nil, nil, 600000, nil
  end
  if win == "BuffWindow" and id == "Buff1" then
    return 12, 20000, "Plague", false, 1, "12", 1, 1, 0, nil, nil, nil, nil, nil, nil, 60000, "D"
  end
  if win == "ShortDurationBuffWindow" and id == "Buff0" then
    return 21, 12000, "Selo's Accelerando", true, 1
  end
  if win == "PetInfoWindow" and id == "PetBuff0" then
    return 31, -1, "Pet Haste", true, 1, nil, nil, nil, nil, nil, nil, nil, nil, 104, 19
  end
  if win == "PetInfoWindow" and id == "PetBuff1" then
    return 32, 30000, "Pet Slow", false, 1, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil
  end
  if win == "TargetWindow" and id == "Buff0" then return 41, 60000, "Spirit of Wolf", true, 1 end
  if win == "BuffWindow" or win == "ShortDurationBuffWindow" or win == "PetInfoWindow" or win == "TargetWindow" then
    return nil
  end
  return buffSlot(win, id, ...)
end
hs.Gauge = function(k, ...)
  if k == 16 then return 1, "Fido", 100 end
  if k == 6 then return 1, "a rat", 100 end
  return gauge(k, ...)
end
hs.ShowSpell = function(id) shownSpell = id end
hs.WindowButton = function(win, id, message)
  if win == "BuffWindow" or win == "ShortDurationBuffWindow" or win == "PetInfoWindow" or win == "TargetWindow" then
    removals[#removals + 1] = win .. ":" .. id .. ":" .. tostring(message)
    return true
  end
  return button(win, id, message)
end
hs.SetWindowText = function(win, id, text)
  if win == "BlockedBuffWnd" or win == "BlockedPetBuffWnd" then
    blocked[#blocked + 1] = win .. ":" .. id .. "=" .. text
    return true
  end
  return setText(win, id, text)
end
hs.ClickChild = function(win, id, b)
  if win == "BlockedBuffWnd" or win == "BlockedPetBuffWnd" then
    blocked[#blocked + 1] = win .. ":" .. id .. ":" .. tostring(b)
    return true
  end
  return click(win, id, b)
end
hs.WindowShown = function(win)
  if win == "AuraWindow" then
    shown(win) -- (counts the window as the pack's, as the real call does)
    return auraShown
  end
  return shown(win)
end
hs.ShowWindow = function(win, on)
  if win == "AuraWindow" then
    auraShows[#auraShows + 1] = tostring(on)
    auraShown = on
    return
  end
  return show(win, on)
end
hs.ListInfo = function(win, list, ...)
  if win == "AuraWindow" and list == "AuraList" then return 1 end
  return listInfo(win, list, ...)
end
hs.ListRow = function(win, list, row, ...)
  if win == "AuraWindow" and list == "AuraList" then return { "Aura of the Muse" } end
  return listRow(win, list, row, ...)
end
hs.ListClick = function(win, list, row, b)
  if win == "AuraWindow" then
    auraClicks[#auraClicks + 1] = list .. ":" .. row .. ":" .. b
    return true
  end
  return listClick(win, list, row, b)
end
hs.SpellSlotLines = function(id, known)
  if not slotLinesOn then return nil end
  if known == 7 then return 7 end
  return 7, "1: Increase AC by 40"
end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): the Buffs window lists each page's effects and shows, removes and blocks them") {
    GamepadFixture f("ui_gamepad_buffs_test");
    f.run(kBuffStub);
    f.s->frames(240); // the pack takes the pad's focus for a window only from 3 seconds after zoning in
    CHECK(ImGui::FindWindowByName("Buffs") == nullptr);
    f.run("GPSTATE.openBuffs('buffs')");
    f.s->frames(20);
    REQUIRE(ImGui::FindWindowByName("Buffs") != nullptr);

    // the player's buffs: names, times, counters and hits, and the focused buff's slot lines (Buff Slot Details)
    CHECK(f.drawn_now("Holy Armor") == "yes");
    CHECK(f.drawn_now("3m 05s") == "yes");
    CHECK(f.drawn_now("Disease 12") == "yes");
    CHECK(f.drawn_now("3 hits left") == "yes");
    CHECK(f.drawn_now("Increase") == "yes");
    f.run("slotLinesOn = false");
    CHECK(f.drawn_now("Increase") == "no"); // the option off: hs.SpellSlotLines answers nothing
    f.run("slotLinesOn = true");

    // A: Spell Info; X: the click-off; Y: Add to Blocked Buffs, the Blocked Buffs window's field and Add
    f.press_a();
    CHECK(f.run("return tostring(shownSpell)") == "11");
    f.press("x");
    CHECK(f.run("return table.concat(removals, '|')") == "BuffWindow:Buff0:3");
    f.press("y");
    CHECK(f.run("return table.concat(blocked, '|')") ==
          "BlockedBuffWnd:BW_EditSpellToBlock=11|BlockedBuffWnd:BW_AddSpellToBlock:left");

    // RB: the songs
    f.run("removals, blocked = {}, {}");
    f.press("rb");
    f.s->frames(3);
    CHECK(f.drawn_now("Selo's Accelerando") == "yes");
    f.press("x");
    CHECK(f.run("return table.concat(removals, '|')") == "ShortDurationBuffWindow:Buff0:3");

    // the pet's: a removable buff is removed and blocked on the pet's own list
    f.run("removals, blocked = {}, {}");
    f.press("rb");
    f.s->frames(3);
    CHECK(f.drawn_now("Pet Haste") == "yes");
    CHECK(f.drawn_now("Permanent") == "yes");
    f.press("x");
    CHECK(f.run("return table.concat(removals, '|')") == "PetInfoWindow:PetBuff0:3");
    f.press("y");
    CHECK(f.run("return table.concat(blocked, '|')") ==
          "BlockedPetBuffWnd:BW_EditSpellToBlockFromPet=31|BlockedPetBuffWnd:BW_AddSpellToBlockFromPet:left");

    // the target's: information only
    f.run("removals, blocked, shownSpell = {}, {}, nil");
    f.press("rb");
    f.s->frames(3);
    CHECK(f.drawn_now("Spirit of Wolf") == "yes");
    f.press("x");
    f.press("y");
    CHECK(f.run("return tostring(#removals + #blocked)") == "0");
    f.press_a();
    CHECK(f.run("return tostring(shownSpell)") == "41");

    // the auras: X removes one with the list's right click
    f.press("rb");
    f.s->frames(3);
    CHECK(f.drawn_now("Aura of the Muse") == "yes");
    f.press("x");
    CHECK(f.run("return table.concat(auraClicks, '|')") == "AuraList:0:right");

    // LB goes back a page, RB from the last page to the first
    f.press("lb");
    f.s->frames(2);
    CHECK(f.drawn_now("Spirit of Wolf") == "yes");
    f.press("rb");
    f.press("rb");
    f.s->frames(2);
    CHECK(f.drawn_now("Holy Armor") == "yes");

    // B closes it
    f.press("b");
    f.s->frames(2);
    CHECK(f.drawn_now("Holy Armor") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the game's Auras window opens Buffs on its Auras page, and B closes both") {
    GamepadFixture f("ui_gamepad_auras_test");
    f.run(kBuffStub);
    f.s->frames(240);
    CHECK(f.s->api.replaces("AuraWindow")); // (the EQ menu offers Auras, and the C++ window stays off)
    f.run("auraShown = true");
    f.s->frames(10);
    CHECK(f.drawn_now("Aura of the Muse") == "yes");
    f.press("b");
    f.s->frames(2);
    CHECK(f.run("return table.concat(auraShows, '|')") == "false");
    CHECK(f.drawn_now("Aura of the Muse") == "no");
    // shown again (its key): open again; hidden by the game while open: closed
    f.run("auraShown = true");
    f.s->frames(3);
    CHECK(f.drawn_now("Aura of the Muse") == "yes");
    f.run("auraShown = false");
    f.s->frames(3);
    CHECK(f.drawn_now("Aura of the Muse") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the Pet window's RB opens its buffs, and B comes back to the Pet window") {
    GamepadFixture f("ui_gamepad_pet_buffs_test");
    f.run(kBuffStub);
    f.run(R"lua(
local shown = hs.WindowShown
hs.WindowShown = function(win)
  if win == "PetInfoWindow" then return true end
  return shown(win)
end
)lua");
    f.s->frames(240);
    f.run("GPSTATE.openPet()");
    f.s->frames(10);
    CHECK(f.drawn_now("Pet buffs") == "yes"); // the hint
    f.press("rb");
    f.s->frames(5);
    CHECK(f.run("return tostring(GPSTATE.buffsOpen) .. ' ' .. tostring(GPSTATE.petOpen)") == "true false");
    CHECK(f.drawn_now("Add to Blocked Pet Spells") == "yes");
    f.press("b");
    f.s->frames(3);
    CHECK(f.run("return tostring(GPSTATE.buffsOpen) .. ' ' .. tostring(GPSTATE.petOpen)") == "false true");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): Y on a spell gem or a book spell opens its Spell Info; RT opens the spell sets") {
    GamepadFixture f("ui_gamepad_spell_info_test");
    f.run(R"lua(
shownSpell = nil
local shown, state, text, book, showSpell = hs.WindowShown, hs.SpellBookState, hs.WindowText, hs.SpellBook, hs.ShowSpell
hs.WindowShown = function(win)
  if win == "SpellBookWnd" then return true end
  return shown(win)
end
hs.SpellBookState = function()
  return { open = true, gems = { 42, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 } }
end
hs.WindowText = function(win, id)
  if win == "SpellBookWnd" then
    if id == "SBW_LeftPageNum" then return "3" end
    if id == "SBW_RightPageNum" then return "4" end
    if id == "SBW_SpellName1" then return "Minor Healing" end
    return ""
  end
  return text(win, id)
end
hs.SpellBook = function()
  return { { slot = 16, id = 200, name = "Courage", level = 1 }, { slot = 17, id = 201, name = "Minor Healing", level = 1 } }
end
hs.ShowSpell = function(id) shownSpell = id end
)lua");
    f.s->frames(240);
    f.s->frames(5);
    // the first gem (gem 0, spell 42)
    f.run("focusId = '##g'");
    f.s->frames(3);
    f.press("y");
    CHECK(f.run("return tostring(shownSpell)") == "42");
    // the left page's second spell: book slot (3 - 1) * 8 + 1 = 17
    f.run("shownSpell = nil; focusId = '##s'");
    f.s->frames(1); // (the first page row, slot 16, has no name here: nothing to show)
    f.press("y");
    CHECK(f.run("return tostring(shownSpell)") == "nil");
    f.run("focusId, focusNth = '##s', 2");
    f.s->frames(3);
    f.press("y");
    CHECK(f.run("return tostring(shownSpell)") == "201");
    // RT: the spell sets, and RT again back to the pages
    f.press("rt");
    f.s->frames(2);
    CHECK(f.drawn_now("Spell Sets") == "yes");
    f.press("rt");
    f.s->frames(2);
    CHECK(f.drawn_now("Spell Book") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the HUD's player panel shows a bard's pulsing song") {
    GamepadFixture f("ui_gamepad_pulsing_song_test");
    f.run(R"lua(
pulsing = nil
hs.PulsingSong = function() if pulsing then return 700, pulsing end return nil end
)lua");
    f.s->frames(5);
    CHECK(f.drawn_now("Pulsing") == "no");
    f.run("pulsing = 'Selo\\'s Accelerando'");
    CHECK(f.drawn_now("Selo's Accelerando") == "yes");
    CHECK(f.drawn_now("Pulsing") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
