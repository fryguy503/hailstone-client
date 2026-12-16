// The merchant's Parcels page and the inventory's coin buttons (0x698290 before CInventoryWnd::ClickedMoneyButton's
// quantity dialog; app/lua_ui_items.cpp, GameConnection::parcel_coin_button / set_parcel_money) over the hs API,
// against the mock server.
#include <doctest/doctest.h>

#include <memory>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "net/guild_bank_packets.h"
#include "net/item_packets.h"
#include "net/merchant_packets.h"
#include "net/packet_io.h"
#include "net/social_packets.h"
#include "net/trade_packets.h"
#include "net/tribute_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

constexpr std::uint32_t kMerchant = 5001;

// A parcel merchant beside the player, opened with all three pages, and 7 platinum 3 gold in the purse, none held.
void open_parcel_merchant(net::GameConnection& conn) {
    auto& w = conn.world_for_test();
    REQUIRE(w.player());
    game::Spawn m = *w.player();
    m.id = kMerchant;
    m.name = "Parcel_Merchant00";
    m.class_id = 41;
    m.is_npc = true;
    w.spawns[kMerchant] = m;
    conn.open_merchant(kMerchant);
    REQUIRE(conn.merchant());
    net::MerchantClick open;
    open.npc_id = kMerchant;
    open.player_id = w.player_id;
    open.rate = 1.0f;
    open.tab_display = 7;
    conn.receive_zone_packet_for_test(net::encode(open));
    REQUIRE(conn.merchant()->open);
    // The mock's profile has coin on the cursor: into the purse first (a coin button with coin held).
    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});
    conn.receive_zone_packet_for_test(net::encode_money_update(net::Coins{7, 3, 0, 0}));
    REQUIRE(conn.coins().platinum == 7);
}

std::array<std::uint32_t, 4> purse(const net::GameConnection& conn) {
    const auto& coins = conn.coins();
    return {coins.platinum, coins.gold, coins.silver, coins.copper};
}

net::AppPacket parcel_send_ack() {
    net::ParcelSend reply;
    reply.quantity = 0xffffffff;
    return net::encode(reply);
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
    void run(const char* code) {
        REQUIRE(luaL_dostring(L, code) == LUA_OK);
        lua_settop(L, 0);
    }
    bool flag(const char* code) {
        REQUIRE(luaL_dostring(L, code) == LUA_OK);
        bool v = lua_toboolean(L, -1);
        lua_settop(L, 0);
        return v;
    }
    lua_Integer integer(const char* code) {
        REQUIRE(luaL_dostring(L, code) == LUA_OK);
        lua_Integer v = lua_tointeger(L, -1);
        lua_settop(L, 0);
        return v;
    }
};

} // namespace

