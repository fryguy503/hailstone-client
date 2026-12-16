// The Advanced Inventory (ui/modern/inventorymanager.lua over app/lua_ui_inventory_manager.cpp) and the Keep marks
// (game/kept_items.h), against the mock server: the window draws in both views without script errors and lists what
// the character wears and carries; a kept item is not destroyed or dropped; the marks are kept per character; the
// Sell marks (net/sell_items.h) both packs share; the bulk sell, destroy and tribute of chosen slots
// (GameConnection::start_bulk_job); /finditem and /advi.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "lua_ui_api_mock.h"

#include "app/lua_ui.h"
#include "app/lua_ui_menu.h"
#include "core/file_writer.h"
#include "game/slash_commands.h"
#include "mock_server/harness.h"
#include "net/merchant_packets.h"
#include "net/tribute_packets.h"
#include "ui/lua/lua_host.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::test;
namespace fs = std::filesystem;

namespace {

fs::path ui_dir() { return fs::path(__FILE__).parent_path().parent_path() / "ui"; }

void frame(ui::lua::LuaUi& lua) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 800);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    lua.frame();
    ImGui::Render();
}

std::uint32_t id_at(const net::GameConnection& c, int slot, int sub = -1) {
    const net::Item* it =
        c.inventory().at(net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub)));
    return it ? it->id : 0u;
}

net::ItemSlot at(int slot, int sub = -1) {
    return net::ItemSlot::possessions(static_cast<std::int16_t>(slot), static_cast<std::int16_t>(sub));
}

net::Item bag_item(std::uint32_t id, const std::string& name, std::int16_t slot) {
    net::Item b = make_item(id, name, slot);
    b.item_class = 1;
    b.bag_slots = 4;
    return b;
}

// The mock's character zones in holding coin (profile_builder.cpp); the bulk jobs, as Sort, want an empty cursor.
void put_coin_away(net::GameConnection& c) {
    for (int i = 0; i < 4; ++i) c.drop_on_doll(); // one coin a click, platinum first
    for (std::uint32_t n : c.cursor_coins()) REQUIRE(n == 0u);
}

std::string file_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

} // namespace

