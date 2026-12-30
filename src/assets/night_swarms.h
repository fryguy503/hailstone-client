#pragma once

// Where fireflies and will-o-wisps gather over a zone's grass at night (docs/graphics.md "Fireflies and wisps"):
// Hailstone's own, not the original's. Each swarm hangs over a plant of the flora, so none is over a road, water or a
// floor, and stands in the same place at every visit. render/night_life.h moves and lights them.

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets {

struct FloraInstance;

enum class NightKind : std::uint8_t { Firefly, Wisp };

// A rules file's `fireflies` and `wisps` lines (assets/zone_flora.h).
struct NightLifeRules {
    float fireflies = 0.0f, wisps = 0.0f; // swarms on 128 x 128 units of grass, on average
    glm::vec3 firefly_color{0.78f, 1.0f, 0.25f}, wisp_color{0.45f, 0.75f, 1.0f}; // display values
    bool empty() const { return fireflies <= 0.0f && wisps <= 0.0f; }
};

struct NightSwarm {
    glm::vec3 position{0.0f}; // the foot of the plant it hangs over
    glm::vec2 slope{0.0f};    // the ground's there (dz/dx, dz/dy)
    std::uint32_t seed = 0;   // its members' places, ways and flashes
    NightKind kind = NightKind::Firefly;
    // The least amount (display.night_life, 1 the rules' own number of swarms) it is there at: 0 .. kMaxNightAmount.
    float from = 0.0f;
};

// The most swarms a rules line may ask for.
inline constexpr float kMaxNightSwarms = 16.0f;
// Swarms are placed for this many times the rules' number, so the slider can show more of them without the grass growing
// again; NightSwarm::from says which show at an amount.
inline constexpr float kMaxNightAmount = 2.0f;
// The ground is cut into squares, one swarm of a kind in each at kMaxNightAmount, so the swarms stand apart instead of in
// clumps. A swarm's spot is somewhere in this much of its square's middle: less looks like a grid, more lets two
// neighbours' swarms meet.
inline constexpr float kNightSwarmStray = 0.6f;
// A swarm hangs over the plant nearest its spot, if one stands within this many units of it.
inline constexpr float kNightSwarmSearch = 8.0f;
// Not over a lawn patch thinner than this (FloraInstance::cover): the frayed edge of a path.
inline constexpr float kNightSwarmCover = 0.9f;

// A well mixed 32-bit value of `v`.
std::uint32_t night_hash(std::uint32_t v);

// The swarms over `plants` for every amount up to kMaxNightAmount, a tile's with its corner at `corner` and `size` units a
// side, appended to `out`. The same plants give the same swarms, and a plant that goes moves no swarm but one that hung
// over it.
void place_night_swarms(std::span<const FloraInstance> plants, glm::vec2 corner, float size,
                        const NightLifeRules& rules, std::vector<NightSwarm>& out);

} // namespace hailstone::assets
