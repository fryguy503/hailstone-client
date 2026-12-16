#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <imgui.h>
#include <lua.hpp>
#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"
#include "net/market_packets.h"
#include "net/merchant_packets.h"
#include "net/social_packets.h"
#include "plugin/hooks.h"
#include "scratch_dir.h"
#include "ui/lua/lua_host.h"

namespace {
using namespace hailstone;
using namespace hailstone::test;

void enter_zone(Rig& rig) {
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app)
        << "2043 Destroy %1?\n5912 Attune %1?\n708 Join %1?\n";
    rig.game.rescan();
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    for (int i = 0; i < 4; ++i) rig.conn.drop_on_doll();
    for (auto n : rig.conn.cursor_coins()) REQUIRE(n == 0);
}

// A marker in the same reliable stream lets the negative assertions run after every earlier request.
void flush_requests(Rig& rig) {
    const auto before = MockEqServer::count(rig.server.zone_log, net::Op::RandomReq);
    rig.conn.send_zone_packet(net::encode_random_request(1, 2));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::RandomReq) > before; }));
}

int cursor_deletes(const Rig& rig) {
    int n = 0;
    for (const auto& p : rig.server.zone_log) {
        if (p.opcode != net::to_wire(net::Op::MoveItem)) continue;
        const auto m = net::decode_move_item(p);
        if (m && m->from.same(net::ItemSlot::possessions(net::kSlotCursor)) && m->to.same(net::ItemSlot::invalid())) ++n;
    }
    return n;
}

void click_and_confirm(bool attune, bool swap, bool gamepad = false, bool hide = false) {
    auto config = MockConfig::standard();
    auto a = make_item(8001, "Amber", 24);
    auto b = make_item(8002, "Beryl", 25);
    if (attune) a.attuneable = b.attuneable = 1;
    config.characters[0].inventory.push_back(a);
    config.characters[0].inventory.push_back(b);
    Rig rig(std::move(config));
    auto& c = rig.conn;
    enter_zone(rig);
    c.set_client_option_for_session(game::ClientOption::FastItemDestroy, gamepad ? 1 : 0);
    ScratchDir scratch("cursor_dialog");
    std::filesystem::create_directories(scratch.path() / "pack");
    std::unique_ptr<ImGuiContext, void (*)(ImGuiContext*)> imgui{ImGui::CreateContext(), ImGui::DestroyContext};
    ImGui::GetIO().IniFilename = nullptr;
    app::UiHost host;
    host.in_game = host.ui_ready = host.trusted_ui = true;
    host.conn = &c;
    host.game = &rig.game;
    app::UiApi api(host);
    api.show("InventoryWindow", true);
    ui::lua::LuaUi pack(scratch.path() / "pack", scratch.path() / "settings.txt");
    pack.add_ui_api([&](lua_State* L) { api.register_functions(L); });
    auto click = [&](const char* code) {
        lua_State* L = pack.state();
        lua_settop(L, 0);
        const int status = luaL_dostring(L, code);
        INFO(code);
        if (status != LUA_OK) FAIL(lua_tostring(L, -1));
        REQUIRE(lua_toboolean(L, -1));
        lua_settop(L, 0);
    };
    click("return hs.UI.inventory.ClickSlot(24,nil,'left')");
    REQUIRE(c.inventory().cursor());
    REQUIRE(c.inventory().cursor()->id == 8001u);
    if (attune) click("return hs.UI.inventory.ClickSlot(13,nil,'left')");
    else if (gamepad) click("return hs.UI.windows.ClickChild('InventoryWindow','Hailstone_ConfirmDestroy','left')");
    else click("return hs.UI.windows.ClickChild('InventoryWindow','IW_Destroy','left')");
    REQUIRE(c.confirmation());
    REQUIRE(c.confirmation()->id == (attune ? net::kConfirmAttune : net::kConfirmDestroy));
    const auto prompt = c.confirmation()->text;
    CAPTURE(prompt);
    REQUIRE(prompt.find("Amber") != std::string::npos);
    if (hide) {
        api.show("InventoryWindow", false);
        CHECK_FALSE(c.confirmation());
        api.show("InventoryWindow", true);
    }
    if (swap) {
        click("return hs.UI.inventory.ClickSlot(25,nil,'left')");
        REQUIRE(c.inventory().cursor());
        REQUIRE(c.inventory().cursor()->id == 8002u);
        REQUIRE(c.inventory().at(net::ItemSlot::possessions(25)));
        REQUIRE(c.inventory().at(net::ItemSlot::possessions(25))->id == 8001u);
    }
    flush_requests(rig);
    const auto moves_before = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
    if (c.confirmation() && c.confirmation()->text == prompt)
        click("return hs.UI.windows.ClickChild('ConfirmationDialogBox','Yes_Button','left')");
    flush_requests(rig);
    const auto moves_after = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
    const auto cursor_id = c.inventory().cursor() ? c.inventory().cursor()->id : 0u;
    const auto* primary = c.inventory().at(net::ItemSlot::possessions(13));
    const auto primary_id = primary ? primary->id : 0u;
    const auto deletes = cursor_deletes(rig);
    CAPTURE(moves_before);
    CAPTURE(moves_after);
    CAPTURE(cursor_id);
    CAPTURE(primary_id);
    CAPTURE(deletes);
    if (!swap && attune) {
        CHECK(moves_after == moves_before + 1);
        CHECK(primary_id == 8001u);
        REQUIRE(primary);
        CHECK(primary->attuned == 1);
        CHECK(cursor_id == 1001u);
    } else if (!swap) {
        CHECK(deletes == 1);
        CHECK(cursor_id == 0u);
    } else {
        CHECK_MESSAGE(moves_after == moves_before, "Yes for Amber must not move Beryl");
        CHECK(cursor_id == 8002u);
        CHECK(primary_id == 1001u);
        CHECK(deletes == 0);
    }
}

