// A feign death spell (SPA 74: Imitate Death, Death Peace) landing on the player, against the mock EQEmu:
// CharacterZoneClient_StopCastAndFeignDeath @0x433b80 ends the bard twist, stops the cast and lies the player down
// (ChangePosition(0x73): OP_SpawnAppearance {me, 14, 115}). EQEmu's SE_FeignDeath sends no appearance itself.

#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "assets/regions.h"
#include "game/collision.h"
#include "game/hit_landing.h"
#include "game/spells.h"
#include "mock_server/harness.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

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

std::vector<SpawnAppearance> appearances(const MockEqServer& server) {
    std::vector<SpawnAppearance> out;
    for (const auto& p : server.zone_log)
        if (from_wire(p.opcode) == Op::SpawnAppearance)
            if (auto a = decode_spawn_appearance(p)) out.push_back(*a);
    return out;
}

Action spell_on(std::uint32_t me, std::uint32_t spell) {
    Action a;
    a.target = static_cast<std::uint16_t>(me);
    a.source = static_cast<std::uint16_t>(me);
    a.type = 231;
    a.spell_id = spell;
    a.spell_level = 10;
    a.effect_flag = 4;
    return a;
}

} // namespace

TEST_CASE("A feign death spell landing on the player lies them down and stops auto attack") {
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "400"}, {1, "Imitation"}, {20, "100"}, {86, "74"}, {83, "1"}}) + "\n" +
                         spell_line({{0, "401"}, {1, "Plain"}, {20, "5"}, {86, "0"}, {83, "1"}})) == 2);
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(table);
    const std::uint32_t me = conn.world().player_id;
    REQUIRE(conn.player_status().stand_state == kStandStanding);
    conn.set_auto_attack(true);
    REQUIRE(conn.auto_attack());

    // A spell without SPA 74 leaves the player standing.
    conn.receive_zone_packet_for_test(encode(spell_on(me, 401)));
    CHECK(conn.player_status().stand_state == kStandStanding);
    CHECK(conn.auto_attack());

    rig.server.zone_log.clear();
    conn.receive_zone_packet_for_test(encode(spell_on(me, 400)));
    CHECK(conn.player_status().stand_state == kStandLying);
    CHECK(conn.world().spawns.at(me).stand_state == kStandLying);
    CHECK_FALSE(conn.auto_attack());
    REQUIRE(rig.until([&] { return !appearances(rig.server).empty(); }));
    const SpawnAppearance a = appearances(rig.server).back();
    CHECK(a.spawn_id == me);
    CHECK(a.type == kAppearanceAnimation);
    CHECK(a.parameter == kStandLying);

    // Landing again while lying sends nothing more (the same state).
    const std::size_t sent = appearances(rig.server).size();
    conn.receive_zone_packet_for_test(encode(spell_on(me, 400)));
    rig.run_for(std::chrono::milliseconds(30));
    CHECK(appearances(rig.server).size() == sent);
}

TEST_CASE("Directional shadow step moves the body once and reports its final pose to the zone") {
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, "402"}, {1, "Directional"}, {20, "6"}, {86, "379"}, {83, "1"}})) == 1);
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(table);
    const auto me = conn.world().player_id;
    const float height = conn.world().spawns.at(me).heights.avatar_height;
    REQUIRE(height > 0.0f);
    const auto mesh = game::CollisionMesh::from_triangles({
        game::CollisionTriangle::make({100, -100, 0}, {-100, -100, 0}, {-100, 200, 0}, 0)});
    const assets::ZoneRegions regions;
    conn.set_shadow_step_world([&](game::ShadowStepWorld& world) {
        world.mesh = &mesh;
        world.regions = &regions;
    });
    conn.set_player_motion({0, 0, height}, 128.0f, glm::vec3(0.0f), false);
    auto action = spell_on(me, 402);
    action.effect_flag = 0;
    conn.receive_zone_packet_for_test(encode(action));
    REQUIRE_FALSE(conn.take_server_motion_correction());
    rig.server.client_updates.clear();
    action.effect_flag = 4;
    conn.receive_zone_packet_for_test(encode(action));
    auto move = conn.take_server_motion_correction();
    REQUIRE(move);
    REQUIRE(move->position);
    CHECK_FALSE(move->settle_on_ground);
    CHECK(move->position->x == doctest::Approx(0.0f));
    CHECK(move->position->y == doctest::Approx(6.0f));
    CHECK(move->position->z == doctest::Approx(height).epsilon(0.002));
    CHECK(conn.world().spawns.at(me).position == *move->position);
    CHECK_FALSE(conn.take_server_motion_correction());
    REQUIRE(rig.until([&] {
        for (const auto& update : rig.server.client_updates)
            if (update.spawn_id == me && update.motion.x == 6.0f && update.motion.y == 0.0f) return true;
        return false;
    }));
}
