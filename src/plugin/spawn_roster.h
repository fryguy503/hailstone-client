#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "core/process_serial.h"
#include "net/game_connection.h"

namespace hailstone::plugin {

// Each script or compiled plugin owns its cursor generation. Cache only membership,
// so movement between calls is visible without sorting the zone again.
class SpawnRoster {
public:
    void refresh(const net::GameConnection& connection) {
        const auto& world = connection.world();
        const auto context = connection.interaction_context();
        if (generation_ && context_ == context && serial_ == world.spawn_set_serial &&
            ids_.size() == world.spawns.size()) return;
        generation_ = 0;
        ids_.clear();
        ids_.reserve(world.spawns.size());
        for (const auto& entry : world.spawns) ids_.push_back(entry.first);
        std::sort(ids_.begin(), ids_.end());
        context_ = context;
        serial_ = world.spawn_set_serial;
        generation_ = core::next_process_identity();
    }

    std::uint64_t generation() const { return generation_; }
    void invalidate() { generation_ = 0; }
    std::size_t total() const { return ids_.size() - (!ids_.empty() && !ids_.front() ? 1u : 0u); }

    std::span<const std::uint32_t> page(std::uint32_t after, std::size_t limit) const {
        const auto first = std::upper_bound(ids_.begin(), ids_.end(), after);
        return {first, std::min(limit, static_cast<std::size_t>(ids_.end() - first))};
    }

private:
    std::vector<std::uint32_t> ids_;
    std::uint64_t context_ = 0, serial_ = 0, generation_ = 0;
};

} // namespace hailstone::plugin