TEST_CASE("Parcels page: an inventory coin button picks money to send, lets the bag item go, and moves no coin") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    MockConfig config = MockConfig::standard();
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    open_parcel_merchant(conn);

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);

    // The rations picked in the bags for sending, on the Parcels page.
    conn.merchant_select(net::ItemSlot::possessions(23));
    REQUIRE(conn.merchant()->selected);
    lua.run("hs.SetTabPage('MerchantWnd', 'MW_MerchantSubwindows', 2)");
    const auto moves_before = MockEqServer::count(rig.server.zone_log, net::Op::MoveCoin);

    // Platinum: the item goes, the button is outlined, the dialog asks how much (all 7 to start).
    CHECK(lua.flag("return hs.ClickChild('InventoryWindow', 'IW_Money0', 'left')"));
    CHECK_FALSE(conn.merchant()->selected);
    CHECK(conn.merchant()->parcel_coin == 0);
    CHECK(lua.flag("return select(2, hs.ChildState('InventoryWindow', 'IW_Money0')) == true"));
    CHECK(lua.flag("return select(2, hs.ChildState('InventoryWindow', 'IW_Money1')) == false"));
    REQUIRE(host.quantity);
    CHECK(host.quantity->max == 7);
    auto done = std::move(host.quantity->done);
    host.quantity.reset();
    done(4);
    // The answer is the money picked for sending (Hailstone): nothing on the cursor, the purse as it was.
    REQUIRE(conn.merchant()->parcel_money);
    CHECK(conn.merchant()->parcel_money->coin == 0);
    CHECK(conn.merchant()->parcel_money->amount == 4);
    CHECK(conn.cursor_coins()[3] == 0);
    CHECK(conn.coins().platinum == 7);
    CHECK(lua.integer("local _, _, _, _, _, m = hs.Parcels() return m.amount") == 4);
    CHECK(lua.integer("local _, _, _, _, _, m = hs.Parcels() return m.coin") == 0);
    const lua_Integer serial = lua.integer("local _, _, _, _, _, m = hs.Parcels() return m.serial");

    // Copper with none in the purse: SelectSlot(0) still runs, but no outline and no dialog.
    lua.run("hs.ClickChild('InventoryWindow', 'IW_Money3', 'left')");
    CHECK(conn.merchant()->parcel_coin == -1);
    CHECK_FALSE(host.quantity);

    // A bag click (SelectSlot) clears the outline.
    lua.run("hs.ClickChild('InventoryWindow', 'IW_Money1', 'left')");
    CHECK(conn.merchant()->parcel_coin == 1);
    REQUIRE(host.quantity);
    done = std::move(host.quantity->done);
    host.quantity.reset();
    done(2);
    CHECK(lua.integer("local _, _, _, _, _, m = hs.Parcels() return m.serial") != serial);
    conn.merchant_select(net::ItemSlot::possessions(23));
    CHECK(conn.merchant()->parcel_coin == -1);

    // Off the Parcels page the button is the original's: the answer comes onto the cursor (OP_MoveCoin 1 -> 0).
    lua.run("hs.SetTabPage('MerchantWnd', 'MW_MerchantSubwindows', 0)");
    lua.run("hs.ClickChild('InventoryWindow', 'IW_Money0', 'left')");
    CHECK(conn.merchant()->selected); // no SelectSlot(0) here
    REQUIRE(host.quantity);
    done = std::move(host.quantity->done);
    host.quantity.reset();
    done(3);
    CHECK(conn.cursor_coins()[3] == 3);
    CHECK(conn.coins().platinum == 4);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::MoveCoin) > moves_before; }));
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Parcels: reject invalid amounts before narrowing and clear the page on a new session") {
    Rig rig(MockConfig::standard());
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    open_parcel_merchant(conn);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);
    CHECK(lua.flag("return hs.ChildShown('MerchantWnd', 'MW_ParcelPage')"));
    lua.run("hs.SetTabPage('MerchantWnd', 'MW_MerchantSubwindows', 2)");
    REQUIRE(api.set_child_text("MerchantWnd", "MW_Send_To_Edit", "Friend"));
    CHECK(lua.flag("return hs.SendParcelMoney('Friend', '', 4294967297) == 'Invalid coin amount.'"));
    CHECK(lua.flag("return hs.SendParcelMoney('Friend', '', 1, -1) == 'Invalid coin amount.'"));
    CHECK_FALSE(conn.merchant()->parcel_sending);
    const auto first = conn.merchant()->serial;
    conn.close_merchant();
    open_parcel_merchant(conn);
    CHECK(conn.merchant()->serial != first);
    CHECK(lua.integer("return hs.TabPage('MerchantWnd','MW_MerchantSubwindows')") == 0);
    CHECK(lua.flag("return (hs.WindowText('MerchantWnd','MW_Send_To_Edit') or '') == ''"));
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::ShopSendParcel) == 0);
}

