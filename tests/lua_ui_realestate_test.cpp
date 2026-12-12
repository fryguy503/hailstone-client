// The real estate windows over the hs API (app/lua_ui_realestate.cpp): what the plot, manage, items, neighborhood and
// plot search windows show from the server's records and what their buttons send, against the mock server.
#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/byte_io.h"
#include "manual_clock.h"
#include "scratch_dir.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/real_estate_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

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

ReDefinition def(std::uint32_t id, ReType type, std::int32_t area_link = -1) {
    ReDefinition d;
    d.id = id;
    d.type = type;
    d.f01 = area_link;
    d.price_group = 100;
    d.upkeep_group = 200;
    d.capacity = 40;
    d.vault_capacity = 10;
    return d;
}

ReRecord rec(std::uint32_t id, std::uint32_t parent, std::uint32_t definition, std::vector<std::uint32_t> children = {}) {
    ReRecord r;
    r.id = id;
    r.parent = parent;
    r.definition = definition;
    r.children = std::move(children);
    r.address = std::to_string(id) + " Main Street";
    return r;
}

const AppPacket* last_sent(const std::vector<AppPacket>& log, std::uint16_t op) {
    for (auto it = log.rbegin(); it != log.rend(); ++it)
        if (it->opcode == op) return &*it;
    return nullptr;
}

net::ConnectionOptions clocked(const ManualClock& clock) {
    auto options = quick_options();
    options.session.clock = clock.source();
    return options;
}

// Access edits go out 3 s after the last one (CRealEstateManageWnd::OnProcessFrame @0x748180): the session clock
// held and moved past that.
void pass_access_delay(ManualClock& clock) {
    clock.hold();
    clock.advance(std::chrono::milliseconds(3001));
}

struct Ui {
    ManualClock clock;
    Rig rig{MockConfig::standard(), clocked(clock)};
    app::UiHost host;
    app::UiApi api{host};
    lua_State* L = nullptr;
    Ui() {
        host.in_game = host.ui_ready = true;
        host.conn = &rig.conn;
        L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~Ui() { lua_close(L); }
    std::string operator()(const std::string& code) { return run(L, code); }
};

} // namespace

