#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_set>

#include <glm/glm.hpp>
#include <imgui.h>

#include "game/group.h"

namespace hailstone::app {

struct GroupIndicatorOptions;
struct UiHost;

// Borrowed from the current roster only until the immediate draw. X and Y point right and down in
// screen space. Elevation is always relative to the player, even with a detached or pitched camera.
struct GroupIndicator {
    std::string_view name;
    int key = 0;
    glm::vec2 direction{};
    float elevation = 0;
    bool behind = false;
    float range = 0;
    int hp = -1;
};

struct GroupIndicators {
    std::array<GroupIndicator, game::kGroupSlots - 1> members{};
    std::size_t count = 0;
};

GroupIndicators group_indicators(const UiHost& host, const glm::mat4& view_proj, glm::vec3 feet,
                                 std::uint32_t hidden, const std::unordered_set<std::uint32_t>& invisible,
                                 const GroupIndicatorOptions& options, game::Spawn& snapshot);
void paint_group_indicators(ImDrawList& list, const GroupIndicators& group, const GroupIndicatorOptions& options,
                            ImVec4 viewport, float scale);

} // namespace hailstone::app
