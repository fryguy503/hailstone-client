// Real estate against the mock server: the server's records, catalog and areas reach the manager, occupancy follows
// the player, and the client's requests go out as the windows send them (net/game_connection_real_estate.cpp).

#include <doctest/doctest.h>

#include <algorithm>

#include "core/byte_io.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/real_estate_packets.h"
#include "net/packet_io.h"
#include "net/notice_packets.h"
#include "net/social_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

ReDefinition def(std::uint32_t id, ReType type, std::int32_t area_link = -1) {
    ReDefinition d;
    d.id = id;
    d.type = type;
    d.f01 = area_link;
    d.price_group = 100;
    return d;
}

ReRecord rec(std::uint32_t id, std::uint32_t parent, std::uint32_t definition, std::vector<std::uint32_t> children = {}) {
    ReRecord r;
    r.id = id;
    r.parent = parent;
    r.definition = definition;
    r.children = std::move(children);
    r.name = "Lot " + std::to_string(id);
    return r;
}

const AppPacket* last_sent(const std::vector<AppPacket>& log, std::uint16_t op) {
    for (auto it = log.rbegin(); it != log.rend(); ++it)
        if (it->opcode == op) return &*it;
    return nullptr;
}

} // namespace

TEST_CASE("mock server: housing placement updates the pending item and anchor transport requires acceptance") {
    using namespace std::chrono_literals;
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    RePlaceReply placement;
    placement.item.key = "0123456789ABCDEF";
    placement.item.tag = "chair";
    placement.item.re = 7;
    placement.item.item_id = 11;
    placement.index.slot = 33;
    server.zone.send_reliable(encode(placement));
    REQUIRE(rig.until([&] { return conn.placement().active(); }));

    auto update = [&](std::string_view key) {
        ByteWriter w;
        w.fixed_string(key, 20);
        w.le<std::int32_t>(2);
        w.le<std::int16_t>(4);
        w.le<std::int16_t>(6);
        w.le<std::int16_t>(-1);
        w.zeros(2);
        w.le<std::uint32_t>(8);
        w.le<std::uint32_t>(12);
        return AppPacket(kOpRePlacementUpdate, w.take());
    };
    server.zone.send_reliable(update("FEDCBA9876543210"));
    rig.run_for(40ms);
    CHECK(conn.placement().ghost().re == 7);
    CHECK(conn.placement().index().slot == 33);
    server.zone.send_reliable(update(placement.item.key));
    REQUIRE(rig.until([&] { return conn.placement().ghost().re == 8; }));
    CHECK(conn.placement().ghost().item_id == 12);
    CHECK(conn.placement().index().slot == 4);
    CHECK(conn.placement().index().sub == 6);

    ByteWriter w;
    detail::write_cstring(w, "Caster");
    for (std::uint32_t value : {14u, 5u, 0u, 1234u, 0xffffffffu}) w.le(value);
    detail::write_cstring(w, "Sunrise Hills");
    AppPacket offer(kOpReAnchorOffer, w.take());
    AppPacket truncated = offer;
    truncated.data.pop_back();
    server.zone.send_reliable(std::move(truncated));
    rig.run_for(40ms);
    CHECK_FALSE(conn.confirmation());
    server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->id == kConfirmReAnchor);
    CHECK(conn.confirmation()->timeout_ms == 30000);
    CHECK(conn.confirmation()->text.find("personal housing anchor") != std::string::npos);
    CHECK(conn.confirmation()->text.find("Sunrise Hills") != std::string::npos);
    conn.answer_confirmation(false);
    rig.run_for(40ms);
    CHECK_FALSE(last_sent(server.zone_log, kOpReAnchorOffer));
    server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReAnchorOffer); }));
    const auto* reply = last_sent(server.zone_log, kOpReAnchorOffer);
    REQUIRE(reply->data.size() == 84);
    ByteReader r(reply->data);
    CHECK(r.fixed_string(64) == "Caster");
    for (std::uint32_t value : {14u, 5u, 0u, 1234u, 0xffffffffu}) CHECK(r.le<std::uint32_t>() == value);
}