TEST_CASE("Inventory UI exposes quest and bag metadata and previews an empty storage slot") {
    MockConfig config = MockConfig::standard();
    net::Item quest = make_item(2001, "Quest Token", 24);
    quest.quest_item = 1;
    quest.no_drop = 0;
    net::Item material = make_item(2002, "Tradeskill Material", 25);
    material.tradeskills = 1;
    material.no_rent = 255;
    net::Item bag = bag_item(2003, "Tradeskill Satchel", 26);
    bag.bag_type = 58;
    bag.bag_size = 2;
    bag.bag_slots = 32;
    bag.contents.push_back({0, make_item(2004, "Stored Material", 26)});
    bag.contents.back().item.tradeskills = 1;
    config.characters[0].inventory.insert(config.characters[0].inventory.end(), {quest, material, bag});
    bag.slot = {net::kInvBank, 2, -1, -1};
    config.characters[0].inventory.push_back(bag);

    Rig rig(std::move(config), quick_options());
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    ScratchDir scratch("inventory_ui_can_place");
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    ui::lua::LuaUi lua(scratch.path(), scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    auto run = [&](const char* script) {
        lua_State* L = lua.state();
        const int status = luaL_dostring(L, script);
        INFO((status == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(status == LUA_OK);
    };

    run(R"lua(
assert(hs.UI.Supports("inventory", "CanPlace"))
assert(hs.Item(24).questItem == true and hs.Item(25).questItem == false)
assert(hs.Item(25).bagType == nil)
assert(hs.Item(26).bagType == 58 and hs.Item(26).bagSize == 2 and hs.Item(26).bagSlots == 32)
local reused = { callerField = true }
assert(hs.Item(26, nil, reused) == reused and reused.bagType == 58 and reused.bagSize == 2)
assert(hs.Item(25, nil, reused) == reused and reused.bagType == nil and reused.bagSize == nil and reused.callerField)
local items = {}
for _, row in ipairs(hs.AllItems()) do
  items[row.place] = row.item
end
assert(items["i:24"].questItem and items["i:25"].tradeskill and items["i:26"].bagType == 58)
assert(hs.CanPlace("i:27") == false)
)lua");

    conn.click_slot(at(24), false, false);
    REQUIRE(id_at(conn, net::kSlotCursor) == quest.id);
    REQUIRE(conn.activate_bank(rig.server.config.own_spawn_id));
    run(R"lua(
local fits = hs.UI.inventory.CanPlace
assert(fits("i:27") and fits("b:1"))
assert(not fits("i:26:31") and not fits("b:2:31") and not fits("s:0"))
assert(hs.BankItem(2).bagType == 58)
)lua");
    conn.click_slot(at(24), false, false);
    conn.click_slot(at(25), false, false);
    REQUIRE(id_at(conn, net::kSlotCursor) == material.id);
    const auto revision = conn.inventory().revision();
    run(R"lua(
local fits = hs.UI.inventory.CanPlace
assert(fits("i:26:31") and fits("b:2:31") and fits("s:0"))
for _, place in ipairs({"i:26:0", "i:26:32", "i:26", "i:13", "i:33", "s:2", "b:24", "i:32768", "i:27\0extra", "i:27:garbage"}) do
  assert(fits(place) == false, place)
end
)lua");
    CHECK(conn.inventory().revision() == revision);
    conn.close_bank();
    run(R"lua(
assert(hs.CanPlace("i:26:31") and not hs.CanPlace("b:2:31") and not hs.CanPlace("s:0"))
)lua");
    conn.click_slot(at(26, 31), false, false);
    CHECK(conn.inventory().cursor() == nullptr);
    CHECK(id_at(conn, 26, 31) == material.id);
}

TEST_CASE("Advanced Inventory: lists what is worn and carried, draws in both views, and marks items") {
    fs::path src = ui_dir() / "modern";
    REQUIRE(fs::exists(src / "inventorymanager.lua"));
    ScratchDir scratch("inventory_manager_ui_test");
    fs::path dir = scratch.path();
    fs::copy(src, dir / "modern", fs::copy_options::recursive);

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        net::ConnectionOptions options = quick_options();
        options.servers_dir = dir / "servers";
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        put_coin_away(conn);

        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &conn;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        ui::lua::LuaUi lua(dir / "modern", dir / "modern.txt");
        lua.add_ui_api([&](lua_State* L) {
            api.register_functions(L);
            lua_pushcfunction(L, [](lua_State* S) { lua_pushboolean(S, 1); return 1; });
            lua_setfield(L, -2, "InGame");
            hailstone::test::sync_ui_api_aliases(L);
        });
        lua_State* L = lua.state();
        auto frames = [&] {
            for (int i = 0; i < 3; ++i) {
                api.begin_frame();
                frame(lua);
                rig.step();
            }
        };
        api.show("InventoryManagerWnd", true);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(ImGui::FindWindowByName("###modern.InventoryManagerWnd") != nullptr);
        // the pack draws it, so the EQ menu offers its row after Inventory
        CHECK(app::menu_command_offered(app::kInventoryManagerCommand, [&](std::string_view s) { return api.replaces(s); }));

        // the mock's character: a Short Sword in Primary, five Rations in the first general slot
        REQUIRE(luaL_dostring(L, R"lua(
local l = hs.AllItems()
return #l, l[1].where, l[1].item.name, l[1].place, l[2].where, l[2].item.count, l[2].place, l[2].kept, l[2].item.serial
)lua") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 2);
        CHECK(std::string(lua_tostring(L, 2)) == "worn");
        CHECK(std::string(lua_tostring(L, 3)) == "Short Sword");
        CHECK(std::string(lua_tostring(L, 4)) == "i:13");
        CHECK(std::string(lua_tostring(L, 5)) == "carried");
        CHECK(lua_tointeger(L, 6) == 5);
        CHECK(std::string(lua_tostring(L, 7)) == "i:23");
        CHECK_FALSE(lua_toboolean(L, 8));
        REQUIRE(lua_isstring(L, 9));
        CHECK(std::string(lua_tostring(L, 9)) == conn.inventory().at(at(23))->serial);
        lua_settop(L, 0);

        // Keep through the shared tools: the client has it, and a Sell mark on the same item clears it
        REQUIRE(luaL_dostring(L, R"lua(
local tools = dofile("lib/itemtools.lua")
local rations = hs.Item(23)
tools.SetKeep(rations, true)
local kept = tools.Kept(rations)
tools.SetSell(rations, true)
return kept, hs.ItemKept(rations.id), tools.Junk(rations)
)lua") == LUA_OK);
        CHECK(lua_toboolean(L, 1));
        CHECK_FALSE(lua_toboolean(L, 2)); // Sell took the Keep mark off
        CHECK(lua_toboolean(L, 3));
        lua_settop(L, 0);
        REQUIRE(luaL_dostring(L, "local t = dofile('lib/itemtools.lua') t.SetKeep(hs.Item(23), true)") == LUA_OK);
        CHECK(conn.kept_items().kept(1002));
        const auto before_batch = conn.kept_items_revision();
        REQUIRE(luaL_dostring(L, R"lua(
local invalid = pcall(hs.SetItemsKept, {{id=1001, name="Sword"}, {id=0}}, true)
return invalid, hs.ItemKept(1001)
)lua") == LUA_OK);
        CHECK_FALSE(lua_toboolean(L, 1));
        CHECK_FALSE(lua_toboolean(L, 2));
        CHECK(conn.kept_items_revision() == before_batch);
        lua_settop(L, 0);
        REQUIRE(luaL_dostring(L, R"lua(
local tools = dofile("lib/itemtools.lua")
tools.SetKeepMany({hs.Item(13), hs.Item(23), hs.Item(13)}, true)
return hs.ItemKept(1001), hs.ItemKept(1002), tools.Junk(hs.Item(23))
)lua") == LUA_OK);
        CHECK(lua_toboolean(L, 1));
        CHECK(lua_toboolean(L, 2));
        CHECK_FALSE(lua_toboolean(L, 3));
        CHECK(conn.kept_items_revision() == before_batch + 1);
        lua_settop(L, 0);
        conn.set_item_kept(1001, "Sword", false);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);

        // the grid, a filter and a sort (Kind, no longer a sort, falls back to Place)
        REQUIRE(luaL_dostring(L, "ui.SetSetting('advinv.view', 'grid') ui.SetSetting('advinv.sort', 'Kind') "
                                 "ui.SetSetting('advinv.mark', 'keep')") == LUA_OK);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);

        // the stats, and the bulk actions' counts (the Rations are kept, the Short Sword worn: neither is taken)
        REQUIRE(luaL_dostring(L, R"lua(
local st = hs.ItemStats()
local l = hs.AllItems()
local nd, ed = hs.BulkItems("destroy", { "i:23", "i:13", "b:0", "nonsense" }, true)
local ns, es = hs.BulkItems("sell", { "i:23" }, true)
local bad = pcall(hs.BulkItems, "juggle", {})
return st[1][1], st[1][2], #st, type(l[1].item.stats), l[2].item.tribute, nd, ed, ns, es, bad
)lua") == LUA_OK);
        CHECK(std::string(lua_tostring(L, 1)) == "ac");
        CHECK(std::string(lua_tostring(L, 2)) == "AC");
        CHECK(lua_tointeger(L, 3) > 40);
        CHECK(std::string(lua_tostring(L, 4)) == "table");
        CHECK(lua_tointeger(L, 5) == 0);
        CHECK(lua_tointeger(L, 6) == 0);
        CHECK(lua_isnil(L, 7)); // nothing stops a destroy, there is just nothing to take
        CHECK(lua_tointeger(L, 8) == 0);
        CHECK(std::string(lua_tostring(L, 9)) == "Open a merchant first.");
        CHECK_FALSE(lua_toboolean(L, 10));
        lua_settop(L, 0);
        REQUIRE(luaL_dostring(L, "local t = dofile('lib/itemtools.lua') t.SetKeep(hs.Item(23), false) "
                                 "local n, err, plan = hs.BulkItems('destroy', { 'i:13', 'i:23', 'i:23' }, true, true) "
                                 "return n, err, table.concat(plan, ',')") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 1); // once, chosen twice
        CHECK(lua_isnil(L, 2));
        REQUIRE(lua_isstring(L, 3));
        CHECK(std::string(lua_tostring(L, 3)) == "i:23"); // the worn sword must not appear in the question
        lua_settop(L, 0);

        // the list with a stat's column and sort, and a selection: the selection's bar draws; a search from
        // /finditem clears the filters and the selection
        REQUIRE(luaL_dostring(L, "ui.SetSetting('advinv.view', 'list') ui.SetSetting('advinv.mark', 'any') "
                                 "ui.SetSetting('advinv.stat', 'ac') ui.SetSetting('advinv.sort', 'Stat')") == LUA_OK);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('advinv.stat', '') ui.SetSetting('advinv.sort', 'Value') "
                                 "local s = ADVANCED_INVENTORY.sel local it = hs.AllItems()[2].item "
                                 "s.places['i:23'] = {id=it.id, serial=it.serial, quantity=it.count} s.n = 1") == LUA_OK);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "return ADVANCED_INVENTORY.sel.n") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 1); // still shown, still selected
        lua_settop(L, 0);
        host.item_search = "Short";
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK_FALSE(host.item_search.has_value());
        REQUIRE(luaL_dostring(L, "return ADVANCED_INVENTORY.sel.n, ui.GetSetting('advinv.mark')") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 0);
        lua_settop(L, 0);

        // the inventory window, with its Advanced Inventory button, draws too
        api.show("InventoryWindow", true);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(ImGui::FindWindowByName("###modern.InventoryWindow") != nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Advanced Inventory selection and confirmation retain item instance and stack identities") {
    ScratchDir scratch("inventory_manager_identity_test");
    const fs::path dir = scratch.path();
    fs::copy(ui_dir() / "modern", dir / "modern", fs::copy_options::recursive);
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    auto config = MockConfig::standard();
    for (auto& item : config.characters[0].inventory)
        if (item.slot.same(net::ItemSlot::possessions(23))) item.serial = "0000000000001002";
    auto options = quick_options();
    options.servers_dir = dir / "servers";
    Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    REQUIRE(conn.inventory().at(at(23)));
    struct Mutation {
        net::GameConnection* conn;
        net::Item replacement;
    } mutation{&conn, *conn.inventory().at(at(23))};
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &rig.game;
    host.conn = &conn;
    app::UiApi api(host);
    api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
    ui::lua::LuaUi lua(dir / "modern", dir / "modern.txt");
    lua.add_ui_api([&](lua_State* state) {
        api.register_functions(state);
        lua_pushcfunction(state, [](lua_State* s) { lua_pushboolean(s, 1); return 1; });
        lua_setfield(state, -2, "InGame");
        hailstone::test::sync_ui_api_aliases(state);
    });
    lua_State* state = lua.state();
    lua_pushlightuserdata(state, &mutation);
    lua_pushcclosure(state, [](lua_State* s) {
        const auto* change = static_cast<Mutation*>(lua_touserdata(s, lua_upvalueindex(1)));
        change->conn->receive_zone_packet_for_test(net::encode_item_packet(false, {net::kItemPacketCharInventory, change->replacement}));
        return 0;
    }, 1);
    lua_setglobal(state, "test_replace");
    REQUIRE(luaL_dostring(state, R"lua(
ui.SetSetting("advinv.view", "grid")
test_started, test_confirm_drawn = 0, 0
local invisible, button, bulk = ui.InvisibleButton, ui.Button, hs.BulkItems
local text, disabled = ui.Text, ui.TextDisabled
ui.Text = function(label, ...)
  if type(label) == "string" and label:find("Rations (General 1)", 1, true) then test_eligible = 1 end
  return text(label, ...)
end
ui.TextDisabled = function(label, ...)
  if type(label) == "string" and label:find("Skipped: Short Sword", 1, true) then test_skipped = 1 end
  return disabled(label, ...)
end
ui.InvisibleButton = function(id, ...)
  local clicked = invisible(id, ...)
  if test_hit == id then test_hit = nil return true end
  return clicked
end
ui.Button = function(label, ...)
  local clicked = button(label, ...)
  if label == "Destroy 1" then test_confirm_drawn = test_confirm_drawn + 1 end
  if test_confirm == label then
    test_confirm = nil
    if test_mutate_on_confirm then test_mutate_on_confirm = nil test_replace() end
    return true
  end
  return clicked
end
hs.BulkItems = function(mode, places, dry, ...)
  if not dry then test_started = test_started + 1 end
  return bulk(mode, places, dry, ...)
end
test_all_items = 0
local all_items = hs.AllItems
hs.AllItems = function(...)
  test_all_items = test_all_items + 1
  return all_items(...)
end
)lua") == LUA_OK);
    hailstone::test::sync_ui_api_aliases(state);
    auto one_frame = [&] {
        api.begin_frame();
        frame(lua);
        REQUIRE(ImGui::FindWindowByName("UI errors") == nullptr);
    };
    auto value = [&](const char* code) {
        REQUIRE(luaL_dostring(state, code) == LUA_OK);
        const auto result = lua_tointeger(state, -1);
        lua_settop(state, 0);
        return result;
    };
    api.show("InventoryManagerWnd", true);
    for (int i = 0; i < 3; ++i) one_frame();
    REQUIRE(luaL_dostring(state, "test_hit = '##gridselecti:23'") == LUA_OK);
    one_frame();
    REQUIRE(value("return ADVANCED_INVENTORY.sel.n") == 1);
    REQUIRE(luaL_dostring(state, R"lua(
local selected = ADVANCED_INVENTORY.sel.places["i:23"]
return selected.id, selected.serial, selected.quantity
)lua") == LUA_OK);
    CHECK(lua_tointeger(state, 1) == 1002);
    REQUIRE(lua_type(state, 2) == LUA_TSTRING);
    CHECK(std::string(lua_tostring(state, 2)) == "0000000000001002");
    CHECK(lua_tointeger(state, 3) == 5);
    lua_settop(state, 0);

    enum class ChangeAt { Selection, Modal, Confirm, Unchanged };
    ChangeAt when = ChangeAt::Modal;
    bool rewrite_selection = false;
    SUBCASE("replacement serial before opening confirmation") {
        when = ChangeAt::Selection;
        mutation.replacement.serial = "0000000000002002";
    }
    SUBCASE("stack count before opening confirmation") {
        when = ChangeAt::Selection;
        mutation.replacement.stack_count = 6;
    }
    SUBCASE("replacement definition before opening confirmation") {
        when = ChangeAt::Selection;
        mutation.replacement.id = 2002;
    }
    SUBCASE("replacement serial while confirmation is open") { mutation.replacement.serial = "0000000000002002"; }
    SUBCASE("stack count while confirmation is open") { mutation.replacement.stack_count = 6; }
    SUBCASE("the modal cannot adopt a rebased selection table") {
        mutation.replacement.serial = "0000000000002002";
        rewrite_selection = true;
    }
    SUBCASE("identity is checked again immediately before starting the job") {
        when = ChangeAt::Confirm;
        mutation.replacement.serial = "0000000000002002";
    }
    SUBCASE("only carried items from the mixed selection appear in the destroy list") {
        when = ChangeAt::Unchanged;
        REQUIRE(luaL_dostring(state, R"lua(
local s, worn = ADVANCED_INVENTORY.sel, hs.AllItems()[1]
s.places[worn.place] = { id = worn.item.id, serial = worn.item.serial, quantity = 1 }
s.n = 2
)lua") == LUA_OK);
    }
    auto replace = [&] {
        conn.receive_zone_packet_for_test(net::encode_item_packet(false, {net::kItemPacketCharInventory, mutation.replacement}));
    };
    if (when == ChangeAt::Selection) {
        replace();
        one_frame();
        CHECK(value("return ADVANCED_INVENTORY.sel.n") == 0);
        REQUIRE(luaL_dostring(state, "test_hit = '##advbulkdestroy'") == LUA_OK);
        one_frame();
    } else {
        REQUIRE(luaL_dostring(state, "test_hit = '##advbulkdestroy'") == LUA_OK);
        one_frame();
        REQUIRE(value("return test_confirm_drawn") > 0);
        if (when == ChangeAt::Unchanged) {
            CHECK(value("return test_eligible") == 1);
            CHECK(value("return test_skipped") == 1);
            // The open dialog checks the snapshot each frame, but reads the items again only when they change.
            const auto before = value("return test_all_items");
            for (int i = 0; i < 5; ++i) one_frame();
            CHECK(value("return test_all_items") - before <= 1);
        }
        if (when == ChangeAt::Modal) {
            replace();
            if (rewrite_selection)
                REQUIRE(luaL_dostring(state, "ADVANCED_INVENTORY.sel.places['i:23'].serial = '0000000000002002'") == LUA_OK);
        }
        REQUIRE(luaL_dostring(state, when == ChangeAt::Confirm ?
            "test_confirm = 'Destroy 1' test_mutate_on_confirm = true" : "test_confirm = 'Destroy 1'") == LUA_OK);
        one_frame();
    }
    const bool unchanged = when == ChangeAt::Unchanged;
    CHECK(value("return test_started") == (unchanged ? 1 : 0));
    CHECK(conn.item_job().has_value() == unchanged);
    CHECK(value("return ADVANCED_INVENTORY.sel.n") == 0);
    REQUIRE(conn.inventory().at(at(23)));
    CHECK(conn.inventory().at(at(23))->id == mutation.replacement.id);
    CHECK(conn.inventory().at(at(23))->serial == mutation.replacement.serial);
    CHECK(conn.inventory().at(at(23))->stack_count == mutation.replacement.stack_count);
    CHECK_FALSE(conn.inventory().cursor());
}

TEST_CASE("Gamepad cursor drop reports refusal, confirmation and sending separately") {
    ScratchDir scratch("pad_drop");
    net::ConnectionOptions options = quick_options();
    options.servers_dir = scratch.path() / "servers";
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    bool confirm = false;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.game = &rig.game;
    host.conn = &conn;
    host.drop_confirm = &confirm;
    app::UiApi api(host);
    fs::create_directories(scratch.path() / "ui");
    ui::lua::LuaUi lua(scratch.path() / "ui", scratch.path() / "settings.txt");
    lua.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    auto drop = [&] { return lua.run_for_test("", "return hs.UI.gamepad.RequestDropCursor()"); };
    auto legacy = [&] { return lua.run_for_test("", "return hs.UI.gamepad.DropCursor()"); };
    CHECK(drop() == "empty");
    CHECK(legacy() == "false");
    conn.set_item_kept(1002, "Rations", true);
    conn.click_slot(at(net::kSlotGeneral1), true);
    REQUIRE(conn.inventory().cursor());
    CHECK(legacy() == "false");
    CHECK(drop() == "refused");
    CHECK_FALSE(confirm);
    conn.set_item_kept(1002, "", false);
    conn.change_client_option(game::ClientOption::FastDrop, -1);
    CHECK(drop() == "refused");
    conn.change_client_option(game::ClientOption::FastDrop, 0);
    CHECK(drop() == "confirm");
    CHECK(confirm);
    confirm = false; // cancel the dialog
    REQUIRE(conn.inventory().cursor());
    CHECK(legacy() == "true");
    CHECK(confirm);
    confirm = false;
    conn.change_client_option(game::ClientOption::FastDrop, 1);
    CHECK(drop() == "sent");
    CHECK_FALSE(confirm);
    CHECK_FALSE(conn.inventory().cursor());
}

TEST_CASE("Kept items: not destroyed or dropped, and kept per character in kept_items.txt") {
    ScratchDir scratch("kept_items_conn_test");
    net::ConnectionOptions options = quick_options();
    options.servers_dir = scratch.path();
    {
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        put_coin_away(conn);
        conn.set_item_kept(1002, "Rations", true);
        fs::path file = conn.own_files().kept_items();
        REQUIRE(fs::exists(file));
        CHECK(file_text(file).find("\n1002 Rations\n") != std::string::npos);

        // the whole stack onto the cursor
        conn.click_slot(net::ItemSlot::possessions(net::kSlotGeneral1), true);
        REQUIRE(conn.inventory().cursor());
        CHECK(conn.inventory().cursor()->id == 1002u);
        conn.destroy_held();
        conn.destroy_cursor();
        CHECK(conn.inventory().cursor());       // still held
        CHECK_FALSE(conn.request_drop_cursor()); // no drop confirmation asked for
        CHECK_FALSE(conn.drop_cursor_on_ground(true));
        CHECK(conn.inventory().cursor());

        // unmarked, it goes
        conn.set_item_kept(1002, "", false);
        conn.destroy_cursor();
        CHECK_FALSE(conn.inventory().cursor());
        conn.set_item_kept(1001, "Short Sword", true);
    }
    // the next login of the character reads them back
    Rig again(MockConfig::standard(), options);
    REQUIRE(again.to_zone());
    CHECK(again.conn.kept_items().kept(1001));
    CHECK_FALSE(again.conn.kept_items().kept(1002));
}

TEST_CASE("Sell marks: kept per character in sell_items.txt, never on a kept item") {
    ScratchDir scratch("sell_items_conn_test");
    net::ConnectionOptions options = quick_options();
    options.servers_dir = scratch.path();
    {
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        const auto rev = conn.sell_items_revision();
        CHECK(conn.set_items_sell_marked({{1002, "Rations"}, {1001, "Short Sword"}}, true));
        CHECK(conn.sell_items_revision() == rev + 1);
        CHECK(conn.sell_items().marked(1002));
        fs::path file = conn.own_files().sell_items();
        core::file_writer().settle(file);
        REQUIRE(fs::exists(file));
        CHECK(file_text(file).find("\n1001 Short Sword\n1002 Rations\n") != std::string::npos);
        CHECK(conn.set_items_sell_marked({{1002, "Rations"}}, true)); // no change: still stored, no new revision
        CHECK(conn.sell_items_revision() == rev + 1);

        // Keep takes the Sell mark off; a kept item is not marked Sell
        conn.set_item_kept(1002, "Rations", true);
        CHECK_FALSE(conn.sell_items().marked(1002));
        CHECK(conn.sell_items_revision() == rev + 2);
        conn.set_items_sell_marked({{1002, "Rations"}}, true);
        CHECK_FALSE(conn.sell_items().marked(1002));
        CHECK(conn.kept_items().kept(1002));
    }
    // the next login of the character reads them back
    Rig again(MockConfig::standard(), options);
    REQUIRE(again.to_zone());
    CHECK(again.conn.sell_items().marked(1001));
    CHECK_FALSE(again.conn.sell_items().marked(1002));
}

TEST_CASE("Sell marks: both packs share the client's, and fold their old settings in once") {
    ScratchDir scratch("sell_marks_packs_test");
    fs::path dir = scratch.path();
    fs::copy(ui_dir() / "modern", dir / "modern", fs::copy_options::recursive);
    fs::copy(ui_dir() / "gamepad", dir / "gamepad", fs::copy_options::recursive);

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        net::ConnectionOptions options = quick_options();
        options.servers_dir = dir / "servers";
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        conn.set_item_kept(1001, "Short Sword", true); // an old Sell mark on a kept item is not folded in

        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &conn;
        auto api_for = [&](app::UiApi& api) {
            return [&api](lua_State* L) {
                api.register_functions(L);
                lua_pushcfunction(L, [](lua_State* S) { lua_pushboolean(S, 1); return 1; });
                lua_setfield(L, -2, "InGame");
                hailstone::test::sync_ui_api_aliases(L);
            };
        };
        app::UiApi modern_api(host), pad_api(host);
        ui::lua::LuaUi modern(dir / "modern", dir / "modern.txt");
        modern.add_ui_api(api_for(modern_api));
        ui::lua::LuaUi pad(dir / "gamepad", dir / "gamepad.txt");
        pad.add_ui_api(api_for(pad_api));
        auto run = [](lua_State* L, const char* code) {
            lua_settop(L, 0);
            REQUIRE(luaL_dostring(L, code) == LUA_OK);
        };
        auto text = [](lua_State* L, int i) { return std::string(lua_isstring(L, i) ? lua_tostring(L, i) : "nil"); };

        // each pack's own key from before: Modern's, with an id that is now kept and one that is no id
        run(modern.state(), "JUNK_KEY = 'items.' .. hs.UI.character.Label(1) .. '.junk' "
                            "ui.SetSetting(JUNK_KEY, '1002,1001,soup') return JUNK_KEY");
        REQUIRE(text(modern.state(), 1) != "items..junk");
        run(pad.state(), "JUNK_KEY = 'items.' .. hs.UI.character.Label(1) .. '.junk' ui.SetSetting(JUNK_KEY, '2002')");

        // Modern's first read folds its own in and empties the key
        run(modern.state(), "local t = dofile('lib/itemtools.lua') "
                            "return t.Junk({id=1002}), t.Junk({id=1001}), t.Junk({id=2002}), ui.GetSetting(JUNK_KEY)");
        CHECK(lua_toboolean(modern.state(), 1));
        CHECK_FALSE(lua_toboolean(modern.state(), 2)); // kept: Keep stays
        CHECK_FALSE(lua_toboolean(modern.state(), 3));
        CHECK(text(modern.state(), 4).empty());
        // the gamepad pack's adds its own and sees Modern's
        run(pad.state(), "local M = dofile('lib/itemmarks.lua') "
                         "return M.Junk({id=1002}), M.Junk({id=2002}), ui.GetSetting(JUNK_KEY), M.Mark({id=1001})");
        CHECK(lua_toboolean(pad.state(), 1));
        CHECK(lua_toboolean(pad.state(), 2));
        CHECK(text(pad.state(), 3).empty());
        CHECK(text(pad.state(), 4) == "keep");
        CHECK(conn.sell_items().marked(1002));
        CHECK(conn.sell_items().marked(2002));
        CHECK_FALSE(conn.sell_items().marked(1001));

        // a mark set in one pack is the other's: a new frame reads the client's again
        run(pad.state(), "local M = dofile('lib/itemmarks.lua') M.SetSell({id=1002, name='Rations'}, false) "
                         "M.SetSell({id=3003, name='Bone Chips'}, true) return M.JunkIds()[1], M.JunkIds()[2]");
        CHECK(lua_tointeger(pad.state(), 1) == 2002);
        CHECK(lua_tointeger(pad.state(), 2) == 3003);
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1280, 800);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        modern_api.begin_frame();
        modern.frame();
        ImGui::Render();
        run(modern.state(), "local t = dofile('lib/itemtools.lua') "
                            "return t.Junk({id=1002}), t.Junk({id=3003}), table.concat(t.JunkIds(), ',')");
        CHECK_FALSE(lua_toboolean(modern.state(), 1));
        CHECK(lua_toboolean(modern.state(), 2));
        CHECK(text(modern.state(), 3) == "2002,3003");
        // Modern's Keep takes the Sell mark off, for both
        run(modern.state(), "local t = dofile('lib/itemtools.lua') t.SetKeep({id=3003, name='Bone Chips'}, true) "
                            "return t.Junk({id=3003}), t.Kept({id=3003})");
        CHECK_FALSE(lua_toboolean(modern.state(), 1));
        CHECK(lua_toboolean(modern.state(), 2));
        CHECK_FALSE(conn.sell_items().marked(3003));
        run(pad.state(), "local M = dofile('lib/itemmarks.lua') return M.Mark({id=3003}), M.Mark({id=2002})");
        CHECK(text(pad.state(), 1) == "keep");
        CHECK(text(pad.state(), 2) == "sell");
        // Clear every sell mark (Modern's Advanced Inventory menu)
        run(modern.state(), "local t = dofile('lib/itemtools.lua') t.ClearSell() return #t.JunkIds()");
        CHECK(lua_tointeger(modern.state(), 1) == 0);
        CHECK(conn.sell_items().empty());
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Sell marks: the hs calls validate their arguments and count the changes") {
    ScratchDir scratch("sell_marks_hs_test");
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    {
        net::ConnectionOptions options = quick_options();
        options.servers_dir = scratch.path() / "servers";
        Rig rig(MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &conn;
        app::UiApi api(host);
        fs::create_directories(scratch.path() / "pack");
        ui::lua::LuaUi lua(scratch.path() / "pack", scratch.path() / "pack.txt");
        lua.add_ui_api([&](lua_State* L) {
            api.register_functions(L);
            hailstone::test::sync_ui_api_aliases(L);
        });
        lua_State* L = lua.state();
        REQUIRE(luaL_dostring(L, R"lua(
local inv = hs.UI.inventory
local _, _, before = inv.ItemsRevision()
local bad1 = pcall(inv.SetItemsSellMarked, {{id=1002}, {id=0}}, true)
local bad2 = pcall(inv.SetItemSellMarked, -1, "", true)
local _, _, unchanged = inv.ItemsRevision()
local stored = inv.SetItemsSellMarked({{id=1002, name="Rations"}, {id=5, name=7}}, true)
local one = inv.SetItemSellMarked(9, "Nine", true)
local _, _, after = inv.ItemsRevision()
return bad1, bad2, unchanged == before, stored, one, after - before, table.concat(inv.SellMarkedItems(), ","),
  inv.ItemSellMarked(1002), inv.ItemSellMarked(4)
)lua") == LUA_OK);
        CHECK_FALSE(lua_toboolean(L, 1));
        CHECK_FALSE(lua_toboolean(L, 2));
        CHECK(lua_toboolean(L, 3));
        CHECK(lua_toboolean(L, 4));
        CHECK(lua_toboolean(L, 5));
        CHECK(lua_tointeger(L, 6) == 2);
        CHECK(std::string(lua_tostring(L, 7)) == "5,9,1002");
        CHECK(lua_toboolean(L, 8));
        CHECK_FALSE(lua_toboolean(L, 9));
        CHECK(conn.sell_items().items().at(5) == "7");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Advanced Inventory bulk destroy: what is chosen and carried, one item at a time") {
    ScratchDir scratch("inventory_bulk_destroy_test");
    MockConfig config = MockConfig::standard();
    auto& inv = config.characters[0].inventory;
    inv.push_back(make_item(2001, "Rusty Dagger", 24));
    net::Item sack = bag_item(2002, "Sack", 25);
    sack.contents.push_back({0, make_item(2003, "Pebble", 25)});
    inv.push_back(sack);
    net::Item heirloom = make_item(2004, "Heirloom", 26);
    heirloom.unknown34_37[3] = 1u << 16; // No Destroy
    inv.push_back(heirloom);
    inv.push_back(bag_item(2005, "Empty Sack", 27));
    net::ConnectionOptions options = quick_options();
    options.servers_dir = scratch.path();
    Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    REQUIRE(id_at(conn, 25, 0) == 2003u);
    conn.set_item_kept(1002, "Rations", true);
    using M = net::GameConnection::ItemJobMode;
    // worn, kept, a bag that holds something and a No Destroy item stay; a bag's content and an empty bag go
    const std::vector<net::ItemSlot> chosen{at(13), at(23), at(24), at(25), at(25, 0), at(26), at(27)};
    auto plan = conn.bulk_items_plan(M::Destroy, chosen);
    REQUIRE(plan.size() == 3);
    CHECK(plan[0].same(at(24)));
    CHECK(plan[1].same(at(25, 0)));
    CHECK(plan[2].same(at(27)));
    CHECK(conn.start_bulk_job(M::Destroy, {at(13), at(23)}) == "Nothing chosen is something you carry that can be destroyed.");

    const int moves = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
    CHECK(conn.start_bulk_job(M::Destroy, chosen).empty());
    CHECK(conn.start_bulk_job(M::Destroy, chosen) == "Already busy with your items.");
    REQUIRE(conn.item_job());
    CHECK(conn.item_job()->mode == M::Destroy);
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 24) == 0u);
    CHECK(id_at(conn, 25, 0) == 0u);
    CHECK(id_at(conn, 27) == 0u);
    CHECK(id_at(conn, 25) == 2002u);
    CHECK(id_at(conn, 26) == 2004u);
    CHECK(id_at(conn, 23) == 1002u);
    CHECK(id_at(conn, 13) == 1001u);
    CHECK_FALSE(conn.inventory().cursor());
    // each one picked up, then destroyed from the cursor
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) >= moves + 6; }));
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) == moves + 6);

    // not while something is held
    conn.click_slot(at(25), true, false);
    REQUIRE(conn.inventory().cursor());
    CHECK(conn.start_bulk_job(M::Destroy, {at(26)}) == "Put down what you are holding first.");
}

