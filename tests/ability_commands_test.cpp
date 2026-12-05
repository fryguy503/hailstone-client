// The ability commands: /melody and the bard twist, /autofire, /stopdisc, /dismount; the combat ability window's
// menu (CCombatAbilityWnd_RebuildAbilityMenus / CategorizeAbility) and its [CombatAbilities] buttons.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <lua.hpp>

#include "app/actions_ui.h"
#include "app/ability_bulk.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "app/stats_ui.h"
#include "core/byte_io.h"
#include "core/config.h"
#include "core/ini_file.h"
#include "game/combat_ability_menu.h"
#include "game/hotbuttons.h"
#include "game/mechanics/sheet_builder.h"
#include "mock_server/harness.h"
#include "mock_server/profile_builder.h"
#include "mq_test_world.h"
#include "net/packet_io.h"
#include "net/spell_packets.h"

using namespace hailstone;

namespace mech = hailstone::game::mechanics;

namespace {

using A = net::GameConnectionTestAccess;

std::vector<std::string> drain(net::GameConnection& c) {
    std::vector<std::string> out;
    while (auto e = c.poll_chat()) out.push_back(e->text);
    return out;
}

// OP_XTargetResponse {max, count, slot, status, id, name}: one slot holding a spawn.
net::AppPacket xtarget_slot(std::uint32_t slot, std::uint32_t id, const std::string& name) {
    ByteWriter w;
    w.le<std::uint32_t>(5);
    w.le<std::uint32_t>(1);
    w.le<std::uint32_t>(slot);
    w.le<std::uint8_t>(1);
    w.le<std::uint32_t>(id);
    w.fixed_string(name, name.size() + 1);
    return net::AppPacket(net::to_wire(net::Op::XTargetResponse), w.take());
}

net::AppPacket death_of(std::uint32_t id) {
    net::Death d;
    d.spawn_id = id;
    d.killer_id = 1;
    d.corpse_id = id;
    return net::encode(d);
}

net::AppPacket hit_on_me(std::uint32_t from, std::int32_t damage = 5, std::uint8_t type = 0,
                        std::uint32_t spell = 0) {
    net::CombatDamage d;
    d.target = 1;
    d.source = static_cast<std::uint16_t>(from);
    d.type = type;
    d.spell_id = spell;
    d.damage = damage;
    return net::encode(d);
}

} // namespace

TEST_CASE("the combat ability menu files abilities by category name, subcategory name and level") {
    const std::map<std::int32_t, std::string> names{{10, "Melee"}, {11, "Defensive"}, {12, "Offensive"},
                                                    {20, "Archery"}, {21, "Utility"}};
    auto name_of = [&](std::int32_t id) {
        auto it = names.find(id);
        return it == names.end() ? std::string() : it->second;
    };
    std::vector<game::CombatAbilityEntry> list{
        {0, 10, 12, 0, 20, "Rage"},
        {1, 10, 11, 12, 30, "Guard"},    // under Defensive and Offensive
        {2, 20, 21, 0, 5, "Aim"},
        {3, 10, 12, 0, 25, "Fury"},      // before Rage (higher level)
        {4, 0, 11, 0, 50, "Nothing"},    // category 0: not filed
        {5, 10, 12, 0, 25, "Fury Two"},  // same level as Fury: after it
        {6, 10, 0, 0, 9, "Loose"},       // no subcategory: not filed
    };
    auto menu = game::build_combat_ability_menu(list, name_of);
    REQUIRE(menu.size() == 2);
    CHECK(menu[0].name == "Archery"); // strcmp order
    CHECK(menu[1].name == "Melee");
    REQUIRE(menu[1].children.size() == 2);
    CHECK(menu[1].children[0].name == "Defensive");
    CHECK(menu[1].children[1].name == "Offensive");
    const auto& off = menu[1].children[1].items;
    REQUIRE(off.size() == 4);
    CHECK(off[0].text == "30 - Guard");
    CHECK(off[1].text == "25 - Fury");
    CHECK(off[2].text == "25 - Fury Two");
    CHECK(off[3].text == "20 - Rage");
    CHECK(off[3].index == 0);
    REQUIRE(menu[0].children.size() == 1);
    CHECK(menu[0].children[0].items.at(0).text == "05 - Aim");
    CHECK(game::build_combat_ability_menu({}, name_of).empty());
}

TEST_CASE("the combat ability buttons are kept in [CombatAbilities]") {
    game::HotButtonStore s;
    for (std::int32_t v : s.combat_abilities) CHECK(v == -1);
    s.combat_abilities[0] = game::kCombatAbilityValueBase + 3;
    s.combat_abilities[7] = game::kCombatAbilityValueBase;
    IniFile ini;
    s.save(ini);
    CHECK(ini.get_int("CombatAbilities", "CombatAbility1", 0) == 0x84 + 3);
    CHECK(ini.get_int("CombatAbilities", "CombatAbility2", 0) == -1);
    game::HotButtonStore t;
    t.load(ini);
    CHECK(t.combat_abilities == s.combat_abilities);
}

TEST_CASE("/melody builds the bard twist and plays it in order") {
    mq_test::World w("hailstone_melody_test");
    auto& c = *w.conn;
    // Not a bard: nothing.
    c.melody_command("1 2");
    CHECK(c.bard_twist().empty());
    A::profile(c)->class_ = 8;
    // Numbers above 0 join, anything else separates them; the first gem is clicked (the position moves on).
    c.melody_command("2, 0 x3 12 99");
    CHECK(c.bard_twist() == std::vector<std::int32_t>{2, 3, 12, 99});
    CHECK(c.current_bard_twist_gem() == 2);
    CHECK(c.next_bard_twist_gem() == 3);
    CHECK(c.current_bard_twist_gem() == 3);
    CHECK(c.next_bard_twist_gem() == 12);
    CHECK(c.next_bard_twist_gem() == 99);
    CHECK(c.next_bard_twist_gem() == 2); // wraps
    // ClearBardTwist (/cast, a gem click, /stopsong).
    c.clear_bard_twist();
    CHECK(c.bard_twist().empty());
    CHECK(c.next_bard_twist_gem() == 0);
    CHECK(c.current_bard_twist_gem() == 0);
}

TEST_CASE("a gem click while a bard song plays stops the song; the next click is free to cast") {
    // HandleSpellLeftClick @0x6488f0: not ready or casting, with a bard song playing, ClearBardTwist and
    // StopCurrentSpellCast(0); anything else "You haven't recovered yet...". The song's cast stays set after it lands
    // (OP_ManaChange keepcasting), so without the stop a bard could never cast again.
    mq_test::World w("hailstone_bard_song_click_test");
    auto& c = *w.conn;
    auto& sp = A::spells(c);
    A::profile(c)->class_ = 8;
    sp.gems[2].spell = 3373; // Test Chant, a song
    c.melody_command("3 1");
    sp.casting = {};
    sp.casting.spell = 3373;
    sp.casting.slot = 2;
    sp.gems[2].ready = 0xffffffffu; // not ready either: the song still stops
    sp.recovery_ready = 0xffffffffu;
    drain(c);
    c.cast_gem(0);
    CHECK_FALSE(sp.casting.casting());
    CHECK(c.bard_twist().empty());
    CHECK(sp.recovery_ready == 0);
    CHECK(sp.gems[2].ready == 0); // a song without a recast unlocks with the song's end
    CHECK(drain(c).size() == 1);  // 12687 Your song ends.

    // Not a song (Minor Healing, cast by a bard): refused, and the cast goes on.
    sp.casting.spell = 200;
    sp.casting.slot = 0;
    c.cast_gem(1);
    CHECK(sp.casting.spell == 200);
    CHECK(drain(c).size() == 1); // 12029

    // The same song for a cleric is not a song: refused.
    A::profile(c)->class_ = 2;
    sp.casting.spell = 3373;
    c.cast_gem(0);
    CHECK(sp.casting.spell == 3373);
    CHECK(drain(c).size() == 1);
}

