// A right click on a good in the point merchants' lists (NewPointMerchantWnd for the adventure merchants, PointMerchantWnd
// for the alternate currency ones; app/lua_ui_market.cpp) inspects it: the handlers send OP_ItemLinkResponse
// with the good's id and name, or with Alt
// (GetKeyboardFlags & 0xc) the item preview request. Over the hs API, against the mock server.
#include <doctest/doctest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "game/bazaar.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"
#include "net/market_packets.h"
#include "net/packet_io.h"
#include "ui/ui_ini.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

constexpr std::uint32_t kMerchant = 5002;

// A merchant of class `class_id` beside the player.
void place_merchant(net::GameConnection& conn, std::uint8_t class_id) {
    auto& w = conn.world_for_test();
    REQUIRE(w.player());
    game::Spawn m = *w.player();
    m.id = kMerchant;
    m.name = "Merchant00";
    m.class_id = class_id;
    m.is_npc = true;
    w.spawns[kMerchant] = m;
}

net::AppPacket text_packet(net::Op op, std::string_view prefix, const std::string& text) {
    net::AppPacket p(net::to_wire(op), {});
    for (char c : prefix) p.data.push_back(static_cast<std::byte>(c));
    for (char c : text) p.data.push_back(static_cast<std::byte>(c));
    p.data.push_back(std::byte{0});
    return p;
}

struct Lua {
    lua_State* L = luaL_newstate();
    explicit Lua(app::UiApi& api) {
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~Lua() { lua_close(L); }
    bool flag(const std::string& code) {
        REQUIRE(luaL_dostring(L, code.c_str()) == LUA_OK);
        bool v = lua_toboolean(L, -1);
        lua_settop(L, 0);
        return v;
    }
};

// The last OP_ItemLinkResponse the server received: the item id and the name (ItemLinkRequest's layout).
std::pair<std::uint32_t, std::string> last_link_request(const std::vector<net::AppPacket>& log) {
    const net::AppPacket* last = nullptr;
    for (const auto& p : log)
        if (net::is_op(p, net::Op::ItemLinkResponse)) last = &p;
    REQUIRE(last);
    REQUIRE(last->data.size() == net::kItemLinkRequestSize);
    std::uint32_t id = 0, flags = 1;
    std::memcpy(&id, last->data.data(), 4);
    std::memcpy(&flags, last->data.data() + 4, 4);
    CHECK(flags == 0);
    std::string name(reinterpret_cast<const char*>(last->data.data() + 8));
    return {id, name};
}

// Right clicks on row 1 of `window`'s `list`: without a key it inspects the good, with Alt it previews it. Ctrl is not
// one of the original's flags (GetKeyboardFlags & 0xc is Alt), so with Ctrl alone it still inspects.
void check_inspect(Rig& rig, Lua& lua, const std::string& window, const std::string& list, std::uint32_t item_id,
                   const std::string& name) {
    auto& io = ImGui::GetIO();
    io.KeyShift = io.KeyCtrl = io.KeyAlt = false;
    CHECK(lua.flag("return hs.ListClick('" + window + "', '" + list + "', 1, 'right', 0)"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ItemLinkResponse) >= 1; }));
    auto [id, sent] = last_link_request(rig.server.zone_log);
    CHECK(id == item_id);
    CHECK(sent == name);

    // Ctrl and a right click: still the inspect, no preview.
    io.KeyCtrl = true;
    CHECK(lua.flag("return hs.ListClick('" + window + "', '" + list + "', 1, 'right', 0)"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ItemLinkResponse) >= 2; }));
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::ItemPreviewRequest) == 0);
    io.KeyCtrl = false;

    // A plain left click only selects; with Alt it inspects too.
    CHECK(lua.flag("return hs.ListClick('" + window + "', '" + list + "', 1, 'left', 0)"));
    io.KeyAlt = true;
    CHECK(lua.flag("return hs.ListClick('" + window + "', '" + list + "', 1, 'left', 0)"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ItemLinkResponse) >= 3; }));

    // Alt and a right click: the item preview, no inspect.
    CHECK(lua.flag("return hs.ListClick('" + window + "', '" + list + "', 1, 'right', 0)"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ItemPreviewRequest) >= 1; }));
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::ItemLinkResponse) == 3);
    io.KeyAlt = false;
}

} // namespace