TEST_CASE("action confirmation: Gamepad LB asks even with Fast Item Destroy and binds the answer to the held item") {
    SUBCASE("same item") { click_and_confirm(false, false, true); }
    SUBCASE("cursor replaced") { click_and_confirm(false, true, true); }
    SUBCASE("inventory hidden and reopened") { click_and_confirm(false, true, true, true); }
}

TEST_CASE("action confirmation: Destroy sends one delete for the original cursor item") {
    click_and_confirm(false, false);
}
TEST_CASE("action confirmation: Destroy must not act on an item swapped under the question") {
    click_and_confirm(false, true);
}
TEST_CASE("action confirmation: Attune equips the original cursor item") {
    click_and_confirm(true, false);
}
TEST_CASE("action confirmation: Attune must not act on an item swapped under the question") {
    click_and_confirm(true, true);
}

TEST_CASE("action confirmation: single Destroy must respect the same No Destroy flag as bulk") {
    auto config = MockConfig::standard();
    auto item = make_item(8003, "Bound", 24);
    item.unknown34_37[3] = 1u << 16;
    config.characters[0].inventory.push_back(item);
    Rig rig(std::move(config));
    auto& c = rig.conn;
    enter_zone(rig);
    const auto at = net::ItemSlot::possessions(24);
    REQUIRE(c.inventory().at(at));
    REQUIRE(c.inventory().at(at)->no_destroy());
    REQUIRE(c.bulk_items_plan(net::GameConnection::ItemJobMode::Destroy, {at}).empty());
    c.set_client_option_for_session(game::ClientOption::FastItemDestroy, 0);
    c.click_slot(at, false, false);
    REQUIRE(c.inventory().cursor());
    c.send_command("/destroy");
    CHECK_FALSE(c.confirmation());
    c.set_client_option_for_session(game::ClientOption::FastItemDestroy, 1);
    c.send_command("/destroy");
    c.send_command("/destroycursor 8003");
    flush_requests(rig);
    CHECK(cursor_deletes(rig) == 0);
    CHECK(c.inventory().cursor() != nullptr);
}

void publish_item(net::GameConnection& c, net::Item item, std::uint32_t type = net::kItemPacketTrade) {
    net::ItemPacket update;
    update.type = type;
    update.item = std::move(item);
    c.receive_zone_packet_for_test(net::encode_item_packet(false, update));
}