TEST_CASE("/melody: a gem number of ten digits or more wraps in 32 bits") {
    // The digits accumulate as core::msvc_atoi's do; a signed product overflowed (undefined behaviour).
    mq_test::World w("hailstone_melody_wrap_test");
    auto& c = *w.conn;
    A::profile(c)->class_ = 8;
    // 4294967309 is 13 (no such gem: nothing is clicked), 2147483648 is negative and left out.
    c.melody_command("4294967309 2147483648 99999999999");
    CHECK(c.bard_twist() == std::vector<std::int32_t>{13, static_cast<std::int32_t>(99999999999ull % 4294967296ull)});
}

TEST_CASE("A periodic interrupt clears a normal cast and ends a bard song abruptly") {
    mq_test::World w("hailstone_periodic_interrupt_test");
    auto& c = *w.conn;
    auto& sp = A::spells(c);
    sp.casting.spell = 200;
    sp.pending = 2;
    c.stop_current_spell_cast(1);
    CHECK_FALSE(sp.casting.casting());
    CHECK(sp.pending == 1);
    CHECK(drain(c).empty()); // Non-song interruptions have no song-ended line.

    A::profile(c)->class_ = 8;
    sp.gems[2].spell = 3373;
    sp.gems[2].ready = 99;
    sp.recovery_ready = 99;
    sp.casting.spell = 3373;
    c.stop_current_spell_cast(1);
    CHECK_FALSE(sp.casting.casting());
    CHECK(sp.gems[2].ready == 0);
    CHECK(sp.recovery_ready == 0);
    CHECK(sp.pending == 1); // Songs do not consume an ordinary pending cast.
    CHECK(drain(c).size() == 1);

    // StopSpellCast keeps a bard's non-song gem with <=100 ms recovery, but resets its item cast.
    sp.casting.spell = 200; // The fixture has zero recovery.
    sp.pending = 1;
    c.stop_current_spell_cast(1);
    CHECK(sp.casting.spell == 200);
    CHECK(sp.pending == 0);
    sp.casting.item_location = {0, 23, 0};
    c.stop_current_spell_cast(1);
    CHECK_FALSE(sp.casting.casting());
}

TEST_CASE("StopSpellCast: a bard's non-song never interrupts or restarts the twist; others interrupt for reason 0") {
    // stop_spell_cast.cpp:84-101: a bard's non-song returns at the launch data reset (kept outright when its
    // recovery is at most 100 ms and it is not an item cast). A non-bard's non-song sends the empty OP_ManaChange
    // for reason 0 only (feign death's StopCastAndFeignDeath is such a caller).
    test::Rig rig;
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    auto spells = std::make_shared<game::SpellTable>();
    REQUIRE(spells->parse(mq_test::spell_line({{0, "6800"}, {1, "Slow Recovery"}, {13, "1000"}, {14, "2000"},
                                               {83, "1"}}) + "\n" +
                          mq_test::spell_line({{0, "6801"}, {1, "Quick Recovery"}, {13, "1000"}, {83, "1"}})) == 2);
    c.set_spell_table_for_test(spells);
    auto profile = *c.profile();
    profile.class_ = 8;
    profile.level = 60;
    c.set_profile_for_test(profile);
    auto& sp = A::spells(c);
    sp.gems[0].spell = 6801; // the twist's gem 1: a restart would cast it
    sp.gems[0].ready = 0;
    sp.recovery_ready = 0;
    c.melody_command("1");
    REQUIRE(c.next_bard_twist_gem() == 1);
    const auto mana_changes = [&] { return test::MockEqServer::count(rig.server.zone_log, net::Op::ManaChange); };
    const auto casts = [&] { return test::MockEqServer::count(rig.server.zone_log, net::Op::CastSpell); };
    for (std::uint8_t reason : {std::uint8_t{0}, std::uint8_t{1}}) {
        sp.casting = {};
        sp.casting.spell = 6800;
        c.stop_current_spell_cast(reason);
        CHECK_FALSE(sp.casting.casting());
    }
    sp.casting = {};
    sp.casting.spell = 6801;
    c.stop_current_spell_cast(0);
    CHECK(sp.casting.spell == 6801); // short recovery, not an item cast: kept
    sp.casting.item_location = {0, 23, 0};
    c.stop_current_spell_cast(0);
    CHECK_FALSE(sp.casting.casting());

    profile.class_ = 2;
    c.set_profile_for_test(profile);
    sp.casting = {};
    sp.casting.spell = 6800;
    c.stop_current_spell_cast(1);
    CHECK_FALSE(sp.casting.casting());
    sp.casting.spell = 6801;
    c.stop_current_spell_cast(0);
    CHECK_FALSE(sp.casting.casting());
    REQUIRE(rig.until([&] { return mana_changes() >= 1; }));
    rig.run_for(std::chrono::milliseconds(30));
    CHECK(mana_changes() == 1); // only the non-bard's reason 0
    CHECK(casts() == 0);        // no twist restart
}

TEST_CASE("Unconscious status follows local damage and conscious recovery without overriding death") {
    mq_test::World w("hailstone_consciousness_test");
    auto& c = *w.conn;
    auto& st = A::status(c);
    st.hp = 0;
    const auto serial = c.consciousness_changes();
    c.update_player_consciousness(true);
    CHECK(st.owner_status == 3);
    CHECK(st.stand_state == net::kStandLying);
    CHECK(c.player_down());
    CHECK(c.live_state().owner_status == 3);
    CHECK(c.consciousness_changes() == serial + 1);
    c.update_player_consciousness(true);
    CHECK(c.consciousness_changes() == serial + 1);
    st.hp = 1;
    CHECK(c.player_down()); // Healing waits for GetConscious after the next HP tick.
    c.update_player_consciousness();
    CHECK(st.owner_status == 0);
    CHECK(st.stand_state == net::kStandStanding);
    CHECK_FALSE(c.player_down());
    CHECK(c.consciousness_changes() == serial + 2);

    st.owner_status = 4;
    st.dead = true;
    st.hp = 100;
    c.update_player_consciousness();
    CHECK(st.owner_status == 4);
    CHECK(st.dead);
    CHECK(c.consciousness_changes() == serial + 2);
}

TEST_CASE("a fresh zone clears the previous character body's unconscious or dead status") {
    for (std::int8_t previous : {std::int8_t{3}, std::int8_t{4}}) {
        mq_test::World w("hailstone_consciousness_zone_test");
        auto& c = *w.conn;
        auto& status = A::status(c);
        status.owner_status = previous;
        status.dead = previous == 4;
        status.stand_state = net::kStandLying;
        net::GameConnectionTestAccess::zone_hand_off(c, 9000);
        CHECK(status.owner_status == 0);
        CHECK_FALSE(status.dead);
        CHECK(status.stand_state == net::kStandStanding);
        CHECK_FALSE(c.player_down());
    }
}

