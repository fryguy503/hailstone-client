// CastSpell over the live adapter (net/game_connection_cast.cpp), against the mock EQEmu: the client's own state
// answers CastSpell's queries, and only a cast that passes them goes out as OP_CastSpell.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "game/collision.h"
#include "game/spells.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/item_packets.h"
#include "net/packet_io.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

using A = GameConnectionTestAccess;

// A spells_us.txt line with every column "0" except the given ones (no effects in slots 1..12: 254).
std::string spell_line(std::initializer_list<std::pair<int, std::string>> set) {
    std::vector<std::string> cols(237, "0");
    for (int i = 1; i <= 8; ++i) cols[static_cast<std::size_t>(i)].clear();
    for (int i = 86; i <= 97; ++i) cols[static_cast<std::size_t>(i)] = "254";
    for (const auto& [c, v] : set) cols[static_cast<std::size_t>(c)] = v;
    std::string line;
    for (std::size_t i = 0; i < cols.size(); ++i) line += (i ? "^" : "") + cols[i];
    return line;
}

} // namespace

TEST_CASE("A bard gem shows as pulsing after its initial cast and clears when the song ends") {
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 8;
    Rig rig(cfg);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    constexpr std::uint32_t kSong = 6800;
    constexpr std::uint32_t kOneShot = 6801;
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "6800"}, {1, "Fixture Song"}, {13, "60000"}, {83, "1"}, {98, "6"},
                                    {111, "1"}, {122, "3"}, {213, "1"}, {214, "1"}}) + "\n" +
                         spell_line({{0, "6801"}, {1, "Fixture Recast Song"}, {13, "60000"}, {15, "1000"},
                                     {83, "1"}, {98, "6"}, {111, "1"}, {122, "3"}, {213, "1"}, {214, "1"}})) == 2);
    conn.set_spell_table_for_test(table);

    auto& spells = A::spells(conn);
    const auto start = [&](std::uint32_t id) {
        spells.gems[0].spell = id;
        spells.gems[0].ready = 0;
        spells.recovery_ready = 0;
        conn.cast_gem(0);
        REQUIRE(spells.casting.spell == id);
    };
    start(kSong);
    const auto eta = spells.casting.eta_ms;
    CHECK(conn.pulsing_song(eta - 1) == nullptr);
    conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, kSong, 1, -1}));
    CHECK(conn.pulsing_song(eta - 1) == nullptr);
    CHECK(conn.pulsing_song(eta) == table->get(kSong)); // server without a spell-bar refresh

    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, kSong, kMemSpellBar}));
    CHECK(spells.casting.slot == 0xff);
    CHECK(conn.pulsing_song(eta - 1) == table->get(kSong));
    conn.receive_zone_packet_for_test(encode(InterruptCast{conn.world().player_id, 12687, {}}));
    CHECK(conn.pulsing_song(eta) == nullptr);
    conn.stop_song();
    CHECK_FALSE(spells.casting.casting());

    start(kSong);
    CHECK(conn.pulsing_song(spells.casting.eta_ms) == table->get(kSong));
    conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, kSong, 0, 0}));
    CHECK(conn.pulsing_song(eta + 60000) == nullptr);

    start(kSong);
    CHECK(conn.pulsing_song(spells.casting.eta_ms) == table->get(kSong));
    conn.stop_cast();
    CHECK(conn.pulsing_song(eta + 60000) == nullptr);
    conn.stop_song();

    start(kSong);
    CHECK(conn.pulsing_song(spells.casting.eta_ms) == table->get(kSong));
    conn.stop_song();
    CHECK(conn.pulsing_song(eta + 60000) == nullptr);

    start(kOneShot);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, kOneShot, kMemSpellBar}));
    CHECK(conn.pulsing_song(spells.casting.eta_ms) == nullptr);
}