TEST_CASE("Money parcels debit the purse before the reply and use the server's refund") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    open_parcel_merchant(conn);
    const net::Coins original{7, 3, 5, 9};
    conn.receive_zone_packet_for_test(net::encode_money_update(original));
    const auto before = purse(conn);

    CHECK_FALSE(conn.send_parcel_money({8, 0, 0, 0}, "Friend", "").empty());
    CHECK_FALSE(conn.send_parcel_money({}, "Friend", "").empty());
    CHECK(purse(conn) == before);
    CHECK_FALSE(conn.merchant()->parcel_sending);

    const std::array<std::uint32_t, 4> amount{4, 2, 3, 7};
    const std::array<std::uint32_t, 4> remaining{3, 1, 2, 2};
    REQUIRE(conn.send_parcel_money(amount, "Friend", "Test").empty());
    CHECK(conn.merchant()->parcel_sending);
    CHECK(purse(conn) == remaining);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ShopSendParcel) == 1; }));

    std::array<std::uint32_t, 4> moved{};
    for (const auto& packet : rig.server.zone_log) {
        if (net::is_op(packet, net::Op::ShopSendParcel)) {
            ByteReader read(packet.data);
            read.skip(12);
            CHECK(read.le<std::uint32_t>() == 4'237);
            CHECK(read.le<std::uint32_t>() == 1);
            break;
        }
        if (!net::is_op(packet, net::Op::MoveCoin)) continue;
        const auto move = net::decode_move_coin(packet);
        REQUIRE(move);
        if (move->to != net::kCoinTrade) continue;
        CHECK(move->from == net::kCoinInventory);
        CHECK(move->type_from == move->type_to);
        REQUIRE(move->type_from >= net::kCoinCopper);
        REQUIRE(move->type_from <= net::kCoinPlatinum);
        REQUIRE(move->amount > 0);
        moved[static_cast<std::size_t>(net::kCoinPlatinum - move->type_from)] += static_cast<std::uint32_t>(move->amount);
    }
    CHECK(moved == amount);

    SUBCASE("Success sends no MoneyUpdate") {
        rig.server.zone.send_reliable(net::make_empty(net::Op::FinishTrade));
        rig.server.zone.send_reliable(parcel_send_ack());
        REQUIRE(rig.until([&] { return !conn.merchant()->parcel_sending; }));
        CHECK(purse(conn) == remaining);
        CHECK_FALSE(conn.send_parcel_money(amount, "Friend", "").empty());
    }
    SUBCASE("The server may refund before the acknowledgement") {
        rig.server.zone.send_reliable(net::encode_money_update(original));
        rig.server.zone.send_reliable(parcel_send_ack());
        REQUIRE(rig.until([&] { return !conn.merchant()->parcel_sending; }));
        CHECK(purse(conn) == before);
    }
    SUBCASE("The server may refund after the acknowledgement") {
        rig.server.zone.send_reliable(parcel_send_ack());
        REQUIRE(rig.until([&] { return !conn.merchant()->parcel_sending; }));
        CHECK(purse(conn) == remaining);
        rig.server.zone.send_reliable(net::encode_money_update(original));
        REQUIRE(rig.until([&] { return purse(conn) == before; }));
    }
}

TEST_CASE("Money parcels stage the exact coin count when the server uses float arithmetic") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    open_parcel_merchant(conn);
    constexpr std::uint32_t amount = 16'777'217;
    conn.receive_zone_packet_for_test(net::encode_money_update(net::Coins{7, amount + 5, 0, 0}));
    REQUIRE(conn.send_parcel_money({0, amount, 0, 0}, "Friend", "").empty());
    CHECK(conn.coins().gold == 5);
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ShopSendParcel) == 1; }));

    std::uint32_t moved = 0;
    for (const auto& packet : rig.server.zone_log) {
        if (!net::is_op(packet, net::Op::MoveCoin)) continue;
        const auto move = net::decode_move_coin(packet);
        REQUIRE(move);
        if (move->to != net::kCoinTrade) continue;
        CHECK(move->type_from == net::kCoinGold);
        CHECK(move->type_to == net::kCoinGold);
        CHECK(static_cast<std::int32_t>(static_cast<float>(move->amount)) == move->amount);
        moved += static_cast<std::uint32_t>(move->amount);
    }
    CHECK(moved == amount);
}

TEST_CASE("Money parcels close the merchant for a refund when only some coin could be staged") {
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    open_parcel_merchant(conn);

    const auto owner = hooks.new_owner("parcel test");
    hooks.on_packet(owner, plugin::Stream::Zone, plugin::Direction::Out, net::to_wire(net::Op::MoveCoin),
                    [](net::AppPacket& packet) {
        const auto move = net::decode_move_coin(packet);
        return move && move->to == net::kCoinTrade && move->type_from == net::kCoinGold
            ? plugin::Flow::Drop : plugin::Flow::Continue;
    });
    CHECK_FALSE(conn.send_parcel_money({4, 2, 0, 0}, "Friend", "").empty());
    CHECK_FALSE(conn.merchant());
    CHECK(purse(conn) == std::array<std::uint32_t, 4>{3, 3, 0, 0});
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ShopEnd) == 1; }));
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::ShopSendParcel) == 0);

    rig.server.zone.send_reliable(net::encode_money_update(net::Coins{7, 3, 0, 0}));
    REQUIRE(rig.until([&] { return conn.coins().platinum == 7; }));
    CHECK(purse(conn) == std::array<std::uint32_t, 4>{7, 3, 0, 0});
}