TEST_CASE("/autofire needs a target and swaps auto attack for auto fire") {
    mq_test::World w("hailstone_autofire_test");
    auto& c = *w.conn;
    drain(c);
    A::world(c).target_id = 0;
    c.autofire_command();
    CHECK_FALSE(c.auto_fire());
    CHECK(drain(c).size() == 1); // 12697
    A::world(c).target_id = 10;
    REQUIRE(c.auto_attack());
    c.autofire_command();
    CHECK(c.auto_fire());
    CHECK_FALSE(c.auto_attack());
    CHECK(drain(c).size() == 1); // Auto fire on.
    // SetAutoRangeAttack(0): "Auto fire off." once.
    c.set_auto_fire(false);
    c.set_auto_fire(false);
    CHECK_FALSE(c.auto_fire());
    CHECK(drain(c).size() == 1);
    c.autofire_command();
    c.autofire_command();
    CHECK_FALSE(c.auto_fire());
}

TEST_CASE("attack_until_xtarget_clear: auto attack outlives the target while the extended target list has more") {
    // The original (DeathReport: the target died): auto attack goes off.
    {
        mq_test::World w("hailstone_attack_hold_off_test");
        auto& c = *w.conn;
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(xtarget_slot(1, 11, "Fippy_Darkpaw000"));
        REQUIRE(c.auto_attack());
        c.receive_zone_packet_for_test(death_of(10));
        CHECK_FALSE(c.auto_attack());
    }
    // The option: on while Fippy is left, off once Fippy dies too.
    {
        mq_test::World w("hailstone_attack_hold_on_test");
        auto& c = *w.conn;
        c.set_attack_until_xtarget_clear(true);
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(xtarget_slot(1, 11, "Fippy_Darkpaw000"));
        c.receive_zone_packet_for_test(death_of(10));
        CHECK(c.world().target_id == 0);
        CHECK(c.auto_attack());
        c.update();
        CHECK(c.auto_attack());
        c.receive_zone_packet_for_test(death_of(11));
        c.update();
        CHECK_FALSE(c.auto_attack());
    }
    // Nothing else on the list: off at once, as without the option.
    {
        mq_test::World w("hailstone_attack_hold_empty_test");
        auto& c = *w.conn;
        c.set_attack_until_xtarget_clear(true);
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(death_of(10));
        CHECK_FALSE(c.auto_attack());
    }
    // A new target taken while held: the usual rules from then on (the list emptying does not stop the attack).
    {
        mq_test::World w("hailstone_attack_hold_retarget_test");
        auto& c = *w.conn;
        c.set_attack_until_xtarget_clear(true);
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(xtarget_slot(1, 11, "Fippy_Darkpaw000"));
        c.receive_zone_packet_for_test(death_of(10));
        REQUIRE(c.auto_attack());
        A::world(c).target_id = 12;
        c.update();
        c.receive_zone_packet_for_test(death_of(11));
        c.update();
        CHECK(c.auto_attack());
    }
}

TEST_CASE("auto_target_xtarget: with no target, an attacking NPC becomes the target") {
    // A miss or block counts even when the attacker is outside the list.
    {
        mq_test::World w("hailstone_auto_target_hit_test");
        auto& c = *w.conn;
        REQUIRE(c.auto_target_xtarget());
        A::world(c).target_id = 0;
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(hit_on_me(11, 0));
        c.update();
        CHECK(c.world().target_id == 11);
        c.set_target(0);
        c.receive_zone_packet_for_test(hit_on_me(11, -1));
        c.update();
        CHECK(c.world().target_id == 11);
    }
    // Keep a manually selected target, then prefer the next attacker even when another attacker is listed.
    {
        mq_test::World w("hailstone_auto_target_held_test");
        auto& c = *w.conn;
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(hit_on_me(10));
        c.receive_zone_packet_for_test(hit_on_me(11));
        c.update();
        CHECK(c.world().target_id == 10);
        c.set_target(0);
        c.update();
        CHECK(c.world().target_id == 0);
        c.receive_zone_packet_for_test(hit_on_me(11, 5, 231, 3004)); // Direct spell damage.
        c.update();
        CHECK(c.world().target_id == 11);
    }
    // Only a live, targetable NPC attacking the local player can trigger a pick.
    {
        mq_test::World w("hailstone_auto_target_ineligible_test");
        auto& c = *w.conn;
        c.set_target(0);
        w.add(14, "PlayerPet", true, 3, {0, 0, 0});
        A::world(c).spawns.at(14).pet_owner_id = 12;
        w.add(15, "Untargetable", true, 3, {0, 0, 0});
        A::world(c).spawns.at(15).targetable = false;
        for (const auto from : {0u, 1u, 12u, 13u, 14u, 15u, 99u}) {
            CAPTURE(from);
            c.receive_zone_packet_for_test(hit_on_me(from));
            c.update();
            REQUIRE(c.world().target_id == 0);
        }
        c.receive_zone_packet_for_test(net::encode(net::CombatDamage{.target = 12, .source = 11, .damage = 5}));
        c.update();
        CHECK(c.world().target_id == 0);
        c.receive_zone_packet_for_test(hit_on_me(11, -25, 231, 200)); // Spell healing.
        c.update();
        CHECK(c.world().target_id == 0);
        c.receive_zone_packet_for_test(hit_on_me(11, -5, 0xf9)); // Damage shield.
        c.update();
        CHECK(c.world().target_id == 0);
    }
    // The target dies: the other attacker still on the list is taken; one only on the list (never hit) is not.
    {
        mq_test::World w("hailstone_auto_target_death_test");
        auto& c = *w.conn;
        c.receive_zone_packet_for_test(xtarget_slot(0, 10, "a_rat01"));
        c.receive_zone_packet_for_test(xtarget_slot(1, 11, "Fippy_Darkpaw000"));
        c.receive_zone_packet_for_test(hit_on_me(10));
        c.receive_zone_packet_for_test(death_of(10));
        c.update();
        CHECK(c.world().target_id == 0);
        A::world(c).target_id = 10; // (a stand-in target, so the next hit only records the attacker)
        c.receive_zone_packet_for_test(hit_on_me(11));
        A::world(c).target_id = 0;
        c.update();
        CHECK(c.world().target_id == 0); // cleared by hand: held until the next hit
        A::world(c).target_id = 11;
        c.receive_zone_packet_for_test(xtarget_slot(2, 14, "a_bat00"));
        w.add(14, "a_bat00", true, 3, {0, 0, 0});
        c.receive_zone_packet_for_test(hit_on_me(14));
        c.receive_zone_packet_for_test(death_of(11));
        c.update();
        CHECK(c.world().target_id == 14);
    }
    // The option off: the original's behaviour.
    {
        mq_test::World w("hailstone_auto_target_disabled_test");
        auto& c = *w.conn;
        c.set_auto_target_xtarget(false);
        A::world(c).target_id = 0;
        c.receive_zone_packet_for_test(hit_on_me(11));
        c.update();
        CHECK(c.world().target_id == 0);
    }
}

