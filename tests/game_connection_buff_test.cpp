// The buff flow over a live GameConnection: a curse's counters (BuffSlot::slot_data) must survive the landing of a
// weaker cure and the server's zeroed OP_Buff refresh, so the buff window keeps drawing them
// (game/hit_landing.cpp, net/game_connection_spells.cpp, game/buff_overlays.cpp).

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "game/buff_overlays.h"
#include "game/spells.h"
#include "mock_server/profile_builder.h"
#include "mq_test_world.h"
#include "net/spell_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

using A = GameConnectionTestAccess;

// A 237-column spells_us.txt line: base, max and effect slots k are at 20+k, 44+k and 86+k (game/spells.cpp). The
// effect slots start as the unused SPA 254 so only the effects a test sets are applied.
std::string spell_line(std::initializer_list<std::pair<int, std::string>> set) {
    std::vector<std::string> cols(237, "0");
    for (int i = 1; i <= 8; ++i) cols[static_cast<std::size_t>(i)].clear();
    for (int i = 86; i <= 97; ++i) cols[static_cast<std::size_t>(i)] = "254";
    for (const auto& [c, v] : set) cols[static_cast<std::size_t>(c)] = v;
    std::string line;
    for (std::size_t i = 0; i < cols.size(); ++i) line += (i ? "^" : "") + cols[i];
    return line;
}

// 7001 Curse of Flames: a buff whose first effect is a curse counter of 12.
// 7002 Weak Cure: an instant spell that takes 3 curse counters off.
// 7003 Strong Cure: an instant spell that takes 12 curse counters off.
// 7004 Poison of Flames: a buff whose first effect is a poison counter of 12 (a different counter type).
std::shared_ptr<game::SpellTable> curse_and_cure() {
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "7001"}, {1, "Curse of Flames"}, {16, "3"}, {17, "600"}, {20, "12"},
                                     {44, "12"}, {70, "100"}, {86, "116"}}) +
                         "\n" +
                         spell_line({{0, "7002"}, {1, "Weak Cure"}, {20, "-3"}, {70, "100"}, {83, "1"},
                                     {86, "116"}}) +
                         "\n" +
                         spell_line({{0, "7003"}, {1, "Strong Cure"}, {20, "-12"}, {70, "100"}, {83, "1"},
                                     {86, "116"}}) +
                         "\n" +
                         spell_line({{0, "7004"}, {1, "Poison of Flames"}, {16, "3"}, {17, "600"}, {20, "12"},
                                     {44, "12"}, {70, "100"}, {86, "36"}})) == 4);
    return table;
}

// The opcode's server packet: the slot's buff with the counters left it carries.
BuffPacket curse_buff(std::uint32_t entity, std::uint32_t slot, std::uint32_t spell, std::int32_t counters) {
    BuffPacket p;
    p.entity_id = entity;
    p.slot = slot;
    p.fade = 0;
    p.buff.effect_type = 2;
    p.buff.level = 50;
    p.buff.spell_id = spell;
    p.buff.duration = 600;
    p.buff.caster_id = 10; // the rat, an NPC
    p.buff.slot_data[0] = counters;
    return p;
}

} // namespace

TEST_CASE("OP_Action places curse counters and a weak cure lowers them before OP_Buff refresh") {
    mq_test::World w("game_connection_buff_cure");
    auto& conn = *w.conn;
    auto table = curse_and_cure();
    conn.set_spell_table_for_test(table);
    auto& spells = A::spells(conn);
    const std::uint32_t me = A::world(conn).player_id;

    spells.buffs.fill({});
    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10; // the rat
    action.type = 231;
    action.spell_id = 7001;
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    constexpr std::uint32_t kSlot = 0; // first free slot
    REQUIRE(spells.buffs[kSlot].spell == 7001);
    REQUIRE(spells.buffs[kSlot].counters_known);
    REQUIRE(spells.buffs[kSlot].slot_data[0] == 12);
    auto before = game::buff_counter_overlay(game::spell_counters(*table->get(7001), spells.buffs));
    REQUIRE(before);
    CHECK(before->text == "12");

    // A -3 cure lands on the player through HitBySpell's landing path.
    action.spell_id = 7002;
    conn.receive_zone_packet_for_test(encode(action));

    // The debuff stays (its 9 counters are left) and the window draws those, not an empty buff.
    CHECK(spells.buffs[kSlot].spell == 7001);
    CHECK(spells.buffs[kSlot].slot_data[0] == 9);
    auto after = game::buff_counter_overlay(game::spell_counters(*table->get(7001), spells.buffs));
    REQUIRE(after);
    CHECK(after->text == "9");

    auto refresh = curse_buff(me, kSlot, 7001, 0);
    refresh.fade = 2;
    conn.receive_zone_packet_for_test(encode(refresh));
    CHECK(spells.buffs[kSlot].slot_data[0] == 9);
    CHECK(spells.buffs[kSlot].counters_known);
}