TEST_CASE("mock server: housing item updates refresh known rows and keep placement in sync") {
    using namespace std::chrono_literals;
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;

    ReItemRow row;
    row.re = 7;
    row.item_id = 12;
    row.item.id = 482;
    row.item.serial = "0123456789ABCDEF";
    row.item.name = "Lamp";
    row.text = "Owner";
    server.zone.send_reliable(encode(kOpReItemSummary, ReItemList{7, "Lot", {row}}));
    REQUIRE(rig.until([&] { return conn.real_estate().summary(7) != nullptr; }));

    RePlaceReply placement;
    placement.item.key = row.item.serial;
    placement.item.re = row.re;
    placement.item.item_id = row.item_id;
    placement.index.slot = 33;
    server.zone.send_reliable(encode(placement));
    REQUIRE(rig.until([&] { return conn.placement().active(); }));

    // A single-row update cannot create a row, even when it names an active placement serial.
    ReItemRow unrelated = row;
    unrelated.item_id = 13;
    server.zone.send_reliable(encode(kOpReItemSummaryUpdate, ReItemList{7, {}, {unrelated}}));
    auto update = [&] {
        ByteWriter w;
        w.le<std::uint32_t>(7);
        write_re_item_row(w, row);
        return AppPacket(kOpReItemSummaryUpdate, w.take());
    };
    AppPacket truncated = update();
    truncated.data.resize(37);
    server.zone.send_reliable(std::move(truncated));
    rig.run_for(40ms);
    REQUIRE(conn.real_estate().summary(7)->rows.size() == 1);
    CHECK(conn.placement().index().slot == 33);

    row.placed = true;
    row.re = 8;
    row.name = "Garden Lamp";
    server.zone.send_reliable(update());
    REQUIRE(rig.until([&] { return conn.placement().ghost().re == 8; }));
    CHECK(conn.real_estate().summary(7)->name == "Lot");
    CHECK(conn.real_estate().summary(7)->rows.front().name == "Garden Lamp");
    CHECK(conn.real_estate().summary(7)->rows.front().placed);
    CHECK(conn.placement().index().slot == -1);

    ByteWriter remove;
    remove.le<std::uint32_t>(8);
    remove.le(row.item_id);
    server.zone.send_reliable(AppPacket(kOpReItemRemoved, remove.take()));
    REQUIRE(rig.until([&] { return !conn.placement().active(); }));
}

TEST_CASE("mock server: housing marks placed NPCs and binds the matching placement preview") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;

    auto marker = [&](std::uint32_t id, std::string_view key) {
        ByteWriter w;
        w.le(id);
        w.fixed_string(key, 20);
        w.le<std::uint32_t>(7);
        w.le<std::uint32_t>(12);
        server.zone.send_reliable(AppPacket(kOpReNpcItem, w.take()));
    };

    RePlaceReply reply;
    reply.item.key = "0123456789ABCDEF";
    reply.item.npc_item = true;
    reply.item.re = 7;
    reply.item.item_id = 12;
    marker(70, "FEDCBA9876543210");
    server.zone.send_reliable(encode(reply));
    REQUIRE(rig.until([&] { return conn.placement().active(); }));
    CHECK_FALSE(conn.placement().npc_spawn_id());
    marker(71, reply.item.key);
    REQUIRE(rig.until([&] { return conn.placement().npc_spawn_id() == 71; }));
    CHECK(conn.re_npc_item(71) == std::pair<std::uint32_t, std::uint32_t>{7, 12});

    server.zone.send_reliable(AppPacket(kOpRePlaceStop));
    REQUIRE(rig.until([&] { return !conn.placement().active(); }));
    CHECK_FALSE(conn.placement().npc_spawn_id());
    server.zone.send_reliable(encode(reply));
    REQUIRE(rig.until([&] { return conn.placement().npc_spawn_id() == 71; }));

    server.remove_spawn(71);
    REQUIRE(rig.until([&] { return !conn.placement().npc_spawn_id(); }));
    CHECK_FALSE(conn.re_npc_item(71));
}

