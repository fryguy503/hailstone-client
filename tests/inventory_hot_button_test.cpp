// An inventory slot onto a hot bar (game/hot_button_menu.h inventory_hot_button, hot_button_item_slot): the left
// button held on a slot puts an item link or an inventory slot hotbutton on the cursor (CInvSlotWnd::
// HandleLButtonHeld, 0x6947f0), a click on a bar puts it there (0x552e00), and a link finds its item where it
// is now. The Lua side (hs.ClickSlot "leftheld", hs.BagSlotClick) against the mock server.
#include <doctest/doctest.h>

#include <array>
#include <string>

#include <imgui.h>
#include <lua.hpp>

#include "app/actions_ui.h"
#include "app/lua_ui.h"
#include "core/config.h"
#include "core/file_writer.h"
#include "core/ini_file.h"
#include "game/hot_button_menu.h"
#include "game/hotbuttons.h"
#include "game/inventory.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"
#include "scratch_dir.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

net::Item item(std::uint32_t id, const char* name, std::int16_t slot, const char* serial, bool bag = false) {
    net::Item it;
    it.id = id;
    it.name = name;
    it.serial = serial;
    it.slot = net::ItemSlot::possessions(slot);
    if (bag) {
        it.item_class = 1;
        it.bag_slots = 8;
    }
    return it;
}

std::string run(lua_State* L, const std::string& code) {
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        std::string e = lua_tostring(L, -1);
        lua_settop(L, 0);
        return "error: " + e;
    }
    std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
    lua_settop(L, 0);
    return out;
}

} // namespace

TEST_CASE("inventory hot button: what the held left button attaches") {
    using game::HotButtonType;
    const net::Item potion = item(13005, "Potion", 25, "0000000000001234");

    // An item without Shift or Ctrl: a link to it (no slot, its GUID and id, no label or icon of its own).
    auto link = game::inventory_hot_button(net::ItemSlot::possessions(25), &potion, false);
    REQUIRE(link);
    CHECK(link->type == HotButtonType::ItemLink);
    CHECK(link->slot == -1);
    CHECK(link->guid == "0000000000001234");
    CHECK(link->item_id == 13005);
    CHECK(link->label.empty());
    CHECK(link->icon_type == -1);
    // in a bag too
    auto in_bag = game::inventory_hot_button(net::ItemSlot::possessions(23, 4), &potion, false);
    REQUIRE(in_bag);
    CHECK(in_bag->type == HotButtonType::ItemLink);

    // Shift or Ctrl, or an empty slot: the slot itself, top-level slots only.
    auto slot = game::inventory_hot_button(net::ItemSlot::possessions(25), &potion, true);
    REQUIRE(slot);
    CHECK(slot->type == HotButtonType::InventorySlot);
    CHECK(slot->slot == 25);
    auto empty = game::inventory_hot_button(net::ItemSlot::possessions(13), nullptr, false);
    REQUIRE(empty);
    CHECK(empty->type == HotButtonType::InventorySlot);
    CHECK(empty->slot == 13);
    CHECK_FALSE(game::inventory_hot_button(net::ItemSlot::possessions(23, 4), &potion, true));
    CHECK_FALSE(game::inventory_hot_button(net::ItemSlot::possessions(23, 4), nullptr, false));

    // Not the possessions (a bank slot), not an invalid slot.
    CHECK_FALSE(game::inventory_hot_button(net::ItemSlot{net::kInvBank, 3, -1, -1, 0, 0}, &potion, false));
    CHECK_FALSE(game::inventory_hot_button(net::ItemSlot::possessions(-1), &potion, false));
}