// hs.BulkItems("destroy") from code other than a shipped pack's own (which asks in its own look first): the client
// asks, with the count and the No Trade warning, and only its Yes starts the job, and only if nothing moved; Options
// Destroy (FastItemDestroy) skips the question.
TEST_CASE("Advanced Inventory bulk destroy: the client asks first unless the shipped pack did or Fast Item Destroy is on") {
    ScratchDir scratch("inventory_bulk_destroy_confirm_test");
    MockConfig config = MockConfig::standard();
    auto& inv = config.characters[0].inventory;
    inv.push_back(make_item(2001, "Rusty Dagger", 24));
    net::Item bound = make_item(2006, "Bound Ring", 26);
    bound.no_drop = 0; // No Trade
    inv.push_back(bound);
    inv.push_back(make_item(2007, "Old Boot", 27));
    inv.push_back(make_item(2008, "Bent Nail", 29));
    inv.push_back(make_item(2009, "Chipped Cup", 30));
    net::ConnectionOptions options = quick_options();
    options.servers_dir = scratch.path();
    Rig rig(std::move(config), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    app::UiHost host;
    host.in_game = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    auto bulk = [&](const char* places) {
        lua_settop(L, 0);
        const std::string code = std::string("return hs.BulkItems('destroy', ") + places + ")";
        REQUIRE(luaL_dostring(L, code.c_str()) == LUA_OK);
    };
    auto answer = [&](bool yes) {
        REQUIRE(host.client_confirm);
        CHECK_FALSE(host.confirm); // never the pack's ConfirmationDialogBox, whose Yes a script could press
        app::answer_client_confirm(host, yes);
    };

    bulk("{ 'i:24', 'i:26' }");
    CHECK(lua_tointeger(L, 1) == 2);
    CHECK(lua_isnil(L, 2));
    CHECK(lua_toboolean(L, 3)); // asked
    CHECK_FALSE(conn.item_job());
    REQUIRE(host.client_confirm);
    CHECK(host.client_confirm->text == "Destroy 2 items? 1 of them is No Trade or attuned and cannot be had back. "
                                "This cannot be undone.");
    bulk("{ 'i:27' }");
    CHECK(std::string(lua_tostring(L, 2)) == "Answer the open question first.");
    answer(false);
    CHECK_FALSE(conn.item_job());
    CHECK(id_at(conn, 24) == 2001u);

    // the items moved before the Yes: nothing is destroyed
    bulk("{ 'i:24' }");
    conn.click_slot(at(24), true, false);
    REQUIRE(conn.inventory().cursor());
    conn.click_slot(at(28), true, false);
    REQUIRE_FALSE(conn.inventory().cursor());
    answer(true);
    CHECK_FALSE(conn.item_job());
    CHECK(id_at(conn, 28) == 2001u);

    // Yes with the same items in place: the job runs
    bulk("{ 'i:27' }");
    answer(true);
    REQUIRE(conn.item_job());
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 27) == 0u);

    // Under an interface Hailstone does not ship, too, the question is the client's own window
    // (UiHost::client_confirm), which that interface may never draw nor answer: only its Yes starts the job
    host.trusted_ui = false;
    bulk("{ 'i:29' }");
    CHECK(lua_toboolean(L, 3)); // asked
    CHECK_FALSE(host.confirm);
    REQUIRE(host.client_confirm);
    CHECK(host.client_confirm->text == "Destroy 1 item? This cannot be undone.");
    bulk("{ 'i:29' }");
    CHECK(std::string(lua_tostring(L, 2)) == "Answer the open question first.");
    app::answer_client_confirm(host, false);
    CHECK_FALSE(host.client_confirm);
    CHECK_FALSE(conn.item_job());
    CHECK(id_at(conn, 29) == 2008u);
    bulk("{ 'i:29' }");
    CHECK_FALSE(conn.item_job());
    app::answer_client_confirm(host, true);
    REQUIRE(conn.item_job());
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 29) == 0u);
    host.trusted_ui = true;

    // Fast Item Destroy: no question
    conn.change_client_option(game::ClientOption::FastItemDestroy, 1);
    bulk("{ 'i:28' }");
    CHECK(lua_isnone(L, 3));
    CHECK_FALSE(host.confirm);
    REQUIRE(conn.item_job());
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 28) == 0u);
    conn.change_client_option(game::ClientOption::FastItemDestroy, 0);

    // The single item's destroy question (ConfirmationDialogBox, kConfirmDestroy): code other than the pack's own
    // cannot press its Yes through the stock-window calls; its No still works, as do the pack's own clicks
    // (hs.ClickChild notes the item rectangle of the click: it needs an ImGui context)
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> imgui{ImGui::CreateContext(), ImGui::DestroyContext};
    auto click = [&](lua_State* S, const char* code) {
        lua_settop(S, 0);
        REQUIRE(luaL_dostring(S, code) == LUA_OK);
        const bool ok = lua_toboolean(S, -1) != 0;
        lua_settop(S, 0);
        return ok;
    };
    conn.click_slot(at(30), true, false);
    REQUIRE(conn.inventory().cursor());
    conn.destroy_held();
    REQUIRE(conn.confirmation());
    REQUIRE(conn.confirmation()->id == net::kConfirmDestroy);
    CHECK(app::destructive_confirmation_up(host));
    CHECK_FALSE(click(L, "return hs.ClickChild('ConfirmationDialogBox', 'Yes_Button')"));
    CHECK_FALSE(click(L, "return hs.WindowButton('ConfirmationDialogBox', 'Yes_Button')"));
    CHECK_FALSE(click(L, "return hs.ClickChildAt('ConfirmationDialogBox', 'Yes_Button', 1, 1)"));
    REQUIRE(conn.confirmation());
    REQUIRE(conn.inventory().cursor());
    CHECK(click(L, "return hs.ClickChild('ConfirmationDialogBox', 'No_Button')"));
    CHECK_FALSE(conn.confirmation());
    REQUIRE(conn.inventory().cursor()); // still held: nothing destroyed
    conn.destroy_held();
    REQUIRE(conn.confirmation());

    lua_close(L);

    // the shipped pack's own code (the interface's state, ui::lua::pack_code) has asked already: no second question
    fs::create_directories(scratch.path() / "pack");
    ui::lua::LuaUi lua(scratch.path() / "pack", scratch.path() / "pack.txt");
    lua.add_ui_api([&](lua_State* S) { api.register_functions(S); });
    lua_State* P = lua.state();
    // the pack draws the destroy question and passes on the player's click: its Yes destroys the held item
    REQUIRE(conn.confirmation());
    CHECK(click(P, "return hs.ClickChild('ConfirmationDialogBox', 'Yes_Button')"));
    CHECK_FALSE(conn.confirmation());
    REQUIRE(rig.until([&] { return !conn.inventory().cursor(); }));
    CHECK_FALSE(app::destructive_confirmation_up(host));
    lua_settop(P, 0);
    REQUIRE(luaL_dostring(P, "return hs.BulkItems('destroy', { 'i:26' })") == LUA_OK);
    CHECK(lua_tointeger(P, 1) == 1);
    CHECK(lua_isnone(P, 3));
    lua_settop(P, 0);
    CHECK_FALSE(host.confirm);
    REQUIRE(conn.item_job());
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 26) == 0u);
}

