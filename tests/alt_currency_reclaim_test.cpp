// The Alt. Currency page's Reclaim and Create Item (app/lua_ui_items.cpp alt_currency_reclaim_button,
// alt_currency_create_button), against the mock server: with a currency that has an item picked, Reclaim puts every
// item of it the player carries back, not only one on the cursor. It sends one OP_AltCurrencyReclaim with the flag
// set, and the server takes them all (EQEmu Handle_OP_AltCurrencyReclaim).
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"
#include "net/packet_io.h"
#include "net/merchant_packets.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

std::vector<std::uint8_t> bytes_of(const net::AppPacket& p) {
    std::vector<std::uint8_t> out;
    for (std::byte b : p.data) out.push_back(std::to_integer<std::uint8_t>(b));
    return out;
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

TEST_CASE("Alt. currency Reclaim: every carried item of the picked currency, nothing on the cursor") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    constexpr std::uint32_t kDoubloon = 22000; // currency 31's item
    MockConfig config = MockConfig::standard();
    auto& inv = config.characters[0].inventory;
    inv.push_back(make_item(kDoubloon, "Doubloon", 25, 5)); // a general slot
    net::Item bag = make_item(17005, "Large Sack", 26);
    bag.item_class = 1;
    bag.bag_slots = 8;
    net::Item inside = make_item(kDoubloon, "Doubloon", 0, 2);
    inside.slot = net::ItemSlot::possessions(26, 3);
    bag.contents.push_back({3, inside}); // in a bag
    inv.push_back(bag);
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    REQUIRE_FALSE(conn.inventory().cursor());

    // 31 (Doubloons, 7 carried as items) and 32 (none carried) have items, 33 has none (item id 0); all three held
    std::vector<net::AltCurrencyEntry> entries{
        {31, kDoubloon, 1500, 1000, true}, {32, 22001, 1501, 500, true}, {33, 0, 1502, 20, true}};
    rig.server.zone.send_reliable(net::encode_alt_currency_populate(entries));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({31, 4}));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({32, 9}));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({33, 2}));
    REQUIRE(rig.until([&] { return conn.alt_currency_list().size() == 3; }));

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    const std::string inv_wnd = "'InventoryWindow'", list = "'AltCurr_PointList'";
    const std::string reclaim = "hs.ClickChild(" + inv_wnd + ", 'AltCurr_ReclaimButton', 'left')";
    const std::string enabled = "return (hs.ChildState(" + inv_wnd + ", 'AltCurr_ReclaimButton'))";

    CHECK(run(L, enabled) == "false"); // none picked
    // 33: no item, so Reclaim is off (CInventoryWnd 0x690100) and a press sends nothing
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 2, 'left')") == "true");
    CHECK(run(L, enabled) == "false");
    CHECK(run(L, "return " + reclaim) == "false");
    // 32: on with none of its items carried, as the original's
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 1, 'left')") == "true");
    CHECK(run(L, enabled) == "true");

    // 31: on with nothing on the cursor, its items in the packs and a bag
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 0, 'left')") == "true");
    CHECK(run(L, enabled) == "true");
    CHECK(run(L, "return " + reclaim) == "true");
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::AltCurrencyReclaim) >= 1; }));
    const net::AppPacket* sent = nullptr;
    for (const auto& p : rig.server.zone_log)
        if (net::is_op(p, net::Op::AltCurrencyReclaim)) {
            sent = &p;
            break;
        }
    REQUIRE(sent);
    // {currency 31, the entry's second word 1, count 0, flag 1} (Send_OP_AltCurrencyReclaim_00690820): the reclaim
    // of everything carried, the first and only one sent (33's refused press sent nothing ahead of it)
    CHECK(bytes_of(*sent) == std::vector<std::uint8_t>{31, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0});
    lua_close(L);
    ImGui::DestroyContext(ctx);
}

