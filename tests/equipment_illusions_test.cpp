#include <doctest/doctest.h>
#include <algorithm>
#include "core/byte_io.h"
#include "game/appearance.h"
#include "game/mounts.h"
#include "mock_server/harness.h"
#include "net/group_packets.h"
#include "net/opcodes.h"
#include "net/social_packets.h"
using namespace hailstone;
using namespace hailstone::test;

namespace {
net::AppPacket illusion(std::uint32_t spawn, std::uint16_t race,
                       std::uint32_t heritage = 0xffffffffu, std::uint32_t tattoo = 0xffffffffu,
                       std::uint32_t details = 0xffffffffu) {
    ByteWriter w;
    w.le(spawn);
    w.zeros(64);
    w.le(race);
    w.zeros(2);
    w.le<std::uint8_t>(0xff); // keep gender
    w.le<std::uint8_t>(0xff); // per-slot armor
    w.zeros(2);
    w.le<std::uint8_t>(0xff); // keep head
    w.zeros(3);
    w.le<std::uint32_t>(0xffffffffu); // keep face
    for (int i = 0; i < 4; ++i) w.le<std::uint8_t>(0xff);
    w.f32(0.0f); // keep height
    w.zeros(152);
    w.le(heritage);
    w.le(tattoo);
    w.le(details);
    return {net::to_wire(net::Op::Illusion), w.take()};
}
}

TEST_CASE("Appearance integration: spawn and wear records retain all five words through save") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto s = make_spawn("Gennro", rig.server.config.own_spawn_id, 0, 1, 0, 0, 3);
    s.texture_type = 0xff;
    for (std::size_t slot = 0; slot < s.equipment.size(); ++slot) {
        auto& e = s.equipment[slot];
        e.material = static_cast<std::uint32_t>(slot + 1);
        e.unknown1 = static_cast<std::uint32_t>(101 + slot);
        e.elite_material = static_cast<std::uint32_t>(201 + slot);
        e.hero_forge_model = static_cast<std::uint32_t>(301 + slot);
        e.material2 = static_cast<std::uint32_t>(401 + slot);
        s.equipment_tint[slot] = 0xff123456u;
    }
    rig.server.add_spawn(s);
    REQUIRE(rig.until([&] { return rig.conn.world().player()->appearance.material[0] == 1; }));
    const auto& a = rig.conn.world().player()->appearance;
    for (std::size_t slot = 0; slot < s.equipment.size(); ++slot) {
        CHECK(a.material[slot] == s.equipment[slot].material);
        CHECK(a.material_variation[slot] == s.equipment[slot].unknown1);
        CHECK(a.elite_material[slot] == s.equipment[slot].elite_material);
        CHECK(a.hero_forge[slot] == s.equipment[slot].hero_forge_model);
        CHECK(a.new_armor_type[slot] == s.equipment[slot].material2);
    }
    CHECK(a.new_armor_bits == (0x08 | 0x02 | 0x01)); // a player, self (group bit) and the local player
    net::WearChange wear;
    wear.spawn_id = static_cast<std::uint16_t>(s.spawn_id);
    wear.slot = game::kSlotHands;
    wear.armor = {3, 71, 72, 73, 74};
    wear.tint = 0xffabcdefu;
    rig.server.zone.send_reliable(net::encode(wear));
    REQUIRE(rig.until([&] { return a.new_armor_type[wear.slot] == 74; }));
    CHECK(a.material_variation[wear.slot] == 71);
    CHECK(a.elite_material[wear.slot] == 72);
    CHECK(a.tint[wear.slot] == 0xffabcdefu);
    rig.conn.camp();
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::Save) != 0; }));
    auto saved = std::find_if(rig.server.zone_log.rbegin(), rig.server.zone_log.rend(),
        [](const net::AppPacket& p) { return net::from_wire(p.opcode) == net::Op::Save; });
    REQUIRE(saved != rig.server.zone_log.rend());
    auto decoded = net::decode_save(*saved);
    REQUIRE(decoded);
    CHECK(decoded->armor[wear.slot].material == 3);
    CHECK(decoded->armor[wear.slot].unknown1 == 71);
    CHECK(decoded->armor[wear.slot].elite_material == 72);
    CHECK(decoded->armor[wear.slot].hero_forge_model == 73);
    CHECK(decoded->armor[wear.slot].material2 == 74);
    CHECK(decoded->armor[0].unknown1 == 101); // untouched slots survive too
}

