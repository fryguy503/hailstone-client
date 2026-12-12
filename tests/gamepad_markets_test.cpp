// The gamepad pack's market windows (ui/gamepad/merchant.lua, bazaar.lua, barter.lua, pointmerchant.lua,
// guildbank.lua, tribute.lua, tradeskill.lua, trophy.lua, itemdisplay.lua, marketplace.lua, potionbelt.lua): the
// shared sort and filter bar (lib/markets.lua's M.view) and the controls the modern pack had alone, driven with a
// stand-in pad in menu mode over stand-in stock windows.
#include <doctest/doctest.h>

#include "ui_pack_session.h"

namespace {

// The pad as hs.gamepad gives it: menu mode, `padPress` the button down this frame. Text the pack draws is kept in
// `drawn` (one string per call), and a button a test wants focused is focused as it is drawn (`focusId`).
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
      ui.SetNavCursorVisible(true) -- (as the pad's own moves show it: A then presses, not just shows the cursor)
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
-- 'yes' when the texts were first drawn in this order (each drawn)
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
)lua";

// Stand-in stock windows: stock.shown[window] shows one; its lists (stock.lists["win.list"] = { rows = { texts... },
// selected }), texts, check states, hidden children and tooltips are the tables below; clicks are recorded.
constexpr const char* kStockStub = R"lua(
stock = { shown = {}, lists = {}, texts = {}, checked = {}, hidden = {}, tips = {}, money = { 5, 0, 0, 0 } }
clicks = {}
heldItem = nil
local shown, info, row, lclick, click, text, setText, state, cshown, tip, money, item =
  hs.WindowShown, hs.ListInfo, hs.ListRow, hs.ListClick, hs.ClickChild, hs.WindowText, hs.SetWindowText,
  hs.ChildState, hs.ChildShown, hs.ChildTooltip, hs.Money, hs.Item
hs.WindowShown = function(w)
  local r = shown(w) -- (counts the window as the pack's, as the real call does)
  if stock.shown[w] then return true end
  return r
end
hs.ListInfo = function(w, id, ...)
  local l = stock.lists[w .. "." .. id]
  if l then return #l.rows, 0, l.selected or -1 end
  return info(w, id, ...)
end
hs.ListRow = function(w, id, r, ...)
  local l = stock.lists[w .. "." .. id]
  if l then return l.rows[r + 1] end
  return row(w, id, r, ...)
end
hs.ListClick = function(w, id, r, b, col)
  local l = stock.lists[w .. "." .. id]
  if l then
    clicks[#clicks + 1] = w .. ":" .. id .. ":" .. r .. ":" .. b
    if b == "left" then l.selected = r end
    return true
  end
  return lclick(w, id, r, b, col)
end
hs.ClickChild = function(w, id, b, ...)
  if stock.shown[w] then
    clicks[#clicks + 1] = w .. ":" .. id .. ":" .. tostring(b)
    local key = w .. "." .. id
    if stock.checked[key] ~= nil and b == "left" then stock.checked[key] = not stock.checked[key] end
    return true
  end
  return click(w, id, b, ...)
end
hs.WindowText = function(w, id)
  local t = stock.texts[w .. "." .. id]
  if t then return t end
  if stock.shown[w] then return "" end
  return text(w, id)
end
hs.SetWindowText = function(w, id, t)
  if stock.shown[w] then
    stock.texts[w .. "." .. id] = t
    return true
  end
  return setText(w, id, t)
end
hs.ChildState = function(w, id)
  if stock.shown[w] then return true, stock.checked[w .. "." .. id] end
  return state(w, id)
end
hs.ChildShown = function(w, id)
  if stock.shown[w] then return not stock.hidden[w .. "." .. id] end
  return cshown(w, id)
end
hs.ChildTooltip = function(w, id)
  local t = stock.tips[w .. "." .. id]
  if t then return t end
  if stock.shown[w] then return "" end
  return tip(w, id)
end
hs.Money = function() return stock.money[1], stock.money[2], stock.money[3], stock.money[4] end
hs.Item = function(slot, bag)
  if slot == 33 and bag == nil then return heldItem end
  return item(slot, bag)
end
function clicked(text)
  for _, c in ipairs(clicks) do
    if c == text then return 'yes' end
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
        run(kStockStub);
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
    std::string run(const std::string& code) { return run(code.c_str()); }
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
    // Focuses the button `id` (its nth of the frame) and presses A on it.
    void a_on(const char* id, int nth = 1) {
        run(std::string("focusId, focusNth = '") + id + "', " + std::to_string(nth));
        s->frames(3);
        press_a();
    }
    // One frame drawn afresh, then `check` (Lua returning 'yes' / 'no') over what it drew.
    std::string after_frame(const std::string& check) {
        run("drawn = {}");
        s->frames(1);
        return run("return " + check);
    }
    std::string drawn_now(const char* text) { return after_frame(std::string("wasDrawn([[") + text + "]])"); }
};

} // namespace

TEST_CASE("UI packs (gamepad): the merchant's goods search, sort and Affordable only, and A buys the right row") {
    GamepadFixture f("ui_gamepad_merchant_view_test");
    // name (2), in stock (3), pp gp sp cp (4..7), level (8); you hold 5pp
    f.run(R"lua(
stock.shown.MerchantWnd = true
stock.lists["MerchantWnd.ItemList"] = { rows = {
  { "", "Mug of Ale", "20", "2", "0", "0", "0", "1" },
  { "", "Zesty Bun", "", "0", "0", "1", "5", "1" },
  { "", "Iron Sword", "1", "100", "0", "0", "0", "10" } } }
)lua");
    f.s->frames(240);
    CHECK(f.after_frame("inOrder('Mug of Ale', 'Zesty Bun', 'Iron Sword')") == "yes"); // the merchant's own order
    CHECK(f.drawn_now("List order") == "yes");

    // Sort: A steps through the orders
    f.a_on("##vsortmerchant");
    CHECK(f.after_frame("inOrder('Iron Sword', 'Mug of Ale', 'Zesty Bun')") == "yes"); // Name
    f.a_on("##vsortmerchant");
    CHECK(f.after_frame("inOrder('Zesty Bun', 'Mug of Ale', 'Iron Sword')") == "yes"); // Price: lowest
    f.a_on("##vsortmerchant");
    CHECK(f.after_frame("inOrder('Iron Sword', 'Mug of Ale', 'Zesty Bun')") == "yes"); // Price: highest

    // Affordable only: the sword (100pp) goes with 5pp held
    f.a_on("##vtogglemerchant1");
    CHECK(f.drawn_now("Iron Sword") == "no");
    CHECK(f.drawn_now("Mug of Ale") == "yes");
    f.run("stock.money = { 200, 0, 0, 0 }");
    f.s->frames(2);
    CHECK(f.drawn_now("Iron Sword") == "yes"); // (the purse changed: the view is made again)
    f.run("stock.money = { 5, 0, 0, 0 }");

    // Search: the keyboard takes the goods' place; "z" leaves the bun alone
    f.a_on("##vsearchmerchant");
    CHECK(f.drawn_now("Show only the goods named") == "yes");
    f.a_on("##kb4_1"); // z
    f.a_on("##kbok");
    CHECK(f.drawn_now("Mug of Ale") == "no");
    CHECK(f.drawn_now("Zesty Bun") == "yes");

    // A on the row shown buys the merchant's row 1 (the bun), not the first row
    f.run("clicks = {}");
    f.a_on("##row");
    f.s->frames(2);
    CHECK(f.run("return clicked('MerchantWnd:ItemList:1:left')") == "yes");
    CHECK(f.run("return clicked('MerchantWnd:MW_Buy_Button:left')") == "yes");
    CHECK(f.run("return clicked('MerchantWnd:ItemList:0:left')") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): point merchants, the guild bank, barter and tribute share the sort and filter bar") {
    GamepadFixture f("ui_gamepad_market_bars_test");
    f.run(R"lua(
stock.shown.PointMerchantWnd = true
stock.lists["PointMerchantWnd.PointMerchant_ItemList"] = { rows = {
  { "Cheap Charm", "10" }, { "Dear Mask", "5,000" }, { "Bronze Ring", "300" } } }
stock.texts["PointMerchantWnd.PointMerchant_PointsAvailableValue"] = "400"
)lua");
    f.s->frames(240);
    CHECK(f.after_frame("inOrder('Cheap Charm', 'Dear Mask', 'Bronze Ring')") == "yes");
    f.a_on("##vsortPoint Merchant", 1);
    f.a_on("##vsortPoint Merchant", 1);
    CHECK(f.after_frame("inOrder('Cheap Charm', 'Bronze Ring', 'Dear Mask')") == "yes"); // Cost: lowest
    f.a_on("##vtogglePoint Merchant1");
    CHECK(f.drawn_now("Dear Mask") == "no"); // 5,000 above the 400 held
    CHECK(f.drawn_now("Bronze Ring") == "yes");
    f.run("stock.shown.PointMerchantWnd = false");

    // the guild bank: Most first
    f.run(R"lua(
stock.shown.GuildBankWnd = true
stock.lists["GuildBankWnd.ItemList"] = { rows = {
  { "", "Arrow", "5", "Public" }, { "", "Bone Chip", "80", "Banker only" }, { "", "Cloth Cap", "1", "Public" } } }
)lua");
    f.s->frames(30);
    f.a_on("##vsortguildbank");
    f.a_on("##vsortguildbank");
    CHECK(f.after_frame("inOrder('Bone Chip', 'Arrow', 'Cloth Cap')") == "yes");
    f.run("stock.shown.GuildBankWnd = false");

    // a buyer's buy lines: Pays most first (the list's price text)
    f.run(R"lua(
stock.shown.BarterMerchantWnd = true
stock.lists["BarterMerchantWnd.BuyLineList"] = { rows = {
  { "", "Wolf Pelt", "10", "2p" }, { "", "Bear Pelt", "4", "9p 5g" }, { "", "Rat Whisker", "50", "3c" } } }
)lua");
    f.s->frames(30);
    f.a_on("##vsortbartermerchant");
    CHECK(f.after_frame("inOrder('Bear Pelt', 'Wolf Pelt', 'Rat Whisker')") == "yes");
    f.run("stock.shown.BarterMerchantWnd = false");

    // the tribute master's available benefits: Cost: lowest
    f.run(R"lua(
stock.shown.TributeMasterWnd = true
stock.lists["TributeMasterWnd.TMW_AvailableBenefitList"] = { rows = {
  { "Strength", "900", "30" }, { "Agility", "50", "10" }, { "Mana", "300", "20" } } }
)lua");
    f.s->frames(30);
    f.a_on("##vsorttributemaster");
    f.a_on("##vsorttributemaster");
    CHECK(f.after_frame("inOrder('Agility', 'Mana', 'Strength')") == "yes");
    // and its search
    f.a_on("##vsearchtributemaster");
    f.a_on("##kb3_1"); // a
    f.a_on("##kb4_6"); // n
    f.a_on("##kbok");
    CHECK(f.drawn_now("Strength") == "no");
    CHECK(f.drawn_now("Mana") == "yes");
    CHECK(f.drawn_now("Agility") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the barter buyer's pages sort their lists as the modern pack's columns do") {
    GamepadFixture f("ui_gamepad_barter_buyer_sort_test");
    f.run(R"lua(
stock.shown.BarterWnd = true
stock.lists["BarterWnd.ItemSearchList"] = { rows = { { "", "Wolf Pelt" }, { "", "Bear Pelt" }, { "", "Cat Tail" } } }
stock.lists["BarterWnd.InventoryList"] = { rows = { { "", "Ruby", "2" }, { "", "Amber", "1" }, { "", "Pearl", "20" } } }
stock.lists["BarterWnd.CompensationList"] = { rows = { { "", "Sapphire", "1" }, { "", "Jade", "3" } } }
stock.lists["BarterWnd.BuyLineList"] = { rows = {
  { "X", "", "Wolf Pelt", "10", "2p" }, { "", "", "Bear Pelt", "4", "9p 5g" }, { "X", "", "Rat Whisker", "50", "3c" } } }
)lua");
    f.s->frames(240);
    // the item search's results: the list's order, then by name
    CHECK(f.after_frame("inOrder('Wolf Pelt', 'Bear Pelt', 'Cat Tail')") == "yes");
    f.a_on("##vsortbtrsearch");
    CHECK(f.after_frame("inOrder('Bear Pelt', 'Cat Tail', 'Wolf Pelt')") == "yes");
    // the offer page: your items by name, then the most first; the offer's items too
    f.press("rb");
    CHECK(f.after_frame("inOrder('Ruby', 'Amber', 'Pearl')") == "yes");
    f.a_on("##vsortbtrinv");
    CHECK(f.after_frame("inOrder('Amber', 'Pearl', 'Ruby')") == "yes");
    f.a_on("##vsortbtrinv");
    CHECK(f.after_frame("inOrder('Pearl', 'Ruby', 'Amber')") == "yes");
    f.a_on("##vsortbtrcomp");
    CHECK(f.after_frame("inOrder('Jade', 'Sapphire')") == "yes");
    // the buy lines: by name, the most wanted, the best paid
    f.press("rb");
    f.a_on("##vsortbtrlines");
    CHECK(f.after_frame("inOrder('Bear Pelt', 'Rat Whisker', 'Wolf Pelt')") == "yes");
    f.a_on("##vsortbtrlines");
    CHECK(f.after_frame("inOrder('Rat Whisker', 'Wolf Pelt', 'Bear Pelt')") == "yes");
    f.a_on("##vsortbtrlines");
    CHECK(f.after_frame("inOrder('Bear Pelt', 'Wolf Pelt', 'Rat Whisker')") == "yes");
    // A on a sorted row still selects the game's row
    f.run("clicks = {}");
    f.a_on("##row");
    CHECK(f.run("return clicked('BarterWnd:BuyLineList:1:left')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): Tradeskill searches a trivial range, combines a count and sorts the recipes") {
    GamepadFixture f("ui_gamepad_tradeskill_test");
    f.run(R"lua(
stock.shown.TradeskillWnd = true
stock.lists["TradeskillWnd.RecipeList"] = { rows = { { "Bread Loaf", "50" }, { "Ale Keg", "20" }, { "Cake Slice", "90" } } }
)lua");
    f.s->frames(240);
    CHECK(f.after_frame("inOrder('Bread Loaf', 'Ale Keg', 'Cake Slice')") == "yes");
    f.a_on("##vsortrecipes");
    CHECK(f.after_frame("inOrder('Ale Keg', 'Bread Loaf', 'Cake Slice')") == "yes"); // Name
    f.a_on("##vsortrecipes");
    f.a_on("##vsortrecipes");
    CHECK(f.after_frame("inOrder('Cake Slice', 'Bread Loaf', 'Ale Keg')") == "yes"); // Trivial: highest

    // X: the search; A on Trivial from types into it, Done searches
    f.press("x");
    f.s->frames(2);
    CHECK(f.drawn_now("Trivial from") == "yes");
    f.a_on("##tsmin");
    f.a_on("##key1_2"); // 2
    f.a_on("##key1_1"); // 1
    f.run("clicks = {}");
    f.a_on("##kdone");
    CHECK(f.run("return stock.texts['TradeskillWnd.MinTrivialEdit']") == "21");
    CHECK(f.run("return clicked('TradeskillWnd:SearchButton:left')") == "yes");

    // Count: typed on the keys, then Combine 3
    f.a_on("##tbCombineCountEdit");
    CHECK(f.drawn_now("HOW MANY TO COMBINE") == "yes");
    f.a_on("##key1_3"); // 3
    f.a_on("##kdone");
    CHECK(f.run("return stock.texts['TradeskillWnd.CombineCountEdit']") == "3");
    CHECK(f.drawn_now("Combine 3") == "yes");
    f.run("clicks = {}");
    f.a_on("##tbCombineCountButton");
    CHECK(f.run("return clicked('TradeskillWnd:CombineCountButton:left')") == "yes");

    // A on the first recipe shown (Trivial: highest) combines the list's row 2
    f.run("clicks = {}");
    f.a_on("##row");
    CHECK(f.run("return clicked('TradeskillWnd:RecipeList:2:left')") == "yes");
    CHECK(f.run("return clicked('TradeskillWnd:CombineOneButton:left')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): bazaar Offline Mode, Find Trader and Hide other traders; the trophies' Opted in") {
    GamepadFixture f("ui_gamepad_bazaar_extras_test");
    f.run("stock.shown.BazaarWnd = true");
    f.s->frames(240);
    f.a_on("##BazaarWndBZW_OfflineMode_Button");
    CHECK(f.run("return clicked('BazaarWnd:BZW_OfflineMode_Button:left')") == "yes");
    f.run("stock.shown.BazaarWnd = false; stock.hidden['BazaarWnd.BZW_OfflineMode_Button'] = true");
    f.s->frames(5);

    f.run(R"lua(
stock.shown.BazaarSearchWnd = true
stock.checked["BazaarSearchWnd.BZR_HideTradersButton"] = false
stock.lists["BazaarSearchWnd.BZR_ItemList"] = { rows = {
  { "", "Fine Steel Sword", "1", "50", "0", "0", "0", "Tradera" },
  { "", "Cloth Shirt", "3", "0", "5", "0", "0", "Traderb" } } }
stock.actor_guides = false
hs.ZoneName = function() return "Bazaar", "bazaar" end
hs.MapPolicy = function() return { actor_guides = stock.actor_guides } end
)lua");
    f.s->frames(30);
    CHECK(f.drawn_now("Find Trader") == "no");
    f.run("stock.actor_guides = true");
    CHECK(f.drawn_now("Find Trader") == "yes");
    f.a_on("##BazaarSearchWndBZR_FindTraderButton");
    CHECK(f.run("return clicked('BazaarSearchWnd:BZR_FindTraderButton:left')") == "yes");
    f.a_on("##BazaarSearchWndBZR_HideTradersButton");
    CHECK(f.run("return tostring(stock.checked['BazaarSearchWnd.BZR_HideTradersButton'])") == "true");
    // the results: Price: lowest first, as found to start
    CHECK(f.after_frame("inOrder('Fine Steel Sword', 'Cloth Shirt')") == "yes");
    f.a_on("##vsortbazaar");
    CHECK(f.after_frame("inOrder('Cloth Shirt', 'Fine Steel Sword')") == "yes");
    f.run("stock.shown.BazaarSearchWnd = false");
    f.s->frames(5);

    f.run(R"lua(
stock.shown.TributeTrophyWnd = true
stock.checked["TributeTrophyWnd.TTW_StatusButton"] = false
)lua");
    f.s->frames(30);
    CHECK(f.drawn_now("Opted in") == "yes");
    f.a_on("##TributeTrophyWnd.TTW_StatusButton");
    CHECK(f.run("return clicked('TributeTrophyWnd:TTW_StatusButton:left')") == "yes");
    f.run("stock.hidden['TributeTrophyWnd.TTW_StatusButton'] = true");
    CHECK(f.drawn_now("Opted in") == "no");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): item details' Modified switch and Buy Now; the marketplace's item of the week") {
    GamepadFixture f("ui_gamepad_item_market_test");
    f.run(R"lua(
stock.shown.ItemDisplayWindow = true
stock.texts["ItemDisplayWindow.IDW_ModButtonLabel"] = " Modified "
stock.hidden["ItemDisplayWindow.IDW_Socket_Slot_1_Screen"] = true
for n = 2, 6 do stock.hidden["ItemDisplayWindow.IDW_Socket_Slot_" .. n .. "_Screen"] = true end
)lua");
    f.s->frames(240);
    CHECK(f.drawn_now("Modified values") == "yes");
    CHECK(f.drawn_now("On: the values as they apply to you") == "yes");
    f.a_on("##idwmod");
    CHECK(f.run("return clicked('ItemDisplayWindow:IDW_ModButton:left')") == "yes");
    f.a_on("##appearance-buy");
    CHECK(f.run("return clicked('ItemDisplayWindow:IDW_Appearance_Socket_Buy_Button:left')") == "yes");
    f.run("stock.texts['ItemDisplayWindow.IDW_ModButtonLabel'] = 'Unmodified'");
    CHECK(f.drawn_now("Off: the item's own values") == "yes");
    f.run("stock.hidden['ItemDisplayWindow.IDW_Appearance_Socket_Buy_Button'] = true");
    CHECK(f.drawn_now("Buy Now") == "no");
    f.run("stock.shown.ItemDisplayWindow = false");
    f.s->frames(5);

    f.run(R"lua(
stock.shown.MarketplaceWnd = true
stock.texts["MarketplaceWnd.MKPW_ItemOfWeekName"] = "Gleaming Lantern"
stock.texts["MarketplaceWnd.MKPW_ItemOfWeekPrice"] = "450 SC"
stock.texts["MarketplaceWnd.MKPW_ItemOfWeekDescription"] = "Lights the way."
)lua");
    f.s->frames(30);
    CHECK(f.drawn_now("Gleaming Lantern") == "yes");
    CHECK(f.drawn_now("450 SC") == "yes");
    CHECK(f.drawn_now("Lights") == "yes"); // (the description, drawn a piece at a time)
    f.a_on("##MarketplaceWndMKPW_ItemOfWeekBuyNowBtn");
    CHECK(f.run("return clicked('MarketplaceWnd:MKPW_ItemOfWeekBuyNowBtn:left')") == "yes");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the Potion Belt window uses a slot, shows it and puts the held item on it") {
    GamepadFixture f("ui_gamepad_potion_belt_test");
    f.run(R"lua(
stock.shown.PotionBeltWnd = true
stock.tips["PotionBeltWnd.PotionSlot0"] = "Healing Potion"
stock.texts["PotionBeltWnd.PotionSlotLabel0"] = "4"
)lua");
    f.s->frames(240);
    CHECK(f.drawn_now("Put potions on the belt") == "no");
    CHECK(f.run("return tostring(GPSTATE.openPotionBelt())") == "true");
    f.s->frames(30); // (past the pad's settling time)
    CHECK(f.drawn_now("Put potions on the belt") == "yes");
    CHECK(f.drawn_now("Healing Potion") == "yes");
    // A on the first slot (focused as the window opens): uses it; Y: the hold (its details)
    f.press_a();
    CHECK(f.run("return clicked('PotionBeltWnd:PotionSlot0:right')") == "yes");
    f.press("y");
    CHECK(f.run("return clicked('PotionBeltWnd:PotionSlot0:rightheld')") == "yes");
    // an empty slot does nothing without an item held; with one, A puts it there
    f.run("clicks = {}");
    f.a_on("##belt2");
    CHECK(f.run("return tostring(#clicks)") == "0");
    f.run("heldItem = { name = 'Mana Draught', id = 7, icon = 500, count = 1 }");
    f.a_on("##belt2");
    CHECK(f.run("return clicked('PotionBeltWnd:PotionSlot2:left')") == "yes");
    f.run("heldItem = nil");
    // LB on a slot with an item: an item hot button for the first one carried (the game's left button held on it),
    // then the slot picker
    f.run(R"lua(
holding, slotClicks = false, {}
hs.HoldingButton = function() return holding end
local item = hs.Item
hs.Item = function(slot, bag)
  if slot == 33 and bag == nil then return heldItem end
  if slot == 23 and bag == nil then return { name = 'Bread', id = 3 } end
  if slot == 24 and bag == nil then return { name = 'Small Bag', id = 4, bagSlots = 4 } end
  if slot == 24 and bag == 2 then return { name = 'Healing Potion', id = 9 } end
  if slot == 24 and bag == 3 then return { name = 'Healing Potion', id = 9 } end
  return nil
end
hs.ClickSlot = function(slot, bag, b)
  slotClicks[#slotClicks + 1] = slot .. ':' .. tostring(bag) .. ':' .. b
  if b == 'leftheld' then holding = true end
  return true
end
)lua");
    f.a_on("##belt0"); // (the focus back on the first slot: A uses it)
    f.press("lb");
    CHECK(f.run("return slotClicks[1] or ''") == "24:2:leftheld");
    CHECK(f.run("return GPSTATE.assign and GPSTATE.assign.label or ''") == "Healing Potion");
    CHECK(f.run("return GPSTATE.assign and GPSTATE.assign.from or ''") == "Potion Belt");
    f.run("GPSTATE.assign, holding, slotClicks = nil, false, {}");
    // an item not carried: nothing picked up, a line says so
    f.run("stock.tips['PotionBeltWnd.PotionSlot1'] = 'Elixir'");
    f.s->frames(2);
    f.a_on("##belt1");
    f.press("lb");
    CHECK(f.run("return tostring(#slotClicks)") == "0");
    CHECK(f.run("return tostring(GPSTATE.assign == nil)") == "true");
    CHECK(f.drawn_now("You carry no Elixir.") == "yes");
    f.press("b");
    f.s->frames(3);
    CHECK(f.run("return tostring(GPSTATE.potionBeltOpen)") == "false");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