TEST_CASE("cast_reply_timeout: a cast the server never answers lets go of the gems after its cast time and recovery") {
    constexpr std::uint32_t kSpell = 6820;  // 2 s cast, 2.5 s recovery, 5 s recast
    constexpr std::uint32_t kOther = 6821;  // 1 s cast, no recovery: the 1.5 s grace
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2;
    Rig rig(cfg);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, std::to_string(kSpell)}, {1, "Reply Test"}, {13, "2000"}, {14, "2500"},
                                     {15, "5000"}, {83, "1"}, {98, "6"}, {105, "1"}, {122, "3"}, {213, "1"},
                                     {214, "1"}}) +
                         "\n" +
                         spell_line({{0, std::to_string(kOther)}, {1, "Other Reply Test"}, {13, "1000"}, {83, "1"},
                                     {98, "6"}, {105, "1"}, {122, "3"}, {213, "1"}, {214, "1"}})) == 2);
    conn.set_spell_table_for_test(table);
    auto& spells = A::spells(conn);
    const auto cast = [&](int gem, std::uint32_t id) {
        for (auto& g : spells.gems) g.ready = 0;
        spells.recovery_ready = 0;
        spells.gems[static_cast<std::size_t>(gem)].spell = id;
        conn.cast_gem(gem);
        REQUIRE(spells.casting.spell == id);
        REQUIRE(spells.pending == 1);
        return spells.casting.eta_ms;
    };
    const auto u32 = [](std::int64_t t) { return static_cast<std::uint32_t>(t); };

    SUBCASE("unanswered: the cast, its request and CastSpell's locks end at the cast time plus the recovery") {
        const std::int64_t due = cast(0, kSpell) + 2500;
        A::update_spells_at(conn, due - 1);
        CHECK(spells.casting.spell == kSpell);
        CHECK(spells.pending == 1);
        CHECK_FALSE(spells.gem_castable(0, u32(due)));
        A::update_spells_at(conn, due);
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.pending == 0);
        CHECK(spells.gems[0].ready == u32(due));
        CHECK(spells.recovery_ready == u32(due));
        CHECK(spells.gem_castable(0, u32(due + 1)));

        // Its reply, should it still come, ends no later cast and answers no later request.
        cast(1, kOther);
        conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, kSpell, 0, 0}));
        CHECK(spells.casting.spell == kOther);
        CHECK(spells.pending == 1);
        conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, kOther, 0, 1}));
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.pending == 0);
    }
    SUBCASE("a spell without recovery waits the 1.5 s grace after its cast time") {
        const std::int64_t due = cast(1, kOther) + net::GameConnection::kCastReplyGraceMs;
        A::update_spells_at(conn, due - 1);
        CHECK(spells.casting.spell == kOther);
        A::update_spells_at(conn, due);
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.pending == 0);
    }
    SUBCASE("answered: the server's recast stays") {
        const std::int64_t eta = cast(0, kSpell);
        conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, kSpell, 0, 0}));
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, kSpell, kMemSpellBar}));
        const auto recast = spells.gems[0].ready;
        const auto recovery = spells.recovery_ready;
        A::update_spells_at(conn, eta + 2500);
        CHECK(spells.gems[0].ready == recast);
        CHECK(spells.recovery_ready == recovery);
        CHECK(spells.pending == 0);
    }
    SUBCASE("a periodic OP_ManaChange took the request off: only the cast and the locks are let go") {
        const std::int64_t due = cast(0, kSpell) + 2500;
        conn.receive_zone_packet_for_test(encode(ManaChange{100, 100, 0xffffffffu, 1, -1}));
        CHECK(spells.pending == 0);
        spells.pending = 1; // another request (a memorise) the server has not answered
        A::update_spells_at(conn, due);
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.pending == 1);
    }
    SUBCASE("off: RoF2's wait") {
        conn.set_cast_reply_timeout(false);
        const std::int64_t due = cast(0, kSpell) + 2500;
        A::update_spells_at(conn, due + 60000);
        CHECK(spells.casting.spell == kSpell);
        CHECK(spells.pending == 1);
    }
}