TEST_CASE("mock server: cursor storage keeps the source index, destination and selected stack quantity") {
    MockConfig config = MockConfig::standard();
    auto held = make_item(22000, "Token", kSlotCursor, 6);
    held.serial = "0123456789ABCDEF";
    config.characters[0].inventory.push_back(held);
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(conn.inventory().cursor());

    ReCatalog catalog;
    catalog.definitions = {def(2, ReType::Plot)};
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(7, game::kReNone, 2)));
    REQUIRE(rig.until([&] { return conn.re_can_store_cursor(3); }));
    CHECK_FALSE(conn.re_can_store_cursor(2));
    CHECK_FALSE(conn.re_store_cursor(3, 0));
    CHECK_FALSE(conn.re_store_cursor(3, 7));
    REQUIRE(conn.re_store_cursor(3, 2));
    CHECK(conn.real_estate().pending());
    CHECK_FALSE(conn.re_store_cursor(3, 2));
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReToStorage); }));
    CHECK(last_sent(server.zone_log, kOpReToStorage)->data == encode_re_store_cursor(held.serial, 3, 2).data);
    REQUIRE(conn.inventory().cursor());
    CHECK(conn.inventory().cursor()->stack_count == 6);
}

TEST_CASE("mock server: escrow accepts a listed housing currency from the cursor") {
    using namespace std::chrono_literals;
    constexpr std::uint32_t currency = 31, sub = 4, token = 22000;
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(make_item(token, "Token", kSlotCursor, 6));
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(conn.inventory().cursor());

    ReCatalog catalog;
    catalog.definitions = {def(2, ReType::Plot)};
    auto plot = rec(7, game::kReNone, 2);
    plot.owner = conn.character_name();
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, plot));
    server.zone.send_reliable(encode_alt_currency_populate({{currency, token, 1, 20, true, sub}}));
    REQUIRE(rig.until([&] {
        return conn.real_estate().occupancy().yard == 7 && conn.alt_currencies().contains(currency);
    }));

    CHECK_FALSE(conn.re_can_deposit());
    conn.re_escrow(ReEscrowAction::Deposit);
    rig.run_for(40ms);
    CHECK_FALSE(last_sent(server.zone_log, kOpReEscrow));

    catalog.costs = {{99, {{1, {{currency, sub, 10}}}}}};
    server.zone.send_reliable(encode(catalog));
    REQUIRE(rig.until([&] { return conn.re_can_deposit(); }));
    conn.re_escrow(ReEscrowAction::Deposit);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReEscrow); }));
    const auto deposit = decode_re_escrow(*last_sent(server.zone_log, kOpReEscrow));
    REQUIRE(deposit);
    CHECK(deposit->action == 0);
    CHECK(deposit->re == 7);
    REQUIRE(deposit->entries.size() == 1);
    CHECK(deposit->entries.front().currency == currency);
    CHECK(deposit->entries.front().coin_type == sub);
    CHECK(deposit->entries.front().amount == 6);
    REQUIRE(conn.inventory().cursor());
    CHECK(conn.inventory().cursor()->stack_count == 6);
}

TEST_CASE("mock server: housing commands open the trophy window and housing help") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    conn.take_context_tips();

    conn.real_estate_command("Trophies");
    auto requests = conn.take_server_window_requests();
    REQUIRE(requests.size() == 1);
    CHECK(requests.front().window == "TributeTrophyWnd");
    CHECK(requests.front().visibility == WindowVisibility::Toggle);

    conn.real_estate_command("overview");
    CHECK(conn.take_context_tips() == std::vector<int>{0x100051});
}