TEST_CASE("Advanced Inventory bulk sell: the chosen carried items the open merchant buys, one sale at a time") {
    MockConfig config = MockConfig::standard();
    auto& inv = config.characters[0].inventory;
    inv.push_back(make_item(2010, "Bone Chips", 24, 3));
    inv.push_back(bag_item(2011, "Sack", 25));
    inv.push_back(make_item(2012, "Spider Silk", 26));
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    using M = net::GameConnection::ItemJobMode;
    const std::vector<net::ItemSlot> chosen{at(13), at(24), at(25), at(26)};
    CHECK(conn.start_bulk_job(M::Sell, chosen) == "Open a merchant first.");
    CHECK(conn.bulk_items_plan(M::Sell, chosen).size() == 2); // not worn, not a bag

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
    rig.server.zone.send_reliable(net::encode(open));
    REQUIRE(rig.until([&] { return conn.merchant() && conn.merchant()->open; }));

    REQUIRE(conn.start_bulk_job(M::Sell, chosen).empty());
    // each sale waits for the merchant's answer
    for (int k = 1; k <= 2; ++k) {
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ShopPlayerSell) == k; }));
        rig.run_for(std::chrono::milliseconds(200));
        CHECK(MockEqServer::count(rig.server.zone_log, net::Op::ShopPlayerSell) == k);
        std::optional<net::MerchantSell> sold;
        for (auto it = rig.server.zone_log.rbegin(); it != rig.server.zone_log.rend(); ++it)
            if (net::from_wire(it->opcode) == net::Op::ShopPlayerSell) {
                sold = net::decode_merchant_sell(*it);
                break;
            }
        REQUIRE(sold);
        CHECK(sold->slot == (k == 1 ? 24 : 26));
        CHECK(sold->quantity == (k == 1 ? 3u : 1u)); // the whole stack
        sold->price = 10;
        rig.server.zone.send_reliable(net::encode(*sold));
    }
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK(id_at(conn, 24) == 0u);
    CHECK(id_at(conn, 26) == 0u);
    CHECK(id_at(conn, 25) == 2011u);
    CHECK(id_at(conn, 13) == 1001u);
}