TEST_CASE("Appearance integration: local Hero's Forge wear updates keep the complete armor record") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto chest = make_item(1001, "Forge chest", net::kSlotChest);
    chest.equip_slots = 1u << net::kSlotChest;
    chest.material = 3;
    chest.material_unknown1 = 5;
    chest.elite_material = 7;
    chest.heros_forge_model = 2001;
    chest.material_unknown2 = 2;
    chest.color = 0xff112233u;

    const auto check = [&](std::uint32_t hero) {
        const auto& worn = rig.conn.world().player()->appearance;
        CHECK(worn.material[game::kSlotChest] == chest.material);
        CHECK(worn.material_variation[game::kSlotChest] == chest.material_unknown1);
        CHECK(worn.elite_material[game::kSlotChest] == chest.elite_material);
        CHECK(worn.hero_forge[game::kSlotChest] == hero);
        CHECK(worn.new_armor_type[game::kSlotChest] == chest.material_unknown2);
        CHECK(worn.tint[game::kSlotChest] == chest.color);
    };
    rig.conn.receive_zone_packet_for_test(net::encode_item_packet(false, {net::kItemPacketTrade, chest}));
    check(2001);

    chest.ornament_hero_model = 10801;
    rig.conn.receive_zone_packet_for_test(net::encode_item_packet(false, {net::kItemPacketTrade, chest}));
    check(10801);

    rig.conn.click_slot(net::ItemSlot::possessions(net::kSlotChest));
    const auto& cleared = rig.conn.world().player()->appearance;
    CHECK(cleared.material[game::kSlotChest] == 0);
    CHECK(cleared.material_variation[game::kSlotChest] == 0);
    CHECK(cleared.elite_material[game::kSlotChest] == 0);
    CHECK(cleared.hero_forge[game::kSlotChest] == 0);
    CHECK(cleared.new_armor_type[game::kSlotChest] == 0);
    CHECK(cleared.tint[game::kSlotChest] == 0);
}

TEST_CASE("Appearance filter: ApplyNewArmorFilter's bits by kind and membership") {
    using game::new_armor_bits;
    CHECK(new_armor_bits(1, false, false, false) == 0x10);
    CHECK(new_armor_bits(1, true, true, true) == 0x10); // membership counts for players only
    CHECK(new_armor_bits(0, false, false, false) == 0x08);
    CHECK(new_armor_bits(0, true, false, false) == 0x0b);
    CHECK(new_armor_bits(0, false, true, false) == 0x0a);
    CHECK(new_armor_bits(0, false, false, true) == 0x0c);
    for (std::uint8_t corpse : {std::uint8_t{2}, std::uint8_t{3}}) CHECK(new_armor_bits(corpse, true, true, true) == 0);
    game::Appearance a;
    CHECK(a.new_armor_bits == game::kNewArmorUnknownKind); // either category bit shows an unknown kind
    CHECK_FALSE(game::appearance_new_armor_filtered(a, 8));
    CHECK_FALSE(game::appearance_new_armor_filtered(a, 16));
    CHECK(game::appearance_new_armor_filtered(a, 0));
    a.new_armor_bits = new_armor_bits(0, false, true, false);
    CHECK(game::appearance_new_armor_filtered(a, 0x10 | 0x04 | 0x01));
    CHECK_FALSE(game::appearance_new_armor_filtered(a, 2));
    a.new_armor_bits = 0; // a corpse: hidden whatever the filter
    CHECK(game::appearance_new_armor_filtered(a, 0x1f));
    // Resolved for the default filter (24) a group member and a stranger look the same; for filter 2 they do not.
    game::Appearance stranger, member;
    stranger.new_armor_bits = new_armor_bits(0, false, false, false);
    member.new_armor_bits = new_armor_bits(0, false, true, false);
    auto resolved = [](game::Appearance x, std::uint32_t filter) {
        game::resolve_new_armor_filter(x, filter);
        return x;
    };
    CHECK(resolved(stranger, 24) == resolved(member, 24));
    CHECK_FALSE(resolved(stranger, 2) == resolved(member, 2));
    CHECK(game::appearance_new_armor_filtered(resolved(stranger, 2), 2));
    CHECK_FALSE(game::appearance_new_armor_filtered(resolved(member, 2), 2));
}