TEST_CASE("real estate windows: the plot window's purchase, the manage window's escrow and access, the items window") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());

        // A neighborhood with plot 2 (area 7 around the player) and its house 3; prices 50 platinum or 20 of
        // currency 5; upkeep 1 platinum a day.
        ReCatalog catalog;
        catalog.definitions = {def(10, ReType::Neighborhood), def(20, ReType::Plot, 7), def(30, ReType::House)};
        catalog.costs = {{100, {{11, {{0, 0, 50000}}}, {12, {{5, 0, 20}}}}}, {200, {{3, {{0, 0, 1000}}}}}};
        server.zone.send_reliable(encode(catalog));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(2, 1, 20, {3})));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(3, 2, 30)));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10, {2})));
        ReArea area;
        area.id = 7;
        area.m = {86, 0, 0, 0, 0, 86, 0, 0, 0, 0, 350, 0, -285, -148, 0, 1};
        server.zone.send_reliable(encode(std::vector<ReArea>{area}));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().yard == 2; }));

        // ---- the plot window on plot 2
        rig.conn.re_show_plot(2);
        const std::string pw = "'RealEstatePurchaseWnd'";
        CHECK(rig.conn.real_estate_ui().purchase_open);
        CHECK(ui("return (hs.WindowText(" + pw + ", 'AddressLabel'))") == "2 Main Street");
        CHECK(ui("return (hs.WindowText(" + pw + ", 'TypeLabel'))") == "Player");
        CHECK(ui("return (hs.WindowText(" + pw + ", 'CapacityLabel'))") == "40");
        CHECK(ui("return #(hs.ComboInfo(" + pw + ", 'PriceCombo'))") == "2");
        CHECK(ui("return (hs.ComboInfo(" + pw + ", 'PriceCombo'))[1]") == " 50 platinum");
        CHECK(ui("return (hs.ChildState(" + pw + ", 'PurchaseButton'))") == "true");
        CHECK(ui("return hs.ChildShown(" + pw + ", 'SellButton')") == "false");
        // The second price, then Purchase: 0x45be with keys 12 and 3.
        CHECK(ui("return hs.ComboSelect(" + pw + ", 'PriceCombo', 1)") == "true");
        CHECK(ui("return hs.ClickChild(" + pw + ", 'PurchaseButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePurchase) != nullptr; }));
        auto buy = decode_re_transaction(*last_sent(server.zone_log, kOpRePurchase));
        REQUIRE(buy);
        CHECK(buy->re == 2);
        CHECK(buy->ac == 12);
        CHECK(buy->b0 == 3);
        CHECK_FALSE(rig.conn.real_estate_ui().purchase_open);

        // The server sells it to us: owned, the window shows Sell / Transfer, Manage is enabled.
        ReRecord owned = rec(2, 1, 20, {3});
        owned.owner = "Gennro";
        owned.upkeep_set = 3;
        owned.escrow = {{0, 2500.0}};
        server.zone.send_reliable(encode_re_record(kOpReRecord, owned));
        ByteWriter ok;
        ok.le<std::int32_t>(0);
        server.zone.send_reliable(AppPacket(kOpReResult, ok.take()));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().already_owned(2) && !rig.conn.real_estate().pending(); }));
        rig.conn.re_show_plot(2);
        CHECK(ui("return hs.ChildShown(" + pw + ", 'SellButton')") == "true");
        CHECK(ui("return hs.ChildShown(" + pw + ", 'PurchaseButton')") == "false");
        CHECK(ui("return (hs.ChildState(" + pw + ", 'ManageButton'))") == "true");
        // Sell asks first (eqstr 7634); yes sends 0x792c for the plot we stand on.
        CHECK(ui("return hs.ClickChild(" + pw + ", 'SellButton', 'left')") == "true");
        REQUIRE(ui.host.confirm);
        auto yes = ui.host.confirm->done;
        ui.host.confirm.reset();
        yes(true);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReSell) != nullptr; }));
        CHECK(decode_re_transaction(*last_sent(server.zone_log, kOpReSell))->re == 2);

        // ---- the manage window: the escrow's coin as denominations, the time left, Add Day, a withdrawal.
        const std::string mw = "'RealEstateManageWnd'";
        ui("hs.ShowWindow(" + mw + ", true)");
        CHECK(rig.conn.real_estate_ui().manage_open);
        CHECK(ui("return (hs.WindowText(" + mw + ", 'TimeLeftLabel'))") == "2d"); // 2500 copper at 1000 a day
        CHECK(ui("return (hs.ListInfo(" + mw + ", 'BalanceList'))") == "4");
        CHECK(ui("return hs.ListRow(" + mw + ", 'BalanceList', 0)[2]") == "2"); // 2 platinum
        CHECK(ui("return hs.ClickChild(" + mw + ", 'AddDayButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReEscrow) != nullptr; }));
        CHECK(decode_re_escrow(*last_sent(server.zone_log, kOpReEscrow))->action == 3);
        // The upkeep plan: escrow action 2 with the entry's key at +8.
        CHECK(ui("return hs.ComboSelect(" + mw + ", 'UpkeepCombo', 0)") == "true");
        REQUIRE(rig.until([&] { return decode_re_escrow(*last_sent(server.zone_log, kOpReEscrow))->action == 2; }));
        CHECK(decode_re_escrow(*last_sent(server.zone_log, kOpReEscrow))->f8 == 3);
        // An access bit toggled: the table takes it at once (Everyone's Enter goes off), and the whole table goes on
        // 0x3146 3 s later (WndNotification @0x745090, OnProcessFrame @0x748180).
        CHECK(ui("return (select(2, hs.ChildState(" + mw + ", 'Perm_0_1')))") == "true");
        CHECK(ui("return hs.ClickChild(" + mw + ", 'Perm_0_1', 'left')") == "true");
        CHECK(ui("return (select(2, hs.ChildState(" + mw + ", 'Perm_0_1')))") == "false");
        CHECK(rig.conn.re_queued_access_edits() == 1);
        rig.step();
        CHECK(last_sent(server.zone_log, kOpReAccessSave) == nullptr);
        pass_access_delay(ui.clock);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReAccessSave) != nullptr; }));
        {
            ByteReader r(last_sent(server.zone_log, kOpReAccessSave)->data);
            CHECK(r.le<std::uint32_t>() == 2);
            r.le<std::uint32_t>();
            CHECK(r.le<std::uint32_t>() == 1); // Everyone: 3 without bit 1
        }

        // ---- the items window: the yard's rows; Shed sends 0x3424 with the key, ids and destination 3.
        ReItemList list;
        list.re = 2;
        list.name = "Plot";
        ReItemRow row;
        row.re = 2;
        row.item_id = 9;
        row.item.id = 1001;
        row.item.name = "Chair";
        row.placed = true;
        row.item.serial = "0000000000000042";
        list.rows = {row};
        server.zone.send_reliable(encode(kOpReItemSummary, list));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().summary(2) != nullptr; }));
        const std::string iw = "'RealEstateItemsWnd'";
        ui("hs.ShowWindow(" + iw + ", true)");
        CHECK(ui("return (hs.ListInfo(" + iw + ", 'ItemList'))") == "1");
        CHECK(ui("return hs.ListRow(" + iw + ", 'ItemList', 0)[2]") == "Chair");
        CHECK(ui("return (hs.ChildState(" + iw + ", 'ShedButton'))") == "false"); // nothing selected
        CHECK(ui("return hs.ListClick(" + iw + ", 'ItemList', 0, 'left')") == "true");
        CHECK(ui("return (hs.ChildState(" + iw + ", 'ShedButton'))") == "true");
        CHECK(ui("return (hs.ChildState(" + iw + ", 'PlaceButton'))") == "false");
        CHECK(ui("return hs.ClickChild(" + iw + ", 'ShedButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReToStorage) != nullptr; }));
        {
            const AppPacket* p = last_sent(server.zone_log, kOpReToStorage);
            REQUIRE(p->data.size() == 48);
            CHECK(std::string(reinterpret_cast<const char*>(p->data.data())) == "0000000000000042");
            ByteReader r(p->data);
            r.skip(0x20);
            CHECK(r.le<std::uint32_t>() == 2);
            CHECK(r.le<std::uint32_t>() == 9);
            r.skip(4);
            CHECK(r.le<std::uint32_t>() == 3);
        }
        // Without a pointer, open the item's menu at the center of the display.
        ImGui::GetIO().DisplaySize = {800, 600};
        CHECK(ui("return hs.ListClick(" + iw + ", 'ItemList', 0, 'right')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReContextMenu) != nullptr; }));
        auto q = decode_re_menu(*last_sent(server.zone_log, kOpReContextMenu));
        REQUIRE(q);
        CHECK(q->key == "0000000000000042");
        CHECK(q->item == 9);
        CHECK(q->f2f8 == 1001);
        CHECK(q->x == 400);
        CHECK(q->y == 300);
        // The server's menu offers entering and adjustment for the same item.
        ReMenu menu = *q;
        menu.name = "Small House";
        menu.restricted = false;
        menu.entries = {{0, 1, 0, 0, -1}, {1, 2, 0, 5244, -1}};
        server.zone.send_reliable(encode(menu));
        REQUIRE(rig.until([&] { return rig.conn.real_estate_ui().menu.has_value(); }));
        auto rows = app::real_estate_menu_rows(ui.host, *rig.conn.real_estate_ui().menu);
        REQUIRE(rows.size() == 3); // the name, then the two entries
        CHECK(rows[0].text == "Small House");
        CHECK(rows[2].enabled);
        REQUIRE(rows[1].act);
        rows[1].act();
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReTravel) != nullptr; }));
        {
            ByteReader r(last_sent(server.zone_log, kOpReTravel)->data);
            CHECK(r.le<std::uint32_t>() == 2);
            CHECK(r.le<std::uint32_t>() == 9);
        }
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("real estate windows: the plot and items titles name the record, with its id for a GM") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        const std::string iw = "'RealEstateItemsWnd'", pw = "'RealEstatePurchaseWnd'";
        // UpdateTitleAndCounts @0x7320d0: with no yard and no house, "Real Estate Items".
        CHECK(ui("return hs.WindowTitle(" + iw + ")") == "Real Estate Items");

        ReCatalog catalog;
        catalog.definitions = {def(10, ReType::Neighborhood), def(20, ReType::Plot, 7), def(30, ReType::House)};
        // PopulateCostCombo @0x74d240: an entry's leaves joined by ",", an entry with no text left out.
        catalog.costs = {{100, {{11, {{0, 0, 50000}, {5, 1, 1}}}, {12, {}}, {13, {{0, 0, 1234}, {5, 0, ~std::uint64_t{19}}}}}},
                         {200, {{3, {{0, 0, 1000}}}}}};
        server.zone.send_reliable(encode(catalog));
        ReRecord plot = rec(2, 1, 20, {3});
        plot.name = "Hilltop Plot";
        server.zone.send_reliable(encode_re_record(kOpReRecord, plot));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(3, 2, 30)));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10, {2})));
        ReArea area;
        area.id = 7;
        area.m = {86, 0, 0, 0, 0, 86, 0, 0, 0, 0, 350, 0, -285, -148, 0, 1};
        server.zone.send_reliable(encode(std::vector<ReArea>{area}));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().yard == 2; }));

        // SetPlotInfo @0x74dcb0: the record's name (+0x38), not its address.
        rig.conn.re_show_plot(2);
        CHECK(ui("return hs.WindowTitle(" + pw + ")") == "Hilltop Plot");
        // 0x5aa5e0: coin in words with a leading space; another currency " <n> " and its name (none known here, and
        // -20 shown as 20).
        CHECK(ui("return #(hs.ComboInfo(" + pw + ", 'PriceCombo'))") == "2");
        CHECK(ui("return (hs.ComboInfo(" + pw + ", 'PriceCombo'))[1]") == " 50 platinum, 1 ");
        CHECK(ui("return (hs.ComboInfo(" + pw + ", 'PriceCombo'))[2]") == " 1 platinum 2 gold 3 silver 4 copper, 20 ");
        CHECK(ui("return hs.WindowTitle(" + iw + ")") == "Items - Hilltop Plot");
        rig.conn.world_for_test().spawns.at(rig.conn.world().player_id).gm = true;
        CHECK(ui("return hs.WindowTitle(" + pw + ")") == "Hilltop Plot (2)");
        CHECK(ui("return hs.WindowTitle(" + iw + ")") == "Items - Hilltop Plot (2)");
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("housing house swap confirms the installed and replacement item IDs") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());

        ReCatalog catalog;
        catalog.definitions = {def(20, ReType::Plot), def(30, ReType::House)};
        server.zone.send_reliable(encode(catalog));
        ReRecord plot = rec(2, game::kReNone, 20, {3});
        plot.owner = rig.conn.character_name();
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, plot));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(3, 2, 30)));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().yard == 2; }));

        ReItemList list;
        list.re = 2;
        ReItemRow installed, replacement;
        installed.re = replacement.re = 2;
        installed.item_id = 81;
        installed.placed = true;
        installed.item.id = 100;
        installed.item.name = "Installed House";
        installed.item.unknowna4 = 3;
        replacement.item_id = 82;
        replacement.item.id = 200;
        replacement.item.name = "Replacement House";
        list.rows = {installed, replacement};
        server.zone.send_reliable(encode(kOpReItemSummary, list));
        REQUIRE(rig.until([&] { return rig.conn.re_house_swap_source(2, 82).has_value(); }));

        ReMenu menu;
        menu.re = 2;
        menu.item = 82;
        menu.name = "Replacement House";
        menu.restricted = true;
        menu.entries = {{0, 0x11, 0, 5336, -1}};
        const auto rows = app::real_estate_menu_rows(ui.host, menu);
        REQUIRE(rows.size() == 2);
        REQUIRE(rows[1].act);
        rows[1].act();
        REQUIRE(ui.host.confirm);
        CHECK(ui.host.confirm->timeout_ms == 30000);
        ui.host.confirm->done(false);
        CHECK(last_sent(server.zone_log, kOpReSwapHouses) == nullptr);

        rows[1].act();
        REQUIRE(ui.host.confirm);
        ui.host.confirm->done(true);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReSwapHouses) != nullptr; }));
        const auto& packet = *last_sent(server.zone_log, kOpReSwapHouses);
        REQUIRE(packet.data.size() == 24);
        ByteReader body(packet.data);
        CHECK(body.le<std::int32_t>() == -1);
        CHECK(body.le<std::uint32_t>() == 0);
        CHECK(body.le<std::uint32_t>() == 2);
        CHECK(body.le<std::uint32_t>() == 81);
        CHECK(body.le<std::uint32_t>() == 2);
        CHECK(body.le<std::uint32_t>() == 82);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("housing item menus expose direct and nested database actions and send their parameters") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        std::ofstream(rig.dir.path() / "dbstr_us.txt") << "201^28^Wind the clockwork toy^0^\n"
                                                     << "202^28^Configure toy^0^\n"
                                                     << "203^28^Appearance^0^\n"
                                                     << "204^28^Change color^0^\n";
        rig.game.rescan();
        rig.conn.reload_game_files();
        REQUIRE(rig.to_zone());

        ReMenu menu;
        menu.re = 2;
        menu.item = 9;
        menu.name = "Clockwork Toy";
        menu.key = "0000000000000042";
        menu.entries = {
            {0, 9, 50, 201, -1}, {1, 0xa, 60, 202, -1}, {2, 0xa, 70, 203, 60},
            {3, 9, 80, 204, 70}, {4, 2, 0, 5244, -1}, {5, 9, 90, 205, 999},
        };
        server.zone.send_reliable(encode(menu));
        REQUIRE(rig.until([&] { return rig.conn.real_estate_ui().menu.has_value(); }));
        const auto rows = app::real_estate_menu_rows(ui.host, *rig.conn.real_estate_ui().menu);
        REQUIRE(rows.size() == 5);
        CHECK(rows[1].text == "Wind the clockwork toy");
        REQUIRE(rows[1].act);
        rows[1].act();
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReMenu9) != nullptr; }));
        {
            ByteReader body(last_sent(server.zone_log, kOpReMenu9)->data);
            CHECK(body.le<std::uint32_t>() == 2);
            CHECK(body.le<std::uint32_t>() == 9);
            CHECK(body.le<std::uint32_t>() == 50);
        }

        CHECK(rows[2].text == "Configure toy");
        REQUIRE(rows[2].submenu);
        const auto group = rows[2].submenu();
        REQUIRE(group.size() == 1);
        CHECK(group[0].text == "Appearance");
        REQUIRE(group[0].submenu);
        const auto nested = group[0].submenu();
        REQUIRE(nested.size() == 1);
        CHECK(nested[0].text == "Change color");
        REQUIRE(nested[0].act);
        nested[0].act();
        REQUIRE(rig.until([&] {
            const auto* packet = last_sent(server.zone_log, kOpReMenu9);
            if (!packet) return false;
            ByteReader body(packet->data);
            body.skip(8);
            return body.le<std::uint32_t>() == 80;
        }));
        CHECK(rows[4].text == "Item action (205)");
        REQUIRE(rows[4].act);

        REQUIRE(rows[3].act);
        rows[3].act();
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePlace) != nullptr; }));
        const auto request = decode_re_place_request(*last_sent(server.zone_log, kOpRePlace));
        REQUIRE(request);
        CHECK(request->key == menu.key);
        CHECK(request->re == menu.re);
        CHECK(request->item == menu.item);
        CHECK(request->operation == 0);
    }
    ImGui::DestroyContext(ctx);
}