TEST_CASE("auto_target_xtarget: only a known detrimental zero-damage spell selects its caster") {
    mq_test::World w("hailstone_auto_target_zero_damage_spell_test");
    auto& c = *w.conn;
    c.set_target(0);

    constexpr std::uint32_t beneficial = 200; // Minor Healing.
    constexpr std::uint32_t detrimental = 3001; // Test Mesmerize.
    constexpr std::uint32_t unknown = 60000;
    for (const auto spell : {beneficial, unknown}) {
        CAPTURE(spell);
        c.receive_zone_packet_for_test(hit_on_me(11, 0, 231, spell));
        c.update();
        REQUIRE(c.world().target_id == 0);
    }
    c.receive_zone_packet_for_test(hit_on_me(11, 0, 231, detrimental));
    c.update();
    CHECK(c.world().target_id == 11);
}

TEST_CASE("auto_target_xtarget: a queued hit cannot select a replacement spawn with the same ID") {
    for (bool delete_first : {false, true}) {
        CAPTURE(delete_first);
        mq_test::World w("hailstone_auto_target_reused_spawn_test");
        auto& c = *w.conn;
        c.set_target(0);

        constexpr std::uint32_t attacker = 11;
        const auto incarnation = c.world().spawns.at(attacker).incarnation;
        c.receive_zone_packet_for_test(hit_on_me(attacker));
        if (delete_first) c.receive_zone_packet_for_test(net::encode_delete_spawn(attacker));
        auto replacement = net::encode(test::make_spawn("Replacement", attacker, 1, 1, 0, 0, 0));
        replacement.opcode = net::to_wire(net::Op::NewSpawn);
        c.receive_zone_packet_for_test(replacement);
        REQUIRE(c.world().spawns.at(attacker).incarnation != incarnation);
        c.update();
        CHECK(c.world().target_id == 0);

        c.receive_zone_packet_for_test(hit_on_me(attacker));
        c.update();
        CHECK(c.world().target_id == attacker);
    }
}

TEST_CASE("auto_target_xtarget: a still-present attacker is selected if the latest one despawns") {
    mq_test::World w("hailstone_auto_target_latest_despawned_test");
    auto& c = *w.conn;
    c.set_target(0);
    REQUIRE(c.xtargets().slots.empty());

    c.receive_zone_packet_for_test(hit_on_me(10));
    c.receive_zone_packet_for_test(hit_on_me(11));
    c.receive_zone_packet_for_test(net::encode_delete_spawn(11));
    REQUIRE_FALSE(c.world().spawns.contains(11));
    c.update();
    CHECK(c.world().target_id == 10);
}

TEST_CASE("auto_target_xtarget: the first incoming hit selects the attacker without an extended target update") {
    test::Rig rig;
    auto& c = rig.conn;
    auto& server = rig.server;
    REQUIRE(rig.to_zone());
    REQUIRE(c.world().target_id == 0);
    REQUIRE(c.xtargets().slots.empty());

    constexpr std::uint16_t attacker = 101; // The mock zone's rat.
    REQUIRE(c.world().spawns.contains(attacker));
    server.zone.send_reliable(net::encode(net::CombatDamage{
        .target = static_cast<std::uint16_t>(c.world().player_id), .source = attacker, .damage = 5
    }));

    const auto target_mouse = [](const net::AppPacket& p) { return p.opcode == net::to_wire(net::Op::TargetMouse); };
    const auto& packets = server.zone_log;
    REQUIRE(rig.until([&] { return std::any_of(packets.begin(), packets.end(), target_mouse); }));
    const auto target = std::find_if(packets.begin(), packets.end(), target_mouse);
    CHECK(net::decode_target(*target) == attacker);
    CHECK(c.world().target_id == attacker);
    CHECK_FALSE(c.auto_attack());
}

TEST_CASE("face_on_attack: the attack key turns the player to the target only when the option is on") {
    mq_test::World w("hailstone_face_on_attack_test");
    auto& c = *w.conn;
    REQUIRE(c.world().target_id == 10);
    c.set_auto_attack(false); // the test world starts attacking
    // On (the default, as the original's AUTOPRIM): turning auto attack on turns the player; turning it off does not.
    REQUIRE(c.face_on_attack());
    CHECK(c.toggle_auto_attack());
    CHECK(c.auto_attack());
    CHECK_FALSE(c.toggle_auto_attack());
    CHECK_FALSE(c.auto_attack());
    // Off: auto attack still goes on, and the heading is left alone.
    c.set_face_on_attack(false);
    CHECK_FALSE(c.toggle_auto_attack());
    CHECK(c.auto_attack());
    CHECK_FALSE(c.toggle_auto_attack());
    // Refused (the player as the target): no attack, no turn.
    c.set_face_on_attack(true);
    A::world(c).target_id = A::world(c).player_id;
    CHECK_FALSE(c.toggle_auto_attack());
    CHECK_FALSE(c.auto_attack());
}

TEST_CASE("/stopdisc and /dismount") {
    mq_test::World w("hailstone_stopdisc_test");
    auto& c = *w.conn;
    drain(c);
    // No discipline: nothing said.
    c.stop_discipline();
    CHECK(drain(c).empty());
    CHECK_FALSE(c.discipline_active());
    // Without a mount.
    c.dismount_command();
    CHECK(drain(c).size() == 1); // 13285
    CHECK(c.mount_id() == 0);
    // A mount race NPC named "<name>`s_Mount00" is the mount once their actors are made (MakeRiderMountUp);
    // another race is not.
    auto actors = [](const hailstone::game::Spawn&) {
        return std::optional<hailstone::game::WorldState::ActorModel>(hailstone::game::WorldState::ActorModel{true, false});
    };
    auto& sp = A::world(c).spawns[40];
    sp.id = 40;
    sp.name = "Tester`s_Mount00";
    sp.is_npc = true;
    sp.race = 1;
    c.smooth(0.0f, {}, actors);
    CHECK(c.mount_id() == 0);
    sp.race = 216;
    sp.actor_made = false;
    c.smooth(0.0f, {}, actors);
    CHECK(c.mount_id() == 40);
    CHECK(c.controlled_id() == 40);
    // /dismount: "Dismounting." and the player gets off.
    drain(c);
    c.dismount_command();
    CHECK(drain(c).size() == 1); // 13284
    CHECK(c.mount_id() == 0);
    CHECK(c.controlled_id() == 0);
    // Frozen.
    A::status(c).stand_state = 102;
    c.dismount_command();
    CHECK(drain(c).size() == 1); // 6159
}