TEST_CASE("Appearance filter: spawn kinds, corpses and group/raid membership") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto npc = make_spawn("Armored_NPC", 301, 1, 1, 0, 0, 3);
    rig.server.add_spawn(npc);
    REQUIRE(rig.until([&] { return rig.conn.world().spawns.contains(301); }));
    CHECK(rig.conn.world().spawns.at(301).appearance.new_armor_bits == 0x10);
    // EQEmu sends NPC 2 for every corpse, a player's too; RoF2 hides hero's forge on any Type above 1.
    auto corpse = make_spawn("Gennro's_corpse", 303, 2, 1, 0, 0, 3);
    rig.conn.receive_zone_packet_for_test(net::encode(corpse));
    CHECK(rig.conn.world().spawns.at(303).appearance.new_armor_bits == 0);
    auto member = make_spawn("Armored_Visitor", 302, 0, 1, 0, 0, 3);
    rig.conn.receive_zone_packet_for_test(net::encode(member));
    auto& bits = rig.conn.world_for_test().spawns.at(302).appearance.new_armor_bits;
    const auto exempt = [&] { return (bits & 0x06) != 0; };
    rig.step();
    CHECK(bits == 0x08);
    // Nothing changed: the bits are not made again every frame.
    bits = 0x80;
    rig.step();
    CHECK(bits == 0x80);
    bits = 0x08;
    net::GroupUpdateB group;
    group.group_id = 7;
    group.leader = rig.conn.world().player()->name;
    net::GroupUpdateMember entry;
    entry.slot = 0;
    entry.name = group.leader;
    group.members.push_back(entry);
    entry.slot = 1;
    entry.name = member.name;
    group.members.push_back(entry);
    rig.conn.receive_zone_packet_for_test(net::encode(group));
    rig.step();
    CHECK(exempt());
    CHECK(bits == 0x0a);
    group.members.pop_back();
    rig.conn.receive_zone_packet_for_test(net::encode(group));
    rig.step();
    CHECK_FALSE(exempt());
    net::RaidUpdate raid;
    raid.general.action = net::kRaidAddMember;
    raid.general.player_name = member.name;
    raid.general.leader_name = group.leader;
    rig.conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
    rig.step();
    CHECK(exempt());
    raid.general.action = net::kRaidRemoveMember;
    rig.conn.receive_zone_packet_for_test(net::encode_raid_update(raid));
    rig.step();
    CHECK_FALSE(exempt());
}

TEST_CASE("Appearance integration: illusions change, retain and reset Drakkin features independently") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto s = make_spawn("Drakkin_Visitor", 301, 0, 522, 0, 0, 3);
    s.drakkin_heritage = 1;
    s.drakkin_tattoo = 2;
    s.drakkin_details = 3;
    rig.conn.receive_zone_packet_for_test(net::encode(s));
    auto& spawn = rig.conn.world_for_test().spawns.at(s.spawn_id);
    auto& a = spawn.appearance;
    REQUIRE(a.drakkin_heritage == 1);
    REQUIRE(a.drakkin_tattoo == 2);
    REQUIRE(a.drakkin_details == 3);
    const auto original = a;
    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 522, 4, 5, 6));
    CHECK(a.drakkin_heritage == 4);
    CHECK(a.drakkin_tattoo == 5);
    CHECK(a.drakkin_details == 6);
    CHECK_FALSE(a == original); // the renderer's appearance comparison sees the change
    CHECK_FALSE(spawn.actor_made);

    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 522));
    CHECK(a.drakkin_heritage == 4);
    CHECK(a.drakkin_tattoo == 5);
    CHECK(a.drakkin_details == 6);
    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 522, 0xffffffffu, 0, 0xffffffffu));
    CHECK(a.drakkin_heritage == 4);
    CHECK(a.drakkin_tattoo == 0);
    CHECK(a.drakkin_details == 6);
    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 522, 0, 0xffffffffu, 0));
    CHECK(a.drakkin_heritage == 0);
    CHECK(a.drakkin_tattoo == 0);
    CHECK(a.drakkin_details == 0);
}

