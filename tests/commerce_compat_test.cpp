#include <doctest/doctest.h>

#include "mq_test_world.h"
#include "net/commerce_compat_packets.h"
#include "net/item_packets.h"
#include "net/merchant_packets.h"

using namespace hailstone;
using namespace hailstone::net;

namespace {

AppPacket item_lore(std::uint32_t item_id, std::string_view lore) {
    ByteWriter w;
    w.le(item_id);
    w.zeros(64);
    w.fixed_string(lore, lore.size() + 1);
    return {kOpItemAdvancedLore, w.take()};
}

AppPacket item_maker(std::uint32_t item_id, std::string_view maker) {
    ByteWriter w;
    w.le(item_id);
    w.le(static_cast<std::uint32_t>(maker.size()));
    w.fixed_string(maker, maker.size());
    return {kOpItemMaker, w.take()};
}

AppPacket listing_update(std::string_view serial, std::uint32_t count, std::uint32_t price) {
    ByteWriter w;
    w.zeros(8);
    w.fixed_string(serial, 17);
    w.zeros(3);
    w.le(count);
    w.le(price);
    return {kOpMerchantListingUpdate, w.take()};
}

AppPacket preview_form() {
    ByteWriter w;
    w.zeros(0x44);
    w.le<std::uint32_t>(2);
    w.le<std::uint8_t>(1);
    w.le<std::uint8_t>(0xff);
    w.le<std::uint8_t>(6);
    w.le<std::uint8_t>(7);
    w.le<std::uint8_t>(0xff);
    w.zeros(0x64 - 0x4d);
    w.zeros(7 * 20);
    w.le<std::uint32_t>(77);
    w.zeros(9 * 4 + 7 * 4);
    w.le<std::uint32_t>(0xff00ff00u);
    w.zeros(4 + 8 + 12);
    return {kOpObjectPreviewItem, w.take()};
}

} // namespace

TEST_CASE("item commerce text stays scoped to its item and ignores malformed updates") {
    mq_test::World w("hailstone_commerce_item_text");
    auto& conn = *w.conn;
    auto lore = item_lore(101, "An item with old markings.");
    conn.receive_zone_packet_for_test(lore);
    conn.receive_zone_packet_for_test(item_maker(101, "Artisan"));
    CHECK(conn.item_commerce_description(101) == "An item with old markings.\nMade by Artisan");
    CHECK(conn.item_commerce_description(102).empty());
    const auto revision = conn.item_commerce_revision();
    lore.data.pop_back();
    CHECK_FALSE(decode_item_commerce_text(lore));
    conn.receive_zone_packet_for_test(lore);
    conn.receive_zone_packet_for_test(item_maker(101, "Artisan"));
    CHECK(conn.item_commerce_revision() == revision);
    conn.receive_zone_packet_for_test(item_maker(101, ""));
    CHECK(conn.item_commerce_description(101) == "An item with old markings.");
}

TEST_CASE("merchant listing changes only update the matching open shop row") {
    mq_test::World w("hailstone_commerce_listing_update");
    auto& conn = *w.conn;
    auto& world = conn.world_for_test();
    auto merchant = *world.player();
    merchant.class_id = 41;
    merchant.id = 5001;
    merchant.is_npc = true;
    world.spawns[merchant.id] = merchant;
    conn.open_merchant(merchant.id);
    MerchantClick open;
    open.npc_id = merchant.id;
    open.player_id = world.player_id;
    open.rate = 1.0f;
    conn.receive_zone_packet_for_test(encode(open));
    REQUIRE(conn.merchant());
    REQUIRE(conn.merchant()->open);

    ItemPacket item;
    item.type = kItemPacketMerchant;
    item.item.id = 100;
    item.item.slot.slot = 1;
    item.item.serial = "0123456789ABCDEF";
    item.item.price = 400;
    conn.receive_zone_packet_for_test(encode_item_packet(false, item));
    REQUIRE(conn.merchant()->items.contains(1));
    conn.receive_zone_packet_for_test(listing_update("0123456789ABCDEG", 3, 25));
    CHECK(conn.merchant()->items.at(1).price == 400);
    conn.receive_zone_packet_for_test(listing_update(item.item.serial, 3, 25));
    CHECK(conn.merchant()->items.at(1).price == 25);
    CHECK(conn.merchant()->items.at(1).merchant_slot == 3);
}