// The reported bug: a cure that is too weak for the server's real counter pool but looks complete against the
// client's stale local data must not make the debuff vanish. The old local remove fired here (3 <= 12).
TEST_CASE("a cure too weak for the server's real counters leaves the icon standing") {
    mq_test::World w("game_connection_buff_weak_cure");
    auto& conn = *w.conn;
    auto table = curse_and_cure();
    conn.set_spell_table_for_test(table);
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kSlot = 2;

    // The client only knows 3 counters (a stale refresh); the server's pool is larger.
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kSlot, 7001, 3)));
    REQUIRE(buffs[kSlot].counters_known);
    REQUIRE(buffs[kSlot].slot_data[0] == 3);

    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7003; // -12, more than the client knows about
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));

    REQUIRE(buffs[kSlot].spell == 7001); // the icon still stands
    CHECK(buffs[kSlot].slot_data[0] == 0);
    CHECK_FALSE(game::buff_counter_overlay(game::spell_counters(*table->get(7001), buffs)).has_value());

    // The server still has the buff and restores the real count; that is the authority the client waits for.
    auto refresh = curse_buff(me, kSlot, 7001, 9);
    refresh.fade = 2;
    conn.receive_zone_packet_for_test(encode(refresh));
    CHECK(buffs[kSlot].spell == 7001);
    CHECK(buffs[kSlot].slot_data[0] == 9);
}

TEST_CASE("a full cure after the server's fade leaves the next curse's counters alone") {
    mq_test::World w("game_connection_buff_server_fade");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kFirst = 0, kSecond = 1;

    for (std::uint32_t slot : {kFirst, kSecond})
        conn.receive_zone_packet_for_test(encode(curse_buff(me, slot, 7001, 12)));
    REQUIRE(buffs[kFirst].spell == 7001);
    REQUIRE(buffs[kSecond].spell == 7001);

    // A success-only server may also send a fade immediately before the cure.
    auto fade = curse_buff(me, kFirst, 7001, 0);
    fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(fade));
    REQUIRE(buffs[kFirst].empty());

    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7003; // -12: enough for either buff on its own
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    conn.update();

    // The server cured only the first buff; the second was never touched and keeps all 12 counters. The old code
    // spent this cure against it and emptied the icon, and it stayed wrong until the buff expired.
    REQUIRE(buffs[kSecond].spell == 7001);
    CHECK(buffs[kSecond].slot_data[0] == 12);
}

TEST_CASE("a cure pairs the server's fade with its landing across network updates") {
    mq_test::World w("game_connection_buff_split_fade");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const auto me = A::world(conn).player_id;
    for (std::uint32_t slot : {0u, 1u})
        conn.receive_zone_packet_for_test(encode(curse_buff(me, slot, 7001, 12)));

    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7003;
    action.spell_level = 50;
    auto fade = curse_buff(me, 0, 7001, 0);
    fade.fade = 1;
    SUBCASE("natural fade before the opening in the same update") {
        conn.receive_zone_packet_for_test(encode(fade));
        action.spell_id = 7002;
        conn.receive_zone_packet_for_test(encode(action));
        action.effect_flag = 4;
        conn.receive_zone_packet_for_test(encode(action));
        CHECK(buffs[1].slot_data[0] == 9);
        return;
    }
    conn.receive_zone_packet_for_test(encode(action));
    conn.update();
    SUBCASE("explicit fade, repeated with the empty spell id") {
        conn.receive_zone_packet_for_test(encode(fade));
        fade.buff.spell_id = 0xffffffffu;
        conn.receive_zone_packet_for_test(encode(fade));
    }
    SUBCASE("full list drops the cured spell") {
        BuffIcons list;
        list.entity_id = me;
        list.all_buffs = 1;
        list.entries = {{1, 7001, 599, 0, "Caster"}};
        conn.receive_zone_packet_for_test(encode(list, false));
    }
    SUBCASE("a new opening replaces a spell without a success") {
        conn.receive_zone_packet_for_test(encode(fade));
        conn.update();
        conn.receive_zone_packet_for_test(encode(action));
        action.effect_flag = 4;
        conn.receive_zone_packet_for_test(encode(action));
        CHECK(buffs[1].slot_data[0] == 0);
        return;
    }
    REQUIRE(buffs[0].empty());
    conn.update();
    conn.update();
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    CHECK(buffs[1].slot_data[0] == 12);
    action.spell_id = 7002;
    conn.receive_zone_packet_for_test(encode(action));
    CHECK(buffs[1].slot_data[0] == 9); // the suppression is spent
}