TEST_CASE("Adventure merchant (LDoN): a right click on a good inspects it") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    place_merchant(conn, 61); // an LDoN merchant
    REQUIRE(conn.open_adventure_merchant(kMerchant));
    // Handle_OP_AdventureMerchantRequest: u8 count, then "^name|id|price|theme|stackable|lore|races|classes".
    conn.receive_zone_packet_for_test(text_packet(net::Op::AdventureMerchantResponse, std::string(1, '\x02'),
                                                  "^Cloak of Guk|1234|150|1|0|1|65535|65535^Ring of Takish|5678|40|5|0|1|65535|65535"));
    REQUIRE(conn.adventure_merchant().items.size() == 2);

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);
    check_inspect(rig, lua, "NewPointMerchantWnd", "NewPointMerchant_ItemList", 5678, "Ring of Takish");
    REQUIRE(lua.flag(R"(
        win, list = 'NewPointMerchantWnd', 'NewPointMerchant_ItemList'
        rev, rows = hs.ListRange(win, list, 1, 1)
        return rows[1][1] == 'Ring of Takish'
    )"));
    conn.receive_zone_packet_for_test(text_packet(net::Op::AdventureMerchantResponse, std::string(1, '\x02'),
                                                  "^Cloak of Guk|1234|150|1|0|1|65535|65535^Ring of Takish|5679|40|5|0|1|65535|65535"));
    REQUIRE(conn.adventure_merchant().items.at(1).item_id == 5679);
    CHECK_FALSE(lua.flag("return hs.ListActivate(win, list, 1, rows[1].token, 'right')"));
    CHECK(lua.flag("local n, page = hs.ListRange(win, list, 1, 1, rev); return n ~= rev and page[1][1] == rows[1][1]"));
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Alternate currency merchant: a right click on a good inspects it") {
    ImGuiContext* ctx = ImGui::CreateContext();
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    place_merchant(conn, 70);
    REQUIRE(conn.open_point_merchant(kMerchant));
    conn.receive_zone_packet_for_test(text_packet(net::Op::AltCurrencyMerchantReply, "",
                                                  "31|1|31|2^Shiny Ring|1001|25|0|1|65535|65535^Old Boot|1002|3|0|1|1|2"));
    REQUIRE(conn.point_merchant().list.items.size() == 2);

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);
    check_inspect(rig, lua, "PointMerchantWnd", "PointMerchant_ItemList", 1002, "Old Boot");
    REQUIRE(lua.flag(R"(
        win, list = 'PointMerchantWnd', 'PointMerchant_ItemList'
        rev, rows = hs.ListRange(win, list, 1, 1)
        return rows[1][1] == 'Old Boot'
    )"));
    conn.receive_zone_packet_for_test(text_packet(net::Op::AltCurrencyMerchantReply, "",
                                                  "31|1|31|2^Shiny Ring|1001|25|0|1|65535|65535^Old Boot|1003|3|0|1|1|2"));
    REQUIRE(conn.point_merchant().list.items.at(1).item_id == 1003);
    CHECK_FALSE(lua.flag("return hs.ListActivate(win, list, 1, rows[1].token, 'right')"));
    CHECK(lua.flag("local n, page = hs.ListRange(win, list, 1, 1, rev); return n ~= rev and page[1][1] == rows[1][1]"));
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Bazaar search: a left click with Alt inspects the row, Shift or Ctrl alone does not (CBazaarSearchWnd @0x635990)") {
    ImGuiContext* ctx = ImGui::CreateContext();
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    net::BazaarResults r;
    net::BazaarResult e;
    e.trader_id = 789, e.serial = "0000000000004321", e.cost = 900, e.quantity = 1, e.item_id = 5023, e.icon = 592;
    e.name = "Fine Steel Sword";
    r.results.push_back(e);
    conn.receive_zone_packet_for_test(net::encode(r));
    REQUIRE(conn.bazaar_search_state().results.size() == 1);

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);
    auto inspects = [&] {
        std::size_t n = 0;
        for (const auto& p : rig.server.zone_log)
            if (net::is_op(p, net::Op::TraderShop))
                if (auto v = net::decode_bazaar_inspect(p); v && v->item_id == 5023) ++n;
        return n;
    };
    auto& io = ImGui::GetIO();
    // GetKeyboardFlags & 0xc is Alt: Shift or Ctrl alone only selects.
    for (bool* key : {&io.KeyShift, &io.KeyCtrl}) {
        *key = true;
        CHECK(lua.flag("return hs.ListClick('BazaarSearchWnd', 'BZR_ItemList', 0, 'left', 0)"));
        *key = false;
    }
    io.KeyAlt = true;
    CHECK(lua.flag("return hs.ListClick('BazaarSearchWnd', 'BZR_ItemList', 0, 'left', 0)"));
    io.KeyAlt = false;
    REQUIRE(rig.until([&] { return inspects() >= 1; }));
    CHECK(inspects() == 1);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Bazaar search class choices use class IDs in display order") {
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    Rig rig(MockConfig::standard());
    REQUIRE(rig.to_zone());
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &rig.conn;
    ui::UiIni ini;
    host.class_colors.load(&ini);
    REQUIRE(host.class_colors.set(8, 0x0011ff)); // Bard, the first class after Any.
    app::UiApi api(host);
    Lua lua(api);
    CHECK(lua.flag(R"lua(
        local win = "BazaarSearchWnd"
        local choices = hs.UI.windows.ComboInfo(win, "BZR_ClassSlotCombobox")
        local r, g, b = hs.UI.windows.ChildColor(win, "BZR_ClassChoice1")
        local cr, cg, cb = hs.UI.settings.ClassColor(8)
        return #choices == 17 and r == cr and g == cg and b == cb
            and hs.UI.windows.ChildColor(win, "BZR_ClassChoice0") == nil
    )lua"));
}