TEST_CASE("Mounted form changes: unseat before rebuild and re-seat against the new model") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& world = rig.conn.world_for_test();
    auto& rider = world.spawns.at(world.player_id);
    auto horse = make_spawn("Gennro`s_Mount00", 9000, 1, 216, 0, 0, 3);
    rig.conn.receive_zone_packet_for_test(net::encode(horse));
    const auto actor = [](const game::Spawn&) -> std::optional<game::WorldState::ActorModel> {
        return game::WorldState::ActorModel{true, false};
    };
    rig.conn.smooth(0.0f, {}, actor);
    REQUIRE(rider.mount_id == 9000);
    REQUIRE(world.controlled_id == 9000);
    rig.conn.receive_zone_packet_for_test(illusion(rider.id, 60));
    CHECK(rider.mount_id == 0);
    CHECK(world.spawns.at(9000).rider_id == 0);
    CHECK(world.controlled_id == 0);
    CHECK(rider.form_mount_id == 9000);
    CHECK_FALSE(rider.actor_made);
    SUBCASE("the replacement model can ride") {
        rig.conn.smooth(0.0f, {}, actor);
        CHECK(rider.mount_id == 9000);
        CHECK(world.spawns.at(9000).rider_id == rider.id);
        CHECK(world.controlled_id == 9000);
        CHECK(rider.form_mount_id == 0);
    }
    SUBCASE("a departing mount cannot reattach through a reused id") {
        rig.conn.receive_zone_packet_for_test(net::encode_delete_spawn(9000));
        horse.name = "Another_Rider`s_Mount00";
        rig.conn.receive_zone_packet_for_test(net::encode(horse));
        rig.conn.smooth(0.0f, {}, actor);
        CHECK(rider.mount_id == 0);
        CHECK(world.controlled_id == 0);
        CHECK(rider.form_mount_id == 0);
    }
}

