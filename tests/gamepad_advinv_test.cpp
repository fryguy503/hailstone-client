// The gamepad pack's Advanced Inventory (ui/gamepad/inventorymanager.lua), item marks (lib/itemmarks.lua) and the
// inventory, bank and merchant pages that use them, against the mock server: the window draws and follows /finditem;
// RT steps an item's mark; A selects a row and the bulk Destroy asks first and destroys only the selected item; the
// inventory's Stats page, the bank's search, Stack and Sort, and merchant tabs and Sell marked.
#include <doctest/doctest.h>

#include <filesystem>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "lua_ui_api_mock.h"

#include "app/lua_ui.h"
#include "app/lua_ui_menu.h"
#include "mock_server/harness.h"
#include "net/merchant_packets.h"
#include "ui/lua/lua_host.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::test;
namespace fs = std::filesystem;

namespace {

fs::path gamepad_dir() { return fs::path(__FILE__).parent_path().parent_path() / "ui" / "gamepad"; }

std::uint32_t id_at(const net::GameConnection& c, int slot, int sub = -1) {
    const net::Item* it =
        c.inventory().at(net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub)));
    return it ? it->id : 0u;
}

void put_coin_away(net::GameConnection& c) {
    for (int i = 0; i < 4; ++i) c.drop_on_doll();
    for (std::uint32_t n : c.cursor_coins()) REQUIRE(n == 0u);
}

// The gamepad pack over a mock server's character: frames step the server too. A stand-in pad (hs.gamepad) in menu
// mode presses `padPress` while it is set; forced[id] makes that button report a click once; focusId makes the item
// with that id report the pad's focus.
struct PadRig {
    ScratchDir scratch;
    fs::path dir;
    Rig rig;
    app::UiHost host;
    app::UiApi api;
    ui::lua::LuaUi lua;

    static fs::path copy_pack(const fs::path& dir) {
        fs::copy(gamepad_dir(), dir / "gamepad", fs::copy_options::recursive);
        return dir;
    }
    PadRig(const char* name, MockConfig config)
        : scratch(name), dir(copy_pack(scratch.path())), rig(std::move(config), options(scratch.path())), api(host),
          lua(dir / "gamepad", dir / "gamepad.txt") {}
    static net::ConnectionOptions options(const fs::path& dir) {
        net::ConnectionOptions o = quick_options();
        o.servers_dir = dir / "servers";
        return o;
    }
    void start() {
        REQUIRE(rig.to_zone());
        put_coin_away(rig.conn);
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &rig.conn;
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        lua.add_ui_api([&](lua_State* L) {
            api.register_functions(L);
            lua_pushcfunction(L, [](lua_State* S) { lua_pushboolean(S, 1); return 1; });
            lua_setfield(L, -2, "InGame");
            hailstone::test::sync_ui_api_aliases(L);
        });
        run(R"lua(
padPress, forced, focusId, lastId = nil, {}, nil, nil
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
local button, isFocused = ui.InvisibleButton, ui.IsItemFocused
ui.InvisibleButton = function(id, ...)
  lastId = id
  local hit = button(id, ...)
  if forced[id] then forced[id] = nil return true end
  return hit
end
ui.IsItemFocused = function()
  if focusId then return lastId == focusId end
  return isFocused()
end
)lua");
        hailstone::test::sync_ui_api_aliases(lua.state()); // (the stand-in pad into hs.UI.gamepad, which the pack reads)
        frames(240); // the pack gives a window the pad's focus only from 3 seconds after zoning in
        api.show("TipWindow", false);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            api.begin_frame();
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2(1920, 1080);
            io.DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            lua.frame();
            ImGui::Render();
            rig.step();
        }
    }
    // A pad button pressed for one frame, then let go, with the window `focus` (when given) holding ImGui's focus
    // (a Tip the game shows meanwhile would hold it otherwise).
    std::string focus;
    void press(const char* button) {
        if (!focus.empty()) {
            run("ui.SetWindowFocus('" + focus + "')");
            frames(1);
        }
        run(std::string("padPress = '") + button + "'");
        frames(1);
        run("padPress = nil");
        frames(2);
    }
    void click(const char* id) {
        run(std::string("forced['") + id + "'] = true");
        frames(3);
    }
    std::string run(const std::string& code) {
        lua_State* L = lua.state();
        const int rc = luaL_dostring(L, code.c_str());
        INFO((rc == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(rc == LUA_OK);
        std::string out = lua_isnone(L, -1) || lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
        lua_settop(L, 0);
        return out;
    }
};

struct ImGuiScope {
    ImGuiContext* ctx;
    ImGuiScope() : ctx(ImGui::CreateContext()) {
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasGamepad;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    }
    ~ImGuiScope() { ImGui::DestroyContext(ctx); }
};

} // namespace

