// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Fryguy
#pragma once

#include <cstdint>
#include <functional>
#include <limits>
#include <span>
#include <vector>

namespace hailstone::app::nameplates {

struct StackBounds {
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
};

struct StackPlate {
    StackBounds bounds;
    double x = 0;
    double y = 0;
    double depth = std::numeric_limits<double>::infinity();
    std::uint32_t id = 0;
    bool target = false;
    bool stack = true;
    bool hide = false;
    double gap = 4;
    double max_offset = 96;
    double offset_y = 0;
    bool hidden = false;
};

class StackWorkspace {
public:
    // Targets and opt-out plates stay at their anchors. Preserve input order.
    void place(std::span<StackPlate>, StackBounds, const std::function<bool()>& exhausted = {});

private:
    struct Interval { double low, high; };
    std::vector<std::size_t> order_;
    std::vector<StackBounds> blockers_;
    std::vector<Interval> intervals_;

    double placed_top(const StackBounds&, double gap);
};

} // namespace hailstone::app::nameplates