TEST_CASE("Spell casts require sight only for spells that check the selected target") {
    const char* target_type = "5";
    const char* spell_type = "0";
    const char* effect = "0";
    bool requires_sight = true;
    SUBCASE("direct damage") {}
    SUBCASE("targeted area effect") { target_type = "8"; }
    SUBCASE("dispel") { spell_type = "1"; effect = "27"; }
    SUBCASE("heal") { spell_type = "1"; requires_sight = false; }
    SUBCASE("optional-target projectile") { target_type = "1"; requires_sight = false; }
    SUBCASE("self with a target selected") { target_type = "6"; spell_type = "1"; requires_sight = false; }
    SUBCASE("point-blank area with a target selected") { target_type = "4"; requires_sight = false; }

    constexpr std::int32_t kSpell = 6810;
    constexpr std::uint32_t kTarget = 101;
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2;
    Rig rig(cfg);
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "108 You cannot see your target.\n";
    rig.game.rescan();
    auto& conn = rig.conn;
    conn.reload_game_files();
    REQUIRE(rig.to_zone());

    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, std::to_string(kSpell)}, {1, "Sight Test"}, {9, "100"}, {13, "1000"},
                                     {20, "-10"}, {83, spell_type}, {86, effect}, {98, target_type}, {105, "1"},
                                     {122, "3"}, {213, "1"}, {214, "1"}})) == 1);
    conn.set_spell_table_for_test(table);

    auto& world = A::world(conn);
    const auto here = A::position(conn);
    world.spawns.at(kTarget).position = here + glm::vec3(6.0f, 0.0f, 0.0f);
    world.target_id = kTarget;
    auto& spells = A::spells(conn);
    spells.gems[0].spell = kSpell;
    spells.gems[0].ready = 0;
    spells.recovery_ready = 0;

    const auto wall = game::CollisionMesh::from_triangles({
        game::CollisionTriangle::make(here + glm::vec3(3.0f, -3.0f, -3.0f), here + glm::vec3(3.0f, 3.0f, -3.0f),
                                      here + glm::vec3(3.0f, 0.0f, 4.0f), 0),
    });
    bool obstructed = true;
    int sight_checks = 0;
    conn.set_line_of_sight([&](const glm::vec3& from, const glm::vec3& to) {
        ++sight_checks;
        return !obstructed || wall.line_of_sight(from, to);
    });
    const auto casts = [&] { return MockEqServer::count(rig.server.zone_log, Op::CastSpell); };

    rig.chat();
    conn.cast_gem(0);
    const auto messages = rig.chat();
    const auto refused = std::any_of(messages.begin(), messages.end(), [](const ChatEvent& e) {
        return e.text == "You cannot see your target.";
    });
    CHECK(refused == requires_sight);
    CHECK(sight_checks == (requires_sight ? 1 : 0));
    if (requires_sight) {
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.gems[0].ready == 0);
        CHECK(spells.recovery_ready == 0);
        rig.run_for(std::chrono::milliseconds(50));
        CHECK(casts() == 0);
        obstructed = false;
        conn.cast_gem(0);
    }
    CHECK(spells.casting.spell == kSpell);
    REQUIRE(rig.until([&] { return casts() == 1; }));
}

TEST_CASE("/cast by gem, by the start of a memorized spell's name, or =its whole name (MacroQuest's Cast)") {
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2;
    Rig rig(cfg);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    // Two self-cast heals (no target, no sight), the first's name the start of the second's.
    auto table = std::make_shared<game::SpellTable>();
    auto heal = [](int id, const char* name) {
        // (122, 213, 214: the travel type and "can cast in / out of combat", as the cast tests above set them)
        return spell_line({{0, std::to_string(id)}, {1, name}, {9, "100"}, {13, "1000"}, {83, "1"}, {98, "6"}, {105, "1"},
                           {122, "3"}, {213, "1"}, {214, "1"}});
    };
    REQUIRE(table->parse(heal(6901, "Minor Healing") + "\n" + heal(6902, "Minor Healing Ward")) == 2);
    conn.set_spell_table_for_test(table);
    auto& spells = A::spells(conn);
    spells.gems[0].spell = 6901;
    spells.gems[2].spell = 6902;
    auto cast = [&](const std::string& line) { // the spell the line started casting, 0 none
        spells.casting = {};
        spells.pending = 0; // the last cast's request, which would hold the next one (cast_gem refuses while pending)
        for (auto& gem : spells.gems) gem.ready = 0;
        spells.recovery_ready = 0;
        rig.chat();
        conn.send_command(line);
        return spells.casting.casting() ? spells.casting.spell : 0u;
    };
    CHECK(cast("/cast 3") == 6902u);                           // RoF2's gem number
    CHECK(cast("/cast \"Minor\"") == 6901u);                   // the first gem whose spell starts with it
    CHECK(cast("/cast minor healing w") == 6901u);             // unquoted: only the first word, "minor", ...
    CHECK(cast("/cast \"minor healing w\"") == 6902u);         // ... quoted: the whole run, any case
    CHECK(cast("/cast \"=Minor Healing Ward\"") == 6902u);     // =: the whole name
    CHECK(cast("/cast \"=minor healing\"") == 6901u);
    CHECK(cast("/cast \"Healing\"") == 0u);                    // not the start of either name
    const auto said = rig.chat();
    CHECK(std::any_of(said.begin(), said.end(), [](const ChatEvent& e) {
        return e.text == "You do not seem to have that spell memorized.";
    }));
    CHECK(cast("/cast \"=Minor\"") == 0u);                     // =: no whole name is "Minor"
}