TEST_CASE("inventory hot button: a link finds its item by serial, else by id") {
    game::Inventory inv;
    net::Item bag = item(1003, "Backpack", 23, "0000000000000010", true);
    net::BagItem inside;
    inside.index = 2;
    inside.item = item(13005, "Potion", 23, "0000000000000020");
    bag.contents.push_back(inside);
    std::vector<net::Item> all{bag, item(13005, "Potion", 30, "0000000000000030"),
                               item(13005, "Potion", net::kSlotCursor, "0000000000000040")};
    inv.load(all);

    game::HotButton link;
    link.type = game::HotButtonType::ItemLink;
    link.slot = -1;
    link.item_id = 13005;

    link.guid = "0000000000000030";
    auto at = game::hot_button_item_slot(inv, link);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(30)));
    // the serial in a bag wins over an earlier slot holding the same item id
    link.guid = "0000000000000020";
    at = game::hot_button_item_slot(inv, link);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(23, 2)));
    // a serial no item has (a new zone's serials): the first item with the id, the bag's contents after the bag
    link.guid = "0000000000009999";
    at = game::hot_button_item_slot(inv, link);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(23, 2)));
    // never the cursor: only the cursor's item has this serial, so the id finds another
    link.guid = "0000000000000040";
    at = game::hot_button_item_slot(inv, link);
    REQUIRE(at);
    CHECK_FALSE(at->same(net::ItemSlot::possessions(net::kSlotCursor)));
    // nothing with the id
    link.guid = "0000000000000000";
    link.item_id = 1;
    CHECK_FALSE(game::hot_button_item_slot(inv, link));

    // An inventory slot button: its slot, item or not; not the cursor.
    game::HotButton slot;
    slot.type = game::HotButtonType::InventorySlot;
    slot.slot = 24;
    at = game::hot_button_item_slot(inv, slot);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(24)));
    slot.slot = net::kSlotCursor;
    CHECK_FALSE(game::hot_button_item_slot(inv, slot));
    // other buttons have no item
    game::HotButton social;
    social.type = game::HotButtonType::Social;
    CHECK_FALSE(game::hot_button_item_slot(inv, social));
}

TEST_CASE("inventory hot button: a link found by its id takes that item's serial and is saved") {
    // CHotButtonWnd_UpdateButtonStates @0x5516c0: FindItemByGUID, else FindItemByID, and on the id match the record
    // takes the item's GUID and SaveHotButtonsToIni runs.
    game::Inventory inv;
    inv.load({item(13005, "Potion", 25, "0000000000000050"), item(13005, "Potion", 26, "0000000000000060")});
    game::HotButton link;
    link.type = game::HotButtonType::ItemLink;
    link.slot = -1;
    link.item_id = 13005;

    // Its serial found: nothing changes.
    link.guid = "0000000000000060";
    CHECK_FALSE(game::rebind_hot_button_link(inv, link));
    CHECK(link.guid == "0000000000000060");
    // A serial no item has (another zone's): the first with the id, whose serial the link keeps from now on.
    link.guid = "0000000000009999";
    CHECK(game::rebind_hot_button_link(inv, link));
    CHECK(link.guid == "0000000000000050");
    CHECK_FALSE(game::rebind_hot_button_link(inv, link));
    // No serial saved at all: the same.
    link.guid.clear();
    CHECK(game::rebind_hot_button_link(inv, link));
    CHECK(link.guid == "0000000000000050");
    // Nothing with the id: left as it was (the button shows eqstr 0x1952).
    link.guid = "0000000000009999";
    link.item_id = 1;
    CHECK_FALSE(game::rebind_hot_button_link(inv, link));
    CHECK(link.guid == "0000000000009999");
    // Not a link.
    game::HotButton slot;
    slot.type = game::HotButtonType::InventorySlot;
    slot.slot = 25;
    CHECK_FALSE(game::rebind_hot_button_link(inv, slot));

    // The bars: a re-bound link is written to the character's file on the file thread.
    test::ScratchDir dir("hot_button_rebind");
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    const auto ini = dir.path() / "hotbuttons.ini";
    actions.enter_zone(ini);
    link.item_id = 13005;
    link.guid = "0000000000009999";
    actions.hot_buttons().current(0, 3) = link;
    CHECK(actions.rebind_item_links(inv));
    CHECK(actions.hot_buttons().current(0, 3).guid == "0000000000000050");
    CHECK_FALSE(actions.rebind_item_links(inv)); // the same inventory and pages: not looked at again
    core::file_writer().flush();
    IniFile saved;
    saved.load(ini);
    game::HotButtonStore reread;
    reread.load(saved);
    CHECK(reread.at(0, 0, 3).type == game::HotButtonType::ItemLink);
    CHECK(reread.at(0, 0, 3).guid == "0000000000000050");
}