TEST_CASE("mock server: first-use alerts, window visibility and PvP confirmation use their own packet paths") {
    using namespace std::chrono_literals;
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    ByteWriter alert_id;
    alert_id.le<std::uint32_t>(77);
    AppPacket show_alert(kOpFirstUseDisplay, alert_id.take());
    server.zone.send_reliable(show_alert);
    rig.run_for(40ms);
    CHECK_FALSE(conn.confirmation());

    ByteWriter alerts;
    alerts.le<std::uint32_t>(1);
    alerts.le<std::uint32_t>(77);
    detail::write_cstring(alerts, "tutorial");
    alerts.zeros(22);
    detail::write_cstring(alerts, "Open your map.");
    alerts.zeros(13);
    alerts.le<std::int32_t>(-1);
    alerts.le<std::uint32_t>(0);
    server.zone.send_reliable(AppPacket(kOpFirstUseCatalog, alerts.take()));
    server.zone.send_reliable(AppPacket(kOpFirstUseCatalog, {std::byte{7}}));
    server.zone.send_reliable(show_alert);
    server.zone.send_reliable(show_alert);
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->text == "Open your map.");
    CHECK(conn.confirmation()->ok_only);
    rig.run_for(40ms);
    conn.answer_confirmation(false);
    CHECK_FALSE(conn.confirmation());

    auto visibility = [&](std::string_view window) {
        ByteWriter w;
        w.zeros(8);
        w.le<std::uint32_t>(2);
        detail::write_cstring(w, window);
        return AppPacket(kOpWindowVisibility, w.take());
    };
    server.zone.send_reliable(visibility("ConfirmationDialogBox"));
    server.zone.send_reliable(visibility("mapviewwnd"));
    std::vector<ServerWindowRequest> windows;
    REQUIRE(rig.until([&] {
        windows = conn.take_server_window_requests();
        return !windows.empty();
    }));
    REQUIRE(windows.size() == 1);
    CHECK(windows.front().window == "MapViewWnd");
    CHECK(windows.front().visibility == WindowVisibility::Toggle);

    ByteWriter window;
    window.le<std::uint32_t>(11);
    window.zeros(132);
    server.zone.send_reliable(AppPacket(kOpServerWindow, window.take()));
    REQUIRE(rig.until([&] {
        windows = conn.take_server_window_requests();
        return !windows.empty();
    }));
    CHECK(windows.front().window == "InventoryWindow");
    CHECK(windows.front().visibility == WindowVisibility::Show);

    server.zone.send_reliable(AppPacket(kOpPvpPrompt));
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->id == kConfirmPvp);
    CHECK(conn.confirmation()->timeout_ms == 20000);
    conn.answer_confirmation(false);
    rig.run_for(40ms);
    CHECK_FALSE(last_sent(server.zone_log, kOpPvpPrompt));
    server.zone.send_reliable(AppPacket(kOpPvpPrompt));
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpPvpPrompt); }));
    CHECK(last_sent(server.zone_log, kOpPvpPrompt)->data.empty());

    rig.chat();
    server.zone.send_reliable(AppPacket(kOpTestCopySimulation));
    REQUIRE(rig.until([&] {
        const auto chat = rig.chat();
        return std::ranges::any_of(chat, [](const ChatEvent& line) {
            return line.text.find("simulation") != std::string::npos;
        });
    }));
}