TEST_CASE("Held models: observers see an offhand swap and removal without zoning") {
    auto config = MockConfig::standard();
    auto& bard = config.characters.front();
    bard.name = "TestBard";
    bard.class_ = 8;
    auto drum = make_item(1001, "Drum", net::kSlotSecondary);
    drum.id_file = "IT11501";
    drum.item_type = net::kItemTypePercussionInstrument;
    auto shield = make_item(1002, "Shield", net::kSlotGeneral1);
    shield.id_file = "IT200";
    shield.ornament_off = "IT207";
    shield.item_type = 8;
    shield.equip_slots = 1u << net::kSlotSecondary;
    shield.color = 0xff183044u;
    bard.inventory = {drum, shield};
    const auto spawn_id = config.own_spawn_id;
    auto skeleton = make_spawn(bard.name, spawn_id, 0, 367, 0, 0, 3);
    skeleton.class_ = bard.class_;
    skeleton.texture_type = 0;
    skeleton.equipment[game::kSlotSecondary].material = 11501;
    Rig wearer(config);
    REQUIRE(wearer.to_zone(bard.name));
    wearer.server.add_spawn(skeleton);
    REQUIRE(wearer.until([&] {
        return wearer.conn.world().player()->appearance.material[game::kSlotSecondary] == 11501;
    }));

    auto observer_config = MockConfig::standard();
    observer_config.own_spawn_id = spawn_id + 1;
    observer_config.zones.at(2).spawns.push_back(skeleton);
    Rig observer(observer_config);
    REQUIRE(observer.to_zone());
    const auto& observed = observer.conn.world().spawns.at(spawn_id).appearance;
    REQUIRE(observed.material[game::kSlotSecondary] == 11501);

    const auto offhand = net::ItemSlot::possessions(net::kSlotSecondary);
    const auto bag_slot = net::ItemSlot::possessions(net::kSlotGeneral1);
    wearer.conn.click_slot(bag_slot); // pick up the shield
    REQUIRE(wearer.until([&] { return MockEqServer::count(wearer.server.zone_log, net::Op::MoveItem) == 1; }));
    CHECK(MockEqServer::count(wearer.server.zone_log, net::Op::WearChange) == 0);

    const auto check_update = [&](std::uint32_t model, std::uint32_t local_tint, const net::ItemSlot& from,
                                  const net::ItemSlot& to) {
        // PlayerClient::DoItemSlot @0x593680: a move through slot 14 sets both hands, 7 (no primary: "0") then 8.
        REQUIRE(wearer.until([&] { return MockEqServer::count(wearer.server.zone_log, net::Op::WearChange) == 2; },
                             1s));
        const auto& sent = wearer.server.zone_log;
        const auto is_wear = [](const net::AppPacket& p) { return net::from_wire(p.opcode) == net::Op::WearChange; };
        const auto move_packet = std::find_if(sent.begin(), sent.end(), [](const net::AppPacket& p) {
            return net::from_wire(p.opcode) == net::Op::MoveItem;
        });
        const auto primary_packet = std::find_if(sent.begin(), sent.end(), is_wear);
        REQUIRE(primary_packet != sent.end());
        const auto wear_packet = std::find_if(primary_packet + 1, sent.end(), is_wear);
        REQUIRE(wear_packet != sent.end());
        REQUIRE(move_packet < primary_packet);
        const auto move = net::decode_move_item(*move_packet);
        REQUIRE(move);
        CHECK(move->from.same(from));
        CHECK(move->to.same(to));
        const auto primary = net::decode_wear_change(*primary_packet);
        REQUIRE(primary);
        CHECK(primary->slot == game::kSlotPrimary);
        CHECK(primary->armor.material == 0);
        const auto wear = net::decode_wear_change(*wear_packet);
        REQUIRE(wear);
        CHECK(wear->spawn_id == spawn_id);
        CHECK(wear->slot == game::kSlotSecondary);
        CHECK(wear->armor.material == model);
        CHECK(wear->tint == 0);
        // EQEmu relays the wear update to other clients in the zone.
        observer.server.zone.send_reliable(*wear_packet);
        REQUIRE(observer.until([&] { return observed.material[game::kSlotSecondary] == model; }));
        const auto& worn = wearer.conn.world().player()->appearance;
        CHECK(worn.material[game::kSlotSecondary] == model);
        CHECK(worn.tint[game::kSlotSecondary] == local_tint);
        CHECK(MockEqServer::count(observer.server.zone_log, net::Op::WearChange) == 0);
    };

    const auto cursor = net::ItemSlot::possessions(net::kSlotCursor);
    wearer.server.zone_log.clear();
    wearer.conn.click_slot(offhand); // replace the worn drum with the ornamented shield
    check_update(207, shield.color, cursor, offhand);
    wearer.conn.click_slot(bag_slot); // put the drum away
    REQUIRE(wearer.until([&] { return MockEqServer::count(wearer.server.zone_log, net::Op::MoveItem) == 2; }));

    wearer.server.zone_log.clear();
    wearer.conn.click_slot(offhand); // remove the shield into the now-empty cursor
    check_update(0, 0, offhand, cursor);
}