TEST_CASE("Trader: Ctrl+Shift+click looks up the item in Bazaar Search") {
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    MockConfig config = MockConfig::standard();
    MockZone bazaar;
    bazaar.id = static_cast<std::uint16_t>(game::kBazaarZoneId);
    bazaar.short_name = "bazaar";
    bazaar.long_name = "The Bazaar";
    config.zones[bazaar.id] = bazaar;
    auto& character = config.characters.front();
    character.zone_id = bazaar.id;
    const std::string long_name = "Longsword of the Silver Crown and the Shimmering Sapphire Flame";
    REQUIRE(long_name.size() == 63);
    const std::string second_name = "Ring of Takish";
    net::Item satchel = make_item(17000, "Trader's Satchel", 24);
    satchel.item_class = 1;
    satchel.bag_type = game::kBagTraderSatchel;
    satchel.bag_slots = 8;
    auto first = make_item(5023, long_name, 24);
    first.slot = net::ItemSlot::possessions(24, 0);
    auto second = make_item(5678, second_name, 24);
    second.slot = net::ItemSlot::possessions(24, 1);
    satchel.contents = {{0, first}, {1, second}};
    character.inventory.push_back(satchel);

    Rig rig(config);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.open_trader_window());
    REQUIRE(conn.trader_state().slots.size() == 2);

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);
    auto click = [&](int slot) {
        return lua.flag("return hs.ClickChild('BazaarWnd', 'BZR_BazaarSlot" + std::to_string(slot) + "', 'left')");
    };
    auto search_name_is = [&](const std::string& name) {
        return lua.flag("return hs.WindowText('BazaarSearchWnd', 'BZR_ItemNameInput') == '" + name + "'");
    };
    auto shop_packets = [&] {
        std::vector<net::AppPacket> packets;
        for (const auto& packet : rig.server.zone_log)
            if (net::is_op(packet, net::Op::TraderShop)) packets.push_back(packet);
        return packets;
    };

    auto& io = ImGui::GetIO();
    CHECK(click(0));
    CHECK(conn.trader_state().selected == 0);
    io.KeyCtrl = true;
    CHECK(click(1));
    CHECK(conn.trader_state().selected == 1);
    io.KeyCtrl = false;
    io.KeyShift = true;
    CHECK(click(0));
    CHECK(conn.trader_state().selected == 0);
    conn.trader_enter_price(12345);
    io.KeyCtrl = true;
    CHECK(click(199));
    CHECK_FALSE(conn.bazaar_search_open());

    CHECK(click(0));
    CHECK(conn.bazaar_search_open());
    CHECK(lua.flag("return hs.WindowShown('BazaarSearchWnd')"));
    CHECK(search_name_is(long_name));
    CHECK(conn.trader_state().selected == 0);
    CHECK(conn.trader_state().entered_price == 12345);
    REQUIRE(conn.bazaar_search_state().searching);

    CHECK(click(1));
    CHECK(search_name_is(long_name));
    CHECK(conn.trader_state().selected == 0);
    CHECK_FALSE(lua.flag("return hs.LookupTraderItem(1)"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::TraderShop) >= 2; }));
    auto packets = shop_packets();
    REQUIRE(packets.size() == 2);
    CHECK(packets[0].data == net::encode_trader_shop_action(net::kBazaarFirstOpen).data);
    net::BazaarQuery expected;
    expected.name = long_name;
    expected.max_cost = 9999999;
    CHECK(packets[1].data == net::encode(expected).data);
    const auto initial_query = net::decode_bazaar_query(packets[1]);
    REQUIRE(initial_query);
    CHECK(initial_query->name == long_name);

    conn.receive_zone_packet_for_test(net::encode(net::BazaarResults{}));
    REQUIRE_FALSE(conn.bazaar_search_state().searching);
    CHECK(lua.flag("return hs.SetWindowText('BazaarSearchWnd', 'BZR_MinPriceInput', '100')"));
    CHECK(lua.flag("return #hs.ComboInfo('BazaarSearchWnd', 'BZR_PlayersCombobox') >= 2"));
    CHECK(lua.flag("return hs.ComboSelect('BazaarSearchWnd', 'BZR_PlayersCombobox', 1)"));
    CHECK(click(1));
    CHECK(search_name_is(second_name));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::TraderShop) >= 3; }));
    packets = shop_packets();
    REQUIRE(packets.size() == 3);
    expected.name = second_name;
    CHECK(packets[2].data == net::encode(expected).data);
    CHECK(conn.trader_state().selected == 0);
    CHECK(conn.trader_state().entered_price == 12345);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::Trader) == 0);

    conn.receive_zone_packet_for_test(net::encode(net::BazaarResults{}));
    CHECK(lua.flag("hs.ShowWindow('BazaarSearchWnd', false); return not hs.WindowShown('BazaarSearchWnd')"));
    CHECK(lua.flag("hs.ShowWindow('BazaarSearchWnd', true); return hs.WindowShown('BazaarSearchWnd')"));
    CHECK(search_name_is(""));

    io.KeyCtrl = io.KeyShift = false;
    CHECK(lua.flag("return not hs.UI.inventory.LookupTraderItem(199)"));
    CHECK(lua.flag("return hs.UI.inventory.LookupTraderItem(1)"));
    CHECK(search_name_is(second_name));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::TraderShop) >= 4; }));
    packets = shop_packets();
    REQUIRE(packets.size() == 4);
    CHECK(packets[3].data == net::encode(expected).data);
}