TEST_CASE("the profile's remaining counter total survives zone-in lists and partial cures") {
    mq_test::World w("game_connection_profile_counters");
    auto& conn = *w.conn;
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "7001"}, {16, "3"}, {17, "600"}, {21, "6"}, {23, "6"},
                                     {87, "116"}, {89, "116"}}) + "\n" +
                         spell_line({{0, "7002"}, {20, "-3"}, {70, "100"}, {83, "1"}, {86, "116"}}) + "\n" +
                         spell_line({{0, "7003"}, {16, "3"}, {17, "600"}, {20, "9"}, {21, "6"},
                                     {86, "35"}, {87, "116"}})) == 3);
    conn.set_spell_table_for_test(table);
    ProfileSpec spec;
    spec.first_buff_spell = 7001;
    spec.first_buff_counters = 8;
    bool known = false;
    SUBCASE("one type, two effects, four counters spent") { known = true; }
    SUBCASE("missing") { spec.first_buff_counters = 0; }
    SUBCASE("larger than the spell data") { spec.first_buff_counters = 13; }
    SUBCASE("mixed types") { spec.first_buff_spell = 7003; }
    conn.receive_zone_packet_for_test(build_player_profile(spec));
    const auto me = A::world(conn).player_id;
    BuffIcons list;
    list.entity_id = me;
    list.all_buffs = 1;
    list.entries = {{0, spec.first_buff_spell, 59, 0, "Caster"}};
    conn.receive_zone_packet_for_test(encode(list, false));
    auto refresh = curse_buff(me, 0, spec.first_buff_spell, 0);
    refresh.fade = 2;
    conn.receive_zone_packet_for_test(encode(refresh));
    const auto& slot = A::spells(conn).buffs[0];
    REQUIRE(slot.spell == spec.first_buff_spell);
    REQUIRE(slot.counters_known == known);
    if (!known) {
        CHECK(slot.slot_data == std::array<std::int32_t, 12>{});
        return;
    }
    CHECK(slot.slot_data == std::array<std::int32_t, 12>{0, 2, 0, 6});
    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7002;
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    CHECK(slot.slot_data == std::array<std::int32_t, 12>{0, 0, 0, 5});
    auto overlay = game::buff_counter_overlay(game::spell_counters(*table->get(7001), A::spells(conn).buffs));
    REQUIRE(overlay);
    CHECK(overlay->text == "5");
}

TEST_CASE("a fade of one counter type does not block a cure of another type") {
    mq_test::World w("game_connection_buff_fade_type_isolation");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kCurse = 0, kPoison = 4;

    conn.receive_zone_packet_for_test(encode(curse_buff(me, kCurse, 7001, 12)));
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kPoison, 7004, 12)));
    REQUIRE(buffs[kCurse].slot_data[0] == 12);
    REQUIRE(buffs[kPoison].slot_data[0] == 12);

    // Only a poison buff fades, so only the poison counter type is suppressed.
    auto fade = curse_buff(me, kPoison, 7004, 0);
    fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(fade));
    REQUIRE(buffs[kPoison].empty());

    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7003; // a curse cure (SPA 116), not a poison cure (SPA 36)
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    conn.update();

    // The curse cure is predicted normally: the curse is drained, not left standing because a poison faded.
    REQUIRE(buffs[kCurse].spell == 7001);
    CHECK(buffs[kCurse].slot_data[0] == 0);
}