TEST_CASE("merchant quantity questions cannot follow a changed listing or carried stack") {
    using namespace hailstone::net;
    enum class Action { Buy, Sell, Parcel };
    enum class Change { None, Replace, Price, Instance, Count, Charges, Selection };
    Action action = Action::Buy;
    Change change = Change::None;
    SUBCASE("buy two") {}
    SUBCASE("sell two") { action = Action::Sell; }
    SUBCASE("send two") { action = Action::Parcel; }
    SUBCASE("same merchant row, new listing") { change = Change::Replace; }
    SUBCASE("same listing, new price") { change = Change::Price; }
    SUBCASE("less stock") { change = Change::Count; }
    SUBCASE("same inventory slot, new item") { action = Action::Sell; change = Change::Replace; }
    SUBCASE("same template, new instance") { action = Action::Sell; change = Change::Instance; }
    SUBCASE("smaller stack") { action = Action::Sell; change = Change::Count; }
    SUBCASE("same serial, different charges") { action = Action::Sell; change = Change::Charges; }
    SUBCASE("changed selection") { action = Action::Sell; change = Change::Selection; }
    SUBCASE("parcel item replaced") { action = Action::Parcel; change = Change::Replace; }

    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    open_parcel_merchant(conn);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    const bool buy = action == Action::Buy;
    const auto slot = ItemSlot::possessions(23);
    auto publish = [&](const Item& item) {
        conn.receive_zone_packet_for_test(encode_item_packet(false, {buy ? kItemPacketMerchant : kItemPacketTrade, item}));
    };
    if (buy) {
        auto item = make_item(8001, "Amber", 1, 5);
        item.price = 10;
        item.merchant_slot = 5;
        publish(item);
        conn.merchant_consider(1);
    } else {
        if (action == Action::Parcel) {
            Lua lua(api);
            lua.run("hs.SetTabPage('MerchantWnd', 'MW_MerchantSubwindows', 2)");
            REQUIRE(api.set_child_text("MerchantWnd", "MW_Send_To_Edit", "Friend"));
        }
        conn.merchant_select(slot);
    }
    const char* button = buy ? "MW_Buy_Button" : action == Action::Sell ? "MW_Sell_Button" : "MW_Send_Button";
    REQUIRE(api.click_child("MerchantWnd", button));
    REQUIRE(host.quantity);
    auto stale = host.quantity->done;
    auto next = buy ? conn.merchant()->items.at(1) : *conn.inventory().at(slot);
    switch (change) {
    case Change::None: break;
    case Change::Replace: next = make_item(8002, "Beryl", buy ? 1 : 23, 5); break;
    case Change::Price: next.price = 100; break;
    case Change::Instance: ++next.instance_id; break;
    case Change::Count:
        if (buy) next.merchant_slot = 2;
        else next.stack_count = 2;
        break;
    case Change::Charges: next.charges = 1; break;
    case Change::Selection: conn.merchant_unselect(); break;
    }
    if (change != Change::Selection) publish(next);
    api.begin_frame();
    if (change == Change::None || change == Change::Charges) {
        REQUIRE(api.shown("QuantityWnd"));
        REQUIRE(api.set_child_text("QuantityWnd", "QTYW_SliderInput", "2"));
        REQUIRE(api.click_child("QuantityWnd", "QTYW_Accept_Button"));
    } else {
        CHECK_FALSE(api.shown("QuantityWnd"));
        stale(2);
    }
    CHECK_FALSE(api.shown("QuantityWnd"));
    const auto n = MockEqServer::count(rig.server.zone_log, Op::RandomReq);
    conn.send_zone_packet(encode_random_request(1, 2));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RandomReq) > n; }));
    const auto expected = change == Change::None ? 1 : 0;
    CHECK(MockEqServer::count(rig.server.zone_log, Op::ShopPlayerBuy) == (buy ? expected : 0));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::ShopPlayerSell) == (action == Action::Sell ? expected : 0));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::ShopSendParcel) == (action == Action::Parcel ? expected : 0));
    for (const auto& packet : rig.server.zone_log) {
        if (is_op(packet, Op::ShopPlayerBuy)) {
            auto request = decode_merchant_buy(packet);
            REQUIRE(request);
            CHECK(request->item_slot == 8001);
            CHECK(request->quantity == 2);
        } else if (is_op(packet, Op::ShopPlayerSell)) {
            auto request = decode_merchant_sell(packet);
            REQUIRE(request);
            CHECK(request->slot == 23);
            CHECK(request->quantity == 2);
        }
    }
}