TEST_CASE("alternate preview form dresses an isolated actor and respects the preview window") {
    mq_test::World w("hailstone_commerce_preview_actor");
    auto& conn = *w.conn;
    const auto packet = preview_form();
    REQUIRE(packet.data.size() == 0x150);
    const auto form = decode_commerce_preview_form(packet);
    REQUIRE(form);
    CHECK(form->race == 2);
    CHECK(form->equipment[7][0] == 77);
    CHECK(form->tints[7] == 0xff00ff00u);
    conn.receive_zone_packet_for_test(packet);
    CHECK_FALSE(conn.item_preview().actor);
    conn.preview_item_id(100);
    conn.receive_zone_packet_for_test(packet);
    REQUIRE(conn.item_preview().actor);
    CHECK(conn.item_preview().actor->appearance.material[7] == 77);
    CHECK(conn.world().player()->appearance.material[7] != 77);
    ByteWriter effect;
    effect.le<std::uint32_t>(5);
    conn.receive_zone_packet_for_test({kOpObjectPreviewActivate, effect.take()});
    CHECK(conn.item_preview().effect == 5);
    auto other = packet;
    other.opcode = kOpMarketplaceCharacterPreview;
    conn.receive_zone_packet_for_test(other);
    CHECK_FALSE(conn.marketplace().preview.actor);
}

TEST_CASE("commerce notices validate untrusted fields before displaying them") {
    ByteWriter parcel;
    parcel.le<std::int32_t>(-1);
    CHECK_FALSE(decode_parcel_limit_notice({kOpParcelLimitNotice, parcel.take()}));

    ByteWriter notice;
    notice.le<std::uint32_t>(50);
    notice.le<std::uint32_t>(2);
    notice.fixed_string("An Item", 8);
    AppPacket purchase{kOpPointPurchaseNotice, notice.take()};
    REQUIRE(decode_point_purchase_notice(purchase));
    CHECK(decode_point_purchase_notice(purchase)->cost == 50);
    purchase.data.pop_back();
    CHECK_FALSE(decode_point_purchase_notice(purchase));

    ByteWriter money;
    money.zeros(72);
    money.le<std::uint8_t>(1);
    money.zeros(3);
    for (std::uint32_t x : {11u, 22u, 33u, 44u}) money.le(x);
    const auto preview = decode_purchase_price_preview({kOpPurchasePricePreview, money.take()});
    REQUIRE(preview);
    CHECK(preview->accepted);
    CHECK(preview->tax == 11);
    CHECK(preview->vat == 22);
    CHECK(preview->discount == 33);
    CHECK(preview->total == 44);
}

TEST_CASE("alternate point merchant replies are scoped to the open vendor and selected item") {
    mq_test::World w("hailstone_commerce_alt_merchant");
    auto& conn = *w.conn;
    auto& world = conn.world_for_test();
    auto vendor = *world.player();
    vendor.id = 5001;
    vendor.class_id = 70;
    vendor.is_npc = true;
    world.spawns[vendor.id] = vendor;
    constexpr std::string_view catalog = "1|1|31|1^A Test Item|101|20|0|1|65535|65535";
    ByteWriter list;
    list.fixed_string(catalog, catalog.size() + 1);
    AppPacket reply{kOpPointMerchantListAlt, list.take()};
    conn.receive_zone_packet_for_test(reply);
    CHECK(conn.point_merchant().list.items.empty());
    REQUIRE(conn.open_point_merchant(vendor.id));
    conn.receive_zone_packet_for_test(reply);
    REQUIRE(conn.point_merchant().list.items.size() == 1);
    CHECK(conn.point_merchant().list.currency == 31);

    ByteWriter quote;
    quote.zeros(10);
    quote.fixed_string("A Test Item", 64);
    quote.zeros(2);
    quote.le<std::uint32_t>(20);
    AppPacket quoted{kOpPointMerchantQuoteAlt, quote.take()};
    conn.receive_zone_packet_for_test(quoted);
    CHECK_FALSE(conn.point_merchant().quote);

    const auto at = ItemSlot::possessions(kSlotGeneral1);
    Item item;
    item.id = 101;
    item.name = "A Test Item";
    item.serial = "0123456789ABCDEF";
    auto& inventory = GameConnectionTestAccess::inventory(conn);
    REQUIRE(inventory.put(at, item));
    conn.point_merchant_quote(at);
    conn.receive_zone_packet_for_test(quoted);
    REQUIRE(conn.point_merchant().quote);
    CHECK(conn.point_merchant().quote->cost == 20);

    conn.point_merchant_quote(at);
    inventory.take(at);
    item.serial = "1123456789ABCDEF";
    REQUIRE(inventory.put(at, item));
    conn.receive_zone_packet_for_test(quoted);
    CHECK_FALSE(conn.point_merchant().quote);
}

TEST_CASE("Charity balances feed the Charity point merchant") {
    mq_test::World w("hailstone_commerce_charity_points");
    auto& conn = *w.conn;
    ByteWriter points;
    points.le<std::uint32_t>(12);
    points.le<std::uint32_t>(40);
    conn.receive_zone_packet_for_test({kOpCharityPointCounts, points.take()});
    REQUIRE(conn.charity_points());
    CHECK(conn.charity_points()->available == 12);
    CHECK(conn.charity_points()->earned == 40);
    CHECK(GameConnection::adventure_merchant_type(65) == 3);
}