TEST_CASE("a cure in a later update predicts counters normally after the fade mask resets") {
    mq_test::World w("game_connection_buff_fade_reset");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kFirst = 0, kSecond = 1;

    for (std::uint32_t slot : {kFirst, kSecond})
        conn.receive_zone_packet_for_test(encode(curse_buff(me, slot, 7001, 12)));

    // One update: a curse fades but no cure follows it.
    auto fade = curse_buff(me, kFirst, 7001, 0);
    fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(fade));
    conn.update();
    REQUIRE(buffs[kFirst].empty());
    REQUIRE(buffs[kSecond].slot_data[0] == 12);

    // A later, separate cure must work normally; the old fade may not suppress it.
    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7003;
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));

    REQUIRE(buffs[kSecond].spell == 7001);
    CHECK(buffs[kSecond].slot_data[0] == 0);
}

TEST_CASE("OP_BuffCreate with unknown counters leaves curses for the server to remove") {
    mq_test::World w("game_connection_buff_unknown_cure");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kFirst = 4, kSecond = 6;

    BuffIcons full;
    full.entity_id = me;
    full.all_buffs = 1;
    full.entries = {{kFirst, 7001, 599, 0, "Caster"}};
    SUBCASE("one unknown curse") {}
    SUBCASE("two unknown curses") { full.entries.push_back({kSecond, 7001, 599, 0, "Caster"}); }
    conn.receive_zone_packet_for_test(encode(full, false));
    for (const auto& e : full.entries) {
        REQUIRE(buffs[e.slot].spell == 7001);
        REQUIRE_FALSE(buffs[e.slot].counters_known);
    }

    Action action;
    action.target = static_cast<std::uint16_t>(me);
    action.source = 10;
    action.type = 231;
    action.spell_id = 7002;
    action.spell_level = 50;
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    for (const auto& e : full.entries) {
        CHECK(buffs[e.slot].spell == 7001);
        CHECK_FALSE(buffs[e.slot].counters_known);
    }

    // Nonzero OP_Buff data makes this slot predictable again, but an earlier unknown slot still stops
    // prediction: the client leaves the cure to the server instead of guessing which buff it removes.
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kSecond, 7001, 9)));
    REQUIRE(buffs[kSecond].counters_known);
    conn.receive_zone_packet_for_test(encode(action));
    CHECK(buffs[kSecond].slot_data[0] == 9);

    auto fade = curse_buff(me, kFirst, 7001, 0);
    fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(fade));
    conn.update();
    CHECK(buffs[kFirst].empty());
    conn.receive_zone_packet_for_test(encode(action));
    REQUIRE(buffs[kSecond].spell == 7001);
    CHECK(buffs[kSecond].slot_data[0] == 6);
    // A strong cure spends the last counters locally but leaves the buff standing; EQEmu's fade=1 is the only
    // thing that clears the icon.
    action.spell_id = 7003;
    conn.receive_zone_packet_for_test(encode(action));
    REQUIRE(buffs[kSecond].spell == 7001);
    CHECK(buffs[kSecond].slot_data[0] == 0);

    auto cured_fade = curse_buff(me, kSecond, 7001, 0);
    cured_fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(cured_fade));
    conn.update();
    CHECK(buffs[kSecond].empty());
}

