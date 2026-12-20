// playprobe's bazaar and merchant choices (tools/market_probe_checks.h): the trader stall it stands on for --trader
// (the client begins trader mode only on one), and whether a merchant's consider answer lets it deal with us (--shop
// any skips one that would refuse).
#include <doctest/doctest.h>

#include <vector>

#include "../tools/market_probe_checks.h"

using namespace hailstone;

namespace {
game::Door door(std::uint8_t id, std::uint8_t type, float server_x, float server_y, float z, bool visible = true) {
    game::Door d;
    d.id = id;
    d.type = type;
    d.x = server_x; // the record's x and y (world_position swaps them)
    d.y = server_y;
    d.z = z;
    d.visible = visible;
    return d;
}
} // namespace

TEST_CASE("market probe: the nearest visible trader stall, and standing on it") {
    const std::vector<game::Door> doors{
        door(1, 0x9a, 0.0f, 0.0f, 0.0f),           // a bazaar switch that is no stall
        door(2, 0x99, 100.0f, 0.0f, 2.0f),
        door(3, 0x9b, 40.0f, 0.0f, 2.0f),
        door(4, 0x99, 10.0f, 0.0f, 2.0f, false),   // invisible
    };
    const glm::vec3 at = doors[0].world_position();
    const auto pick = probe::nearest_trader_stall(doors, at);
    REQUIRE(pick);
    CHECK(doors[*pick].id == 3);
    CHECK_FALSE(probe::nearest_trader_stall(std::vector<game::Door>{door(1, 0x9a, 0, 0, 0)}, at));
    CHECK_FALSE(probe::nearest_trader_stall(std::vector<game::Door>{}, at));

    const auto& stall = doors[2];
    const glm::vec3 on = stall.world_position();
    CHECK(probe::on_trader_stall(stall, on));
    CHECK(probe::on_trader_stall(stall, on + glm::vec3(2.0f, 2.0f, 1.0f)));
    CHECK_FALSE(probe::on_trader_stall(stall, on + glm::vec3(3.0f, 3.0f, 0.0f)));
    CHECK_FALSE(probe::on_trader_stall(stall, on + glm::vec3(0.0f, 0.0f, 20.0f)));
}

TEST_CASE("market probe: a merchant deals unless its consider says dubious or worse") {
    // EQEmu's consider answer swaps 6 <-> 9 and 7 <-> 8: the refused levels 7, 8, 9 arrive as 8, 7, 6.
    for (std::uint32_t f : {1u, 2u, 3u, 4u, 5u, 9u}) CHECK(probe::merchant_deals(f));
    for (std::uint32_t f : {0u, 6u, 7u, 8u, 10u}) CHECK_FALSE(probe::merchant_deals(f));
}