// Create Item's enabling and press (CInventoryWnd 0x690100, 0x6905f0): off for a currency with no item even when some
// is held, off with none held, and on with an item on the cursor, which neither the enabling nor the press looks at.
TEST_CASE("Alt. currency Create Item: needs an item and some held, not an empty cursor") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    constexpr std::uint32_t kDoubloon = 22000;  // currency 31's item
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(make_item(1001, "Held Thing", net::kSlotCursor));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.inventory().cursor());

    // 31: an item, 1 held (at most one out, so the quantity dialog answers 1 at once); 32: an item, none held; 33: no item, 2 held
    std::vector<net::AltCurrencyEntry> entries{
        {31, kDoubloon, 1500, 1000, true}, {32, 22001, 1501, 500, true}, {33, 0, 1502, 20, true}};
    rig.server.zone.send_reliable(net::encode_alt_currency_populate(entries));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({31, 1}));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({33, 2}));
    REQUIRE(rig.until([&] { return conn.alt_currency_list().size() == 2; }));

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    const std::string inv_wnd = "'InventoryWindow'", list = "'AltCurr_PointList'";
    const std::string enabled = "return (hs.ChildState(" + inv_wnd + ", 'AltCurr_CreateItemButton'))";
    auto sent = [&] { return MockEqServer::count(rig.server.zone_log, net::Op::AltCurrencyReclaim); };

    // 33 (row 1 without Display Missing): held but no item, so off and a press sends nothing
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 1, 'left')") == "true");
    CHECK(run(L, enabled) == "false");
    CHECK_FALSE(app::alt_currency_create_button(host));
    // 32 (row 1 with Display Missing): an item but none held, off
    CHECK(run(L, "return hs.ClickChild(" + inv_wnd + ", 'AltCurr_DisplayMissingButton', 'left')") == "true");
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 1, 'left')") == "true");
    CHECK(conn.alt_currency_selected() == 32);
    CHECK(run(L, enabled) == "false");
    CHECK_FALSE(app::alt_currency_create_button(host));
    CHECK(sent() == 0);

    // 31: on with something on the cursor, and the press sends {31, 1, count 1, flag 0}
    CHECK(run(L, "return hs.ListClick(" + inv_wnd + ", " + list + ", 0, 'left')") == "true");
    CHECK(conn.alt_currency_selected() == 31);
    CHECK(run(L, enabled) == "true");
    CHECK(app::alt_currency_create_button(host));
    REQUIRE(rig.until([&] { return sent() >= 1; }));
    for (const auto& p : rig.server.zone_log)
        if (net::is_op(p, net::Op::AltCurrencyReclaim)) {
            CHECK(bytes_of(p) == std::vector<std::uint8_t>{31, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0});
            break;
        }
    lua_close(L);
    ImGui::DestroyContext(ctx);
}

// Create Item's quantity dialog (0x6905f0 with -1, CQuantityWnd::Open 0x725b00): it always opens, at the button's
// centre, with max = start = the amount held capped at the entry's max stack, with no floor. A max stack of 0 makes
// max equal min, so the dialog closes at once and nothing is sent; Ctrl answers 1 at once and Shift the max. The
// answer sends for the currency picked when it comes, and 0 sends nothing.
TEST_CASE("Alt. currency Create Item: the quantity dialog, capped at the max stack with no floor") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(1024, 768);
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    // 31: 5 held, a stack of 3; 32: 4 held, max stack 0; 33: 2 held, a stack of 10
    std::vector<net::AltCurrencyEntry> entries{
        {31, 22000, 1500, 3, true}, {32, 22001, 1501, 0, true}, {33, 22002, 1502, 10, true}};
    rig.server.zone.send_reliable(net::encode_alt_currency_populate(entries));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({31, 5}));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({32, 4}));
    rig.server.zone.send_reliable(net::encode_alt_currency_update({33, 2}));
    REQUIRE(rig.until([&] { return conn.alt_currency_list().size() == 3; }));

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    host.forced_mods = std::array<bool, 2>{false, false};
    auto sent = [&] { return MockEqServer::count(rig.server.zone_log, net::Op::AltCurrencyReclaim); };
    auto last_sent = [&] {
        std::vector<std::uint8_t> out;
        for (const auto& p : rig.server.zone_log)
            if (net::is_op(p, net::Op::AltCurrencyReclaim)) out = bytes_of(p);
        return out;
    };

    // 32: enabled (an item, some held), but max 0: the dialog closes at once and nothing goes
    conn.select_alt_currency(32);
    CHECK(app::alt_currency_create_button(host));
    CHECK_FALSE(host.quantity);

    // 31: the dialog at the button's centre, max and start 3 (5 held, a stack of 3)
    conn.select_alt_currency(31);
    host.click_rect = {100, 200, 141, 221};
    CHECK(app::alt_currency_create_button(host));
    REQUIRE(host.quantity);
    CHECK(host.quantity->min == 0);
    CHECK(host.quantity->max == 3);
    CHECK(host.quantity->slider == 3);
    CHECK(host.quantity->position == std::optional<std::pair<int, int>>(std::pair{120, 210}));
    auto done = std::move(host.quantity->done);
    host.quantity.reset();
    // answered 0: nothing; answered 2 after 33 was picked: 2 of 33
    done(0);
    conn.select_alt_currency(33);
    done(2);
    REQUIRE(rig.until([&] { return sent() >= 1; }));
    CHECK(sent() == 1);
    CHECK(last_sent() == std::vector<std::uint8_t>{33, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0});

    // Ctrl: 1 at once; Shift: the max (2 of 33's 2 held) at once
    host.forced_mods = std::array<bool, 2>{false, true};
    CHECK(app::alt_currency_create_button(host));
    CHECK_FALSE(host.quantity);
    REQUIRE(rig.until([&] { return sent() >= 2; }));
    CHECK(last_sent() == std::vector<std::uint8_t>{33, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0});
    host.forced_mods = std::array<bool, 2>{true, false};
    CHECK(app::alt_currency_create_button(host));
    CHECK_FALSE(host.quantity);
    REQUIRE(rig.until([&] { return sent() >= 3; }));
    CHECK(last_sent() == std::vector<std::uint8_t>{33, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0});
    ImGui::DestroyContext(ctx);
}