TEST_CASE("mock server: poll list shows only open, eligible polls") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    auto& server = rig.server;
    auto request = [&server](std::uint32_t id, std::string_view heading) {
        ByteWriter w;
        w.le(id);
        detail::write_cstring(w, heading);
        server.zone.send_reliable(AppPacket(kOpPollList, w.take()));
    };
    auto poll = [](ByteWriter& w, std::uint32_t id, std::string_view title, std::uint32_t state) {
        w.le(id);
        w.zeros(8);
        detail::write_cstring(w, title);
        w.zeros(8);
        w.le(state);
        w.zeros(12);
        detail::write_cstring(w, "");
        w.le<std::uint8_t>(0);
        w.le<std::uint8_t>(1);
    };

    rig.chat();
    request(17, {});
    REQUIRE(rig.until([&] { return has_line(rig.chat(), "There are no active polls to vote on."); }));
    CHECK_FALSE(conn.confirmation());
    ByteWriter catalog;
    catalog.le<std::uint16_t>(3);
    poll(catalog, 17, "Town services", 2);
    poll(catalog, 18, "Upcoming events", 2);
    poll(catalog, 19, "Closed poll", 3);
    server.zone.send_reliable(AppPacket(kOpPollCatalog, catalog.take()));
    ByteWriter eligibility;
    eligibility.le<std::uint32_t>(3);
    eligibility.le<std::uint32_t>(17);
    eligibility.le<std::uint8_t>(1);
    eligibility.le<std::uint32_t>(18);
    eligibility.le<std::uint8_t>(0);
    eligibility.le<std::uint32_t>(19);
    eligibility.le<std::uint8_t>(1);
    server.zone.send_reliable(AppPacket(kOpPollEligibility, eligibility.take()));
    request(0, {});
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->text == "(17) Town services");
    CHECK(conn.confirmation()->ok_only);
    conn.answer_confirmation(false);
    request(17, "Choose a town project");
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    CHECK(conn.confirmation()->text == "(17) Choose a town project");
}