// PlayerClient::DoItemSlot @0x593680, after a move through slot 11, 13 or 14: 13 or 14 set both hands to the
// primary and the secondary, then hand 8 to the range item when both are empty; 11 shows the range item in hand 8
// with hand 7 empty, or both hands' items without one.
TEST_CASE("Held models: a move through a weapon slot sets both hands as DoItemSlot does") {
    auto config = MockConfig::standard();
    auto bow = make_item(1001, "Bow", net::kSlotGeneral1);
    bow.item_type = 5;
    bow.id_file = "IT10641";
    bow.equip_slots = 1u << net::kSlotRange;
    auto sword = make_item(1002, "Sword", net::kSlotPrimary);
    sword.id_file = "IT2";
    config.characters.front().inventory = {bow, sword};
    Rig rig(config);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ClientReady) != 0; }));
    auto& conn = rig.conn;
    const auto& a = conn.world().player()->appearance;
    auto wear_changes = [&] {
        std::vector<std::pair<std::uint8_t, std::uint32_t>> out;
        for (const auto& p : rig.server.zone_log)
            if (net::from_wire(p.opcode) == net::Op::WearChange)
                if (auto w = net::decode_wear_change(p)) out.emplace_back(w->slot, w->armor.material);
        return out;
    };
    using Sent = std::vector<std::pair<std::uint8_t, std::uint32_t>>;
    const auto general = net::ItemSlot::possessions(net::kSlotGeneral1);
    const auto range = net::ItemSlot::possessions(net::kSlotRange);
    const auto primary = net::ItemSlot::possessions(net::kSlotPrimary);

    // A move that touches no weapon slot sends nothing.
    rig.server.zone_log.clear();
    conn.click_slot(general); // pick up the bow
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::MoveItem) == 1; }));
    rig.run_for(std::chrono::milliseconds(30));
    CHECK(wear_changes().empty());

    // The bow into the range slot: hand 7 "0", hand 8 the bow, though a sword is worn.
    conn.click_slot(range);
    REQUIRE(rig.until([&] { return wear_changes().size() == 2; }));
    CHECK(wear_changes() == Sent{{game::kSlotPrimary, 0}, {game::kSlotSecondary, 10641}});
    CHECK(a.material[game::kSlotPrimary] == 0);
    CHECK(a.material[game::kSlotSecondary] == 10641);

    // The sword taken from the primary: both hands empty, so hand 8 shows the bow after its "0".
    rig.server.zone_log.clear();
    conn.click_slot(primary); // pick up the sword
    REQUIRE(rig.until([&] { return wear_changes().size() == 3; }));
    CHECK(wear_changes() == Sent{{game::kSlotPrimary, 0}, {game::kSlotSecondary, 0}, {game::kSlotSecondary, 10641}});
    CHECK(a.material[game::kSlotSecondary] == 10641);

    // The sword back: the hands show the sword and an empty secondary.
    rig.server.zone_log.clear();
    conn.click_slot(primary);
    REQUIRE(rig.until([&] { return wear_changes().size() == 2; }));
    CHECK(wear_changes() == Sent{{game::kSlotPrimary, 2}, {game::kSlotSecondary, 0}});
    CHECK(a.material[game::kSlotPrimary] == 2);
    CHECK(a.material[game::kSlotSecondary] == 0);

    // The bow taken from the range slot: with no range item, the primary and the secondary.
    rig.server.zone_log.clear();
    conn.click_slot(range); // pick up the bow
    REQUIRE(rig.until([&] { return wear_changes().size() == 2; }));
    CHECK(wear_changes() == Sent{{game::kSlotPrimary, 2}, {game::kSlotSecondary, 0}});
}

TEST_CASE("Held models: a bow shot shows the range item in the left hand and sends OP_WearChange") {
    auto config = MockConfig::standard();
    auto bow = make_item(1001, "Bow", net::kSlotRange);
    bow.item_type = 5;
    bow.id_file = "IT10641";
    bow.ornament_off = "IT99"; // only a secondary-slot item reads its own ornament string
    auto sword = make_item(1002, "Sword", net::kSlotPrimary);
    sword.id_file = "IT2";
    auto shield = make_item(1003, "Shield", net::kSlotSecondary);
    shield.id_file = "IT200";
    config.characters.front().inventory = {bow, sword, shield};
    Rig rig(config);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::ClientReady) != 0; }));
    auto& conn = rig.conn;
    const auto me = static_cast<std::uint16_t>(conn.world().player_id);
    const auto& a = conn.world().player()->appearance;
    auto wear_changes = [&] {
        std::vector<net::WearChange> out;
        for (const auto& p : rig.server.zone_log)
            if (net::from_wire(p.opcode) == net::Op::WearChange)
                if (auto w = net::decode_wear_change(p)) out.push_back(*w);
        return out;
    };
    rig.server.zone_log.clear();

    // DoRangedAttack's pair: 7 "0", 8 the range item's main model.
    conn.set_held_model(game::kSlotPrimary, -1);
    conn.set_held_model(game::kSlotSecondary, net::kSlotRange);
    CHECK(a.material[game::kSlotPrimary] == 0);
    CHECK(a.material[game::kSlotSecondary] == 10641);
    REQUIRE(rig.until([&] { return wear_changes().size() == 2; }));
    auto sent = wear_changes();
    CHECK(sent[0].spawn_id == me);
    CHECK(sent[0].slot == game::kSlotPrimary);
    CHECK(sent[0].armor.material == 0);
    CHECK(sent[1].spawn_id == me);
    CHECK(sent[1].slot == game::kSlotSecondary);
    CHECK(sent[1].armor.material == 10641);
    CHECK(sent[1].armor.hero_forge_model == 0);
    CHECK(sent[1].tint == 0);

    // The next melee swing's preamble puts the worn weapons back.
    rig.server.zone_log.clear();
    conn.set_held_model(game::kSlotPrimary, net::kSlotPrimary);
    conn.set_held_model(game::kSlotSecondary, net::kSlotSecondary);
    CHECK(a.material[game::kSlotPrimary] == 2);
    CHECK(a.material[game::kSlotSecondary] == 200);
    REQUIRE(rig.until([&] { return wear_changes().size() == 2; }));
    sent = wear_changes();
    CHECK(sent[0].armor.material == 2);
    CHECK(sent[1].armor.material == 200);
    CHECK(sent[1].slot == game::kSlotSecondary);
}