TEST_CASE("OP_Buff with a zeroed slot_data does not wipe counters the client already knows") {
    mq_test::World w("game_connection_buff_guard");
    auto& conn = *w.conn;
    auto table = curse_and_cure();
    conn.set_spell_table_for_test(table);
    auto& spells = A::spells(conn);
    const std::uint32_t me = A::world(conn).player_id;

    constexpr std::uint32_t kSlot = 4;
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kSlot, 7001, 9)));
    REQUIRE(spells.buffs[kSlot].spell == 7001);
    REQUIRE(spells.buffs[kSlot].slot_data[0] == 9);
    spells.buffs[kSlot].caster_name = "Old caster";

    // EQEmu's refresh (fade 2) sends the slot_data as zeros; the counters the client knows are not the server's to
    // erase (a cure already lowered them locally and the next OP_Buff must not empty the icon).
    BuffPacket refresh = curse_buff(me, kSlot, 7001, 0);
    refresh.fade = 2;
    refresh.buff.duration = 601;
    conn.receive_zone_packet_for_test(encode(refresh));
    CHECK(spells.buffs[kSlot].spell == 7001);
    CHECK(spells.buffs[kSlot].slot_data[0] == 9);
    CHECK(spells.buffs[kSlot].tics == 601); // the rest of the refresh did arrive
    CHECK(spells.buffs[kSlot].caster_name == "Old caster");
    auto overlay = game::buff_counter_overlay(game::spell_counters(*table->get(7001), spells.buffs));
    REQUIRE(overlay);
    CHECK(overlay->text == "9");

    // Same spell with fade 2 but a real server value must overwrite local counters (guard only for zeroed).
    BuffPacket with_data = curse_buff(me, kSlot, 7001, 5);
    with_data.fade = 2;
    conn.receive_zone_packet_for_test(encode(with_data));
    CHECK(spells.buffs[kSlot].spell == 7001);
    CHECK(spells.buffs[kSlot].slot_data[0] == 5);

    // fade 0 with zeroed slot_data is not a refresh and must overwrite: guard only keeps at fade 2.
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kSlot, 7001, 9)));
    REQUIRE(spells.buffs[kSlot].slot_data[0] == 9);
    BuffPacket zero_fade0 = curse_buff(me, kSlot, 7001, 0);
    zero_fade0.fade = 0;
    conn.receive_zone_packet_for_test(encode(zero_fade0));
    CHECK(spells.buffs[kSlot].spell == 7001);
    CHECK(spells.buffs[kSlot].slot_data[0] == 0);

    // A different spell in the slot is a new buff: nothing of the old counters applies to it.
    // fade 2 here exercises the same_spell guard (zeroed slot_data of another spell must not keep the old).
    conn.receive_zone_packet_for_test(encode(curse_buff(me, kSlot, 7001, 9)));
    REQUIRE(spells.buffs[kSlot].slot_data[0] == 9);
    BuffPacket other = curse_buff(me, kSlot, 7002, 0);
    other.fade = 2;
    conn.receive_zone_packet_for_test(encode(other));
    CHECK(spells.buffs[kSlot].spell == 7002);
    CHECK(spells.buffs[kSlot].slot_data[0] == 0);
    CHECK(spells.buffs[kSlot].caster_name.empty());

    // The fade still clears the slot.
    BuffPacket fade = curse_buff(me, kSlot, 7002, 0);
    fade.fade = 1;
    conn.receive_zone_packet_for_test(encode(fade));
    CHECK(spells.buffs[kSlot].empty());
}

TEST_CASE("a partial OP_BuffCreate replacing the slot's spell clears the old caster") {
    mq_test::World w("game_connection_buff_stale_caster");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    auto& buffs = A::spells(conn).buffs;
    buffs.fill({});
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kSlot = 3;

    // OP_Buff puts the player's own buff in the slot.
    BuffPacket own = curse_buff(me, kSlot, 7001, 0);
    own.buff.caster_id = me;
    conn.receive_zone_packet_for_test(encode(own));
    REQUIRE(buffs[kSlot].spell == 7001);
    REQUIRE(buffs[kSlot].caster_id == me);

    // A partial OP_BuffCreate (no all_buffs) puts another spell, from another caster, in the same slot.
    BuffIcons partial;
    partial.entity_id = me;
    partial.all_buffs = 0;
    partial.entries = {{kSlot, 7004, 599, 0, "Someone Else"}};
    conn.receive_zone_packet_for_test(encode(partial, false));
    REQUIRE(buffs[kSlot].spell == 7004);
    CHECK(buffs[kSlot].caster_id == 0);
    CHECK(buffs[kSlot].caster_name == "Someone Else");

    // OP_Buff names the new caster; a partial OP_BuffCreate refresh of the same spell keeps its id.
    BuffPacket known = curse_buff(me, kSlot, 7004, 0);
    known.buff.caster_id = 42;
    conn.receive_zone_packet_for_test(encode(known));
    REQUIRE(buffs[kSlot].caster_id == 42);
    partial.entries = {{kSlot, 7004, 598, 0, "Someone Else"}};
    conn.receive_zone_packet_for_test(encode(partial, false));
    CHECK(buffs[kSlot].spell == 7004);
    CHECK(buffs[kSlot].caster_id == 42);
}

