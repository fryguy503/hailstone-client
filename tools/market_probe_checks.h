#pragma once

// playprobe's bazaar and merchant choices that read no connection (tools/market_probe.h, tools/shop_probe.h), kept
// apart so tests/market_probe_checks_test.cpp can check them. Test tool code only.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include <glm/glm.hpp>

#include "game/bazaar.h"
#include "game/doors.h"

namespace hailstone::probe {

// How close (horizontally, and in height) the probe must stand to a trader stall's switch to count as on it. The
// client's own test is the floor sweep's touched switch (GameConnection::trader_start, 0x4431a0), which the headless
// probe has no collision for: it stands on the stall's own position instead.
inline constexpr float kStallReach = 3.0f;
inline constexpr float kStallHeight = 8.0f;

// The nearest visible trader stall (doors of switch type 0x99 or 0x9b, game::is_trader_stall) to `at`, world
// coordinates; nullopt when the zone has none.
inline std::optional<std::size_t> nearest_trader_stall(std::span<const game::Door> doors, const glm::vec3& at) {
    std::optional<std::size_t> best;
    float best_d = 0.0f;
    for (std::size_t i = 0; i < doors.size(); ++i) {
        const auto& d = doors[i];
        if (!d.visible || !game::is_trader_stall(d.type)) continue;
        const glm::vec3 p = d.world_position();
        const float dist = glm::length(glm::vec2(p.x - at.x, p.y - at.y));
        if (!best || dist < best_d) {
            best = i;
            best_d = dist;
        }
    }
    return best;
}

inline bool on_trader_stall(const game::Door& d, const glm::vec3& at) {
    const glm::vec3 p = d.world_position();
    return glm::length(glm::vec2(p.x - at.x, p.y - at.y)) <= kStallReach && std::fabs(p.z - at.z) <= kStallHeight;
}

// Whether a merchant whose OP_Consider answer carried `faction` will open its shop to us. EQEmu's
// Handle_OP_ShopRequest refuses at faction level 7 (dubiously) and worse (the merchant says one of the "get out of
// here" lines and the window stays shut); Handle_OP_Consider sends the level with 6 <-> 9 and 7 <-> 8 swapped (the
// RoF2 client's con order), so the refused levels 7, 8 and 9 arrive as 8, 7 and 6. 1-5 and 9 (apprehensively) deal;
// anything else is not a level.
inline bool merchant_deals(std::uint32_t faction) { return (faction >= 1 && faction <= 5) || faction == 9; }

} // namespace hailstone::probe