TEST_CASE("action confirmation: changed instance, equipment or coin invalidates a cursor answer") {
    Rig rig;
    auto& c = rig.conn;
    enter_zone(rig);
    c.set_client_option_for_session(game::ClientOption::FastItemDestroy, 0);
    SUBCASE("another placement of an identical item") {
        auto item = make_item(8011, "Copy", net::kSlotCursor);
        publish_item(c, item);
        c.destroy_held();
        publish_item(c, item);
    }
    SUBCASE("the equipment changed before attuning") {
        auto item = make_item(8012, "Amber", net::kSlotCursor);
        item.attuneable = 1;
        publish_item(c, item);
        c.click_slot(net::ItemSlot::possessions(13));
        publish_item(c, make_item(8013, "Replacement", 13));
    }
    SUBCASE("different amount of the same coin") {
        c.receive_zone_packet_for_test(net::encode_money_update(net::Coins{5, 0, 0, 0}));
        c.inventory_money_button(0, 2, nullptr);
        c.destroy_held();
        c.drop_on_doll();
        c.inventory_money_button(0, 1, nullptr);
    }
    REQUIRE(c.confirmation());
    flush_requests(rig);
    const auto moves = MockEqServer::count(rig.server.zone_log, net::Op::MoveItem);
    const auto coin_moves = MockEqServer::count(rig.server.zone_log, net::Op::MoveCoin);
    c.answer_confirmation(true);
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) == moves);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::MoveCoin) == coin_moves);
}

TEST_CASE("action confirmation: an inventory split needs the original stack and a free cursor") {
    Rig rig;
    auto& c = rig.conn;
    enter_zone(rig);
    c.click_slot(net::ItemSlot::possessions(23));
    REQUIRE(c.quantity_request());
    SUBCASE("fewer left") { publish_item(c, make_item(1002, "Rations", 23, 3)); }
    SUBCASE("a reward arrived") { publish_item(c, make_item(8014, "Reward", net::kSlotCursor)); }
    c.finish_quantity(2);
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) == 0);
}

TEST_CASE("action confirmation: a completed corpse cannot leave a quantity prompt for the next corpse") {
    Rig rig;
    auto& c = rig.conn;
    enter_zone(rig);
    app::UiHost host;
    host.conn = &c;
    host.in_game = host.ui_ready = true;
    app::UiApi api(host);
    c.set_client_option_for_session(game::ClientOption::LootNoDrop, 0);
    auto open_loot = [&](std::uint32_t id, net::Item item) {
        auto& w = c.world_for_test();
        REQUIRE(w.player());
        game::Spawn corpse;
        corpse.id = id;
        corpse.name = "a_rat_s_corpse00";
        corpse.is_npc = corpse.is_corpse = true;
        corpse.position = w.player()->position;
        corpse.heights.avatar_height = 2.0f;
        w.spawns[id] = corpse;
        REQUIRE(c.loot(id));
        net::MoneyOnCorpse money{};
        money.response = 1;
        c.receive_zone_packet_for_test(net::encode(money));
        net::ItemPacket ip;
        ip.type = net::kItemPacketLoot;
        ip.item = std::move(item);
        c.receive_zone_packet_for_test(net::encode_item_packet(false, ip));
        REQUIRE(c.loot_session());
        REQUIRE(c.loot_session()->items.count(23) == 1);
    };
    open_loot(4010, make_item(8005, "Stack", 23, 7));
    c.click_slot(net::ItemSlot::corpse(23));
    REQUIRE(c.quantity_request());
    REQUIRE(c.quantity_request()->op == net::QuantityOp::Loot);
    auto second = make_item(8006, "Other", 23);
    second.no_drop = 0;
    SUBCASE("a new corpse") {
        c.end_loot();
        CHECK_FALSE(c.quantity_request());
        c.receive_zone_packet_for_test(net::AppPacket{net::to_wire(net::Op::LootComplete), {}});
        REQUIRE_FALSE(c.loot_session());
        open_loot(4011, second);
    }
    SUBCASE("a different item in the same slot") { publish_item(c, second, net::kItemPacketLoot); }
    REQUIRE(c.loot_session()->items.at(23).no_trade());
    if (c.quantity_request()) REQUIRE(api.click_child("QuantityWnd", "QTYW_Accept_Button"));
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::LootItem) == 0);
    c.click_slot(net::ItemSlot::corpse(23));
    REQUIRE(c.confirmation());
    CHECK(c.confirmation()->id == net::kConfirmLootNoDrop);
    second.serial = "new-instance";
    publish_item(c, second, net::kItemPacketLoot);
    c.answer_confirmation(true);
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::LootItem) == 0);
    c.click_slot(net::ItemSlot::corpse(23));
    REQUIRE(c.confirmation());
    c.answer_confirmation(true);
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::LootItem) == 1);
}