TEST_CASE("/debug_model: your own model changes on this client alone and comes back") {
    Rig rig;
    REQUIRE(rig.to_zone());
    using M = net::GameConnection::DebugModel;
    auto& world = rig.conn.world_for_test();
    REQUIRE(world.spawns.contains(world.player_id));
    auto& me = world.spawns.at(world.player_id);
    me.heights.height = 2.5f; // a height of the player's own, which the new race's must replace
    const auto race = me.race;
    const auto gender = me.gender;
    const auto height = me.heights.height;
    const auto look = me.appearance;
    me.actor_made = true;

    CHECK(rig.conn.debug_model("") == M::NotChanged); // nothing to put back
    CHECK(rig.conn.debug_model("XYZ") == M::UnknownCode);
    CHECK(me.race == race);

    // Any race's code, in any case: the Dark Elf female (race 6, female), then an Ogre's (race 10, male).
    CHECK(rig.conn.debug_model(" daf ") == M::Changed);
    CHECK(me.race == 6);
    CHECK(me.gender == 1);
    CHECK_FALSE(me.actor_made); // the actor is made again with the new model
    CHECK(rig.conn.debug_model("OGM") == M::Changed);
    CHECK(me.race == 10);
    CHECK(me.gender == 0);
    // the new race's own height, not the player's (a size of 0 kept the Dark Elf's for the Ogre)
    CHECK(me.heights.height > 0.0f);
    CHECK(me.heights.height != doctest::Approx(2.5f));

    // Off: the race, gender, height and look from before the first change, whatever came between.
    me.actor_made = true;
    CHECK(rig.conn.debug_model("off") == M::Restored);
    CHECK(me.race == race);
    CHECK(me.gender == gender);
    CHECK(me.heights.height == height);
    CHECK(me.appearance == look);
    CHECK_FALSE(me.actor_made);
    CHECK(rig.conn.debug_model("off") == M::NotChanged);

    // The server's own illusion, which shares the form change, still applies as before.
    auto s = make_spawn("Bystander", 302, 1, 1, 0, 0, 3);
    rig.conn.receive_zone_packet_for_test(net::encode(s));
    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 6));
    CHECK(world.spawns.at(s.spawn_id).race == 6);

    REQUIRE(rig.conn.debug_model("DAF") == M::Changed);
    me.appearance.show_helm = !look.show_helm;
    rig.conn.receive_zone_packet_for_test(illusion(world.player_id, 10));
    CHECK(rig.conn.debug_model("off") == M::NotChanged);
    CHECK(me.race == 10);
    CHECK(me.gender == gender);
    CHECK(me.appearance.show_helm != look.show_helm);

    REQUIRE(rig.conn.debug_model("DAF") == M::Changed);
    ByteWriter size;
    size.le<std::uint32_t>(world.player_id);
    size.f32(3.5f);
    size.le<std::uint32_t>(0);
    size.f32(1.0f);
    rig.conn.receive_zone_packet_for_test({net::to_wire(net::Op::ChangeSize), size.take()});
    CHECK(rig.conn.debug_model("off") == M::NotChanged);
    CHECK(me.race == 10);
    CHECK(me.size == 3.5f);
}