TEST_CASE("merchant quantity questions end with their session, including a reopened merchant") {
    for (bool parcels : {false, true}) {
        for (bool reopen_before_frame : {false, true}) {
            CAPTURE(parcels);
            CAPTURE(reopen_before_frame);
            ImGuiContext* ctx = ImGui::CreateContext();
            ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
            Rig rig(MockConfig::standard());
            auto& conn = rig.conn;
            REQUIRE(rig.to_zone());
            open_parcel_merchant(conn);
            app::UiHost host;
            host.in_game = host.ui_ready = true;
            host.conn = &conn;
            app::UiApi api(host);
            Lua lua(api);

            if (parcels) {
                lua.run("hs.SetTabPage('MerchantWnd', 'MW_MerchantSubwindows', 2)");
                lua.run("hs.ClickChild('InventoryWindow', 'IW_Money0', 'left')");
            } else {
                conn.merchant_select(net::ItemSlot::possessions(23));
                REQUIRE(lua.flag("return hs.ClickChild('MerchantWnd', 'MW_Sell_Button', 'left')"));
            }
            REQUIRE(host.quantity);
            auto stale_answer = host.quantity->done;
            conn.close_merchant();
            if (reopen_before_frame) open_parcel_merchant(conn);
            api.begin_frame();
            CHECK_FALSE(host.quantity);
            CHECK_FALSE(lua.flag("return hs.WindowShown('QuantityWnd')"));
            if (!reopen_before_frame) open_parcel_merchant(conn);
            stale_answer(2);
            CHECK(conn.merchant()->pending == 0);
            CHECK_FALSE(conn.merchant()->parcel_money);
            CHECK(conn.coins().platinum == 7);
            CHECK(conn.cursor_coins() == std::array<std::uint32_t, 4>{});
            CHECK(conn.inventory().at(net::ItemSlot::possessions(23))->stack_count == 5);
            conn.close_merchant();
            ImGui::DestroyContext(ctx);
        }
    }
}

TEST_CASE("tribute coin questions close with the personal or guild master session") {
    for (bool guild : {false, true}) {
        CAPTURE(guild);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
        Rig rig(MockConfig::standard());
        auto& conn = rig.conn;
        REQUIRE(rig.to_zone());
        auto& world = conn.world_for_test();
        game::Spawn master = *world.player();
        master.id = kMerchant;
        master.name = "Tribute_Master00";
        master.is_npc = true;
        master.class_id = guild ? 64 : 63;
        world.spawns[kMerchant] = master;
        conn.receive_zone_packet_for_test(net::encode_money_update(net::Coins{7, 0, 0, 0}));
        auto open = [&] {
            auto packet = net::encode(net::StartTribute{world.player_id, kMerchant, 1});
            if (guild) packet.opcode = net::to_wire(net::Op::OpenGuildTributeMaster);
            conn.receive_zone_packet_for_test(packet);
            REQUIRE((guild ? conn.guild_tribute().master_id : conn.tribute().master_id) == kMerchant);
        };
        open();
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        app::UiApi api(host);
        Lua lua(api);
        REQUIRE(lua.flag("return hs.ClickChild('TributeMasterWnd', 'TMW_CoinButton', 'left')"));
        REQUIRE(host.quantity);
        auto stale_answer = host.quantity->done;
        if (guild) conn.close_guild_tribute_master();
        else conn.close_tribute_master();
        open(); // even reopening the same master cannot reuse the old quantity question
        api.begin_frame();
        CHECK_FALSE(host.quantity);
        stale_answer(3);
        CHECK(lua.integer("return tonumber((hs.WindowText('TributeMasterWnd', 'TMW_CoinButton')))") == 0);
        REQUIRE(lua.flag("return hs.ClickChild('TributeMasterWnd', 'TMW_CoinButton', 'left')"));
        REQUIRE(host.quantity);
        host.quantity->done(2);
        host.quantity.reset();
        CHECK(lua.integer("return tonumber((hs.WindowText('TributeMasterWnd', 'TMW_CoinButton')))") == 2);
        if (guild) conn.close_guild_tribute_master();
        else conn.close_tribute_master();
        open();
        api.begin_frame();
        CHECK(lua.integer("return tonumber((hs.WindowText('TributeMasterWnd', 'TMW_CoinButton')))") == 0);
        ImGui::DestroyContext(ctx);
    }
}