TEST_CASE("mock server: real estate arrives, occupancy follows the plot's area, a purchase and an offer go out") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    rig.chat();

    // The bring-up order: the catalog, the records (parents first), the current estate, then the areas. The mock's
    // character stands at (-285, -148, 3.5); plot 2's area is around it.
    ReCatalog catalog;
    catalog.definitions = {def(10, ReType::Neighborhood), def(20, ReType::Plot, 7), def(30, ReType::House)};
    catalog.costs = {{100, {{1, {{0, 0, 50000}}}}}};
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReRecord, rec(2, 1, 20, {3})));
    server.zone.send_reliable(encode_re_record(kOpReRecord, rec(3, 2, 30)));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10, {2})));
    ReArea area;
    area.id = 7;
    area.m = {86, 0, 0, 0, 0, 86, 0, 0, 0, 0, 350, 0, -285, -148, 0, 1};
    server.zone.send_reliable(encode(std::vector<ReArea>{area}));
    REQUIRE(rig.until([&] { return conn.real_estate().occupancy().yard == 2; }));
    CHECK(conn.real_estate().occupancy().root == 1);
    CHECK(conn.real_estate().occupancy().current == 2);
    CHECK(conn.real_estate().occupancy().house == 3);

    // The plot window on plot 2, then Purchase: 0x45be with the combos' keys; the window hides itself.
    conn.re_show_plot(2);
    CHECK(conn.re_can_purchase(2, false));
    conn.re_purchase(1, 0);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpRePurchase) != nullptr; }));
    auto buy = decode_re_transaction(*last_sent(server.zone_log, kOpRePurchase));
    REQUIRE(buy);
    CHECK(buy->re == 2);
    CHECK(buy->ac == 1);
    CHECK_FALSE(conn.real_estate_ui().purchase_open);
    CHECK(conn.real_estate().pending());

    // The server's answer: 0x45be {1} opens the manage window, the record comes back owned, the result code
    // releases the latch.
    ReRecord owned = rec(2, 1, 20, {3});
    owned.owner = "Gennro";
    server.zone.send_reliable(AppPacket(kOpRePurchase, {std::byte{1}}));
    server.zone.send_reliable(encode_re_record(kOpReRecord, owned));
    ByteWriter ok;
    ok.le<std::int32_t>(0);
    server.zone.send_reliable(AppPacket(kOpReResult, ok.take()));
    REQUIRE(rig.until([&] { return !conn.real_estate().pending(); }));
    CHECK(conn.real_estate_ui().manage_open);
    CHECK(conn.real_estate().already_owned(2));
    // Owned now: a second purchase is refused before anything is sent.
    CHECK_FALSE(conn.re_can_purchase(2, false));

    // An unlisted result code prints "request failed" (5223).
    rig.chat();
    ByteWriter bad;
    bad.le<std::int32_t>(1);
    server.zone.send_reliable(AppPacket(kOpReResult, bad.take()));
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& e : rig.chat()) lines.push_back(std::move(e));
        return !lines.empty();
    }));

    // The 0x5a63 offer asks; a yes echoes the body with +0xb9 set.
    ReTransaction offer;
    offer.re = 2;
    offer.text0c = "Bob";
    server.zone.send_reliable(encode(kOpReOffer, offer));
    REQUIRE(rig.until([&] { return conn.confirmation().has_value(); }));
    conn.answer_confirmation(true);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReOffer) != nullptr; }));
    const AppPacket* echoed = last_sent(server.zone_log, kOpReOffer);
    REQUIRE(echoed->data.size() == kReTransactionSize);
    CHECK(echoed->data[0xb9] == std::byte{1});

    // A withdrawal: the escrow object with the u8 set and action 1 puts the coin on the cursor.
    ReEscrow pay;
    pay.action = 1;
    pay.re = 2;
    pay.b = 1;
    pay.entries = {{0, 3, 12}};
    server.zone.send_reliable(encode(pay));
    REQUIRE(rig.until([&] { return conn.cursor_coins()[3] == 12; }));
    // ... and deposited again from the cursor: one entry {coin, platinum, 12}, the cursor emptied.
    conn.re_escrow(ReEscrowAction::Deposit);
    CHECK(conn.cursor_coins()[3] == 0);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReEscrow) != nullptr; }));
    auto dep = decode_re_escrow(*last_sent(server.zone_log, kOpReEscrow));
    REQUIRE(dep);
    CHECK(dep->action == 0);
    CHECK(dep->re == 2);
    REQUIRE(dep->entries.size() == 1);
    CHECK(dep->entries[0].coin_type == 3);
    CHECK(dep->entries[0].amount == 12);

    // A placed object reaches the manager; its removal takes it away.
    RePlacedItem chair;
    chair.tag = "IT63";
    chair.key = "0000000000000009";
    chair.re = 2;
    chair.item_id = 9;
    chair.server_pos = {-280, -150, 3.5f};
    server.zone.send_reliable(encode(chair));
    REQUIRE(rig.until([&] { return conn.real_estate().placed(2, 9) != nullptr; }));
    std::vector<std::byte> gone(0x28, std::byte{0});
    gone[0x20] = std::byte{2};
    gone[0x24] = std::byte{9};
    server.zone.send_reliable(AppPacket(kOpRePlacedItemRemove, gone));
    REQUIRE(rig.until([&] { return conn.real_estate().placed(2, 9) == nullptr; }));
}

TEST_CASE("mock server: a zone change keeps the records and forgets the root and the item rows") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    ReCatalog catalog;
    catalog.definitions = {def(10, ReType::Neighborhood), def(20, ReType::Plot, 7)};
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReRecord, rec(2, 1, 20)));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10, {2})));
    ReItemList list;
    list.re = 2;
    list.name = "Lot 2";
    server.zone.send_reliable(encode(kOpReItemSummary, list));
    REQUIRE(rig.until([&] { return conn.real_estate().occupancy().root == 1 && conn.real_estate().summary(2); }));
    conn.set_real_estate_window(GameConnection::ReWindow::Items, true);

    // ProcessGame @0x541016 -> 0x5aff20: the root and its type, and map B; the records and catalog stay.
    server.request_zone_change(1, 20, 10, 3);
    REQUIRE(rig.until([&] { return conn.state() == ConnectionState::ZoneConnecting; }));
    CHECK(conn.real_estate().occupancy().root == game::kReNone);
    CHECK(conn.real_estate().occupancy().root_type == ReType::Unknown);
    CHECK(conn.real_estate().summaries().empty());
    CHECK(conn.real_estate().record(1) != nullptr);
    CHECK(conn.real_estate().record(2) != nullptr);
    CHECK(conn.real_estate().definition(20) != nullptr);
    CHECK_FALSE(conn.real_estate_ui().items_open);
}