TEST_CASE("CastSpell over the live adapter: SPA 129 range focus from a worn item lets a cast past Range go out") {
    // A detrimental single-target nuke with Range 100 (cleric level 1), and a 5% range focus (SPA 129) on an
    // earring: GetFocusRangeModifier gives 100 x 5 x 0.01 = 5, so the reach is 105 (under the 5 x Range cap).
    std::uint32_t spell_id = 6810;
    SUBCASE("stock spell IDs") {}
    SUBCASE("spell IDs above 16 bits") { spell_id = 106810; }
    const auto focus_id = static_cast<std::int32_t>(spell_id + 1);
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, std::to_string(spell_id)}, {1, "Range Bolt"}, {9, "100"}, {13, "1000"}, {20, "-10"},
                                     {83, "0"}, {86, "0"}, {98, "5"}, {105, "1"}, {213, "1"}, {214, "1"}}) +
                         "\n" + spell_line({{0, std::to_string(focus_id)}, {1, "Range Focus"}, {20, "5"}, {83, "1"}, {86, "129"}})) ==
            2);
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2; // a cleric: pure melee classes get no focus
    Rig rig(cfg);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(table);
    REQUIRE(conn.profile()->class_ == 2);

    auto& world = A::world(conn);
    const std::uint32_t me = world.player_id;
    constexpr std::uint32_t kTarget = 101; // a_rat001
    REQUIRE(world.spawns.count(kTarget) == 1);
    REQUIRE(world.spawns.at(kTarget).is_npc);

    const auto casts = [&] { return MockEqServer::count(rig.server.zone_log, Op::CastSpell); };
    // Places the target `distance` units from the player along one axis and clicks gem 1 (CastSpell runs at once).
    auto cast_at = [&](float distance) {
        auto& sp = A::spells(conn);
        sp.casting = {};
        sp.pending = 0;
        sp.gems[0].spell = spell_id;
        sp.gems[0].ready = 0;
        sp.recovery_ready = 0;
        const glm::vec3 here = A::position(conn);
        if (world.spawns.count(me)) world.spawns.at(me).position = here;
        world.spawns.at(kTarget).position = here + glm::vec3(distance, 0.0f, 0.0f);
        world.target_id = kTarget;
        rig.chat();
        conn.cast_gem(0);
    };

    rig.server.zone_log.clear();
    // No focus: 101 is past Range 100, refused locally.
    cast_at(101.0f);
    CHECK_FALSE(A::spells(conn).casting.casting());
    rig.run_for(std::chrono::milliseconds(50));
    CHECK(casts() == 0);

    // The earring in ear slot 1: the reach is 105.
    Item ear = make_item(2001, "Range Earring", 1);
    ear.effects[kEffectFocus].effect = focus_id;
    REQUIRE(A::inventory(conn).put(ItemSlot::possessions(1), ear));

    // 106 is still past 105 (the bonus is the focus's 5, not the cap's 400).
    cast_at(106.0f);
    CHECK_FALSE(A::spells(conn).casting.casting());
    rig.run_for(std::chrono::milliseconds(50));
    CHECK(casts() == 0);

    // 101 is now in reach: the cast starts and OP_CastSpell goes out for the spell on the target.
    cast_at(101.0f);
    CHECK(A::spells(conn).casting.spell == spell_id);
    REQUIRE(rig.until([&] { return casts() == 1; }));
    const AppPacket* sent = nullptr;
    for (const auto& p : rig.server.zone_log)
        if (from_wire(p.opcode) == Op::CastSpell) sent = &p;
    REQUIRE(sent);
    auto packet = decode_cast_spell(*sent);
    REQUIRE(packet);
    CHECK(packet->spell_id == spell_id);
    CHECK(packet->spell_crc == table->spell_crc(spell_id));
    CHECK(packet->target_id == kTarget);
}