TEST_CASE("barter and guild bank questions cannot survive a new service session") {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
    Rig rig(MockConfig::standard());
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    Lua lua(api);

    auto& buyer = const_cast<game::BarterMerchantState&>(conn.barter_merchant());
    auto open_buyer = [&](std::uint64_t serial) {
        buyer.buyer_id = kMerchant;
        buyer.serial = serial;
        net::BuyLine line;
        line.item_id = 1002;
        line.enabled = line.toggle = true;
        line.quantity = 5;
        line.slot = 0;
        buyer.lines = {line};
        buyer.selected_slot = 0;
    };
    open_buyer(1);
    REQUIRE(lua.flag("return hs.ClickChild('BarterMerchantWnd', 'SellButton', 'left')"));
    REQUIRE(host.quantity);
    auto stale_sale = host.quantity->done;
    conn.close_buyer();
    open_buyer(2);
    api.begin_frame();
    CHECK_FALSE(host.quantity);
    stale_sale(2);
    CHECK(buyer.pending == 0);
    conn.close_buyer();

    auto& bank = const_cast<net::GameConnection::GuildBank&>(conn.guild_bank());
    auto open_bank = [&](std::uint64_t serial) {
        bank.banker = kMerchant;
        bank.serial = serial;
        bank.selected = 0;
        net::GuildBankItem item;
        item.item_id = 1002;
        item.quantity = 5;
        bank.deposit = {item};
    };
    open_bank(3);
    REQUIRE(lua.flag("return hs.ClickChild('GuildBankWnd', 'WithdrawButton', 'left')"));
    REQUIRE(host.quantity);
    auto stale_withdraw = host.quantity->done;
    conn.close_guild_bank();
    open_bank(4);
    api.begin_frame();
    CHECK_FALSE(host.quantity);
    stale_withdraw(2);
    CHECK(bank.pending == 0);

    REQUIRE(lua.flag("return hs.ClickChild('GuildBankWnd', 'ChangeTargetButton', 'left')"));
    REQUIRE(host.text_entry);
    conn.close_guild_bank();
    open_bank(5);
    api.begin_frame();
    CHECK_FALSE(host.text_entry);
    CHECK_FALSE(lua.flag("return hs.WindowShown('TextEntryWnd')"));

    // Another member updates a slot while the quantity or member prompt is open. Reselecting the
    // very same key must not let the old answer through, even for another copy of the same item.
    net::GuildBankMessage update;
    update.kind = net::GuildBankMessage::Update;
    update.area = net::GuildBankArea::Deposit;
    update.item = bank.deposit[0];
    REQUIRE(lua.flag("return hs.ClickChild('GuildBankWnd', 'SplitButton', 'left')"));
    REQUIRE(host.quantity);
    auto stale_split = host.quantity->done;
    update.slot = 1;
    conn.receive_zone_packet_for_test(net::encode(update));
    api.begin_frame();
    REQUIRE(host.quantity);
    update.slot = 0;
    conn.receive_zone_packet_for_test(net::encode(update));
    CHECK(bank.selected == -1);
    conn.guild_bank_select(0);
    api.begin_frame();
    CHECK_FALSE(host.quantity);
    stale_split(1);
    CHECK(bank.pending == 0);

    REQUIRE(lua.flag("return hs.ClickChild('GuildBankWnd', 'ChangeTargetButton', 'left')"));
    REQUIRE(host.text_entry);
    update.item->item_id = 1003;
    conn.receive_zone_packet_for_test(net::encode(update));
    api.begin_frame();
    CHECK_FALSE(host.text_entry);
    CHECK(bank.selected == -1);
    CHECK(lua.integer("local _, index = hs.ComboInfo('GuildBankWnd', 'PermissionCombo') return index") == 0);
    ImGui::DestroyContext(ctx);
}