TEST_CASE("mock server: queued access edits go out before a 0x485d is applied, not before a 0x3968") {
    ManualClock clock; // held: the 3 s send never comes due here
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    auto saves = [&] {
        std::vector<std::uint32_t> estates;
        for (const auto& p : server.zone_log)
            if (p.opcode == kOpReAccessSave) estates.push_back(ByteReader(p.data).le<std::uint32_t>());
        return estates;
    };
    auto barrier = [&] {
        const auto before = server.zone_log.size();
        conn.send_zone_packet(AppPacket(0x7f01));
        REQUIRE(rig.until([&] {
            return server.zone_log.size() > before && server.zone_log.back().opcode == 0x7f01;
        }));
    };
    clock.hold();
    ReAccess edited;
    edited.groups[0].bits = 1;
    conn.re_save_access(5, edited);
    conn.re_save_access(2, edited);
    CHECK(conn.real_estate().access(2)->groups[0].bits == 1); // the table takes the edit at once
    CHECK(conn.re_queued_access_edits() == 2);

    // HandleMessage @0x5b2500: 0x3968 is applied without sending the queue ...
    ReAccessMessage table;
    table.re = 7;
    table.tail = 0;
    server.zone.send_reliable(encode(kOpReAccess, table));
    REQUIRE(rig.until([&] { return conn.real_estate().access(7) != nullptr; }));
    barrier();
    CHECK(saves().empty());
    // ... 0x485d sends it first (SendQueuedUpdates @0x747ed0, in estate order), then is applied.
    table.re = 2;
    table.tail.reset();
    server.zone.send_reliable(encode(kOpReAccessUpdate, table));
    REQUIRE(rig.until([&] { return saves().size() == 2; }));
    CHECK(saves() == std::vector<std::uint32_t>{2, 5});
    CHECK(conn.re_queued_access_edits() == 0);
    CHECK(conn.real_estate().access(2)->groups[0].bits == 3);
}

TEST_CASE("mock server: a purchase check on a plot whose parents form a cycle ends") {
    // Plot 5 under house 6 under plot 5: neither a guild plot nor a neighborhood, so both walks up used to loop.
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    ReCatalog catalog;
    catalog.definitions = {def(20, ReType::Plot), def(30, ReType::House)};
    catalog.costs = {{100, {{1, {{0, 0, 50000}}}}}};
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReRecord, rec(5, 6, 20)));
    server.zone.send_reliable(encode_re_record(kOpReRecord, rec(6, 5, 30)));
    REQUIRE(rig.until([&] { return conn.real_estate().record(6) != nullptr; }));
    CHECK(conn.re_can_purchase(5, false));
}