TEST_CASE("an active discipline refreshes and its icon asks the server for its slot to fade") {
    test::EmptyGameDir dir;
    std::ofstream(dir.path() / "spells_us.txt")
        << mq_test::spell_line({{0, "4498"}, {1, "Test Discipline"}, {17, "5"}, {83, "1"}}) << '\n';
    GameDir game(dir.path());
    test::MockEqServer server(test::MockConfig::standard());
    net::GameConnection c(game, test::quick_options());
    auto until = [&](const std::function<bool()>& done) {
        return test::pump([&] { c.update(); server.poll(); }, done);
    };
    auto barriers = [&] {
        return std::count_if(server.zone_log.begin(), server.zone_log.end(),
            [](const net::AppPacket& p) { return p.opcode == 0x7f01; });
    };
    auto barrier = [&] {
        const auto before = barriers();
        c.send_zone_packet(net::AppPacket(0x7f01));
        REQUIRE(until([&] { return barriers() > before; }));
    };
    c.start(server.ticket());
    REQUIRE(until([&] { return c.state() == net::ConnectionState::CharacterSelect; }));
    c.enter_world("Gennro");
    REQUIRE(until([&] { return c.state() == net::ConnectionState::InZone && c.player_status().max_hp != 0; }));
    REQUIRE(c.spell_table().get(4498));
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.actions = &actions;
    host.hot_buttons = &actions.hot_buttons();
    app::UiApi api(host);
    constexpr auto disc_slot = static_cast<std::uint32_t>(game::kBuffSlots - 1);
    const auto& discipline = c.spell_state().buffs[disc_slot];

    // With no discipline, the stop command sends no removal request.
    c.stop_discipline();
    barrier();
    CHECK(test::MockEqServer::count(server.zone_log, net::Op::BuffRemoveRequest) == 0);

    net::BuffIcons icons;
    icons.entity_id = c.world().player_id;
    icons.entries = {{1, 4498, 10, 0, "Caster"}, {disc_slot, 4498, 5, 0, "Caster"}};
    server.zone.send_reliable(net::encode(icons, false));
    REQUIRE(until([&] { return c.discipline_active(); }));
    CHECK(discipline.spell == 4498);
    CHECK(discipline.tics == 5);

    // The same duration updates used for buffs also refresh the dedicated discipline slot.
    net::BuffPacket refresh;
    refresh.entity_id = c.world().player_id;
    refresh.slot = disc_slot;
    refresh.fade = 2;
    refresh.buff.spell_id = 4498;
    refresh.buff.duration = 3;
    refresh.buff.level = 50;
    server.zone.send_reliable(net::encode(refresh));
    REQUIRE(until([&] { return discipline.tics == 3; }));
    CHECK(discipline.level == 50);

    REQUIRE(api.click_child("CombatAbilityWnd", "CAW_CombatEffectButton"));
    REQUIRE(until([&] { return test::MockEqServer::count(server.zone_log, net::Op::BuffRemoveRequest) == 1; }));
    const auto request = std::find_if(server.zone_log.begin(), server.zone_log.end(),
        [](const net::AppPacket& p) { return net::is_op(p, net::Op::BuffRemoveRequest); });
    REQUIRE(request != server.zone_log.end());
    REQUIRE(request->data.size() == 8);
    ByteReader bytes(request->data);
    CHECK(bytes.le<std::uint32_t>() == disc_slot);
    CHECK(bytes.le<std::uint32_t>() == c.world().player_id);
    CHECK(c.discipline_active()); // The server, rather than the click, confirms removal.
    CHECK(discipline.tics == 3);
    CHECK(c.spell_state().buffs[1].spell == 4498);

    refresh.fade = 1; // The server sends the same fade for cancellation and natural expiry.
    server.zone.send_reliable(net::encode(refresh));
    REQUIRE(until([&] { return !c.discipline_active(); }));
    CHECK(discipline.empty());
    CHECK(c.spell_state().buffs[1].spell == 4498);
    c.stop_discipline();
    barrier();
    CHECK(test::MockEqServer::count(server.zone_log, net::Op::BuffRemoveRequest) == 1);
}

// hs.Disciplines lists what CCombatSkillsSelectWnd::ShouldDisplayThisSkill does (an ability is hidden when another of
// the character's is a higher rank of its spell group), found in one sorted pass rather than 300 x 300 lookups: the
// same list as the pairwise rule, worked out here the old way.
TEST_CASE("hs.Disciplines: higher ranks hide lower ones of their group, as the pairwise rule") {
    test::EmptyGameDir dir;
    std::ofstream spells(dir.path() / "spells_us.txt");
    // {id, group, rank}: group 10 ranks 1..3 (two copies of rank 3), group 20 rank 5 alone, group 0 ranks 1 and 2
    const std::array<std::array<int, 3>, 7> table{{{6101, 10, 1}, {6102, 10, 3}, {6103, 10, 2}, {6104, 10, 3},
                                                   {6105, 20, 5}, {6106, 0, 1}, {6107, 0, 2}}};
    for (const auto& [id, group, rank] : table)
        spells << mq_test::spell_line({{0, std::to_string(id)}, {1, "Disc" + std::to_string(id)}, {207, std::to_string(group)},
                                       {208, std::to_string(rank)}}) << '\n';
    spells.close();
    GameDir game(dir.path());
    net::GameConnection c(game, {});
    c.receive_zone_packet_for_test(test::build_player_profile(test::ProfileSpec{}));
    ByteWriter known;
    for (std::uint32_t i = 0; i < 300; ++i)
        known.le<std::uint32_t>(i < table.size() ? static_cast<std::uint32_t>(table[i][0]) : i == 299 ? 6105u : 0u);
    c.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::DisciplineUpdate), known.take()));
    // the pairwise rule, as should_display had it
    std::string want;
    for (int n = 0; n < 300; ++n) {
        const game::SpellData* s = c.combat_ability(n) ? c.spell_table().get(c.combat_ability(n)) : nullptr;
        if (!s) continue;
        bool shown = true;
        for (int k = 0; k < 300 && shown; ++k) {
            const game::SpellData* o = k == n ? nullptr : c.spell_table().get(c.combat_ability(k));
            shown = !(o && o->spell_group == s->spell_group && s->spell_rank < o->spell_rank);
        }
        CHECK(app::combat_ability_listed(c, n) == shown);
        if (shown) want += std::to_string(n) + ":" + std::to_string(c.combat_ability(n)) + " ";
    }
    CHECK(want == "1:6102 3:6104 4:6105 6:6107 299:6105 ");
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    app::UiApi api(host);
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    luaL_openlibs(lua.get());
    lua_newtable(lua.get());
    api.register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    REQUIRE(luaL_dostring(lua.get(), "local t = {} for _, d in ipairs(hs.Disciplines()) do "
                                     "t[#t + 1] = d.index .. ':' .. d.spell .. ' ' end return table.concat(t)") == LUA_OK);
    CHECK(std::string(lua_tostring(lua.get(), -1)) == want);
}