// Transfer asks first, naming the target (dialog 0x65, eqstr 7635); its Yes goes to that player only. Hailstone: a
// target changed while the question was up gets nothing (the original reads the target at the Yes).
TEST_CASE("real estate windows: Transfer goes only to the player the question named") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        ReCatalog catalog;
        catalog.definitions = {def(10, ReType::Neighborhood), def(20, ReType::Plot, 7)};
        server.zone.send_reliable(encode(catalog));
        ReRecord owned = rec(2, 1, 20);
        owned.owner = rig.conn.character_name();
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(1, game::kReNone, 10, {2})));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, owned));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().current == 2; }));
        auto& world = GameConnectionTestAccess::world(rig.conn);
        for (std::uint32_t id : {501u, 502u}) {
            game::Spawn pc;
            pc.id = id;
            pc.name = id == 501 ? "Anna" : "Bert";
            world.spawns[id] = pc;
        }
        ++world.spawn_set_serial;
        auto transfer = [&](std::uint32_t asked, std::uint32_t answered) {
            world.target_id = asked;
            REQUIRE(rig.conn.re_can_transfer(false));
            REQUIRE(ui.api.click_child("RealEstateManageWnd", "TransferButton"));
            REQUIRE(ui.host.confirm);
            auto yes = std::move(ui.host.confirm->done);
            ui.host.confirm.reset();
            world.target_id = answered;
            yes(true);
        };
        transfer(501, 502); // the target changed: nothing
        transfer(502, 502);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReTransfer) != nullptr; }));
        int transfers = 0;
        for (const auto& p : server.zone_log) transfers += p.opcode == kOpReTransfer;
        CHECK(transfers == 1);
        const AppPacket& p = *last_sent(server.zone_log, kOpReTransfer);
        std::string body;
        for (std::byte b : p.data) body.push_back(static_cast<char>(b));
        CHECK(body.find("Bert") != std::string::npos);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("real estate windows: the neighborhood list and the plot search") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        ReCatalog catalog;
        catalog.definitions = {def(10, ReType::Neighborhood)};
        server.zone.send_reliable(encode(catalog));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10)));
        ReSearchReply hoods;
        hoods.kind = ReSearchReply::Neighborhoods;
        hoods.target = 0;
        hoods.show = true;
        hoods.header_id = 1;
        hoods.neighborhoods = {{1, "Hilltop", -1, 10, 2, 4, 1}};
        server.zone.send_reliable(encode(hoods));
        REQUIRE(rig.until([&] { return rig.conn.real_estate_ui().neighborhood_open; }));
        const std::string nw = "'RealEstateNeighborhoodWnd'";
        CHECK(ui("return hs.ListRow(" + nw + ", 'NeighborhoodList', 0)[1]") == "Hilltop");
        CHECK(ui("return hs.ListRow(" + nw + ", 'NeighborhoodList', 0)[3]") == "2/10");
        // A row: 0x2691 subtype 2 with its id; Go: 0x218c {1, -1}.
        CHECK(ui("return hs.ListClick(" + nw + ", 'NeighborhoodList', 0, 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReSearch) != nullptr; }));
        {
            ByteReader r(last_sent(server.zone_log, kOpReSearch)->data);
            CHECK(r.le<std::uint32_t>() == 2);
            CHECK(r.le<std::uint32_t>() == 1);
        }
        CHECK(ui("return hs.ClickChild(" + nw + ", 'GoButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReTravel) != nullptr; }));
        {
            ByteReader r(last_sent(server.zone_log, kOpReTravel)->data);
            CHECK(r.le<std::uint32_t>() == 1);
            CHECK(r.le<std::uint32_t>() == 0xffffffffu);
        }

        // The plot search: the name at +0x5c; the reply's rows; Go with mode 1 sends 0x796c.
        server.zone.send_reliable(AppPacket(kOpRePlotSearchOpen, {std::byte{1}}));
        REQUIRE(rig.until([&] { return rig.conn.real_estate_ui().plot_search_open; }));
        const std::string sw = "'RealEstatePlotSearchWnd'";
        ui("hs.SetWindowText(" + sw + ", 'NameEdit', 'Bob')");
        std::size_t before = server.zone_log.size();
        CHECK(ui("return hs.ClickChild(" + sw + ", 'SearchButton', 'left')") == "true");
        REQUIRE(rig.until([&] {
            const AppPacket* p = last_sent(server.zone_log, kOpReSearch);
            return server.zone_log.size() > before && p && p->data.size() == 0xe0 && p->data[0x5c] == std::byte{'B'};
        }));
        ReSearchReply plots;
        plots.kind = ReSearchReply::PlotList;
        plots.target = 4;
        plots.title = "Plots of Bob";
        plots.plots = {{600, ReType::Plot, 2, "Bob", "2 Main Street"}};
        server.zone.send_reliable(encode(plots));
        REQUIRE(rig.until([&] { return rig.conn.real_estate_ui().plots.size() == 1; }));
        CHECK(ui("return hs.WindowTitle(" + sw + ")") == "Plots of Bob");
        CHECK(ui("return (hs.ChildState(" + sw + ", 'GoButton'))") == "false");
        CHECK(ui("return hs.ListClick(" + sw + ", 'PlotList', 0, 'left')") == "true");
        CHECK(ui("return hs.ClickChild(" + sw + ", 'GoButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePlotSelect) != nullptr; }));
        ByteReader r(last_sent(server.zone_log, kOpRePlotSelect)->data);
        CHECK(r.le<std::uint32_t>() == 2);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("real estate items: filters, placement and location use the current row") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());

        ReCatalog catalog;
        catalog.definitions = {def(20, ReType::Plot), def(30, ReType::House)};
        server.zone.send_reliable(encode(catalog));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(3, 2, 30)));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(2, game::kReNone, 20, {3})));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().house == 3; }));

        ReItemRow chair;
        chair.re = 2;
        chair.item_id = 9;
        chair.item.id = 101;
        chair.item.name = "Chair";
        chair.text = rig.conn.character_name();
        chair.item.placeable = 8;
        chair.item.serial = "0000000000000042";
        ReItemRow rug = chair;
        rug.item_id = 10;
        rug.item.id = 102;
        rug.item.name = "Rug";
        rug.item.serial = "0000000000000043";
        rug.placed = true;
        rug.text = "AnotherOwner";
        ReItemRow gem;
        gem.re = 3;
        gem.item_id = 11;
        gem.item.id = 103;
        gem.item.name = "Gem";
        gem.item.serial = "0000000000000044";
        server.zone.send_reliable(encode(kOpReItemSummary, ReItemList{2, "Yard", {chair, rug}}));
        server.zone.send_reliable(encode(kOpReItemSummary, ReItemList{3, "House", {gem}}));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().summary(3) != nullptr; }));

        ui("iw = 'RealEstateItemsWnd'; hs.ShowWindow(iw, true)");
        CHECK(ui("return (hs.ListInfo(iw, 'ItemList'))") == "3");
        CHECK(ui("return hs.ListRow(iw, 'ItemList', 0)[5]") == rig.conn.character_name());
        CHECK(ui("return hs.ClickChild(iw, 'ShowUnowned', 'left')") == "true");
        CHECK(ui("return (hs.ListInfo(iw, 'ItemList'))") == "1");
        CHECK(ui("return hs.ClickChild(iw, 'ShowUnowned', 'left')") == "true");
        CHECK(ui("return (hs.ListInfo(iw, 'ItemList'))") == "3");
        CHECK(ui("return hs.ListRow(iw, 'CapacityList', 0)[2]") == "2 / 40");
        CHECK(ui("return hs.ListRow(iw, 'CapacityList', 1)[3]") == "1 / 10");
        CHECK(ui("return (hs.ChildState(iw, 'PackButton'))") == "false");
        CHECK(ui("return hs.ListClick(iw, 'ItemList', 0, 'left')") == "true");
        CHECK(ui("return (hs.ChildState(iw, 'PlaceButton'))") == "true");
        CHECK(ui("return (hs.ChildState(iw, 'ShedButton'))") == "false");
        CHECK(ui("return (hs.ChildState(iw, 'ClosetButton'))") == "true");
        CHECK(ui("return (hs.ChildState(iw, 'LocateButton'))") == "false");

        CHECK(ui("return hs.ClickChild(iw, 'ShowStored', 'left')") == "true");
        CHECK(ui("return (select(2, hs.ChildState(iw, 'ShowStored')))") == "false");
        CHECK(ui("return (hs.ListInfo(iw, 'ItemList'))") == "1");
        CHECK(ui("return (hs.ChildState(iw, 'PlaceButton'))") == "false");
        CHECK(ui("return hs.ListClick(iw, 'ItemList', 0, 'left')") == "true");
        CHECK(ui("return hs.ClickChild(iw, 'LocateButton', 'left')") == "true");
        const auto find_opcode = to_wire(Op::FindPersonRequest);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, find_opcode) != nullptr; }));
        ByteReader find(last_sent(server.zone_log, find_opcode)->data);
        CHECK(find.le<std::uint32_t>() == 3);
        CHECK(find.le<std::uint32_t>() == 0xffff);
        CHECK(find.le<std::uint32_t>() == 2);
        CHECK(find.le<std::uint32_t>() == 10);

        CHECK(ui("return hs.ClickChild(iw, 'ShowStored', 'left')") == "true");
        CHECK(ui("return hs.ClickChild(iw, 'ShowVault', 'left')") == "true");
        CHECK(ui("return (hs.ListInfo(iw, 'ItemList'))") == "2");
        CHECK(ui("return hs.ListClick(iw, 'ItemList', 0, 'left')") == "true");
        ImGui::GetIO().DisplaySize = {1000, 800};
        CHECK(ui("return hs.ClickChild(iw, 'PlaceButton', 'left')") == "true");
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePlace) != nullptr; }));
        const auto request = decode_re_place_request(*last_sent(server.zone_log, kOpRePlace));
        REQUIRE(request);
        CHECK(request->key == chair.item.serial);
        CHECK(request->re == chair.re);
        CHECK(request->item == chair.item_id);
        CHECK(request->x == 500);
        CHECK(request->y == 400);
        CHECK(request->index.location == -1);

        ByteWriter remove;
        remove.le(chair.re);
        remove.le(chair.item_id);
        server.zone.send_reliable(AppPacket(kOpReItemRemoved, remove.take()));
        REQUIRE(rig.until([&] {
            const auto* summary = rig.conn.real_estate().summary(2);
            return summary && summary->rows.size() == 1;
        }));
        CHECK(ui("return (hs.ChildState(iw, 'InspectButton'))") == "false");

        ByteWriter result;
        result.le<std::int32_t>(0);
        server.zone.send_reliable(AppPacket(kOpReResult, result.take()));
        REQUIRE(rig.until([&] { return !rig.conn.real_estate().pending(); }));
        auto& inventory = GameConnectionTestAccess::inventory(rig.conn);
        const ItemSlot cursor{kInvPossessions, kSlotCursor, -1, -1};
        Item held = chair.item;
        held.max_stack = 20;
        held.stack_count = 6;
        held.serial = "0000000000000091";
        REQUIRE(inventory.put(cursor, held));
        CHECK(ui("return (hs.WindowText(iw, 'CursorItemLabel'))") == "Held item: Chair");
        CHECK(ui("return (hs.ChildState(iw, 'ShedButton'))") == "true");
        CHECK(ui("return hs.ClickChild(iw, 'ShedButton', 'left')") == "true");
        REQUIRE(ui.host.quantity);
        CHECK(ui.host.quantity->max == 6);
        auto stale = std::move(ui.host.quantity->done);
        ui.host.quantity.reset();
        held.serial = "0000000000000092";
        REQUIRE(inventory.put(cursor, held));
        stale(2);
        CHECK_FALSE(rig.conn.real_estate().pending());

        CHECK(ui("return hs.ClickChild(iw, 'ShedButton', 'left')") == "true");
        REQUIRE(ui.host.quantity);
        auto accept = std::move(ui.host.quantity->done);
        ui.host.quantity.reset();
        accept(3);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReToStorage) != nullptr; }));
        ByteReader move(last_sent(server.zone_log, kOpReToStorage)->data);
        move.skip(0x14);
        CHECK(move.le<std::uint32_t>() == 0);
        CHECK(move.le<std::uint16_t>() == kSlotCursor);
        move.skip(6);
        CHECK(move.le<std::uint32_t>() == game::kReNone);
        CHECK(move.le<std::uint32_t>() == game::kReNone);
        CHECK(move.le<std::uint32_t>() == 3);
        CHECK(move.le<std::uint32_t>() == 3);
        REQUIRE(rig.conn.inventory().cursor());
        CHECK(rig.conn.inventory().cursor()->stack_count == 6);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("real estate management prompts keep their original plot") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        ReCatalog catalog;
        catalog.definitions = {def(20, ReType::Plot)};
        server.zone.send_reliable(encode(catalog));
        auto go_to_plot = [&](std::uint32_t id) {
            ReRecord plot = rec(id, game::kReNone, 20);
            plot.owner = rig.conn.character_name();
            plot.escrow = {{0, 2000.0}};
            server.zone.send_reliable(encode_re_record(kOpReSetCurrent, plot));
            REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().yard == id; }));
        };
        auto withdraw = [&] {
            REQUIRE(ui("return (hs.ListInfo(mw, 'BalanceList'))") == "4");
            REQUIRE(ui("return hs.ListClick(mw, 'BalanceList', 0, 'left')") == "true");
            REQUIRE(ui("return hs.ClickChild(mw, 'WithdrawButton', 'left')") == "true");
            REQUIRE(ui.host.quantity);
            auto accept = std::move(ui.host.quantity->done);
            ui.host.quantity.reset();
            return accept;
        };
        auto add_member = [&] {
            REQUIRE(ui("return hs.ClickChild(mw, 'AddMemberButton', 'left')") == "true");
            REQUIRE(ui.host.text_entry);
            auto accept = std::move(ui.host.text_entry->done);
            ui.host.text_entry.reset();
            return accept;
        };
        go_to_plot(2);
        ui("mw = 'RealEstateManageWnd'; hs.ShowWindow(mw, true)");
        auto previous_withdraw = withdraw();
        auto previous_add = add_member();

        go_to_plot(3);
        previous_withdraw(2);
        previous_add("WrongPlot");
        withdraw()(1);
        add_member()("RightPlot");
        pass_access_delay(ui.clock);
        REQUIRE(rig.until([&] {
            return last_sent(server.zone_log, kOpReEscrow) && last_sent(server.zone_log, kOpReAccessSave);
        }));
        int withdrawals = 0, access_edits = 0;
        for (const auto& packet : server.zone_log) {
            if (packet.opcode == kOpReEscrow) {
                ++withdrawals;
                const auto escrow = decode_re_escrow(packet);
                REQUIRE(escrow);
                CHECK(escrow->re == 3);
            }
            if (packet.opcode == kOpReAccessSave) {
                ++access_edits;
                ByteReader access(packet.data);
                CHECK(access.le<std::uint32_t>() == 3);
            }
        }
        CHECK(withdrawals == 1);
        CHECK(access_edits == 1);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("real estate items: Store All and Pack ask the original's questions and set the pending latch") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        Ui ui;
        auto& rig = ui.rig;
        auto& server = rig.server;
        REQUIRE(rig.to_zone());
        ReCatalog catalog;
        catalog.definitions = {def(20, ReType::Plot), def(40, ReType::Crate)};
        server.zone.send_reliable(encode(catalog));
        server.zone.send_reliable(encode_re_record(kOpReRecord, rec(4, 2, 40)));
        server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(2, game::kReNone, 20, {4})));
        REQUIRE(rig.until([&] { return rig.conn.real_estate().occupancy().crate == 4; }));
        ui("iw = 'RealEstateItemsWnd'; hs.ShowWindow(iw, true)");

        // WndNotification @0x73cc50: eqstr 5218, Yes / No, 10 s.
        CHECK(ui("return hs.ClickChild(iw, 'StowButton', 'left')") == "true");
        REQUIRE(ui.host.confirm);
        CHECK(ui.host.confirm->timeout_ms == 10000);
        CHECK(ui.host.confirm->text == rig.conn.strings().format(5218, std::vector<std::string>{}));
        auto store = ui.host.confirm->done;
        ui.host.confirm.reset();
        // Pack: eqstr 5238.
        CHECK(ui("return hs.ClickChild(iw, 'PackButton', 'left')") == "true");
        REQUIRE(ui.host.confirm);
        CHECK(ui.host.confirm->text == rig.conn.strings().format(5238, std::vector<std::string>{}));
        auto pack = ui.host.confirm->done;
        ui.host.confirm.reset();

        // DialogResponse @0x735480: a yes sends 0x6917 and sets the pending latch, so the pack's yes sends nothing.
        store(true);
        CHECK(rig.conn.real_estate().pending());
        pack(true);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReStoreAll) != nullptr; }));
        ByteWriter result;
        result.le<std::int32_t>(0);
        server.zone.send_reliable(AppPacket(kOpReResult, result.take()));
        REQUIRE(rig.until([&] { return !rig.conn.real_estate().pending(); }));
        CHECK(last_sent(server.zone_log, kOpRePackCrate) == nullptr);
        CHECK(ui("return hs.ClickChild(iw, 'UnpackButton', 'left')") == "true");
        REQUIRE(ui.host.confirm);
        CHECK(ui.host.confirm->text == rig.conn.strings().format(5239, std::vector<std::string>{}));
        ui.host.confirm->done(true);
        REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePackCrate) != nullptr; }));
        ByteReader r(last_sent(server.zone_log, kOpRePackCrate)->data);
        CHECK(r.le<std::uint8_t>() == 0);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("housing layouts: Items saves, restores and undoes placements through the loopback server") {
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().IniFilename = nullptr;
    ScratchDir scratch("housing_layouts");
    ManualClock clock;
    auto options = clocked(clock);
    options.servers_dir = scratch.path();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    auto& server = rig.server;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    app::UiApi api(host);
    ReCatalog catalog;
    catalog.definitions = {def(20, ReType::Plot)};
    auto plot = rec(2, game::kReNone, 20);
    plot.owner = c.character_name();
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, plot));
    std::vector<ReItemRow> rows;
    std::vector<RePlacedItem> original;
    for (std::uint32_t i = 0; i < 2; ++i) {
        ReItemRow row;
        row.re = 2;
        row.item_id = 9 + i;
        row.placed = true;
        row.item = make_item(100 + i, i == 0 ? "Chair" : "Table", 23);
        row.item.placeable = 8;
        rows.push_back(row);
        RePlacedItem obj;
        obj.re = 2;
        obj.item_id = row.item_id;
        obj.tag = "decor";
        obj.key = row.item.serial;
        obj.server_pos = {50 + 10.0f * static_cast<float>(i), 30, 2};
        original.push_back(obj);
    }
    server.zone.send_reliable(encode(kOpReItemSummary, ReItemList{2, "Yard", rows}));
    for (const auto& item : original) server.zone.send_reliable(encode(item));
    REQUIRE(rig.until([&] { return c.housing_scope().has_value() && c.real_estate().placed_items().size() == 2; }));
    api.show("RealEstateItemsWnd", true);
    REQUIRE(rig.until([&] { return c.housing_layouts() != nullptr; }));
    auto choose = [&](const std::string& label) {
        REQUIRE(api.click_child("RealEstateItemsWnd", "LayoutsButton"));
        REQUIRE_FALSE(host.menus.empty());
        const auto& menu = host.menus.front().rows;
        const auto row = std::find_if(menu.begin(), menu.end(), [&](const auto& r) { return r.text == label; });
        CAPTURE(label);
        REQUIRE(row != menu.end());
        REQUIRE(row->enabled);
        REQUIRE(row->act);
        auto click = row->act;
        host.menus.clear();
        click();
    };
    auto answer = [&](bool yes) {
        REQUIRE(host.confirm);
        auto respond = host.confirm->done;
        host.confirm.reset();
        respond(yes);
    };
    auto sent = [&](std::uint16_t op) {
        return std::count_if(server.zone_log.begin(), server.zone_log.end(), [op](const auto& p) { return p.opcode == op; });
    };
    choose("Save layout here...");
    REQUIRE(host.text_entry);
    auto save = host.text_entry->done;
    host.text_entry.reset();
    save("Study");
    REQUIRE(rig.until([&] { return !c.housing_busy(); }));
    REQUIRE(c.housing_layouts()->named.contains("Study"));
    REQUIRE(c.housing_layouts()->named.at("Study").poses.size() == 2);
    CHECK(std::filesystem::exists(c.own_files().housing_layouts()));

    auto moved = original;
    for (auto& obj : moved) {
        obj.server_pos.y += 10;
        obj.heading = 64;
        server.zone.send_reliable(encode(obj));
    }
    REQUIRE(rig.until([&] { return c.plan_housing_restore("Study").after.poses.size() == 2; }));
    choose("Restore Study");
    answer(false);
    CHECK_FALSE(c.restoring_layout());
    choose("Restore Study");
    REQUIRE(host.confirm);
    CHECK(host.confirm->text.find("Move 2") != std::string::npos);

    { // The estate changed before Yes.
        auto replacement = moved.front();
        replacement.key = "0000000000000055";
        c.receive_zone_packet_for_test(encode(replacement));
        answer(true);
        CHECK_FALSE(c.restoring_layout());
        CHECK_FALSE(c.housing_layouts()->undo);
        c.receive_zone_packet_for_test(encode(moved.front()));
        choose("Restore Study");
    }

    answer(true);
    REQUIRE(c.restoring_layout());
    REQUIRE(rig.until([&] { return sent(kOpRePlace) == 1; }));
    REQUIRE(c.housing_layouts()->undo);
    auto preview = [&](const RePlacedItem& from, const RePlacedItem& target, std::uint32_t code = 0) {
        const auto* packet = last_sent(server.zone_log, kOpRePlace);
        REQUIRE(packet);
        const auto request = decode_re_place_request(*packet);
        REQUIRE(request);
        CHECK(request->key == from.key);
        CHECK(request->re == from.re);
        CHECK(request->item == from.item_id);
        RePlaceReply reply;
        reply.item = from;
        reply.b1 = 1;
        reply.codes.emplace_back(2, code);
        server.zone.send_reliable(encode(reply));
        REQUIRE(rig.until([&] { return c.placement().active() || !c.restoring_layout(); }));
        REQUIRE(c.placement().active());
        CHECK(c.placement().ghost().server_pos == target.server_pos);
        CHECK(c.placement().ghost().heading == target.heading);
    };
    auto result = [&](std::int32_t status) {
        ByteWriter w;
        w.le(status);
        server.zone.send_reliable(AppPacket(kOpReResult, w.take()));
    };
    auto validate = [&](const glm::vec3& feet = glm::vec3(0)) {
        c.validate_housing_restore(glm::vec3(-1), glm::vec3(1), feet);
    };

    SUBCASE("closing Items before the reply cannot leave a late preview") {
        api.show("RealEstateItemsWnd", false);
        RePlaceReply late;
        late.item = moved[0];
        c.receive_zone_packet_for_test(encode(late));
        CHECK_FALSE(c.restoring_layout());
        CHECK_FALSE(c.placement().active());
        CHECK(sent(kOpRePlaceConfirm) == 0);
    }
    SUBCASE("closing Items stops before confirmation") {
        preview(moved[0], original[0]);
        api.show("RealEstateItemsWnd", false);
        CHECK_FALSE(c.restoring_layout());
        CHECK_FALSE(c.placement().active());
        CHECK(sent(kOpRePlaceConfirm) == 0);
    }
    SUBCASE("server rejection stops before the second object") {
        result(1);
        REQUIRE(rig.until([&] { return !c.restoring_layout(); }));
        CHECK(sent(kOpRePlace) == 1);
    }
    SUBCASE("timeout stops instead of completing the item") {
        clock.hold();
        clock.advance(std::chrono::milliseconds(5001));
        rig.step();
        CHECK_FALSE(c.restoring_layout());
        CHECK(sent(kOpRePlace) == 1);
    }
    SUBCASE("the area rejects the saved position") {
        preview(moved[0], original[0], 1);
        validate();
        CHECK_FALSE(c.restoring_layout());
        CHECK(sent(kOpRePlaceConfirm) == 0);
    }
    SUBCASE("a player blocks the saved position") {
        preview(moved[0], original[0]);
        validate(original[0].server_pos);
        CHECK_FALSE(c.restoring_layout());
        CHECK(sent(kOpRePlaceConfirm) == 0);
    }
    SUBCASE("restore waits for both replies in either order and Undo survives a login") {
        auto move = [&](const RePlacedItem& from, const RePlacedItem& target, int number) {
            REQUIRE(rig.until([&] { return sent(kOpRePlace) == number; }));
            preview(from, target);
            validate();
            REQUIRE(rig.until([&] { return sent(kOpRePlaceConfirm) == number; }));
            const auto confirm = decode_re_place_confirm(*last_sent(server.zone_log, kOpRePlaceConfirm));
            REQUIRE(confirm);
            CHECK(confirm->key == target.key);
            CHECK(confirm->pos == target.server_pos);
            CHECK(confirm->heading == target.heading);
            if (number % 2) {
                result(0);
                REQUIRE(rig.until([&] { return !c.real_estate().pending(); }));
                CHECK(sent(kOpRePlace) == number);
                CHECK(c.restoring_layout());
                server.zone.send_reliable(encode(target));
            } else {
                server.zone.send_reliable(encode(target));
                REQUIRE(rig.until([&] {
                    const auto* placed = c.real_estate().placed(target.re, target.item_id);
                    return placed && placed->server_pos == target.server_pos;
                }));
                CHECK(c.restoring_layout());
                CHECK(sent(kOpRePlace) == number);
                result(0);
            }
        };
        move(moved[0], original[0], 1);
        move(moved[1], original[1], 2);
        REQUIRE(rig.until([&] { return !c.restoring_layout(); }));
        CHECK(c.plan_housing_restore("Study").after.poses.empty());
        REQUIRE(c.plan_housing_restore("").after.poses.size() == 2);

        Rig again(MockConfig::standard(), options);
        REQUIRE(again.to_zone());
        again.server.zone.send_reliable(encode(catalog));
        again.server.zone.send_reliable(encode_re_record(kOpReSetCurrent, plot));
        REQUIRE(again.until([&] { return again.conn.housing_scope().has_value(); }));
        again.conn.set_real_estate_window(GameConnection::ReWindow::Items, true);
        REQUIRE(again.until([&] { return again.conn.housing_layouts() != nullptr; }));
        CHECK(again.conn.housing_layouts()->undo == c.housing_layouts()->undo);
        CHECK(again.conn.housing_layouts()->named == c.housing_layouts()->named);

        choose("Undo last restore");
        answer(true);
        move(original[0], moved[0], 3);
        move(original[1], moved[1], 4);
        REQUIRE(rig.until([&] { return !c.restoring_layout(); }));
        CHECK(c.plan_housing_restore("").after.poses.empty());
    }
}