TEST_CASE("Click casting checks a living roster member and follows the spell across gems") {
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    auto cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2;
    Rig rig(cfg, options);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    constexpr std::uint32_t kHeal = 106820, kFriend = 502;
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "106820"}, {1, "Click Heal"}, {9, "100"}, {13, "1000"}, {83, "1"},
                                     {98, "5"}, {105, "1"}, {122, "3"}, {213, "1"}, {214, "1"}}) + "\n" +
                         spell_line({{0, "6821"}, {1, "Range Focus"}, {20, "5"}, {83, "1"}, {86, "129"}}) + "\n" +
                         spell_line({{0, "6822"}, {1, "Detrimental"}, {83, "0"}, {98, "5"}}) + "\n" +
                         spell_line({{0, "6823"}, {1, "Self Only"}, {83, "1"}, {98, "6"}})) == 4);
    conn.set_spell_table_for_test(table);
    auto& world = A::world(conn);
    world.target_id = 101;
    auto& member = world.spawns[kFriend];
    member.id = kFriend;
    member.name = "Willow";
    member.incarnation = 81;
    member.position = A::position(conn) + glm::vec3(50, 0, 150); // the cast uses horizontal distance
    auto& group = A::group(conn);
    auto& raid = A::raid(conn);
    auto& spells = A::spells(conn);
    spells.gems[0].spell = kHeal;
    spells.gems[0].ready = 0;
    spells.recovery_ready = 0;
    REQUIRE(group.add(member.name, 50, false, ""));
    const auto pressed = conn.click_cast_member(false, "Willow", kHeal, 0, false);
    REQUIRE(pressed.reason.empty());
    CHECK(pressed.gem == 0);
    CHECK(pressed.distance == doctest::Approx(50));
    CHECK(pressed.spawn_id == kFriend);
    CHECK(pressed.incarnation == 81);
    CHECK(world.target_id == 101);
    CHECK_FALSE(spells.casting.casting());
    const auto click = [&](bool from_raid = false) {
        return conn.click_cast_member(from_raid, "Willow", kHeal, pressed.spawn_id, true, pressed.incarnation);
    };
    const auto count = [&](Op op) { return MockEqServer::count(rig.server.zone_log, op); };
    rig.server.zone_log.clear();
    const auto check_cast = [&](bool from_raid, std::uint32_t gem) {
        const auto result = click(from_raid);
        REQUIRE(result.reason.empty());
        CHECK(world.target_id == kFriend);
        CHECK(spells.casting.target == kFriend);
        CHECK_FALSE(click(from_raid).reason.empty());
        REQUIRE(rig.until([&] { return count(Op::CastSpell) >= 1; }));
        CHECK(count(Op::CastSpell) == 1);
        CHECK(count(Op::TargetMouse) == 1);
        for (const auto& p : rig.server.zone_log) {
            if (from_wire(p.opcode) != Op::CastSpell) continue;
            const auto packet = decode_cast_spell(p);
            REQUIRE(packet);
            CHECK(packet->target_id == kFriend);
            CHECK(packet->spell_id == kHeal);
            CHECK(packet->slot == gem);
        }
    };
    SUBCASE("a group's own player row is valid only while on its roster") {
        const auto* me = world.player();
        REQUIRE(me);
        CHECK_FALSE(conn.click_cast_member(false, me->name, kHeal, 0, false).reason.empty());
        REQUIRE(group.add(me->name, 50, false, ""));
        const auto self = conn.click_cast_member(false, me->name, kHeal, 0, false);
        REQUIRE(self.reason.empty());
        CHECK(self.spawn_id == world.player_id);
        CHECK(self.distance == 0);
        REQUIRE(conn.click_cast_member(false, me->name, kHeal, self.spawn_id, true, self.incarnation).reason.empty());
        REQUIRE(rig.until([&] { return count(Op::CastSpell) == 1; }));
        for (const auto& p : rig.server.zone_log) {
            if (from_wire(p.opcode) != Op::CastSpell) continue;
            const auto packet = decode_cast_spell(p);
            REQUIRE(packet);
            CHECK(packet->target_id == world.player_id);
        }
    }
    SUBCASE("the binding follows the usable gem, including a focused cast past base range") {
        spells.gems[0].spell = 6823;
        CHECK_FALSE(click().reason.empty());
        spells.gems[3].spell = kHeal;
        spells.gems[3].ready = 0;
        member.position = A::position(conn) + glm::vec3(101, 0, 0);
        CHECK(click().reason == "Out of range");
        CHECK(world.target_id == 101);
        Item ear = make_item(2001, "Range Earring", 1);
        ear.effects[kEffectFocus].effect = 6821;
        REQUIRE(A::inventory(conn).put(ItemSlot::possessions(1), ear));
        auto preview = conn.click_cast_member(false, "Willow", kHeal, 0, false);
        CHECK(preview.range == doctest::Approx(105));
        CHECK(preview.gem == 3);
        CHECK(preview.reason.empty());
        check_cast(false, 3);
    }
    SUBCASE("a raid member outside the player's group") {
        group.clear();
        game::RaidMember row;
        row.name = member.name;
        REQUIRE(raid.add(row));
        raid.active = true;
        CHECK_FALSE(click().reason.empty());
        CHECK(conn.click_cast_member(true, "Willow", kHeal, 0, false).reason.empty());
        check_cast(true, 0);
    }
    SUBCASE("unavailable spells and stale rows never redirect a cast to the previous target") {
        CHECK_FALSE(conn.click_cast_member(false, "Willow", kHeal, 0, true).reason.empty());
        for (const auto id : {6822u, 6823u}) {
            spells.gems[0].spell = id;
            CHECK_FALSE(conn.click_cast_member(false, "Willow", id, kFriend, true, 81).reason.empty());
        }
        spells.gems[0].spell = kHeal;
        spells.pending = 1;
        CHECK_FALSE(click().reason.empty());
        spells.pending = 0;
        spells.gems[0].ready = 0xffffffffu;
        CHECK_FALSE(click().reason.empty());
        spells.gems[0].ready = 0;
        member.is_corpse = true;
        CHECK_FALSE(click().reason.empty());
        member.is_corpse = false;
        member.is_npc = true;
        CHECK_FALSE(click().reason.empty());
        member.is_npc = false;
        member.linkdead = true;
        CHECK_FALSE(click().reason.empty());
        member.linkdead = false;
        ++member.incarnation;
        CHECK_FALSE(click().reason.empty());
        --member.incarnation;
        group.clear();
        CHECK_FALSE(click().reason.empty());
        CHECK(world.target_id == 101);
        CHECK_FALSE(spells.casting.casting());
        conn.set_target(0); // reliable barrier after the rejected clicks
        REQUIRE(rig.until([&] { return count(Op::TargetMouse) > 0; }));
        CHECK(count(Op::TargetMouse) == 1);
        CHECK(count(Op::CastSpell) == 0);
    }
    SUBCASE("a roster change in an outgoing hook cancels the cast without locking gems") {
        auto op = Op::TargetMouse;
        SUBCASE("during targeting") {}
        SUBCASE("during the spell send") { op = Op::CastSpell; }
        const auto owner = hooks.new_owner("click casting test");
        hooks.on_packet(owner, plugin::Stream::Zone, plugin::Direction::Out, to_wire(op), [&](AppPacket&) {
            group.clear();
            return plugin::Flow::Continue;
        });
        CHECK_FALSE(click().reason.empty());
        hooks.remove(owner);
        CHECK_FALSE(group.active);
        CHECK_FALSE(spells.casting.casting());
        CHECK(spells.pending == 0);
        CHECK(spells.gems[0].ready == 0);
        CHECK(spells.recovery_ready == 0);
        conn.set_target(0);
        REQUIRE(rig.until([&] { return count(Op::TargetMouse) >= 2; }));
        CHECK(count(Op::CastSpell) == 0);
    }
}