TEST_CASE("UI packs (gamepad): Advanced Inventory follows /finditem, marks with RT and destroys what is selected") {
    ImGuiScope imgui;
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(make_item(2001, "Rusty Dagger", 24));
    PadRig p("gamepad_advinv_test", std::move(config));
    p.start();
    auto& conn = p.rig.conn;

    p.api.show("InventoryManagerWnd", true);
    p.frames(3);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    CHECK(ImGui::FindWindowByName("Advanced Inventory") != nullptr);
    // the pack draws it, so the EQ menu offers its row (and /finditem, /advi toggle a window that is there)
    CHECK(app::menu_command_offered(app::kInventoryManagerCommand, [&](std::string_view s) { return p.api.replaces(s); }));
    CHECK(p.run("return GP_ADVINV.shown") == "3"); // the Short Sword worn, the Rations and the Rusty Dagger carried

    // /finditem <text>: searched, the filters cleared
    p.run("ui.SetSetting('advinv.place', 'worn')");
    p.host.item_search = "Rations";
    p.frames(3);
    CHECK_FALSE(p.host.item_search.has_value());
    CHECK(p.run("return GP_ADVINV.search") == "Rations");
    CHECK(p.run("return ui.GetSetting('advinv.place')") == "all");
    CHECK(p.run("return GP_ADVINV.shown") == "1");

    // RT on the focused row: Keep, then the next mark (Sell for an item a merchant buys, else none)
    p.run("focusId = '##row'");
    p.press("rt");
    CHECK(conn.kept_items().kept(1002));
    p.press("rt");
    CHECK_FALSE(conn.kept_items().kept(1002));
    CHECK(p.run("local M = dofile('lib/itemmarks.lua') local it = hs.Item(23) return tostring(M.Junk(it) == (it.sellable == true))") ==
          "true");
    // X: the row's actions; A on the first (Keep) marks it and closes them
    p.press("x");
    CHECK(p.run("return GP_ADVINV.menu ~= nil") == "true");
    p.run("focusId = nil");
    p.click("##row");
    CHECK(p.run("return GP_ADVINV.menu == nil") == "true");
    CHECK(conn.kept_items().kept(1002));
    conn.set_item_kept(1002, "Rations", false);
    // Stat: its list, which B leaves
    p.click("##stat");
    CHECK(p.run("return GP_ADVINV.picker") == "stat");
    p.press("b");
    CHECK(p.run("return GP_ADVINV.picker") == "nil");
    CHECK(p.api.shown("InventoryManagerWnd"));
    p.run("local M = dofile('lib/itemmarks.lua') M.SetSell(hs.Item(23), false) focusId = nil");

    // A selects the row. Add a worn item and kept Rations to the selection too.
    p.run("GP_ADVINV.search = 'Rusty'");
    p.frames(3);
    CHECK(p.run("return GP_ADVINV.shown") == "1");
    p.click("##row");
    CHECK(p.run("return GP_ADVINV.sel.n") == "1");
    p.click("##advclear");
    conn.set_item_kept(1002, "Rations", true);
    p.run("GP_ADVINV.search = ''");
    p.frames(3);
    p.click("##advselall");
    CHECK(p.run("return GP_ADVINV.sel.n") == "3");
    p.run(R"lua(
review_draw = ui.DrawText
review = {}
ui.DrawText = function(x, y, r, g, b, a, text)
  review[text] = true
  return review_draw(x, y, r, g, b, a, text)
end
)lua");
    p.click("##advbulkdestroy");
    CHECK(p.run("return review['Rusty Dagger (General 2)']") == "true");
    CHECK(p.run("return review['Skipped: 2']") == "true");
    p.run("ui.DrawText, review_draw, review = review_draw, nil, nil");
    CHECK(id_at(conn, 24) == 2001u);
    conn.set_item_kept(1002, "Rations", false); // becoming eligible after review must not add it to the job
    p.click("##confirmyes");
    REQUIRE(p.rig.until([&] {
        p.frames(1);
        return id_at(conn, 24) == 0u && !conn.item_job();
    }));
    CHECK(id_at(conn, 23) == 1002u);
    CHECK(id_at(conn, 13) == 1001u);
    CHECK(p.run("return GP_ADVINV.sel.n") == "0");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);

    // B closes it
    p.run("GP_ADVINV.search = ''");
    p.frames(2);
    p.press("b");
    CHECK_FALSE(p.api.shown("InventoryManagerWnd"));

    // a warmed, unchanged frame: what the open window adds to the HUD's own allocation
    auto sample = [&] {
        p.frames(90);
        const std::size_t before = p.lua.allocated_bytes();
        p.frames(120);
        return (p.lua.allocated_bytes() - before) / 120;
    };
    const std::size_t hud_only = sample();
    p.api.show("InventoryManagerWnd", true);
    const std::size_t with_window = sample();
    INFO("Lua bytes per frame: HUD " << hud_only << ", with the Advanced Inventory " << with_window);
    CHECK(with_window < hud_only + 3000); // (measured: about 950 bytes a frame, the 1 s re-read of the items included)
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): the inventory marks items, shows the Stats page and runs Stack / Sort") {
    ImGuiScope imgui;
    PadRig p("gamepad_inventory_marks_test", MockConfig::standard());
    p.start();
    auto& conn = p.rig.conn;
    p.run("calls = {} local sort = hs.UI.inventory.SortItems hs.UI.inventory.SortItems = function(where, mode, opts) "
          "calls[#calls + 1] = where .. ':' .. mode return sort(where, mode, opts) end");

    p.api.show("InventoryWindow", true);
    p.frames(3);
    CHECK(ImGui::FindWindowByName("Inventory") != nullptr);
    p.focus = "Inventory";
    // RT on the focused slot (the general slot 23: the Rations) marks it Keep
    p.run("focusId = '##gen23'");
    p.press("rt");
    CHECK(conn.kept_items().kept(1002));
    p.run("focusId = nil");
    // the Stats page in place of the slots, and B back to them before the window closes
    p.click("##statspage");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    p.press("b");
    CHECK(p.api.shown("InventoryWindow"));
    // the Advanced button opens the Advanced Inventory
    p.click("##advinv");
    CHECK(p.api.shown("InventoryManagerWnd"));
    p.api.show("InventoryManagerWnd", false);
    p.frames(2);
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    // (Stack and Sort show under an open bag: the mock's character carries none, so they are asked directly)
    p.run("local M = dofile('lib/itemmarks.lua') M.Run('inventory', 'stack') M.Run('inventory', 'sort')");
    CHECK(p.run("return table.concat(calls, ',')") == "inventory:stack,inventory:sort");
}