TEST_CASE("discipline buttons share server reuse timers despite different recasts") {
    test::EmptyGameDir dir;
    std::ofstream spells(dir.path() / "spells_us.txt");
    spells << mq_test::spell_line({{0, "6001"}, {1, "Long Guard"}, {15, "600000"}, {167, "1"}, {168, "1"}}) << '\n';
    spells << mq_test::spell_line({{0, "6002"}, {1, "Short Guard"}, {15, "300000"}, {167, "1"}, {168, "1"}}) << '\n';
    spells << mq_test::spell_line({{0, "6003"}, {1, "Independent"}, {15, "600000"}, {167, "2"}, {168, "1"}}) << '\n';
    spells << mq_test::spell_line({{0, "6004"}, {1, "Timer Zero"}, {15, "120000"}, {167, "0"}, {168, "1"}}) << '\n';
    spells << mq_test::spell_line({{0, "6005"}, {1, "No Recast"}, {15, "0"}, {167, "1"}, {168, "1"}}) << '\n';
    spells.close();
    GameDir game(dir.path());
    net::GameConnection c(game, {});
    test::ProfileSpec profile;
    const auto now = static_cast<std::uint32_t>(std::time(nullptr));
    profile.combat_ability_timers[0] = now + 120;
    profile.combat_ability_timers[1] = now + 600;
    profile.combat_ability_timers[2] = now - 1;
    c.receive_zone_packet_for_test(test::build_player_profile(profile));
    ByteWriter known;
    for (std::uint32_t i = 0; i < 300; ++i) known.le<std::uint32_t>(i < 5 ? 6001 + i : 0);
    c.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::DisciplineUpdate), known.take()));
    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    for (int i = 0; i < 5; ++i)
        actions.hot_buttons().combat_abilities[static_cast<std::size_t>(i)] = game::kCombatAbilityValueBase + i;
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.actions = &actions;
    host.hot_buttons = &actions.hot_buttons();
    app::UiApi api(host);
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    REQUIRE(lua);
    lua_newtable(lua.get());
    api.register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");
    struct CoolDown { bool shown; std::int64_t top, left, reuse; };
    auto cooldown = [&](int button) {
        lua_settop(lua.get(), 0);
        const auto code = "return hs.ButtonCoolDown('CombatAbilityWnd','CAW_Button" + std::to_string(button) + "',0,100)";
        REQUIRE(luaL_dostring(lua.get(), code.c_str()) == LUA_OK);
        REQUIRE(lua_gettop(lua.get()) == 7);
        return CoolDown{lua_isnumber(lua.get(), 1) != 0, lua_tointeger(lua.get(), 1),
                        lua_tointeger(lua.get(), 6), lua_tointeger(lua.get(), 7)};
    };
    CHECK(api.child_checked("CombatAbilityWnd", "CAW_Button1") == true);
    CHECK(api.child_checked("CombatAbilityWnd", "CAW_Button2") == true);
    const auto short_guard = cooldown(2);
    CHECK(short_guard.shown);
    CHECK(short_guard.top == 0); // The shared wait exceeds this button's own 300-second recast.
    CHECK(short_guard.left > short_guard.reuse);
    CHECK(short_guard.reuse == 300000);
    CHECK(cooldown(5).shown); // A zero-recast ability on the same shared timer is also unavailable.
    CHECK(cooldown(5).reuse == 0);
    CHECK(cooldown(5).top == 0);
    CHECK_FALSE(cooldown(3).shown); // Independent group's profile timer already expired.
    CHECK(cooldown(3).left == 0);
    CHECK(api.child_checked("CombatAbilityWnd", "CAW_Button3") == false);
    CHECK(cooldown(4).shown); // Timer id zero is valid.
    CHECK(cooldown(4).left > 0);
    REQUIRE(luaL_dostring(lua.get(), "local d=hs.Disciplines(); return #d==5 and d[1].timer==1 and d[2].timer==1 "
        "and d[1].remaining>0 and d[1].remaining==d[2].remaining and d[1].remaining==d[5].remaining "
        "and d[3].remaining==0 and d[4].timer==0 and d[4].remaining>0") == LUA_OK);
    CHECK(lua_toboolean(lua.get(), -1));

    // The same tile can be replaced or emptied while cooling without inheriting the old ability's overlay.
    actions.hot_buttons().combat_abilities[1] = game::kCombatAbilityValueBase + 2;
    CHECK_FALSE(cooldown(2).shown);
    actions.hot_buttons().combat_abilities[1] = -1;
    CHECK_FALSE(cooldown(2).shown);
    CHECK(cooldown(2).left == 0);
    actions.hot_buttons().combat_abilities[1] = game::kCombatAbilityValueBase + 1;
    CHECK(cooldown(2).shown);

    auto timer = [&](std::uint32_t id, std::uint32_t seconds) {
        ByteWriter bytes;
        bytes.le<std::uint32_t>(id);
        bytes.le<std::uint32_t>(seconds);
        bytes.le<std::uint32_t>(0);
        c.receive_zone_packet_for_test(net::AppPacket(net::to_wire(net::Op::DisciplineTimer), bytes.take()));
    };
    timer(1, 20);
    CHECK(cooldown(1).left > 0);
    CHECK(cooldown(1).left <= 20000);
    CHECK(cooldown(2).left > 0);
    CHECK(cooldown(2).left <= 20000);
    CHECK(cooldown(2).top > 0);
    CHECK(cooldown(5).left > 0);
    CHECK_FALSE(cooldown(3).shown);
    timer(2, 30);
    CHECK(cooldown(3).shown);
    timer(1, 0); // The server's reset releases every ability in group 1, and leaves other groups alone.
    CHECK_FALSE(cooldown(1).shown);
    CHECK_FALSE(cooldown(2).shown);
    CHECK_FALSE(cooldown(5).shown);
    CHECK(cooldown(1).left == 0);
    CHECK(cooldown(1).reuse == 0);
    CHECK(cooldown(3).shown);
    CHECK(cooldown(4).shown);
    timer(0, 0);
    CHECK_FALSE(cooldown(4).shown);
    timer(20, 60);
    CHECK(c.discipline_reuse_timer(20) == 0); // Stock timer ids stop at 19.

    // The Lua timing detail is not truncated to a 32-bit millisecond span.
    A::spells(c).discipline_ready[1] = 0xfffffffeu;
    CHECK(cooldown(2).left > 0xffffffffLL);
    CHECK(cooldown(2).top == 0);
}

TEST_CASE("CYCLE_XTARGET after the server shrank the list past the cursor ends") {
    // The cursor at slot 7 of 10; the list then shrinks to 5 (or 0) empty slots: the cycle used to look for its start
    // forever. The cursor stays in the list, and the cycle looks at every slot once.
    mq_test::World w("hailstone_xtarget_shrink_test");
    auto& c = *w.conn;
    auto response = [](std::uint32_t max, std::int32_t slot, std::uint32_t id) {
        ByteWriter b;
        b.le<std::uint32_t>(max);
        b.le<std::uint32_t>(id ? 1 : 0);
        if (id) {
            b.le<std::int32_t>(slot);
            b.le<std::uint8_t>(1);
            b.le<std::uint32_t>(id);
            b.fixed_string("a_rat01", 8);
        }
        return net::AppPacket(net::to_wire(net::Op::XTargetResponse), b.take());
    };
    c.receive_zone_packet_for_test(response(10, 7, 10));
    w.conn->world_for_test().target_id = 0;
    c.target_next_xtarget();
    REQUIRE(c.xtargets().current == 7);
    CHECK(c.world().target_id == 10);
    c.receive_zone_packet_for_test(response(5, 0, 0));
    CHECK(c.xtargets().current < 5);
    c.target_next_xtarget(); // no slot holds a spawn
    CHECK(c.xtargets().current < 5);
    c.receive_zone_packet_for_test(response(0, 0, 0));
    c.target_next_xtarget();
    CHECK(c.xtargets().current == 0);
    // A spawn in the shrunk list is still found.
    c.receive_zone_packet_for_test(response(5, 2, 11));
    c.target_next_xtarget();
    CHECK(c.world().target_id == 11);
}