TEST_CASE("inventory hot button: the bars' kept item slots answer as the search does, until the inventory changes") {
    game::Inventory inv;
    std::vector<net::Item> all{item(13005, "Potion", 30, "0000000000000030"),
                               item(13006, "Elixir", 31, "0000000000000031")};
    inv.load(all);
    game::HotButton potion;
    potion.type = game::HotButtonType::ItemLink;
    potion.slot = -1;
    potion.item_id = 13005;
    potion.guid = "0000000000000030";
    game::HotButton elixir = potion;
    elixir.item_id = 13006;
    elixir.guid = "0000000000000031";
    game::HotButton slot_button;
    slot_button.type = game::HotButtonType::InventorySlot;
    slot_button.slot = 24;

    game::HotButtonItemSlots slots;
    for (int frame = 0; frame < 3; ++frame) { // (asked every frame: the same answers)
        auto at = slots.find(inv, potion);
        REQUIRE(at);
        CHECK(at->same(net::ItemSlot::possessions(30)));
        at = slots.find(inv, elixir);
        REQUIRE(at);
        CHECK(at->same(net::ItemSlot::possessions(31)));
        at = slots.find(inv, slot_button);
        REQUIRE(at);
        CHECK(at->same(net::ItemSlot::possessions(24)));
    }
    // The potion moves: the inventory's revision changes, and the link finds it where it is now.
    REQUIRE(inv.swap(net::ItemSlot::possessions(30), net::ItemSlot::possessions(25)));
    auto at = slots.find(inv, potion);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(25)));
    CHECK(at->same(*game::hot_button_item_slot(inv, potion)));
    // Gone: none, as the search says.
    REQUIRE(inv.take(net::ItemSlot::possessions(25)));
    CHECK_FALSE(slots.find(inv, potion));
    CHECK_FALSE(game::hot_button_item_slot(inv, potion));
    // Another inventory (a new connection) is searched anew.
    game::Inventory other;
    other.load({item(13005, "Potion", 27, "0000000000000030")});
    at = slots.find(other, potion);
    REQUIRE(at);
    CHECK(at->same(net::ItemSlot::possessions(27)));
}