TEST_CASE("Advanced Inventory bulk tribute: donated one at a time to the open tribute master; a refused one goes back") {
    MockConfig config = MockConfig::standard();
    auto& inv = config.characters[0].inventory;
    net::Item gem = make_item(2020, "Gem", 24);
    gem.favor = 50;
    inv.push_back(gem);
    inv.push_back(make_item(2021, "Lint", 25)); // worth no favour
    net::Item ruby = make_item(2022, "Ruby", 26);
    ruby.favor = 10;
    inv.push_back(ruby);
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    put_coin_away(conn);
    using M = net::GameConnection::ItemJobMode;
    const std::vector<net::ItemSlot> chosen{at(13), at(24), at(25), at(26)};
    CHECK(conn.start_bulk_job(M::Tribute, chosen) == "Open a tribute master first.");
    auto master = *conn.world().player();
    master.id = 77;
    master.is_npc = true;
    conn.world_for_test().spawns[77] = master;
    rig.server.zone.send_reliable(net::encode(net::StartTribute{conn.world().player_id, 77, 1}));
    REQUIRE(rig.until([&] { return conn.tribute().master_id == 77u; }));
    CHECK(conn.bulk_items_plan(M::Tribute, chosen).size() == 2);

    REQUIRE(conn.start_bulk_job(M::Tribute, chosen).empty());
    auto donation = [&](int k) {
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::TributeItem) == k; }));
        std::optional<net::TributeItem> t;
        for (auto it = rig.server.zone_log.rbegin(); it != rig.server.zone_log.rend() && !t; ++it)
            if (net::from_wire(it->opcode) == net::Op::TributeItem) t = net::decode_tribute_item(*it);
        REQUIRE(t);
        CHECK(t->slot.same(net::ItemSlot::possessions(net::kSlotCursor))); // from the cursor, as the window's Donate
        CHECK(t->master_id == 77u);
        REQUIRE(conn.inventory().cursor());
        return *t;
    };
    net::TributeItem first = donation(1);
    CHECK(conn.inventory().cursor()->id == 2020u);
    rig.run_for(std::chrono::milliseconds(200)); // the next waits for the answer
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::TributeItem) == 1);
    first.points = 50;
    rig.server.zone.send_reliable(net::encode(first));
    net::TributeItem second = donation(2);
    CHECK(conn.inventory().cursor()->id == 2022u);
    second.points = 0; // refused
    rig.server.zone.send_reliable(net::encode(second));
    REQUIRE(rig.until([&] { return !conn.item_job(); }));
    CHECK_FALSE(conn.inventory().cursor());
    CHECK(id_at(conn, 24) == 0u);
    CHECK(id_at(conn, 25) == 2021u);
    CHECK(id_at(conn, 26) == 2022u); // back in its slot
    CHECK(conn.tribute().last_donation == 0);
}