TEST_CASE("a spawn killed while moving stops where it died (PlayerZoneClient::IDied zeroes its velocities)") {
    mq_test::World w("hailstone_death_stops_motion_test");
    auto& c = *w.conn;
    auto& rat = A::world(c).spawns[10];
    rat.velocity = glm::vec3(2.0f, -1.0f, 0.5f);
    rat.speed_run = 0.7f;
    rat.speed_heading = 3.0f;
    rat.fly_mode = 2;
    rat.update_time = 100.0;
    c.receive_zone_packet_for_test(death_of(10));
    CHECK(rat.is_corpse);
    CHECK(rat.velocity == glm::vec3(0.0f));
    CHECK(rat.speed_run == 0.0f);
    CHECK(rat.speed_heading == 0.0f);
    CHECK(rat.fly_mode == 0);
    // Stepped within the 12 s after its last update, the corpse stays put.
    const glm::vec3 at = rat.position;
    const float heading = rat.heading;
    A::world(c).smooth(0.5f, 101.0);
    CHECK(rat.position == at);
    CHECK(rat.heading == heading);
}

TEST_CASE("a spawn that dies is renamed as PlayerZoneClient::IDied names it, with OP_Death's corpse id") {
    mq_test::World w("hailstone_death_corpse_name_test");
    auto& c = *w.conn;
    auto& spawns = A::world(c).spawns;
    auto die = [&](std::uint32_t id, std::uint32_t corpse_id) {
        net::Death d;
        d.spawn_id = id;
        d.killer_id = 1;
        d.corpse_id = corpse_id;
        c.receive_zone_packet_for_test(net::encode(d));
        REQUIRE(spawns.at(id).is_corpse);
        return spawns.at(id).name;
    };
    // MakeCorpseName: a digit among the last three characters ends the name there
    CHECK(die(10, 10) == "a_rat's_corpse10");
    CHECK(die(11, 77) == "Fippy_Darkpaw's_corpse77");
    // a player: "%s's corpse%u", as EQEmu names a player corpse it spawns
    CHECK(die(12, 12) == "Groupie's corpse12");
    // an LDoN object (class 62): "_%u"
    w.add(20, "a_chest00", true, 1, {0, 0, 0});
    spawns.at(20).class_id = 62;
    CHECK(die(20, 20) == "a_chest_20");
    // a name cut to fit 64 bytes with the suffix
    w.add(21, std::string(70, 'x'), true, 1, {0, 0, 0});
    CHECK(die(21, 21) == std::string(63 - 11, 'x') + "'s_corpse21");
    // a corpse is not renamed again
    CHECK(die(13, 99) == "a_rat02");
}

TEST_CASE("aa_readiness_bulk answers like aa_readiness, for the profile and without it") {
    test::EmptyGameDir dir;
    GameDir game(dir.path());
    test::MockEqServer server(test::MockConfig::standard());
    net::GameConnection c(game, test::quick_options());
    auto until = [&](const std::function<bool()>& done) {
        return test::pump([&] { c.update(); server.poll(); }, done);
    };
    c.start(server.ticket());
    REQUIRE(until([&] { return c.state() == net::ConnectionState::CharacterSelect; }));
    c.enter_world("Gennro");
    REQUIRE(until([&] { return c.state() == net::ConnectionState::InZone && c.player_status().max_hp != 0; }));

    auto& aa = A::alt_adv(c);
    game::AltAbility timed;
    timed.id = 1003;
    timed.group = 5;
    timed.refresh = 600;
    timed.timers = {7};
    aa.add(timed);
    game::AltAbility instant;
    instant.id = 1004;
    instant.group = 6;
    instant.refresh = 0;
    aa.add(instant);
    aa.owned = {{1003, 1, 0}, {1004, 1, 0}};
    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    aa.set_timer(7, static_cast<std::uint32_t>(now), static_cast<std::uint32_t>(now), now);

    const std::vector<std::uint32_t> ids{1003, 1004, 9999};
    const auto bulk = c.aa_readiness_bulk(ids);
    REQUIRE(bulk.size() == ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const game::AAReadiness one = c.aa_readiness(ids[i]);
        CHECK(bulk[i].ready == one.ready);
        CHECK(bulk[i].remaining == one.remaining);
        CHECK(bulk[i].total == one.total);
    }
    CHECK_FALSE(bulk[0].ready); // its 600 s reuse started now
    CHECK(bulk[0].total == 600);
    CHECK(bulk[0].remaining >= 599); // the second may have ticked between set_timer and the read
    CHECK(bulk[0].remaining <= 600);
    CHECK(bulk[2].ready); // an id the AA table does not hold
    CHECK(bulk[2].total == 0);

    // With the frame's player (the stats window's character, as the hot bars pass it): the same answers, without a
    // sheet built for the call.
    app::StatsUi stats(game);
    stats.update(c);
    REQUIRE(stats.character());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const game::AAReadiness one = c.aa_readiness(ids[i]);
        const game::AAReadiness with = c.aa_readiness(ids[i], stats.character());
        CHECK(with.ready == one.ready);
        CHECK(with.remaining == one.remaining);
        CHECK(with.total == one.total);
    }

    // No profile: nothing to reduce, but the same answers from the AA timers.
    A::profile(c).reset();
    const auto none = c.aa_readiness_bulk(ids);
    REQUIRE(none.size() == ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const game::AAReadiness one = c.aa_readiness(ids[i]);
        CHECK(none[i].ready == one.ready);
        CHECK(none[i].remaining == one.remaining);
        CHECK(none[i].total == one.total);
    }
}

TEST_CASE("the Ability Book's plugin bulk rows: order, ids, names and readiness") {
    test::EmptyGameDir dir;
    std::ofstream(dir.path() / "spells_us.txt")
        << mq_test::spell_line({{0, "200"}, {1, "Minor Healing"}, {9, "100"}, {13, "1500"}, {17, "0"}, {19, "10"},
                                {83, "1"}, {98, "5"}, {104, "255"}, {105, "1"}})
        << '\n'
        << mq_test::spell_line({{0, "4498"}, {1, "Test Discipline"}, {17, "5"}, {83, "1"}}) << '\n';
    GameDir game(dir.path());
    test::MockEqServer server(test::MockConfig::standard());
    net::GameConnection c(game, test::quick_options());
    auto until = [&](const std::function<bool()>& done) {
        return test::pump([&] { c.update(); server.poll(); }, done);
    };
    c.start(server.ticket());
    REQUIRE(until([&] { return c.state() == net::ConnectionState::CharacterSelect; }));
    c.enter_world("Gennro");
    REQUIRE(until([&] { return c.state() == net::ConnectionState::InZone && c.player_status().max_hp != 0; }));

    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.actions = &actions;
    bool ran = false;
    A::with_character(c, [&](mech::Character& ch) {
        host.character = &ch;
        auto& aa = A::alt_adv(c);
        game::AltAbility rank;
        rank.id = 1003;
        rank.group = 5;
        rank.rank = 1;
        rank.spell = 200; // activated: its spell's name when the game folder has no dbstr title
        aa.add(rank);
        aa.owned = {{1003, 1, 0}};
        A::profile(c)->disciplines = {4498, 0};

        const auto rows = app::ability_bulk_rows(host);
        REQUIRE(rows.size() >= 3);
        // The Ability Book's order: the activated AAs, the disciplines, then the skills.
        CHECK(rows[0].kind == mq::AbilityKind::AltAbility);
        CHECK(rows[0].id == 5);
        CHECK(rows[0].name == "Minor Healing");
        CHECK(rows[0].ready);
        CHECK(rows[0].remaining_ms == 0);
        CHECK(rows[0].reuse_ms == 0);
        CHECK(rows[1].kind == mq::AbilityKind::Discipline);
        CHECK(rows[1].id == 4498); // the spell's id, not the profile slot
        CHECK(rows[1].name == "Test Discipline");
        const game::SpellData* disc = c.spell_table().get(4498);
        REQUIRE(disc);
        CHECK(rows[1].reuse_ms == std::int64_t{disc->recast_time / 1000} * 1000);
        const auto kick = std::find_if(rows.begin() + 2, rows.end(), [](const plugin::AbilityBulkRow& r) {
            return r.kind == mq::AbilityKind::Skill && r.id == static_cast<std::int32_t>(mech::skill::kKick);
        });
        REQUIRE(kick != rows.end());
        CHECK(kick->name == "Kick");
        CHECK(kick->ready);
        CHECK(kick->reuse_ms == 8000);
        CHECK(std::none_of(rows.begin() + 2, rows.end(), [](const plugin::AbilityBulkRow& r) {
            return r.kind != mq::AbilityKind::Skill;
        }));
        // No character (before the world, or at the login screen): nothing to list.
        host.character = nullptr;
        CHECK(app::ability_bulk_rows(host).empty());
        ran = true;
    });
    REQUIRE(ran);
}

