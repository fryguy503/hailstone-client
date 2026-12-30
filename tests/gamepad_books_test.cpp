// The gamepad pack's books and lists (ui/gamepad/spells.lua's Find page and moves, abilitybook.lua, aa.lua,
// skills.lua, title.lua), driven with a stand-in pad in menu mode over the shared Session: the game's answers are
// stand-ins (hs.SpellBook, hs.AbilityBook, the AA window's lists, ...) and the test reads what the pack drew and
// what it asked the game to do.
#include <doctest/doctest.h>

#include <cstring>

#include "ui_pack_session.h"

namespace {

// The pad as hs.gamepad gives it: menu mode, `padPress` the button down this frame. Text the pack draws is kept in
// `drawn`; focusId puts the pad's focus on the button of that id as it is drawn (the focusNth-th of that id this
// frame), and forced[id] makes that button report a click once.
constexpr const char* kPadStub = R"lua(
padPress, drawn, focusId, focusNth, forced = nil, {}, nil, nil, {}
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
  if drawn then -- (nil while allocation is measured)
    local n = select('#', ...)
    drawn[#drawn + 1] = tostring(select(n, ...))
  end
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
      ui.SetNavCursorVisible(true) -- (as the pad's own move shows it)
      focusId, focusNth = nil, nil
    end
  end
  local hit = button(id, ...)
  if forced[id] then
    forced[id] = nil
    return true
  end
  return hit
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
    std::string run(const std::string& code) {
        auto* L = s->lua.state();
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
    // A, as ImGui's navigation takes it (the focused item's activation)
    void press_a() {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
        s->frames(1);
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
        s->frames(2);
    }
    // The button of that id reports a click once (the pad's settling time is long past by then).
    void click(const char* id) {
        run(std::string("forced['") + id + "'] = true");
        s->frames(3);
    }
    void focus(const char* id, int nth = 1) {
        run(std::string("focusId, focusNth = '") + id + "', " + std::to_string(nth));
        s->frames(3);
    }
    // Types `text` (lower-case letters only) on the pack's on-screen keys, then Done.
    void type(const std::string& text) {
        static const char* rows[] = {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?"};
        for (char ch : text) {
            for (int r = 0; r < 4; ++r) {
                const char* at = std::strchr(rows[r], ch);
                if (!at) continue;
                const std::string id = "##kb" + std::to_string(r + 1) + "_" + std::to_string(at - rows[r] + 1);
                click(id.c_str());
                break;
            }
        }
        click("##kbok");
    }
    // Lua bytes allocated a frame, warmed, with nothing changing (the text is not recorded meanwhile).
    std::size_t per_frame() {
        run("drawn = nil");
        s->frames(90);
        const std::size_t before = s->lua.allocated_bytes();
        s->frames(120);
        const std::size_t n = (s->lua.allocated_bytes() - before) / 120;
        run("drawn = {}");
        return n;
    }
    // One frame's text, drawn afresh.
    std::string drawn_now(const char* text) {
        run("drawn = {}");
        s->frames(1);
        return run(std::string("return wasDrawn([[") + text + "]])");
    }
};

// The spell book as the game would answer: four spells in two categories, gem 1 holding Courage, sitting.
constexpr const char* kBookStub = R"lua(
shownSpell, swaps, memorized, deletes, swapSlot, sitting = nil, {}, {}, {}, nil, true
local shown, label, text = hs.WindowShown, hs.Label, hs.WindowText
hs.WindowShown = function(win)
  if win == "SpellBookWnd" then
    shown(win)
    return true
  end
  return shown(win)
end
hs.Label = function(k, ...)
  if k == 2 then return "20" end
  return label(k, ...)
end
hs.WindowText = function(win, id)
  if win == "SpellBookWnd" then
    if id == "SBW_LeftPageNum" then return "1" end
    if id == "SBW_RightPageNum" then return "2" end
    if id == "SBW_SpellName0" then return "Courage" end
    if id == "SBW_SpellName1" then return "Minor Healing" end
    return ""
  end
  return text(win, id)
end
local function spell(slot, id, name, level, cat, sub, beneficial, gem, deletable)
  return { slot = slot, id = id, name = name, icon = 0, level = level, mana = 10, endurance = 0, castTime = 1500,
    recastTime = 0, range = 100, beneficial = beneficial, skillName = "Alteration", categoryName = cat,
    subcategoryName = sub, gem = gem, deletable = deletable ~= false }
end
hs.SpellBook = function()
  return { spell(0, 200, "Courage", 1, "Statistic Buffs", "Armor Class", true, 0),
    spell(1, 201, "Minor Healing", 1, "Heals", "Heals", true, nil, false),
    spell(2, 202, "Strike", 4, "Direct Damage", "Magic", false),
    spell(3, 203, "Greater Healing", 34, "Heals", "Heals", true) }
end
hs.SpellBookState = function()
  return { open = true, sitting = sitting, sittingOrMounted = sitting, usableGems = 8, swapSlot = swapSlot,
    gems = { 200, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 } }
end
hs.SpellDetails = function(id) return "Spell", "Desc" .. id .. "<BR>Increase hit points" end
hs.ShowSpell = function(id) shownSpell = id end
hs.SpellBookSwap = function(slot)
  swaps[#swaps + 1] = slot
  if swapSlot == slot then swapSlot = nil elseif swapSlot then swapSlot = nil else swapSlot = slot end
end
hs.SpellBookMemorize = function(slot, gem) memorized[#memorized + 1] = slot .. ":" .. gem end
hs.SpellBookDelete = function(slot, id) deletes[#deletes + 1] = slot .. ":" .. id end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): the spell book moves a spell with X, and LT finds, filters, details and memorizes") {
    GamepadFixture f("ui_gamepad_book_find_test");
    f.run(kBookStub);
    f.s->frames(245);
    REQUIRE(f.drawn_now("Spell Book") == "yes");

    // X on a page spell picks it up to move (the stock right click); X on another slot swaps the two
    f.focus("##s");
    CHECK(f.drawn_now("Move") == "yes");
    f.press("x");
    CHECK(f.run("return tostring(swapSlot)") == "0");
    CHECK(f.drawn_now("Put back") == "yes");
    f.focus("##s", 2);
    f.press("x");
    CHECK(f.run("return table.concat(swaps, ',')") == "0,1");
    // X on a gem still forgets
    f.focus("##g");
    CHECK(f.drawn_now("Forget") == "yes");

    // LT: the Find page, every spell with the focused one's details
    f.press("lt");
    CHECK(f.drawn_now("Find Spells") == "yes");
    CHECK(f.drawn_now("Greater Healing") == "yes");
    CHECK(f.drawn_now("4 of 4 spells shown") == "yes");
    CHECK(f.drawn_now("Desc200") == "yes"); // sorted by level: Courage first, focused
    f.press("y");
    CHECK(f.run("return tostring(shownSpell)") == "200");

    // the search, on the keys: "heal" leaves the two heals
    f.click("##fsearch");
    f.type("heal");
    CHECK(f.drawn_now("2 of 4 spells shown") == "yes");
    CHECK(f.drawn_now("Strike") == "no");
    // the level: up to the character's level (20) leaves Minor Healing
    f.click("##flevel");
    CHECK(f.drawn_now("1 of 4 spells shown") == "yes");
    CHECK(f.drawn_now("Greater Healing") == "no");
    // Clear, then the category list: Direct Damage (its count drawn) leaves Strike
    f.click("##fclear");
    CHECK(f.drawn_now("4 of 4 spells shown") == "yes");
    f.click("##fcat");
    CHECK(f.drawn_now("All categories") == "yes");
    CHECK(f.drawn_now("Direct Damage") == "yes");
    f.focus("##row", 2); // All, Direct Damage, its Magic, Heals, ... (sorted): row 2 is Direct Damage
    f.press_a();
    CHECK(f.drawn_now("1 of 4 spells shown") == "yes");
    CHECK(f.drawn_now("Strike") == "yes");

    // A on Strike: the gems to memorize into; gem 1 holds Courage, gem 2 is empty
    f.focus("##row");
    f.press_a();
    CHECK(f.drawn_now("Memorize Strike into") == "yes");
    f.focus("##row");
    f.press_a();
    CHECK(f.run("return #memorized") == "0"); // gem 1 is not empty
    CHECK(f.drawn_now("forget it first") == "yes");
    f.focus("##row", 2);
    f.press_a();
    CHECK(f.run("return table.concat(memorized, ',')") == "2:1");

    // X moves it in the book from here too; B goes back to the pages, then closes the book
    f.focus("##row");
    f.press("x");
    CHECK(f.run("return swaps[#swaps]") == "2");
    f.press("b");
    CHECK(f.drawn_now("Pages 1 - 2") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the spell book asks before RS deletes a spell, on the pages and in Find") {
    GamepadFixture f("ui_gamepad_book_delete_test");
    f.run(kBookStub);
    f.run(R"lua(
bookHidden = false
local shown = hs.WindowShown
hs.WindowShown = function(win, ...)
  if win == 'SpellBookWnd' and bookHidden then shown(win) return false end
  return shown(win, ...)
end
)lua");
    f.s->frames(245);
    REQUIRE(f.drawn_now("Spell Book") == "yes");

    // RS on a page spell asks first; Cancel has the focus, so A sends nothing
    f.focus("##s");
    CHECK(f.drawn_now("Delete (press)") == "yes");
    f.press("rs");
    CHECK(f.drawn_now("Delete Courage from your spell book?") == "yes");
    CHECK(f.drawn_now("It stays in gem 1") == "yes");
    CHECK(f.run("return tostring(#deletes)") == "0");
    f.press_a();
    CHECK(f.run("return tostring(#deletes)") == "0");
    CHECK(f.drawn_now("Delete Courage from your spell book?") == "no");

    // a question left open when the book is hidden is dropped when it shows again
    f.focus("##s");
    f.press("rs");
    CHECK(f.drawn_now("Delete Courage from your spell book?") == "yes");
    f.run("bookHidden = true");
    f.s->frames(3);
    f.run("bookHidden = false");
    f.s->frames(20); // (the reopened window's pad settling time passes)
    CHECK(f.drawn_now("Delete Courage from your spell book?") == "no");
    CHECK(f.run("return tostring(#deletes)") == "0");

    // yes sends the spell's book slot and id; B on the next question cancels it and leaves the book open
    f.focus("##s");
    f.press("rs");
    f.click("##confirmyes");
    CHECK(f.run("return table.concat(deletes, ',')") == "0:200");
    f.focus("##s");
    f.press("rs");
    f.press("b");
    CHECK(f.run("return table.concat(deletes, ',')") == "0:200");
    CHECK(f.drawn_now("Delete Courage from your spell book?") == "no");
    CHECK(f.drawn_now("Spell Book") == "yes");
    // a gem has no slot to delete from, so its hints leave Delete out
    f.focus("##g");
    CHECK(f.drawn_now("Delete (press)") == "no");

    // Find: RS on the focused row deletes that spell's slot and id; a spell that cannot be deleted asks nothing
    f.press("lt");
    REQUIRE(f.drawn_now("Find Spells") == "yes");
    f.focus("##row", 4); // Greater Healing, slot 3 (id 203)
    CHECK(f.drawn_now("Delete (press)") == "yes");
    f.press("rs");
    CHECK(f.drawn_now("Delete Greater Healing from your spell book?") == "yes");
    f.click("##confirmyes");
    CHECK(f.run("return table.concat(deletes, ',')") == "0:200,3:203");
    f.focus("##row", 2); // Minor Healing (201) cannot be deleted
    f.press("rs");
    CHECK(f.drawn_now("Delete Minor Healing from your spell book?") == "no");
    CHECK(f.run("return table.concat(deletes, ',')") == "0:200,3:203");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

namespace {

// The AA window as the game would answer: four abilities on two tabs (ModernList: title, cur/max, cost, category,
// tab, era, activated, expansion), the selection following hs.ListClick, Hand of Piety greyed (not trainable).
constexpr const char* kAAStub = R"lua(
aaClicks, aaChildClicks, aaSel, trainAll = {}, {}, nil, false
local AA_ROWS = {
  { "Innate Strength", "0/5", "1", "Statistics", "1", "Classic", "0", "1" },
  { "Mass Group Buff", "1/1", "", "Spells", "1", "Luclin", "1", "3" },
  { "Fury of Magic", "2/3", "4", "Spells", "3", "Planes of Power", "0", "4" },
  { "Hand of Piety", "0/1", "9", "Healing", "3", "Luclin", "1", "3" },
}
local shown, text, list, row, info, click, state, child, clickChild = hs.WindowShown, hs.WindowText, hs.WindowList,
  hs.ListRow, hs.ListInfo, hs.ListClick, hs.ChildState, hs.ChildShown, hs.ClickChild
hs.WindowShown = function(win)
  if win == "AAWindow" then
    shown(win)
    return true
  end
  return shown(win)
end
hs.WindowList = function(win, id)
  if win == "AAWindow" and id == "ModernList" then
    local out = {}
    for i, r in ipairs(AA_ROWS) do out[i] = { table.unpack(r) } end
    return out
  end
  return list(win, id)
end
hs.ListRow = function(win, id, r)
  if win == "AAWindow" and id == "ModernList" then
    local t = AA_ROWS[r + 1]
    if not t then return nil end
    local grey = r == 3 and 0.75 or 1
    return { table.unpack(t) }, grey, grey, grey
  end
  return row(win, id, r)
end
hs.ListInfo = function(win, id)
  if win == "AAWindow" and id == "ModernList" then return #AA_ROWS, 8, aaSel or -1 end
  return info(win, id)
end
hs.ListClick = function(win, id, r, b)
  if win == "AAWindow" then
    aaClicks[#aaClicks + 1] = id .. ":" .. r
    aaSel = r
    return true
  end
  return click(win, id, r, b)
end
hs.WindowText = function(win, id)
  if win == "AAWindow" then
    local t = aaSel and AA_ROWS[aaSel + 1]
    if id == "ModernSelected" then
      if not t then return "" end
      local cur, max = t[2]:match("(%d+)/(%d+)")
      return table.concat({ 100 + aaSel, t[1], cur, max, t[3] }, "\t")
    end
    if id == "ModernLevel" then return t and "51" or "" end
    if id == "ModernPrereqs" then
      if aaSel == 2 then return "Innate Strength\t2\t0\nMass Group Buff\t1\t1" end
      return ""
    end
    if id == "ModernReuse" then return (t and t[7] == "1") and "900\t0" or "" end
    if id == "Description" then return t and ("About" .. aaSel) or "" end
    if id == "CurrentCount" then return "12" end
    if id == "ExpCount" then return "50%" end
    return ""
  end
  return text(win, id)
end
hs.ChildState = function(win, id)
  if win == "AAWindow" then
    if id == "TrainAllButton" then return true, trainAll end
    if id == "TrainButton" then return aaSel ~= 3 end
    if id == "ModernLevel" then return true, false end
    if id == "CanPurchaseFilter" then return true, false end
    return true
  end
  return state(win, id)
end
hs.ChildShown = function(win, id)
  if win == "AAWindow" then return id ~= "MonsterLabel" end
  return child(win, id)
end
hs.ClickChild = function(win, id, b)
  if win == "AAWindow" then
    aaChildClicks[#aaChildClicks + 1] = id
    if id == "TrainAllButton" then trainAll = not trainAll end
    return true
  end
  return clickChild(win, id, b)
end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): LB on a memorized gem puts it on a hot button through the slot picker") {
    GamepadFixture f("ui_gamepad_book_gem_hotbutton_test");
    f.run(kBookStub);
    f.run(R"lua(
holding, pickedUp, pageTurns = false, {}, 0
hs.HoldingButton = function() return holding end
hs.PickUp = function(win, child)
  pickedUp[#pickedUp + 1] = win .. ':' .. child
  holding = true
  return true
end
local clickChild = hs.ClickChild
hs.ClickChild = function(win, child, ...)
  if win == 'SpellBookWnd' and child == 'SBW_PageDown_Button' then pageTurns = pageTurns + 1 end
  if clickChild then return clickChild(win, child, ...) end
end
)lua");
    f.s->frames(245);
    REQUIRE(f.drawn_now("Spell Book") == "yes");

    // gem 1 holds Courage: the hints offer it, and LB picks the gem's hotbutton up for the slot picker
    f.focus("##g");
    CHECK(f.drawn_now("Hot button") == "yes");
    CHECK(f.drawn_now("Cast") == "yes");
    f.press("lb");
    CHECK(f.run("return table.concat(pickedUp, ',')") == "CastSpellWnd:CSPW_Spell0");
    CHECK(f.run("return GPSTATE.assign and GPSTATE.assign.from or ''") == "Spell Book");
    CHECK(f.run("return tostring(pageTurns)") == "0"); // (LB on a gem does not also turn the page)
    f.run("GPSTATE.assign, holding, pickedUp = nil, false, {}");
    f.s->frames(3);

    // gem 2 is empty: LB turns the page as elsewhere in the book, nothing is picked up
    f.focus("##g", 2);
    CHECK(f.drawn_now("Hot button") == "no");
    f.press("lb");
    CHECK(f.run("return tostring(#pickedUp)") == "0");
    CHECK(f.run("return tostring(GPSTATE.assign == nil)") == "true");
    CHECK(f.run("return tostring(pageTurns)") == "1");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the AA window lists every tab, filters, shows the requirements and trains all ranks") {
    GamepadFixture f("ui_gamepad_aa_test");
    f.run(kAAStub);
    f.s->frames(245);
    REQUIRE(f.drawn_now("Alternate Advancement") == "yes");

    // one list over the tabs, with the era column
    CHECK(f.drawn_now("Innate Strength") == "yes");
    CHECK(f.drawn_now("Fury of Magic") == "yes");
    CHECK(f.drawn_now("Planes of Power") == "yes");
    // (sorted by name, as the modern pack's list starts: Fury, Hand, Innate, Mass)
    // the focus selects the row in the game's list: the details show its level and description
    f.focus("##row", 3);
    CHECK(f.run("return aaClicks[#aaClicks]") == "ModernList:0");
    CHECK(f.drawn_now("About0") == "yes");
    CHECK(f.drawn_now("51") == "yes");
    // Fury of Magic: the abilities it needs, one held and one not
    f.focus("##row");
    CHECK(f.run("return aaClicks[#aaClicks]") == "ModernList:2");
    CHECK(f.drawn_now("Requires") == "yes");
    CHECK(f.drawn_now("rank 2") == "yes");

    // A trains (the stock button); RT: Train all ranks
    f.press_a();
    CHECK(f.run("return aaChildClicks[#aaChildClicks]") == "TrainButton");
    f.press("rt");
    CHECK(f.run("return tostring(trainAll)") == "true");
    CHECK(f.drawn_now("All ranks: on") == "yes");

    // RB: the General tab alone; the search and the category filter
    f.press("rb");
    CHECK(f.drawn_now("Fury of Magic") == "no");
    CHECK(f.drawn_now("Innate Strength") == "yes");
    f.press("lb");
    f.click("##aasearch");
    f.type("hand");
    CHECK(f.drawn_now("Hand of Piety") == "yes");
    CHECK(f.drawn_now("Innate Strength") == "no");
    f.click("##aaclear");
    f.click("##aacat");
    CHECK(f.drawn_now("All categories") == "yes");
    f.focus("##row", 3); // All, Healing, Spells, Statistics
    f.press_a();
    CHECK(f.drawn_now("Mass Group Buff") == "yes");
    // (not Innate Strength: Fury of Magic, first by name and so focused, lists it among the abilities it needs)
    CHECK(f.drawn_now("Hand of Piety") == "no");
    // Show: owned only leaves those with a rank
    f.click("##aaclear");
    f.click("##aaview");
    CHECK(f.drawn_now("Fury of Magic") == "yes");
    CHECK(f.drawn_now("Hand of Piety") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the AA window sorts as the modern pack's column heads do (aa.sort)") {
    GamepadFixture f("ui_gamepad_aa_sort_test");
    f.run(kAAStub);
    f.run(R"lua(
function inOrder(...)
  local last = 0
  for _, text in ipairs({ ... }) do
    local at = 0
    for i, t in ipairs(drawn) do
      if t:find(text, 1, true) then at = i break end
    end
    if at == 0 or at < last then return 'no' end
    last = at
  end
  return 'yes'
end
)lua");
    f.s->frames(245);
    auto order = [&](const char* check) {
        f.run("drawn = {}");
        f.s->frames(1);
        return f.run(std::string("return ") + check);
    };
    // by name, A to Z, to start with
    CHECK(order("inOrder('Fury of Magic', 'Hand of Piety', 'Innate Strength', 'Mass Group Buff')") == "yes");
    CHECK(f.drawn_now("Name, A to Z") == "yes");
    // Sort steps to Z to A, saved as the modern pack's value
    f.click("##aasort");
    CHECK(f.run("return ui.GetSetting('aa.sort') or ''") == "name:desc");
    CHECK(order("inOrder('Mass Group Buff', 'Innate Strength', 'Hand of Piety', 'Fury of Magic')") == "yes");
    // a value the modern pack's heads set: the next rank's cost, lowest first, maxed as the dearest
    f.run("ui.SetSetting('aa.sort', 'cost:asc')");
    CHECK(order("inOrder('Innate Strength', 'Fury of Magic', 'Hand of Piety', 'Mass Group Buff')") == "yes");
    CHECK(f.drawn_now("Cost, lowest first") == "yes");
    // the era, newest first; a tie (Luclin) by name
    f.run("ui.SetSetting('aa.sort', 'era:desc')");
    CHECK(order("inOrder('Fury of Magic', 'Hand of Piety', 'Mass Group Buff', 'Innate Strength')") == "yes");
    // the focus still selects the game's row under the order
    f.focus("##row");
    CHECK(f.run("return aaClicks[#aaClicks]") == "ModernList:2");
    // an unknown value: by name
    f.run("ui.SetSetting('aa.sort', 'bogus')");
    CHECK(order("inOrder('Fury of Magic', 'Hand of Piety', 'Innate Strength', 'Mass Group Buff')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

namespace {

// The Ability Book as the game would answer: an AA, a combat ability and a skill, the AA on the autoskill list.
constexpr const char* kAbilityBookStub = R"lua(
abShown, used, favs, autos, moves, rules, enables, shows = false, {}, {}, {}, {}, {}, {}, {}
autoOn, autoList = false, { { key = "aa:1", endurance = 0, mana = 0, targetHp = 0, targetHpAbove = 0, selfHp = 0,
  when = "fighting", keepBuff = false }, { key = "skill:8", endurance = 0, mana = 0, targetHp = 0, targetHpAbove = 0,
  selfHp = 0, when = "fighting", keepBuff = false } }
local shown, show = hs.WindowShown, hs.ShowWindow
hs.WindowShown = function(win)
  if win == "AbilityBookWnd" then
    shown(win)
    return abShown
  end
  if win == "CombatAbilityWnd" then
    shown(win)
    return cawShown == true
  end
  return shown(win)
end
hs.ShowWindow = function(win, on)
  if win == "AbilityBookWnd" or win == "CombatAbilityWnd" then
    shows[#shows + 1] = win .. ":" .. tostring(on)
    if win == "AbilityBookWnd" then abShown = on else cawShown = on end
    return
  end
  return show(win, on)
end
local function ability(key, kind, name, desc, timer, reuse, remaining, fav)
  return { key = key, kind = kind, id = 1, name = name, icon = -1, spell = 0, classes = 0, level = 10, rank = 1,
    maxRank = 1, endurance = kind == "disc" and 50 or 0, mana = 0, timerKind = kind, timer = timer, reuse = reuse,
    remaining = remaining, ready = remaining <= 0, description = desc, combat = kind == "skill", autoable = true,
    beneficial = kind == "aa", buff = kind == "aa", buffOn = false, favorite = fav }
end
hs.AbilityBook = function()
  return { ability("aa:1", "aa", "Rampage", "Hits everything near you", 5, 600, 0, false),
    ability("disc:3", "disc", "Defensive Discipline", "", 2, 1200, 300, true),
    ability("skill:8", "skill", "Kick", "A swift kick", -1, 6, 0, false) }
end
hs.AbilityBookState = function()
  local list = {}
  for i, r in ipairs(autoList) do
    list[i] = {}
    for k, v in pairs(r) do list[i][k] = v end
  end
  return { classes = { { id = 1, name = "Warrior" } }, autoskill = { on = autoOn, allowed = true, held = false, list = list } }
end
hs.AbilityBookUse = function(key) used[#used + 1] = key return true end
hs.AbilityBookFavorite = function(key, on) favs[#favs + 1] = key .. ":" .. tostring(on) end
hs.AbilityBookAutoskill = function(key, on) autos[#autos + 1] = key .. ":" .. tostring(on) end
hs.AbilityBookAutoskillMove = function(key, d) moves[#moves + 1] = key .. ":" .. d end
hs.AbilityBookAutoskillRule = function(key, e, m, th, ta, s, when, keep)
  rules[#rules + 1] = table.concat({ key, e, m, th, ta, s, when, tostring(keep) }, ",")
  for _, r in ipairs(autoList) do
    if r.key == key then
      r.endurance, r.mana, r.targetHp, r.targetHpAbove, r.selfHp, r.when, r.keepBuff = e, m, th, ta, s, when, keep
    end
  end
end
hs.AbilityBookAutoskillEnable = function(on) enables[#enables + 1] = tostring(on) autoOn = on end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): the Ability Book lists, uses and filters abilities and sets Autoskill's list") {
    GamepadFixture f("ui_gamepad_ability_book_test");
    f.run(kAbilityBookStub);
    f.s->frames(245);
    CHECK(f.s->api.replaces("AbilityBookWnd")); // (the EQ menu offers the Ability Book, and /abilitybook opens it)

    // RT in Combat Abilities opens it
    f.run("cawShown = true");
    f.s->frames(5);
    f.press("rt");
    CHECK(f.run("return table.concat(shows, ',')") == "AbilityBookWnd:true");
    f.run("cawShown = false");
    f.s->frames(5);
    CHECK(f.drawn_now("Ability Book") == "yes");

    // the list, with the focused ability's details; A uses it, Y makes it a favourite, RT puts it on autoskill
    CHECK(f.drawn_now("Defensive Discipline") == "yes");
    CHECK(f.drawn_now("Kick") == "yes");
    f.focus("##row"); // sorted by name: Defensive Discipline, Kick, Rampage
    CHECK(f.drawn_now("50 end") == "yes");
    f.press_a();
    CHECK(f.run("return table.concat(used, ',')") == "disc:3");
    f.press("y");
    CHECK(f.run("return table.concat(favs, ',')") == "disc:3:false");
    f.press("rt");
    CHECK(f.run("return table.concat(autos, ',')") == "disc:3:true");
    f.focus("##row", 3);
    CHECK(f.drawn_now("Hits everything near you") == "no"); // (words drawn one by one)
    CHECK(f.drawn_now("near") == "yes");

    // the search on the keys (a name or the description), and the kind filter
    f.s->frames(200); // (the last word, naming the discipline, gone)
    f.click("##absearch");
    f.type("kick");
    CHECK(f.drawn_now("Rampage") == "no");
    CHECK(f.drawn_now("Kick") == "yes");
    f.click("##abclear");
    f.click("##abkind"); // All -> AAs
    CHECK(f.drawn_now("Rampage") == "yes");
    CHECK(f.drawn_now("Kick") == "no");
    f.click("##abclear");
    f.click("##abready"); // the discipline's reuse runs: not ready
    CHECK(f.drawn_now("Defensive Discipline") == "no");
    f.click("##abclear");

    // RB: Autoskill. The switch; X / Y move an entry; A sets its conditions (left / right); RT takes it off
    f.press("rb");
    CHECK(f.drawn_now("Autoskill: Off") == "yes");
    CHECK(f.drawn_now("While you fight") == "yes");
    f.click("##abswitch");
    CHECK(f.run("return table.concat(enables, ',')") == "true");
    f.focus("##row", 2);
    f.press("x");
    CHECK(f.run("return table.concat(moves, ',')") == "skill:8:-1");
    f.focus("##row");
    f.press("y");
    CHECK(f.run("return moves[#moves]") == "aa:1:1");
    f.focus("##row");
    f.press_a();
    CHECK(f.drawn_now("Only when its buff has worn off") == "yes"); // Rampage leaves a buff
    f.focus("##row"); // Use it: While you fight -> Any time (Rampage is beneficial)
    f.press("right");
    CHECK(f.run("return rules[#rules]") == "aa:1,0,0,0,0,0,always,false");
    f.focus("##row", 3); // Endurance at least: 5%
    f.press("right");
    CHECK(f.run("return rules[#rules]") == "aa:1,5,0,0,0,0,always,false");
    f.press("b");
    CHECK(f.drawn_now("Autoskill: On") == "yes");
    f.focus("##row");
    f.press("rt");
    CHECK(f.run("return autos[#autos]") == "aa:1:false");
    // B closes it
    f.press("b");
    CHECK(f.run("return shows[#shows]") == "AbilityBookWnd:false");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

namespace {

// The Skills and Titles windows' lists as the game would answer.
constexpr const char* kListsStub = R"lua(
listClicks, skillsShown, titlesShown = {}, false, false
local LISTS = {
  SkillList = { { "1H Blunt", "Master", "200/200" }, { "Bash", "Expert", "150/175" }, { "Kick", "Expert", "140/175" },
    { "Swimming", "Adept", "100/200" } },
  Title_AvailableTitles = { { "Baron" }, { "Sir" }, { "Grand Master" } },
  Title_AvailableSuffixes = { { "the Brave" }, { "of the Grove" } },
}
local shown, info, row, list, click = hs.WindowShown, hs.ListInfo, hs.ListRow, hs.WindowList, hs.ListClick
hs.WindowShown = function(win)
  if win == "SkillsWindow" then shown(win) return skillsShown end
  if win == "TitleWnd" then shown(win) return titlesShown end
  return shown(win)
end
hs.ListInfo = function(win, id)
  if LISTS[id] then return #LISTS[id], 1, -1 end
  return info(win, id)
end
hs.ListRow = function(win, id, r)
  if LISTS[id] then
    local t = LISTS[id][r + 1]
    return t and { table.unpack(t) } or nil
  end
  return row(win, id, r)
end
hs.WindowList = function(win, id)
  if LISTS[id] then
    local out = {}
    for i, t in ipairs(LISTS[id]) do out[i] = { table.unpack(t) } end
    return out
  end
  return list(win, id)
end
hs.ListClick = function(win, id, r, b)
  if LISTS[id] then listClicks[#listClicks + 1] = id .. ":" .. r return true end
  return click(win, id, r, b)
end
)lua";

} // namespace

TEST_CASE("UI packs (gamepad): Skills and Titles search their lists by name on the on-screen keys") {
    GamepadFixture f("ui_gamepad_skills_titles_search_test");
    f.run(kListsStub);
    f.s->frames(245);

    // Skills: "ki" leaves Kick; A on it selects the stock row (row 2)
    f.run("skillsShown = true");
    f.s->frames(5);
    CHECK(f.drawn_now("Swimming") == "yes");
    f.click("##skillsearch");
    f.type("ki");
    CHECK(f.drawn_now("Swimming") == "no");
    CHECK(f.drawn_now("Kick") == "yes");
    CHECK(f.drawn_now("1 of 4 skills and languages") == "yes");
    f.focus("##row");
    f.press_a();
    CHECK(f.run("return listClicks[#listClicks]") == "SkillList:2");
    f.run("skillsShown = false");
    f.s->frames(5);

    // Titles: "gr" leaves Grand Master among the titles and of the Grove among the suffixes
    f.run("titlesShown = true");
    f.s->frames(5);
    CHECK(f.drawn_now("Baron") == "yes");
    f.click("##titlesearch");
    f.type("gr");
    CHECK(f.drawn_now("Baron") == "no");
    CHECK(f.drawn_now("Grand Master") == "yes");
    CHECK(f.drawn_now("Titles (1 of 3)") == "yes");
    f.focus("##row");
    f.press_a();
    CHECK(f.run("return listClicks[#listClicks]") == "Title_AvailableTitles:2");
    f.press("rb");
    CHECK(f.drawn_now("of the Grove") == "yes");
    CHECK(f.drawn_now("the Brave") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the spell book's Find page, the Ability Book and the AA window allocate little a frame") {
    GamepadFixture f("ui_gamepad_books_alloc_test");
    f.run(kBookStub);
    f.run(kAAStub);
    f.run(kAbilityBookStub);
    f.run("hs.WindowShown = (function(shown) return function(win) "
          "if win == 'SpellBookWnd' then shown(win) return bookOpen == true end "
          "if win == 'AAWindow' then shown(win) return aaOpen == true end return shown(win) end end)(hs.WindowShown)");
    f.s->frames(245);
    const std::size_t hud = f.per_frame();
    f.run("bookOpen = true");
    f.s->frames(5);
    f.press("lt");
    REQUIRE(f.drawn_now("Find Spells") == "yes");
    const std::size_t find = f.per_frame();
    f.run("bookOpen = false; aaOpen = true");
    f.s->frames(5);
    REQUIRE(f.drawn_now("Fury of Magic") == "yes");
    const std::size_t aa = f.per_frame();
    f.run("aaOpen = false; abShown = true");
    f.s->frames(5);
    REQUIRE(f.drawn_now("Defensive Discipline") == "yes");
    const std::size_t abilities = f.per_frame();
    f.press("rb");
    REQUIRE(f.drawn_now("Autoskill: Off") == "yes");
    const std::size_t autoskill = f.per_frame();
    INFO("Lua bytes per frame: HUD " << hud << ", Find " << find << ", AA " << aa << ", Ability Book " << abilities
                                        << ", Autoskill " << autoskill);
    // (measured over this HUD: about 1070 bytes a frame for Find, 770 for AA, 840 for the Ability Book and 960 for its
    // Autoskill page, the stand-in answers' own tables and the windows' quarter-second re-reads included)
    CHECK(find < hud + 2500);
    CHECK(aa < hud + 2500);
    CHECK(abilities < hud + 2500);
    CHECK(autoskill < hud + 2500);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