TEST_CASE("mock server: the plot search window needs a neighborhood and asks for the plots when shown") {
    Rig rig;
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    // Not in a neighborhood: refused (eqstr 8078), nothing sent; /realestate plot asks the same way.
    conn.set_real_estate_window(GameConnection::ReWindow::PlotSearch, true);
    CHECK_FALSE(conn.real_estate_ui().plot_search_open);
    conn.send_command("/realestate plot");
    CHECK_FALSE(conn.real_estate_ui().plot_search_open);
    // /realestate items toggles the items window; /leaverealestate sends 0x1da9 with 4 bytes.
    conn.send_command("/realestate items");
    CHECK(conn.real_estate_ui().items_open);
    conn.send_command("/realestate ITEMS");
    CHECK_FALSE(conn.real_estate_ui().items_open);
    conn.send_command("/leaverealestate");
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReLeave) != nullptr; }));
    CHECK(last_sent(server.zone_log, kOpReLeave)->data.size() == 4);

    ReCatalog catalog;
    catalog.definitions = {def(10, ReType::Neighborhood)};
    server.zone.send_reliable(encode(catalog));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(1, game::kReNone, 10)));
    REQUIRE(rig.until([&] { return conn.real_estate().occupancy().root == 1; }));
    // The server opens it with 0x2b35 {mode}: the window shows and sends the empty name search {4, root}.
    server.zone.send_reliable(AppPacket(kOpRePlotSearchOpen, {std::byte{1}}));
    REQUIRE(rig.until([&] { return conn.real_estate_ui().plot_search_open; }));
    CHECK(conn.real_estate_ui().plot_search_mode == 1);
    REQUIRE(rig.until([&] { return last_sent(server.zone_log, kOpReSearch) != nullptr; }));
    const AppPacket* q = last_sent(server.zone_log, kOpReSearch);
    REQUIRE(q->data.size() == 0xe0);
    ByteReader r(q->data);
    CHECK(r.le<std::uint32_t>() == 4);
    CHECK(r.le<std::uint32_t>() == 1);

    ReSearchReply plots;
    plots.kind = ReSearchReply::PlotList;
    plots.target = 4;
    plots.title = "Plots";
    plots.plots = {{600, ReType::Plot, 2, "", "1 Main"}};
    server.zone.send_reliable(encode(plots));
    REQUIRE(rig.until([&] { return conn.real_estate_ui().plots.size() == 1; }));
    CHECK(conn.real_estate_ui().plot_search_title == "Plots");
}

TEST_CASE("mock server: an instanced guild hall's bank is the guild's whose guild plot holds it") {
    // The character in an instanced Grand Guild Hall (737, bit 15 of the zone word set).
    MockConfig cfg = MockConfig::standard();
    constexpr std::uint16_t kHall = 737 | 0x8000;
    MockZone hall = cfg.zones.at(cfg.characters.at(0).zone_id);
    hall.id = kHall;
    cfg.zones[kHall] = hall;
    cfg.characters.at(0).zone_id = kHall;
    Rig rig(cfg);
    auto& conn = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(conn.zone_id() == kHall);
    CHECK(conn.in_guild_hall_zone());
    server.zone.send_reliable(net::encode(net::SpawnAppearance{0, 22, 3}));
    REQUIRE(rig.until([&] { return conn.guild().in_guild(); }));
    CHECK_FALSE(conn.guild_bank_allowed()); // no estate says whose hall it is

    // The hall (a guild hall estate) under guild plot 5 of guild 3: the root is the hall.
    ReCatalog catalog;
    catalog.definitions = {def(80, ReType::GuildPlot), def(20, ReType::GuildHall)};
    server.zone.send_reliable(encode(catalog));
    ReRecord plot = rec(5, game::kReNone, 80, {6});
    plot.guild_id = 3;
    server.zone.send_reliable(encode_re_record(kOpReRecord, plot));
    server.zone.send_reliable(encode_re_record(kOpReSetCurrent, rec(6, 5, 20)));
    REQUIRE(rig.until([&] { return conn.real_estate().occupancy().root == 6; }));
    CHECK(conn.guild_bank_allowed());
    // Another guild's plot: refused.
    plot.guild_id = 4;
    server.zone.send_reliable(encode_re_record(kOpReRecord, plot));
    REQUIRE(rig.until([&] { return conn.real_estate().record(5)->guild_id == 4; }));
    CHECK_FALSE(conn.guild_bank_allowed());
}