TEST_CASE("/doability by name: a skill, then a discipline, then an activated AA, in any case") {
    test::EmptyGameDir dir;
    // Each name is given to more than one kind: "Kick" is the skill's, a discipline's and an AA's; "Fury" a
    // discipline's and an AA's; "Lone Strike" an AA's alone.
    std::ofstream(dir.path() / "spells_us.txt")
        << mq_test::spell_line({{0, "200"}, {1, "Kick"}, {9, "100"}, {13, "1500"}, {17, "0"}, {19, "10"}, {83, "1"},
                                {98, "5"}, {104, "255"}, {105, "1"}})
        << '\n'
        << mq_test::spell_line({{0, "201"}, {1, "Fury"}, {9, "100"}, {13, "1500"}, {17, "0"}, {19, "10"}, {83, "1"},
                                {98, "5"}, {104, "255"}, {105, "1"}})
        << '\n'
        << mq_test::spell_line({{0, "202"}, {1, "Lone Strike"}, {9, "100"}, {13, "1500"}, {17, "0"}, {19, "10"},
                                {83, "1"}, {98, "5"}, {104, "255"}, {105, "1"}})
        << '\n'
        << mq_test::spell_line({{0, "4498"}, {1, "Kick"}, {17, "5"}, {83, "1"}}) << '\n'
        << mq_test::spell_line({{0, "4499"}, {1, "Fury"}, {17, "5"}, {83, "1"}}) << '\n';
    GameDir game(dir.path());
    test::MockEqServer server(test::MockConfig::standard());
    net::GameConnection c(game, test::quick_options());
    auto until = [&](const std::function<bool()>& done) {
        return test::pump([&] { c.update(); server.poll(); }, done);
    };
    c.start(server.ticket());
    REQUIRE(until([&] { return c.state() == net::ConnectionState::CharacterSelect; }));
    c.enter_world("Gennro");
    REQUIRE(until([&] { return c.state() == net::ConnectionState::InZone && c.player_status().max_hp != 0; }));

    Config config;
    app::ActionsUi actions(config, dir.path() / "hailstone.ini");
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &c;
    host.actions = &actions;
    std::vector<game::HotButton> pressed;
    host.run_button = [&](const game::HotButton& b) { pressed.push_back(b); };
    bool ran = false;
    A::with_character(c, [&](mech::Character& ch) {
        host.character = &ch;
        auto& aa = A::alt_adv(c);
        int n = 0;
        for (std::int32_t spell : {200, 201, 202}) {
            game::AltAbility rank;
            rank.id = static_cast<std::uint32_t>(1003 + n);
            rank.group = 5 + n; // 5 Kick, 6 Fury, 7 Lone Strike
            rank.rank = 1;
            rank.spell = spell;
            aa.add(rank);
            aa.owned.push_back({rank.id, 1, 0});
            ++n;
        }
        A::profile(c)->disciplines = {4498, 4499, 0};
        auto doability = [&](const std::string& args) {
            actions.doability_command(c, &ch, app::AbilityView{}, args,
                                      [&](std::string_view name) { return app::use_ability_named(host, name); });
            return actions.take_messages();
        };

        // The skill, over the discipline and the AA of the same name.
        CHECK(doability("KICK").empty());
        REQUIRE(pressed.size() == 1);
        CHECK(pressed[0].type == game::HotButtonType::Skill);
        CHECK(pressed[0].slot == static_cast<std::int32_t>(mech::skill::kKick));
        // The discipline, over the AA.
        CHECK(doability("  fury ").empty());
        REQUIRE(pressed.size() == 2);
        CHECK(pressed[1].type != game::HotButtonType::Skill);
        CHECK(pressed[1].type != game::HotButtonType::Social);
        // The AA, when nothing else has the name: its hot button, the AA window's (a social slot past the socials).
        CHECK(doability("lone strike").empty());
        REQUIRE(pressed.size() == 3);
        CHECK(pressed[2].type == game::HotButtonType::Social);
        CHECK(pressed[2].slot == game::kSocialCount + 7);

        // A quoted name is the same name.
        CHECK(doability("\"Kick\"").empty());
        CHECK(doability(" \" lone strike \" ").empty());
        REQUIRE(pressed.size() == 5);
        CHECK(pressed[3].type == game::HotButtonType::Skill);
        CHECK(pressed[4].type == game::HotButtonType::Social);
        // Quoted, a number is a name too, not a button.
        const auto quoted_number = doability("\"1\"");
        REQUIRE(quoted_number.size() == 1);
        CHECK(quoted_number.front().first == "No ability by that name [1].");
        CHECK(pressed.size() == 5);
        pressed.erase(pressed.begin() + 3, pressed.end());

        // None of the player's: says so and presses nothing.
        const auto none = doability("Flying Kick");
        REQUIRE(none.size() == 1);
        CHECK(none.front().first == "No ability by that name [Flying Kick].");
        const auto none_quoted = doability("\"Flying Kick\"");
        REQUIRE(none_quoted.size() == 1);
        CHECK(none_quoted.front().first == "No ability by that name [Flying Kick].");
        CHECK(pressed.size() == 3);
        // Without the name lookup, the same.
        actions.doability_command(c, &ch, app::AbilityView{}, "Kick");
        const auto unlooked = actions.take_messages();
        REQUIRE(unlooked.size() == 1);
        CHECK(unlooked.front().first == "No ability by that name [Kick].");
        // Found but not usable now (out of the world): nothing pressed and nothing said, as its hot button.
        host.in_game = false;
        CHECK(doability("Kick").empty());
        CHECK(pressed.size() == 3);
        CHECK(app::use_ability_named(host, "Kick") == std::optional<bool>(false));
        CHECK_FALSE(app::use_ability_named(host, "Flying Kick").has_value());
        ran = true;
    });
    REQUIRE(ran);
}