TEST_CASE("/finditem and /advi go to the Advanced Inventory's handler") {
    Rig rig;
    REQUIRE(rig.to_zone());
    std::vector<std::pair<std::string, std::string>> calls;
    rig.conn.set_client_commands([&](std::string_view h, const std::string& args) {
        calls.emplace_back(std::string(h), args);
        return true;
    });
    rig.conn.send_command("/finditem rusty dagger");
    rig.conn.send_command("/ADVI");
    REQUIRE(calls.size() == 2);
    CHECK(calls[0] == std::pair<std::string, std::string>{"Hailstone_finditem", "rusty dagger"});
    CHECK(calls[1] == std::pair<std::string, std::string>{"Hailstone_finditem", ""});
}

TEST_CASE("/camera goes to the client's camera handler (docs/isometric.md)") {
    Rig rig;
    REQUIRE(rig.to_zone());
    std::vector<std::pair<std::string, std::string>> calls;
    rig.conn.set_client_commands([&](std::string_view h, const std::string& args) {
        calls.emplace_back(std::string(h), args);
        return true;
    });
    rig.conn.send_command("/camera");
    rig.conn.send_command("/camera reveal 25");
    rig.conn.send_command("/CAMERA iso");
    REQUIRE(calls.size() == 3);
    CHECK(calls[0] == std::pair<std::string, std::string>{"Hailstone_camera", ""});
    CHECK(calls[1] == std::pair<std::string, std::string>{"Hailstone_camera", "reveal 25"});
    CHECK(calls[2] == std::pair<std::string, std::string>{"Hailstone_camera", "iso"});
}