TEST_CASE("CastSpell checks direct spawn properties and expands explicit body type sets") {
    constexpr std::uint32_t kSet = 9100;
    constexpr std::int32_t kSpell = 6810;
    const std::vector<std::uint32_t> undead_properties{1, 3};
    MockConfig cfg = MockConfig::standard();
    cfg.characters[0].class_ = 2;
    auto& spawns = cfg.zones.at(cfg.characters[0].zone_id).spawns;
    const std::uint32_t set_target = spawns[0].spawn_id;
    const std::uint32_t direct_target = spawns[1].spawn_id;
    spawns[0].properties = {kSet};
    spawns[1].properties = undead_properties;

    Rig rig(std::move(cfg));
    auto& conn = rig.conn;
    const auto resources = rig.dir.path() / "Resources";
    std::filesystem::create_directories(resources);
    {
        std::ofstream file(resources / "characterpropertysets.txt");
        file << "9100^1\n9100^3\n9100^1\n9100^8junk\n3^25\n";
        REQUIRE(file.good());
    }
    rig.game.rescan();
    conn.reload_game_files();
    REQUIRE(rig.to_zone());

    auto spells = std::make_shared<game::SpellTable>();
    REQUIRE(spells->parse(spell_line({{0, std::to_string(kSpell)}, {1, "Undead Bolt"}, {9, "100"}, {13, "1000"},
                                      {20, "-10"}, {83, "0"}, {86, "0"}, {98, "10"}, {105, "1"}, {213, "1"},
                                      {214, "1"}})) == 1);
    conn.set_spell_table_for_test(spells);

    auto& world = A::world(conn);
    REQUIRE(world.spawns.contains(set_target));
    REQUIRE(world.spawns.contains(direct_target));
    CHECK(world.spawns.at(set_target).body_type == kSet);
    CHECK(world.spawns.at(set_target).properties == std::vector<std::uint32_t>{kSet});
    CHECK(world.spawns.at(direct_target).body_type == 1);
    CHECK(world.spawns.at(direct_target).properties == undead_properties);

    const auto cast_at = [&](std::uint32_t target_id) {
        auto& state = A::spells(conn);
        state.casting = {};
        state.pending = 0;
        state.gems[0].spell = kSpell;
        state.gems[0].ready = 0;
        state.recovery_ready = 0;
        const auto here = A::position(conn);
        world.spawns.at(world.player_id).position = here;
        world.spawns.at(target_id).position = here + glm::vec3(5.0f, 0.0f, 0.0f);
        world.target_id = target_id;
        conn.cast_gem(0);
    };
    const auto sent_to = [&](std::uint32_t target_id) {
        return rig.until([&] {
            for (const auto& p : rig.server.zone_log) {
                if (!is_op(p, Op::CastSpell)) continue;
                if (auto cast = decode_cast_spell(p); cast && cast->spell_id == kSpell && cast->target_id == target_id)
                    return true;
            }
            return false;
        });
    };

    cast_at(set_target);
    CHECK_FALSE(A::spells(conn).casting.casting());

    cast_at(direct_target);
    REQUIRE(sent_to(direct_target));

    ByteWriter update;
    update.le(set_target);
    update.le(kSet);
    rig.server.zone.send_reliable(make_packet(Op::SetBodyType, std::move(update)));
    REQUIRE(rig.until([&] { return world.spawns.at(set_target).properties == undead_properties; }));
    // As for a spawn record, the body type is the list's first entry.
    CHECK(world.spawns.at(set_target).body_type == 1);
    CHECK(MockEqServer::count(rig.server.zone_log, Op::CastSpell) == 1);
    cast_at(set_target);
    REQUIRE(sent_to(set_target));

    // An unknown set clears the list (0x8cfd90), so the undead-only spell is refused again.
    ByteWriter unknown;
    unknown.le(set_target);
    unknown.le(std::uint32_t{9999});
    rig.server.zone.send_reliable(make_packet(Op::SetBodyType, std::move(unknown)));
    REQUIRE(rig.until([&] { return world.spawns.at(set_target).properties.empty(); }));
    CHECK(world.spawns.at(set_target).body_type == 0);
    CHECK_FALSE(world.spawns.at(set_target).has_property(0));
    cast_at(set_target);
    CHECK_FALSE(A::spells(conn).casting.casting());
    CHECK(MockEqServer::count(rig.server.zone_log, Op::CastSpell) == 2);
}

TEST_CASE("SetBodyType without CharacterPropertySets.txt keeps the set ID as the property") {
    Rig rig;
    REQUIRE(rig.to_zone());
    auto& world = A::world(rig.conn);
    std::uint32_t target = 0;
    for (const auto& [id, spawn] : world.spawns)
        if (id != world.player_id) { target = id; break; }
    REQUIRE(target != 0);
    ByteWriter update;
    update.le(target);
    update.le(std::uint32_t{9100});
    rig.server.zone.send_reliable(make_packet(Op::SetBodyType, std::move(update)));
    REQUIRE(rig.until([&] { return world.spawns.at(target).properties == std::vector<std::uint32_t>{9100}; }));
    CHECK(world.spawns.at(target).body_type == 9100);
    CHECK(world.spawns.at(target).has_property(9100));
}
