#include "assets/night_swarms.h"

#include <algorithm>
#include <cmath>

#include "assets/flora.h"

namespace hailstone::assets {

std::uint32_t night_hash(std::uint32_t v) {
    v ^= v >> 16;
    v *= 0x7feb352du;
    v ^= v >> 15;
    v *= 0x846ca68bu;
    v ^= v >> 16;
    return v;
}

namespace {

float share(std::uint32_t v) { return static_cast<float>(v >> 8) / 16777216.0f; } // 0 .. 1, 1 left out

struct Spot {
    glm::vec2 at{0.0f};
    std::uint32_t seed = 0;
    float from = 0.0f;
    float best = kNightSwarmSearch * kNightSwarmSearch;
    const FloraInstance* plant = nullptr;
};

// The order the squares of each four by four get their swarms in as the amount rises (an ordered dither's): the swarms
// there are at any amount stand evenly, at half of them on every other square like a chessboard's.
constexpr int kOrder[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

} // namespace

void place_night_swarms(std::span<const FloraInstance> plants, glm::vec2 corner, float size,
                        const NightLifeRules& rules, std::vector<NightSwarm>& out) {
    // Past the bound a square's number would not fit; written so that a NaN is turned down.
    constexpr float kFar = 1.0e7f;
    if (rules.empty() || plants.empty() || !(size > 0.0f && size < kFar) ||
        !(std::abs(corner.x) < kFar && std::abs(corner.y) < kFar))
        return;
    std::vector<Spot> spots;
    for (const NightKind kind : {NightKind::Firefly, NightKind::Wisp}) {
        const float wanted = kind == NightKind::Firefly ? rules.fireflies : rules.wisps;
        if (!(wanted > 0.0f)) continue;
        // The squares are the world's, not the tile's, so they go on evenly from one tile to the next. No smaller than a
        // 64th of the tile, whatever its size.
        const float cell = std::max(128.0f / std::sqrt(wanted * kMaxNightAmount), size / 64.0f);
        const auto square = [&](float v) { return static_cast<std::int32_t>(std::floor(v / cell)); };
        spots.clear();
        for (std::int32_t y = square(corner.y); y <= square(corner.y + size); ++y) {
            const std::uint32_t row =
                night_hash(static_cast<std::uint32_t>(y) + (kind == NightKind::Wisp ? 0x9e3779b9u : 0u));
            for (std::int32_t x = square(corner.x); x <= square(corner.x + size); ++x) {
                Spot s;
                s.seed = night_hash(static_cast<std::uint32_t>(x) ^ row);
                const glm::vec2 stray(share(night_hash(s.seed + 2u)) - 0.5f, share(night_hash(s.seed + 3u)) - 0.5f);
                s.at = (glm::vec2(static_cast<float>(x), static_cast<float>(y)) + 0.5f + stray * kNightSwarmStray) * cell;
                // A square over the tile's edge is the tile's whose ground its spot is on.
                const glm::vec2 in = s.at - corner;
                if (in.x < 0.0f || in.y < 0.0f || in.x >= size || in.y >= size) continue;
                s.from = (static_cast<float>(kOrder[y & 3][x & 3]) + share(night_hash(s.seed + 1u))) / 16.0f *
                         kMaxNightAmount;
                spots.push_back(s);
            }
        }
        if (spots.empty()) continue;
        for (const auto& p : plants) {
            if (p.cover < kNightSwarmCover) continue;
            for (auto& s : spots) {
                const glm::vec2 off = glm::vec2(p.position) - s.at;
                const float d2 = glm::dot(off, off);
                if (!(d2 < s.best)) continue;
                s.best = d2;
                s.plant = &p;
            }
        }
        for (const auto& s : spots)
            if (s.plant) out.push_back({s.plant->position, s.plant->slope, s.seed, kind, s.from});
    }
}

} // namespace hailstone::assets