TEST_CASE("/debug_model target: your target's model changes on this client alone and comes back") {
    Rig rig;
    REQUIRE(rig.to_zone());
    using M = net::GameConnection::DebugModel;
    auto& world = rig.conn.world_for_test();
    auto& me = world.spawns.at(world.player_id);
    const auto my_race = me.race;
    auto s = make_spawn("Bystander", 302, 1, 1, 0, 0, 3);
    rig.conn.receive_zone_packet_for_test(net::encode(s));
    auto& npc = world.spawns.at(s.spawn_id);
    const auto race = npc.race;
    const auto gender = npc.gender;
    const auto height = npc.heights.height;

    // No target: nothing changes.
    world.target_id = 0;
    CHECK(rig.conn.debug_model("DAF", true) == M::NoTarget);
    CHECK(rig.conn.debug_model("off", true) == M::NotChanged);

    // The target, not you.
    world.target_id = s.spawn_id;
    npc.actor_made = true;
    CHECK(rig.conn.debug_model("XYZ", true) == M::UnknownCode);
    // A smaller model's AvatarHeight than the new race's (the mock has no race tables: every race takes the same).
    npc.heights.avatar_height = 2.0f;
    const float avatar = npc.heights.avatar_height;
    CHECK(rig.conn.debug_model("daf", true) == M::Changed);
    CHECK(npc.race == 6);
    CHECK(npc.gender == 1);
    CHECK_FALSE(npc.actor_made);
    CHECK(me.race == my_race);
    // The server still places it for its own model: its look is raised by the new AvatarHeight less the old, so its
    // feet stay where they were. Its position is the server's.
    CHECK(npc.heights.avatar_height > avatar);
    CHECK(npc.debug_model_rise == doctest::Approx(npc.heights.avatar_height - avatar));
    // A second change is measured from its own model, not the first change's.
    CHECK(rig.conn.debug_model("OGM", true) == M::Changed);
    CHECK(npc.debug_model_rise == doctest::Approx(npc.heights.avatar_height - avatar));
    CHECK(rig.conn.debug_model("off", true) == M::Restored);
    CHECK(npc.debug_model_rise == 0.0f);
    CHECK(npc.race == race);
    CHECK(npc.gender == gender);
    CHECK(npc.heights.height == height);
    CHECK(rig.conn.debug_model("off", true) == M::NotChanged);

    // Off without "target" puts back every spawn it changed: yours and the target's.
    REQUIRE(rig.conn.debug_model("OGM", true) == M::Changed);
    REQUIRE(rig.conn.debug_model("DAF") == M::Changed);
    CHECK(me.debug_model_rise == 0.0f); // your own z is this client's, made for the new model
    CHECK(rig.conn.debug_model("off") == M::Restored);
    CHECK(npc.race == race);
    CHECK(me.race == my_race);
    CHECK(rig.conn.debug_model("off") == M::NotChanged);

    // Off with "target" leaves your own change alone.
    REQUIRE(rig.conn.debug_model("OGM", true) == M::Changed);
    REQUIRE(rig.conn.debug_model("DAF") == M::Changed);
    CHECK(rig.conn.debug_model("off", true) == M::Restored);
    CHECK(me.race == 6);
    CHECK(rig.conn.debug_model("off") == M::Restored);
    CHECK(me.race == my_race);

    // The server's illusion of a changed target ends its change, as it does yours.
    REQUIRE(rig.conn.debug_model("DAF", true) == M::Changed);
    rig.conn.receive_zone_packet_for_test(illusion(s.spawn_id, 10));
    CHECK(npc.race == 10);
    CHECK(rig.conn.debug_model("off", true) == M::NotChanged);

    // A new spawn that took a changed one's id is not given the old one's look.
    REQUIRE(rig.conn.debug_model("DAF", true) == M::Changed);
    npc.incarnation += 1000;
    npc.race = 3;
    CHECK(rig.conn.debug_model("off", true) == M::NotChanged);
    CHECK(npc.race == 3);
}
