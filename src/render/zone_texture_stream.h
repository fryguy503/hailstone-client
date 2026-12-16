#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>

namespace hailstone::render::zone_stream {

inline constexpr unsigned kFadeSteps = 4; // per mip

// Extra detail only. The permanent tails already count in heap usage. Leave 10% for other
// renderers and transient uploads and never spend more than an eighth of the local budget.
inline std::uint64_t detail_budget(std::uint64_t budget, std::uint64_t usage, std::uint64_t resident) {
    const auto other = usage - std::min(usage, resident);
    const auto ceiling = budget - budget / 10;
    return other >= ceiling ? 0 : std::min(budget / 8, ceiling - other);
}

// Two active pools divide one allowance. The smaller character pool gives unused capacity
// above its hard cap back to scenery. With no characters the zone has the entire allowance.
inline std::uint64_t pool_share(std::uint64_t total, bool actors, bool other_active, std::uint64_t other_bytes = 0) {
    const auto character = std::min<std::uint64_t>(other_active ? total / 4 : total, 64u << 20);
    const auto share = actors ? character : other_active ? total - character : total;
    // A new pool can appear while its sibling still holds last plan's larger allowance.
    return other_active ? std::min(share, total - std::min(total, other_bytes)) : share;
}

struct Demand {
    std::uint64_t bytes = 0;
    float distance = std::numeric_limits<float>::max();
    bool resident = false;
    bool wanted = false;
    bool failed = false;

    // A wider exit band keeps the camera from cycling the same texture at a boundary.
    float priority() const { return resident ? distance * 0.8f : distance; }
};

// The caller reuses the sorted indices for the read queue. Slot order breaks ties between maps
// of one material (colour first). A large image that does not fit need not block smaller ones.
inline void select(std::span<Demand> demand, std::span<std::size_t> order, std::uint64_t budget, float range) {
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        const float x = demand[a].priority(), y = demand[b].priority();
        return x == y ? a < b : x < y;
    });
    for (auto i : order) {
        auto& item = demand[i];
        item.wanted = !item.failed && item.priority() <= range && item.bytes <= budget;
        if (item.wanted) budget -= item.bytes;
    }
}

} // namespace hailstone::render::zone_stream