TEST_CASE("/chattabs goes to the client's chat tab handler, not through the original's table") {
    // Hailstone's own command: an exact word after the original's table found nothing (a prefix of it, such as
    // /chatt, stays "not a valid command", and the table keeps the original's prefix matching).
    CHECK(game::parse_command_line("/chattabs status", false).kind == game::CommandLine::Kind::Invalid);
    Rig rig;
    REQUIRE(rig.to_zone());
    std::vector<std::pair<std::string, std::string>> calls;
    rig.conn.set_client_commands([&](std::string_view h, const std::string& args) {
        calls.emplace_back(std::string(h), args);
        return true;
    });
    rig.conn.send_command("/ChatTabs status");
    rig.conn.send_command("/chattabs");
    rig.conn.send_command("/chatt status");
    REQUIRE(calls.size() == 2);
    CHECK(calls[0] == std::pair<std::string, std::string>{"Hailstone_chattabs", "status"});
    CHECK(calls[1] == std::pair<std::string, std::string>{"Hailstone_chattabs", ""});
}

TEST_CASE("Advanced Inventory: the bank as last seen is listed, marked stale, and out of reach") {
    fs::path src = ui_dir() / "modern";
    ScratchDir scratch("inventory_manager_bank_seen");
    fs::path dir = scratch.path();
    fs::copy(src, dir / "modern", fs::copy_options::recursive);

    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
    {
        MockConfig config = MockConfig::standard();
        net::Item bag = bag_item(17005, "Large Sack", 0);
        bag.slot = net::ItemSlot{net::kInvBank, 3, -1, -1, 0, 0};
        net::Item ring = make_item(9990, "Fine Steel Ring", 0);
        ring.slot = net::ItemSlot{net::kInvBank, 3, 1, -1, 0, 0};
        bag.contents.push_back({1, ring});
        config.characters[0].inventory.push_back(bag);
        net::ConnectionOptions options = quick_options();
        options.servers_dir = dir / "servers";
        Rig rig(std::move(config), options);
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        put_coin_away(conn);
        // the next zone-in leaves the bank out (EQEmu's Inventory:LazyLoadBank)
        rig.server.config.characters[0].inventory.pop_back();
        const int entries = rig.server.zone_entries;
        rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
        REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && conn.state() == net::ConnectionState::InZone; }));
        REQUIRE(rig.until([&] { return conn.player_status().max_hp != 0; }));
        REQUIRE_FALSE(conn.bank_live());

        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.game = &rig.game;
        host.conn = &conn;
        app::UiApi api(host);
        api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
        ui::lua::LuaUi lua(dir / "modern", dir / "modern.txt");
        lua.add_ui_api([&](lua_State* L) {
            api.register_functions(L);
            lua_pushcfunction(L, [](lua_State* S) { lua_pushboolean(S, 1); return 1; });
            lua_setfield(L, -2, "InGame");
            hailstone::test::sync_ui_api_aliases(L);
        });
        lua_State* L = lua.state();
        auto frames = [&] {
            for (int i = 0; i < 3; ++i) {
                api.begin_frame();
                frame(lua);
                rig.step();
            }
        };

        REQUIRE(luaL_dostring(L, R"lua(
local rows, bank, ring = hs.AllItems(), nil, nil
for _, r in ipairs(rows) do
  if r.place == "b:3" then bank = r end
  if r.place == "b:3:1" then ring = r end
end
local live, age = hs.BankSeen()
local n, _, found = hs.FindItems("bank", "steel ring")
local carried = hs.AllItems()[2]
return bank and bank.stale, ring and ring.stale, ring and ring.bag, live, age, n, found[1] and found[1].stale,
  carried.stale == nil
)lua") == LUA_OK);
        CHECK(lua_toboolean(L, 1));
        CHECK(lua_toboolean(L, 2));
        CHECK(std::string(lua_tostring(L, 3)) == "Large Sack");
        CHECK_FALSE(lua_toboolean(L, 4));
        CHECK(lua_isinteger(L, 5));
        CHECK(lua_tointeger(L, 6) == 1);
        CHECK(lua_toboolean(L, 7));
        CHECK(lua_toboolean(L, 8)); // only banked rows are ever stale
        lua_settop(L, 0);

        // Nothing reaches the copy: a bank click, a withdraw, a destroy.
        const int moves = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
        REQUIRE(luaL_dostring(L, R"lua(
hs.BankSlotClick(3, nil, "left", false)
hs.BankSlotClick(3, 1, "left", false)
local w = hs.BulkItems("withdraw", { "b:3:1" }, true)
local d = hs.BulkItems("destroy", { "b:3" }, true)
return w, d
)lua") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 0);
        CHECK(lua_tointeger(L, 2) == 0);
        lua_settop(L, 0);
        CHECK(conn.inventory().cursor() == nullptr);

        // The window draws the stale rows in both views.
        api.show("InventoryManagerWnd", true);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('advinv.view', 'list') ui.SetSetting('advinv.place', 'bank')") == LUA_OK);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        REQUIRE(luaL_dostring(L, "ui.SetSetting('advinv.view', 'grid')") == LUA_OK);
        frames();
        CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        CHECK(MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) == moves);

        // Opened at a banker, the bank is what the server has: no longer stale (here, empty, as nothing came).
        REQUIRE(conn.activate_bank(rig.server.config.own_spawn_id));
        REQUIRE(luaL_dostring(L, R"lua(
local stale = 0
for _, r in ipairs(hs.AllItems()) do if r.stale then stale = stale + 1 end end
return stale, (hs.BankSeen())
)lua") == LUA_OK);
        CHECK(lua_tointeger(L, 1) == 0);
        CHECK(lua_toboolean(L, 2));
        lua_settop(L, 0);
    }
    ImGui::DestroyContext(ctx);
}