TEST_CASE("action confirmation: raid invitation Yes must match the displayed leader") {
    Rig rig;
    auto& c = rig.conn;
    enter_zone(rig);
    auto invite = [&](const char* name) {
        net::RaidUpdate update;
        update.general.action = net::kRaidInviteSent;
        update.general.player_name = "Gennro";
        update.general.leader_name = name;
        rig.server.zone.send_reliable(net::encode_raid_update(update));
    };
    invite("Alice");
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    REQUIRE(c.confirmation()->id == net::kConfirmRaidInvite);
    REQUIRE(c.confirmation()->text.find("Alice") != std::string::npos);
    invite("Bob");
    REQUIRE(rig.until([&] { return c.raid().inviter == "Bob"; }));
    REQUIRE(c.confirmation());
    REQUIRE(c.confirmation()->text.find("Alice") != std::string::npos);
    SUBCASE("Yes") { c.answer_confirmation(true); }
    SUBCASE("No or timeout") { c.answer_confirmation(false); }
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::RaidInvite) == 0);
    REQUIRE(c.confirmation());
    REQUIRE(c.confirmation()->text.find("Bob") != std::string::npos);
    c.answer_confirmation(true);
    flush_requests(rig);
    CHECK(MockEqServer::count(rig.server.zone_log, net::Op::RaidInvite) == 1);
    for (const auto& p : rig.server.zone_log) {
        if (p.opcode != net::to_wire(net::Op::RaidInvite)) continue;
        const auto reply = net::decode_raid_update(p);
        REQUIRE(reply);
        CHECK(reply->general.action == net::kRaidAccept);
        CHECK(reply->general.player_name == "Bob");
    }
    invite("Carl");
    REQUIRE(rig.until([&] { return c.confirmation().has_value(); }));
    c.send_command("/raiddecline");
    CHECK_FALSE(c.confirmation());
}

TEST_CASE("action confirmation: only queued transactions keep the shop waiting") {
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    auto& c = rig.conn;
    enter_zone(rig);
    auto& w = c.world_for_test();
    REQUIRE(w.player());
    auto npc = *w.player();
    npc.id = 5001;
    npc.class_id = 41;
    npc.is_npc = true;
    npc.name = "Seller00";
    w.spawns[npc.id] = npc;
    auto op = net::Op::ShopPlayerSell;
    bool reopen = false;
    SUBCASE("NPC sale") {}
    SUBCASE("NPC purchase") { op = net::Op::ShopPlayerBuy; }
    SUBCASE("trader purchase") { op = net::Op::TraderShop; }
    SUBCASE("a new session at the same shop") { reopen = true; }

    auto open_shop = [&] {
        if (op == net::Op::TraderShop) {
            REQUIRE(c.open_trader(npc.id));
            c.receive_zone_packet_for_test(net::encode(net::TraderClick{net::kTraderClick, npc.id, 1}));
        } else {
            c.open_merchant(npc.id);
            net::MerchantClick open;
            open.npc_id = npc.id;
            open.player_id = w.player_id;
            open.rate = 1.0f;
            c.receive_zone_packet_for_test(net::encode(open));
        }
        REQUIRE(c.merchant());
        REQUIRE(c.merchant()->open);
        auto item = make_item(8020, "Ware", 1);
        item.price = 10;
        publish_item(c, item, net::kItemPacketMerchant);
        REQUIRE(c.merchant()->items.count(1));
    };
    c.receive_zone_packet_for_test(net::encode_money_update(net::Coins{1, 0, 0, 0}));
    open_shop();
    flush_requests(rig);
    const auto before = MockEqServer::count(rig.server.zone_log, op);
    int attempts = 0;
    const auto owner = hooks.new_owner("shop cancellation test");
    hooks.on_packet(owner, plugin::Stream::Zone, plugin::Direction::Out, net::to_wire(op), [&](net::AppPacket&) {
        if (++attempts != 1) return plugin::Flow::Continue;
        if (!reopen) return plugin::Flow::Drop;
        c.close_merchant();
        open_shop();
        return plugin::Flow::Continue;
    });
    auto request = [&] {
        if (op == net::Op::ShopPlayerSell) c.merchant_sell(net::ItemSlot::possessions(23), 1);
        else c.merchant_buy(1, 1);
    };
    request();
    flush_requests(rig);
    REQUIRE(attempts == 1);
    REQUIRE(MockEqServer::count(rig.server.zone_log, op) == before);
    REQUIRE(c.merchant());
    CHECK(c.merchant()->pending == 0);
    request();
    CHECK(c.merchant()->pending == 1);
    flush_requests(rig);
    CHECK(attempts == 2);
    CHECK(MockEqServer::count(rig.server.zone_log, op) == before + 1);
}
} // namespace