TEST_CASE("UI packs (gamepad): the bank searches, stacks and sorts its bags and puts the held item away") {
    ImGuiScope imgui;
    MockConfig config = MockConfig::standard();
    net::Item sword = make_item(5019, "Banked Sword", 0);
    sword.slot = {net::kInvBank, 0, -1, -1, 0, 0};
    config.characters[0].inventory.push_back(sword);
    net::Item shield = make_item(5020, "Banked Shield", 0);
    shield.slot = {net::kInvBank, 1, -1, -1, 0, 0};
    config.characters[0].inventory.push_back(shield);
    PadRig p("gamepad_bank_tools_test", std::move(config));
    p.start();
    auto& conn = p.rig.conn;
    const auto me = conn.world().player()->position; // (in reach: the window closes out of it)
    p.rig.server.add_spawn(make_spawn("Banker", 60, 1, 1, me.y, me.x, me.z)); // (y first, as the wire has it)
    REQUIRE(p.rig.until([&] { return conn.world().spawns.count(60) == 1; }));
    REQUIRE(conn.activate_bank(60));
    p.frames(5);
    REQUIRE(p.api.shown("BigBankWnd"));
    p.api.show("TipWindow", false);
    p.run("calls = {} local sort = hs.UI.inventory.SortItems hs.UI.inventory.SortItems = function(where, mode, opts) "
          "calls[#calls + 1] = where .. ':' .. mode return sort(where, mode, opts) end "
          "found = {} local find = hs.UI.inventory.FindItems hs.UI.inventory.FindItems = function(where, text) "
          "found[#found + 1] = where .. ':' .. text return find(where, text) end");
    // Search on the keyboard: "sw" (the keys q.. on row 2: s is row 3's second, w row 2's second), then Done
    p.click("##banksearch");
    p.click("##kb3_2");
    p.click("##kb2_2");
    p.click("##kbok");
    CHECK(p.run("return found[#found]") == "bank:sw");
    CHECK(p.run("return #found") == "1"); // asked once, not every frame
    p.frames(5);
    CHECK(p.run("return #found") == "1");
    p.click("##bankstack");
    p.click("##banksort");
    CHECK(p.run("return table.concat(calls, ',')") == "bank:stack,bank:sort");
    // Auto-Inventory: the held item into your bags
    conn.click_slot(net::ItemSlot::possessions(23, -1), true, false);
    REQUIRE(conn.inventory().cursor());
    p.frames(2);
    p.click("##autoinv");
    REQUIRE(p.rig.until([&] {
        p.frames(1);
        return conn.inventory().cursor() == nullptr;
    }));
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}

