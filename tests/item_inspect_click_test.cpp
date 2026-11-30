// A left click with Alt held on an item slot shows the item's display, as the right button held does, instead of
// picking the item up: hs.ClickSlot (the inventory and bag slots' logic), hs.BagSlotClick (a bag window's places)
// and hs.ClickChild (any stock window's item child). The Lua packs report the click this way; the modifier is
// checked here for the API callers that pass "left".
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "game/inventory.h"
#include "net/player_packets.h"
#include "mock_server/harness.h"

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

TEST_CASE("item inspect: a left click with Alt shows the item's display, not a pick-up") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs click functions read the keyboard's modifiers
    ImGui::GetIO().IniFilename = nullptr;
    MockConfig config = MockConfig::standard();
    net::Item potion = item(13005, "Potion", 25, "0000000000000020");
    net::Item bag = item(1003, "Backpack", 23, "0000000000000010", true);
    net::Item inside = item(1002, "Dagger", 23, "0000000000000011");
    bag.contents.push_back({2, inside});
    net::Item banked = item(5019, "Banked Sword", 0, "0000000000000030");
    banked.slot = {net::kInvBank, 0, -1, -1, 0, 0};
    config.characters[0].inventory.push_back(potion);
    config.characters[0].inventory.push_back(bag);
    config.characters[0].inventory.push_back(banked);
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    std::vector<std::uint32_t> inspected;
    host.inspect_item = [&](const net::Item& it) { inspected.push_back(it.id); };
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");

    const net::ItemSlot potion_slot = net::ItemSlot::possessions(25);
    const net::ItemSlot bank_slot{net::kInvBank, 0, -1, -1, 0, 0};

    // The inventory slot: Alt + left shows the potion and leaves it where it is, with nothing on the cursor.
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    REQUIRE(inspected.size() == 1);
    CHECK(inspected.back() == 13005);
    CHECK(conn.inventory().at(potion_slot) != nullptr);
    CHECK(conn.inventory().cursor() == nullptr);

    // Without Alt the same click picks it up, and again puts it down.
    ImGui::GetIO().KeyAlt = false;
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    REQUIRE(conn.inventory().cursor() != nullptr);
    CHECK(conn.inventory().cursor()->id == 13005);
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    CHECK(conn.inventory().cursor() == nullptr);
    REQUIRE(conn.inventory().at(potion_slot) != nullptr);

    // A bag's place: the bag opens on its quick right click, then Alt + left shows the place's item.
    CHECK(run(L, "return hs.ClickSlot(23, nil, 'right')") == "true");
    REQUIRE(run(L, "return hs.WindowShown('Pack1')") == "true");
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 2, 'left')") == "true");
    REQUIRE(inspected.size() == 2);
    CHECK(inspected.back() == 1002);
    CHECK(conn.inventory().cursor() == nullptr);

    // The potion on the cursor stays there: an empty place is inspected (nothing to show), not a put-down.
    ImGui::GetIO().KeyAlt = false;
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true");
    REQUIRE(conn.inventory().cursor() != nullptr);
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.BagSlotClick('Pack1', 0, 'left')") == "true");
    CHECK(conn.inventory().cursor() != nullptr);
    CHECK(inspected.size() == 2); // an empty place has nothing to inspect
    ImGui::GetIO().KeyAlt = false;
    CHECK(run(L, "return hs.ClickSlot(25, nil, 'left')") == "true"); // put it back
    CHECK(conn.inventory().cursor() == nullptr);

    // Any stock window's item child: the bank's first slot, filled from the zone-in inventory. With the bank closed
    // its slots take nothing (CInvSlot::HandleLButtonUp @0x695670 returns before the Alt test for a bank slot past
    // the open window's count, InvSlot_IsBankSlotBeyondLimit @00694140).
    REQUIRE(conn.inventory().at(bank_slot) != nullptr);
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.ClickChild('BankWnd', 'BW_BankSlot0', 'left')") == "true");
    CHECK(inspected.size() == 2);
    // Without Alt the child is the window's own to handle (the bank is not open here, so it takes nothing).
    ImGui::GetIO().KeyAlt = false;
    CHECK(run(L, "return hs.ClickChild('BankWnd', 'BW_BankSlot0', 'left')") == "false");
    CHECK(inspected.size() == 2);

    // At a banker the open window's slot shows its item; the other bank window (the 16-slot one, not the one open
    // for this account's 24) does not.
    rig.server.add_spawn(make_spawn("Banker", 60, 1, 1, 5.0f, 5.0f, 3.0f));
    REQUIRE(rig.until([&] { return conn.world().spawns.count(60) == 1; }));
    REQUIRE(conn.activate_bank(60));
    REQUIRE(conn.bank()->slots == 24);
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.ClickChild('BigBankWnd', 'BIGB_BankSlot0', 'left')") == "true");
    REQUIRE(inspected.size() == 3);
    CHECK(inspected.back() == 5019);
    CHECK(run(L, "return hs.ClickChild('BankWnd', 'BW_BankSlot0', 'left')") == "true");
    CHECK(inspected.size() == 3);
    CHECK(conn.inventory().cursor() == nullptr);
    ImGui::GetIO().KeyAlt = false;

    // The inspect container: Alt + left click does nothing there (CInvSlot::HandleLButtonUp @0x695670 returns
    // before its Alt test), though the slot holds an item. Its items carry only a name and an icon, so the display
    // would have nothing to show either way; this pins that the click is taken and nothing is shown or picked up.
    net::InspectAnswer answer;
    answer.requester = answer.player = conn.world().player_id;
    answer.names[13] = "Rusty Short Sword";
    answer.icons.fill(0xffffffffu);
    answer.icons[13] = 592;
    conn.receive_zone_packet_for_test(net::encode(answer));
    REQUIRE(conn.inspect_view());
    REQUIRE(run(L, "return hs.WindowShown('InspectWnd')") == "true"); // fills the slots from the answer
    CHECK(run(L, "return hs.SlotItem('InspectWnd', 'InvSlot13').name") == "Rusty Short Sword");
    const std::size_t before = inspected.size();
    ImGui::GetIO().KeyAlt = true;
    CHECK(run(L, "return hs.ClickChild('InspectWnd', 'InvSlot13', 'left')") == "true");
    CHECK(inspected.size() == before);
    CHECK(conn.inventory().cursor() == nullptr);
    ImGui::GetIO().KeyAlt = false;

    lua_close(L);
    ImGui::DestroyContext(ctx);
}
