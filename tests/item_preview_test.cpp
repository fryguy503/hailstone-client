// The item preview (game/item_preview.h): OP_ItemPreviewRequest's bytes, the reply, which items show and on whom,
// and the player's copy wearing the item (0x5769a0).
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>

#include "game/appearance.h"
#include "game/item_preview.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"
#include "net/opcodes.h"

using namespace hailstone;
using namespace hailstone::game;

TEST_CASE("item preview: a body item carries the complete material record without changing the player") {
    Appearance original;
    original.material[1] = 1;
    net::Item chest;
    chest.equip_slots = 1u << 17;
    chest.material = 3;
    chest.material_unknown1 = 9;
    chest.elite_material = 12;
    chest.heros_forge_model = 15;
    chest.material_unknown2 = 18;
    const auto preview = preview_appearance(original, chest, nullptr, nullptr);
    CHECK(preview.material[1] == 3);
    CHECK(preview.material_variation[1] == 9);
    CHECK(preview.elite_material[1] == 12);
    CHECK(preview.hero_forge[1] == 15);
    CHECK(preview.new_armor_type[1] == 18);
    CHECK(original.material[1] == 1);
    CHECK(original.elite_material[1] == 0);

    chest.aug_sockets[0] = {21, 1, 0};
    chest.ornament_hero_model = 10801;
    auto& ornament = chest.contents.emplace_back();
    ornament.index = 0;
    ornament.item.equip_slots = chest.equip_slots;
    CHECK(preview_appearance(original, chest, nullptr, nullptr).hero_forge[1] == 10801);
    ornament.item.aug_texture_disabled = true;
    CHECK(preview_appearance(original, chest, nullptr, nullptr).hero_forge[1] == 15);
}

namespace {

net::Item item(std::uint32_t slots, const char* id_file) {
    net::Item i;
    i.id = 1234;
    i.name = "Thing";
    i.equip_slots = slots;
    i.id_file = id_file;
    return i;
}

} // namespace

TEST_CASE("item preview: the request (Send_OP_ItemPreviewRequest) and the reply") {
    net::Item plain = item(0, "IT63");
    net::AppPacket p = net::encode_item_preview_request(plain.id, &plain);
    REQUIRE(p.data.size() == 80);
    std::uint32_t id = 0;
    std::memcpy(&id, p.data.data(), 4);
    CHECK(id == 1234);
    std::int32_t a1 = 0;
    std::memcpy(&a1, p.data.data() + 0x40, 4);
    CHECK(a1 == -1);                          // unknowna1's default
    CHECK(p.data[0x4d] == std::byte{0});      // no ornamentation
    net::Item orn = plain;
    orn.ornament_main = "IT123";
    orn.ornament_hero_model = 7;
    p = net::encode_item_preview_request(orn.id, &orn);
    CHECK(p.data[0x4d] == std::byte{1});
    CHECK(std::memcmp(p.data.data() + 4, "IT123", 5) == 0);
    std::uint32_t hero = 0;
    std::memcpy(&hero, p.data.data() + 0x44, 4);
    CHECK(hero == 7);

    net::ItemPreviewReply r{plain, 0};
    auto back = net::decode_item_preview(net::encode(r));
    REQUIRE(back);
    CHECK(back->item.id == 1234);
    CHECK(back->trailing == 0);
}

TEST_CASE("item preview: requests omit a disabled Hero's Forge ornament") {
    test::Rig rig;
    REQUIRE(rig.to_zone());
    net::Item chest = item(1u << 17, "IT63");
    chest.heros_forge_model = 2001;
    chest.ornament_hero_model = 10801;
    chest.aug_sockets[0] = {21, 1, 0};
    chest.contents.emplace_back();

    auto check_request = [&](const net::Item* appearance) {
        rig.server.zone_log.clear();
        rig.conn.preview_item(&chest);
        REQUIRE(rig.until([&] { return test::MockEqServer::count(rig.server.zone_log, net::Op::ItemPreviewRequest) != 0; }));
        auto packet = std::find_if(rig.server.zone_log.begin(), rig.server.zone_log.end(), [](const net::AppPacket& p) {
            return p.opcode == net::to_wire(net::Op::ItemPreviewRequest);
        });
        REQUIRE(packet != rig.server.zone_log.end());
        CHECK(packet->data == net::encode_item_preview_request(chest.id, appearance).data);
    };
    check_request(&chest);
    chest.contents.front().item.aug_texture_disabled = true;
    check_request(nullptr);
}

TEST_CASE("item preview: what shows, and on whom") {
    CHECK(worn_in_visible_slot(item(1u << 17, "IT63"))); // chest
    CHECK(worn_in_visible_slot(item(1u << 13, "IT5")));  // primary
    CHECK_FALSE(worn_in_visible_slot(item(1u << 15, "IT63"))); // a ring
    auto s = item_preview_show(item(1u << 15, "IT63"), 0);
    CHECK_FALSE(s.show);
    s = item_preview_show(item(0, "IT23948"), 0);
    CHECK(s.show);
    CHECK_FALSE(s.on_player);
    s = item_preview_show(item(1u << 17, "IT63"), 0);
    CHECK(s.show);
    CHECK(s.on_player);
    CHECK(item_preview_show(item(0, "IT64"), 1).on_player);
    CHECK(preview_material_slot(10) == 3);
    CHECK(preview_material_slot(9) == -1);
    CHECK(item_model_number("IT112") == 112);
    CHECK(item_model_number("xyz") == 0);
}