TEST_CASE("UI packs (gamepad): ordinary merchants skip unavailable tabs and Sell marked sells the carried items marked Sell") {
    ImGuiScope imgui;
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(make_item(2012, "Spider Silk", 24));
    PadRig p("gamepad_merchant_junk_test", std::move(config));
    p.start();
    auto& conn = p.rig.conn;
    auto& world = conn.world_for_test();
    game::Spawn m = *world.player();
    m.id = 5001;
    m.name = "Merchant00";
    m.class_id = 41;
    m.is_npc = true;
    world.spawns[m.id] = m;
    conn.open_merchant(m.id);
    net::MerchantClick open;
    open.npc_id = m.id;
    open.player_id = world.player_id;
    open.rate = 1.0f;
    p.rig.server.zone.send_reliable(net::encode(open));
    REQUIRE(p.rig.until([&] { return conn.merchant() && conn.merchant()->open; }));
    p.frames(5);
    REQUIRE(ImGui::FindWindowByName("Merchant") != nullptr);
    p.api.show("TipWindow", false);
    p.focus = "Merchant";
    p.run("sold = {} local sell = hs.UI.inventory.SellJunk hs.UI.inventory.SellJunk = function(ids) "
          "sold[#sold + 1] = table.concat(ids, ',') return sell(ids) end");

    // RB stops on Sell. This merchant offers neither parcels nor a buy back list.
    CHECK(p.run("return tostring(hs.ChildShown('MerchantWnd', 'MW_ParcelPage'))") == "false");
    p.press("rb");
    p.press("rb");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    // Still on Sell, X sells the items marked Sell.
    CHECK(p.run("return hs.TabPage('MerchantWnd', 'MW_MerchantSubwindows')") == "0");
    p.run("local M = dofile('lib/itemmarks.lua') M.SetSell(hs.Item(24), true)");
    p.press("x");
    CHECK(p.run("return sold[1]") == "2012");
    CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
}