TEST_CASE("a same-spell refresh can change caster in either packet order") {
    mq_test::World w("game_connection_buff_recast");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    const auto me = A::world(conn).player_id;
    constexpr std::uint32_t kSlot = 3;
    auto& slot = A::spells(conn).buffs[kSlot];
    auto packet = curse_buff(me, kSlot, 7001, 0);
    packet.buff.caster_id = me;
    BuffIcons partial;
    partial.entity_id = me;
    partial.all_buffs = 0;
    auto refresh = [&](const char* name) {
        partial.entries = {{kSlot, 7001, 599, 0, name}};
        conn.receive_zone_packet_for_test(encode(partial, false));
    };
    conn.receive_zone_packet_for_test(encode(packet));
    REQUIRE(slot.caster_id == me);
    refresh("Groupie");
    CHECK(slot.caster_id == 0);
    CHECK(slot.caster_name == "Groupie");
    packet.buff.caster_id = 42;
    conn.receive_zone_packet_for_test(encode(packet));
    refresh("gRoUpIe");
    CHECK(slot.caster_id == 42);
    refresh("Tester");
    CHECK(slot.caster_id == 0);
    CHECK(slot.caster_name == "Tester");
    conn.receive_zone_packet_for_test(encode(packet));
    CHECK(slot.caster_name.empty());
    CHECK(slot.caster_id == 42);
    refresh("Groupie");
    refresh("Another");
    CHECK(slot.caster_id == 0);
    CHECK(slot.caster_name == "Another");

    // OP_Buff supplies its own id field even when zero. The name is still available.
    packet.buff.caster_id = 43;
    conn.receive_zone_packet_for_test(encode(packet));
    REQUIRE(slot.caster_id == 43);
    packet.buff.caster_id = 0;
    conn.receive_zone_packet_for_test(encode(packet));
    CHECK(slot.caster_id == 0);
    CHECK(slot.caster_name == "Another");
}

TEST_CASE("same-spell refreshes distinguish two other players by their spawn names") {
    mq_test::World w("game_connection_buff_other_casters");
    w.add(43, "Another", false, 48, {});
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    const auto me = A::world(conn).player_id;
    constexpr std::uint32_t kSlot = 3;
    auto& slot = A::spells(conn).buffs[kSlot];
    auto packet = curse_buff(me, kSlot, 7001, 0);
    packet.buff.caster_id = 12; // Groupie
    conn.receive_zone_packet_for_test(encode(packet));
    BuffIcons partial;
    partial.entity_id = me;
    partial.all_buffs = 0;
    partial.entries = {{kSlot, 7001, 599, 0, "Another"}};
    conn.receive_zone_packet_for_test(encode(partial, false));
    CHECK(slot.caster_id == 0);
    packet.buff.caster_id = 43;
    conn.receive_zone_packet_for_test(encode(packet));
    CHECK(slot.caster_id == 43);
    CHECK(slot.caster_name == "Another");

    slot = {};
    conn.receive_zone_packet_for_test(encode(partial, false));
    REQUIRE(slot.caster_name == "Another");
    packet.buff.caster_id = 12;
    conn.receive_zone_packet_for_test(encode(packet));
    CHECK(slot.caster_id == 12);
    CHECK(slot.caster_name.empty());
}

TEST_CASE("OP_BuffCreate full list preserves counters only for unchanged buff slots") {
    mq_test::World w("game_connection_buff_full_list");
    auto& conn = *w.conn;
    conn.set_spell_table_for_test(curse_and_cure());
    const auto& buffs = A::spells(conn).buffs;
    const std::uint32_t me = A::world(conn).player_id;
    constexpr std::uint32_t kKept = 4, kMissing = 5, kReplaced = 6;
    for (const auto slot : {kKept, kMissing, kReplaced}) {
        conn.receive_zone_packet_for_test(encode(curse_buff(me, slot, 7001, 9)));
        REQUIRE(buffs[slot].spell == 7001);
        REQUIRE(buffs[slot].slot_data[0] == 9);
    }

    BuffIcons full;
    full.entity_id = me;
    full.all_buffs = 1;
    full.entries = {{kKept, 7001, 599, 0, "Caster"}, {kReplaced, 7003, 20, 0, "Caster"}};
    conn.receive_zone_packet_for_test(encode(full, false));

    CHECK(buffs[kKept].spell == 7001);
    CHECK(buffs[kKept].tics == 599);
    CHECK(buffs[kKept].slot_data[0] == 9);
    CHECK(buffs[kKept].counters_known);
    CHECK(buffs[kMissing].empty());
    CHECK(buffs[kMissing].slot_data[0] == 0);
    CHECK(buffs[kReplaced].spell == 7003);
    CHECK(buffs[kReplaced].slot_data[0] == 0);
    CHECK_FALSE(buffs[kReplaced].counters_known);
}