TEST_CASE("inventory hot button: held on a slot, dropped on a bar") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(item(1003, "Backpack", 23, "0000000000000010", true));
    config.characters[0].inventory.push_back(item(13005, "Potion", 25, "0000000000000020"));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    game::HotButtonStore store;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    host.hot_buttons = &store;
    host.set_hot_button = [&](int bar, int button, const game::HotButton& b) { store.current(bar, button) = b; };
    int pressed = -1;
    host.press_hot_button = [&](int, int button, bool) { pressed = button; };
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");

    // hs.HasSlot: a possessions slot, and a bag place only inside the bag that slot holds (empty places count).
    CHECK(run(L, "return hs.HasSlot(0)") == "true");
    CHECK(run(L, "return hs.HasSlot(33)") == "true");
    CHECK(run(L, "return hs.HasSlot(34)") == "false");
    CHECK(run(L, "return hs.HasSlot(-1)") == "false");
    CHECK(run(L, "return hs.HasSlot(23, 0)") == "true");
    CHECK(run(L, "return hs.HasSlot(23, 7)") == "true");
    CHECK(run(L, "return hs.HasSlot(23, 8)") == "false"); // the backpack has 8 places
    CHECK(run(L, "return hs.HasSlot(25, 0)") == "false"); // a potion is no bag
    CHECK(run(L, "return hs.HasSlot(24, 0)") == "false"); // nothing there
    CHECK(run(L, "return hs.HasSlot(13, 0)") == "false"); // a worn slot holds no open bag
    host.in_game = false;
    CHECK(run(L, "return hs.HasSlot(23)") == "false");
    host.in_game = true;

    // hs.BagSlotClick and hs.BagSlotItem: only the open bag's own places. -1 would be the bag itself (sub -1), and an
    // index of 65536 + k would alias place k as an int16.
    CHECK(run(L, "return hs.ClickSlot(23, nil, 'right')") == "true"); // opens the backpack: Pack1
    REQUIRE(run(L, "return hs.WindowShown('Pack1')") == "true");
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 0, 'right')") == "true");
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 7, 'right')") == "true");
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 8, 'right')") == "false");
    CHECK(run(L, "return hs.BagSlotClick('Pack1', -1, 'right')") == "false");
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 65536, 'right')") == "false");
    CHECK(run(L, "return hs.BagSlotItem('Pack1', -1).name") == "Backpack"); // (-1: the bag itself, as documented)
    CHECK(run(L, "return hs.BagSlotItem('Pack1', 65536)") == "nil");
    run(L, "hs.ShowWindow('Pack1', false)"); // closed again
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 0, 'right')") == "false");

    // The mock's profile has coin on the cursor (a type 3 attachment: nothing attaches over it). Into the purse first.
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'leftheld')") == "false");
    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});

    // The potion held: a link on the cursor, the potion still in its slot.
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'leftheld')") == "true");
    CHECK(run(L, "return hs.HoldingButton()") == "true");
    CHECK(conn.inventory().at(net::ItemSlot::possessions(25)) != nullptr);
    CHECK(conn.inventory().cursor() == nullptr);
    // only one on the cursor at a time
    CHECK(run(L, "return hs.ClickSlot(23, nil, 'leftheld')") == "false");
    CHECK(run(L, "return hs.ClickHotButton('HotButtonWnd', 'HB_Button4', 'left')") == "true");
    CHECK(pressed == -1); // put there, not pressed
    CHECK(run(L, "return hs.HoldingButton()") == "false");
    CHECK(store.current(0, 3).type == game::HotButtonType::ItemLink);
    CHECK(store.current(0, 3).guid == "0000000000000020");
    CHECK(store.current(0, 3).item_id == 13005);
    CHECK(run(L, "return (hs.HotButton('HotButtonWnd', 'HB_Button4'))") == "item");

    // Alt (GetKeyboardFlags & 0xc): the slot itself.
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'leftheld')") == "true");
    CHECK(run(L, "return hs.ClickHotButton('HotButtonWnd', 'HB_Button5', 'left')") == "true");
    CHECK(store.current(0, 4).type == game::HotButtonType::InventorySlot);
    CHECK(store.current(0, 4).slot == 25);
    // Alt on a bag's slot: nothing
    CHECK(run(L, "return hs.ClickSlot(23, 0, 'leftheld')") == "false");
    ImGui::GetIO().KeyAlt = false;

    // Shift or Ctrl are not the original's flags: still the item link.
    // Each onto an empty button: a drop onto a full one puts the old button on the cursor.
    int index = 5;
    for (bool* key : {&ImGui::GetIO().KeyShift, &ImGui::GetIO().KeyCtrl}) {
        *key = true;
        CHECK(run(L, "return hs.ClickSlot(25, nil, 'leftheld')") == "true");
        CHECK(run(L, "return hs.ClickHotButton('HotButtonWnd', 'HB_Button" + std::to_string(index + 1) + "', 'left')") == "true");
        CHECK(store.current(0, index).type == game::HotButtonType::ItemLink);
        CHECK(run(L, "return hs.HoldingButton()") == "false");
        *key = false;
        ++index;
    }

    // An item on the cursor: no hotbutton (CCursorAttachment::RemoveAttachment), and the click still picks up.
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    REQUIRE(conn.inventory().cursor() != nullptr);
    CHECK(run(L, "return hs.ClickSlot(23, nil, 'leftheld')") == "false");
    CHECK(run(L, "return hs.HoldingButton()") == "false");

    lua_close(L);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("inventory hot button: live stack counts follow item links and fixed slots") {
    ScratchDir files("hot_button_stack_count");
    GameDir game_dir(files.path());
    net::GameConnection conn(game_dir, {});
    const auto top = net::ItemSlot::possessions(25);

    net::Item arrows = item(8005, "Arrow", top.slot, "0000000000000030");
    arrows.max_stack = 100;
    arrows.stack_count = 13;
    net::Item bag = item(1003, "Backpack", 23, "0000000000000010", true);
    net::Item spare = arrows;
    spare.serial = "0000000000000031";
    spare.stack_count = 8;
    bag.contents.push_back({2, spare});
    net::Item held = arrows;
    held.slot = net::ItemSlot::possessions(net::kSlotCursor);
    held.stack_count = 30;
    net::Item banked = arrows;
    banked.slot = {net::kInvBank, 0, -1, -1, 0, 0};
    banked.stack_count = 50;
    net::Item sword = item(5019, "Sword", 26, "0000000000000040");
    conn.receive_zone_packet_for_test(net::encode_char_inventory({arrows, bag, held, banked, sword}));

    game::HotButtonStore store;
    store.current(0, 0) = *game::inventory_hot_button(top, &arrows, false);
    store.current(0, 0).label = "99"; // An assigned label has no effect on the quantity.
    store.current(0, 1) = *game::inventory_hot_button(top, &arrows, true);
    store.current(0, 2) = *game::inventory_hot_button(sword.slot, &sword, false);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    host.hot_buttons = &store;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    REQUIRE(luaL_dostring(L, R"lua(
local info = {}
function count(button)
  return hs.HotButtonInfo('HotButtonWnd', 'HB_Button' .. button, info).stackCount
end
)lua") == LUA_OK);
    CHECK(run(L, "return type(count(1))") == "number");
    CHECK(run(L, "return count(1)") == "21");
    CHECK(run(L, "return count(2)") == "13");
    CHECK(run(L, "return count(3)") == "nil");

    // Consuming part of the stack changes its count in place.
    conn.receive_zone_packet_for_test(net::encode_delete_item({top, net::ItemSlot::invalid(), static_cast<std::uint32_t>(-12)}));
    CHECK(run(L, "return count(1)") == "9");
    CHECK(run(L, "return count(2)") == "1");

    // The linked serial is gone, so the item link still sees the other carried stack by ID.
    conn.receive_zone_packet_for_test(net::encode_char_inventory({bag, held, banked, sword}));
    CHECK(run(L, "return count(2)") == "nil");
    CHECK(run(L, "return count(1)") == "8");

    // A reused Lua record loses its quantity after the last carried stack goes away.
    conn.receive_zone_packet_for_test(net::encode_char_inventory({held, banked, sword}));
    CHECK(run(L, "return count(1)") == "nil");
    lua_close(L);
}

TEST_CASE("cursor attachment: a single stackable item has a quantity of 1, an item that does not stack has none") {
    ImGuiContext* ctx = ImGui::CreateContext();
    MockConfig config = MockConfig::standard();
    net::Item arrow = item(8005, "Arrow", 25, "0000000000000030");
    arrow.max_stack = 100;
    arrow.stack_count = 1;
    config.characters[0].inventory.push_back(arrow);
    config.characters[0].inventory.push_back(item(5019, "Sword", 26, "0000000000000031"));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");

    // (the mock's profile has coin on the cursor: into the purse first)
    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});

    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    REQUIRE(conn.inventory().cursor() != nullptr);
    CHECK(run(L, "return hs.CursorAttachment().quantity") == "1");
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true"); // put back
    REQUIRE(conn.inventory().cursor() == nullptr);

    CHECK(run(L, "return hs.ClickSlot(26, nil, 'left')") == "true");
    REQUIRE(conn.inventory().cursor() != nullptr);
    CHECK(run(L, "return hs.CursorAttachment().quantity") == "nil");

    lua_close(L);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("cursor attachment: coin on the cursor is reported with its type and count") {
    ImGuiContext* ctx = ImGui::CreateContext();
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");

    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});
    CHECK(run(L, "return hs.CursorAttachment()") == "nil");

    // 5 of the first coin the purse has (0 platinum .. 3 copper) onto the cursor
    int taken = -1;
    for (int t = 0; t < 4 && taken < 0; ++t) {
        conn.inventory_money_button(t, 5, nullptr);
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)] == 5) taken = t;
    }
    REQUIRE(taken >= 0);
    CHECK(run(L, "return hs.CursorAttachment().coin") == std::to_string(taken));
    CHECK(run(L, "return hs.CursorAttachment().quantity") == "5");
    CHECK(run(L, "return hs.CursorAttachment().icon") == "nil");
    CHECK(run(L, "return hs.CursorAttachment().iconRect ~= nil") == "true");

    // back into the purse: nothing on the cursor
    conn.inventory_money_button(taken, -1, nullptr);
    CHECK(run(L, "return hs.CursorAttachment()") == "nil");

    lua_close(L);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("cursor attachment: a shown box's hot button or book spell is drawn from its frame's record, at this mouse") {
    ImGuiContext* ctx = ImGui::CreateContext();
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
    REQUIRE(run(L, "return hs.CursorAttachment()") == "nil");

    // The box's /hotbutton social: its face, with its label (no icon: a social's face is its label).
    host.box_cursor = net::box::UiCursor{net::box::UiCursorKind::HotButton, net::box::UiCursorIcon::None, 0, "Pull"};
    CHECK(run(L, "return hs.CursorAttachment().button") == "true");
    CHECK(run(L, "return hs.CursorAttachment().text") == "Pull");
    CHECK(run(L, "return hs.CursorAttachment().bgRect ~= nil") == "true");
    CHECK(run(L, "return hs.CursorAttachment().spell") == "nil");
    // A book spell: its name, not a button's face.
    host.box_cursor = net::box::UiCursor{net::box::UiCursorKind::BookSpell, net::box::UiCursorIcon::Spell, 3, "Strike"};
    CHECK(run(L, "return hs.CursorAttachment().spell") == "Strike");
    CHECK(run(L, "return hs.CursorAttachment().button") == "nil");
    // An item held (the copy's cursor) is drawn over it: the box holds one thing at a time, and the item is the
    // server's.
    CHECK(run(L, "return hs.ClickSlot(13, nil, 'left')") == "true"); // (the sword: one, so no quantity asked)
    REQUIRE(conn.inventory().cursor() != nullptr);
    CHECK(run(L, "return hs.CursorAttachment().spell") == "nil");
    host.box_cursor.reset();

    lua_close(L);
    ImGui::DestroyContext(ctx);
}