TEST_CASE("item preview: shown and retained hands resolve their own enabled ornaments") {
    net::Item primary = item(1u << 13, "IT10"), secondary = item(1u << 14, "IT20");
    primary.ornament_main = "IT110";
    secondary.ornament_main = "IT120";
    secondary.ornament_off = "IT121";
    auto look = preview_appearance({}, primary, nullptr, &secondary);
    CHECK(look.material[kSlotPrimary] == 110);
    CHECK(look.material[kSlotSecondary] == 121);
    secondary.ornament_off.clear();
    look = preview_appearance({}, secondary, &primary, nullptr);
    CHECK(look.material[kSlotPrimary] == 110);
    CHECK(look.material[kSlotSecondary] == 120);
    secondary.aug_sockets[0] = {21, 1, 0};
    auto& ornament = secondary.contents.emplace_back();
    ornament.index = 0;
    ornament.item.equip_slots = secondary.equip_slots;
    ornament.item.aug_texture_disabled = true;
    look = preview_appearance({}, secondary, &primary, nullptr);
    CHECK(look.material[kSlotSecondary] == 20);
    primary.item_type = 4;
    CHECK(preview_appearance({}, secondary, &primary, nullptr).material[kSlotPrimary] == 0);
    CHECK(preview_appearance({}, primary, nullptr, &secondary).material[kSlotSecondary] == 0);
}

TEST_CASE("item preview: player filter and race tint rules apply to the newly shown armor") {
    Appearance me;
    me.new_armor_bits = new_armor_bits(0, true, false, false);
    auto chest = item(1u << 17, "IT63");
    chest.color = 0xff112233;
    chest.heros_forge_model = 15;
    auto look = drawn_item_preview(me, 1, 1, chest, nullptr, nullptr);
    CHECK(look.tint[kSlotChest] == chest.color);
    CHECK(look.new_armor_bits == kNewArmorAllBits);
    look = drawn_item_preview(me, 68, 0, chest, nullptr, nullptr);
    CHECK(look.tint[kSlotChest] == 0);
    CHECK(look.new_armor_bits == 0);
    CHECK(me.tint[kSlotChest] == 0);
}

TEST_CASE("item preview: the same reply and spawn look can draw a different player copy") {
    Appearance me;
    me.tint[kSlotChest] = 0xff112233;
    const auto shown = item(1u << 13, "IT10");
    auto other = item(1u << 14, "IT20");
    const auto first = drawn_item_preview(me, 1, 1, shown, nullptr, &other);
    CHECK(first == drawn_item_preview(me, 1, 1, shown, nullptr, &other));
    CHECK_FALSE(first == drawn_item_preview(me, 68, 1, shown, nullptr, &other));
    other.ornament_off = "IT121";
    const auto changed = drawn_item_preview(me, 1, 1, shown, nullptr, &other);
    CHECK_FALSE(first == changed);
    CHECK(changed.material[kSlotSecondary] == 121);
    CHECK(me.material[kSlotSecondary] == 0);
}

TEST_CASE("item preview: the player's copy wearing it (0x5769a0)") {
    Appearance me;
    me.material[kSlotPrimary] = 10;
    me.material[kSlotSecondary] = 20;
    net::Item sword = item(1u << 13 | 1u << 14, "IT5");
    net::Item primary = item(1u << 13, "IT10"), secondary = item(1u << 14, "IT20");
    Appearance a = preview_appearance(me, sword, &primary, &secondary);
    CHECK(a.material[kSlotPrimary] == 5); // the first visible slot: primary
    CHECK(a.material[kSlotSecondary] == 20);
    sword.item_type = 1; // two-handed: nothing in the other hand
    a = preview_appearance(me, sword, &primary, &secondary);
    CHECK(a.material[kSlotSecondary] == 0);
    net::Item shield = item(1u << 14, "IT200");
    a = preview_appearance(me, shield, &primary, &secondary);
    CHECK(a.material[kSlotSecondary] == 200);
    CHECK(a.material[kSlotPrimary] == 10);
    net::Item chest = item(1u << 17, "IT63");
    chest.material = 3;
    chest.color = 0xff112233;
    a = preview_appearance(me, chest, &primary, &secondary);
    CHECK(a.material[1] == 3);
    CHECK(a.tint[1] == 0xff112233);
    net::Item bow = item(1u << 11, "IT8");
    a = preview_appearance(me, bow, &primary, &secondary);
    CHECK(a.material[kSlotPrimary] == 0);
    CHECK(a.material[kSlotSecondary] == 8);
}
