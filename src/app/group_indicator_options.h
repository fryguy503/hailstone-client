#pragma once

#include <optional>
#include <string_view>

#include "core/config.h"

namespace hailstone::app {

// Hailstone's per-character display options. Keep the live values beside the other display settings so the
// world overlay can read them at camera speed without looking up strings in the configuration every frame.
struct GroupIndicatorOptions {
    bool enabled = false;
    bool all = false;
    bool name = true;
    bool elevation = true;
    bool numbers = true;
    bool compact = false;
    bool rear = true;
    bool distance = false;
    bool health = false;
    bool background = true;
    enum Placement { Automatic, Sides, TopBottom, Left, Right, Top, Bottom };
    enum Shape { Arrow, Chevron, Triangle };
    int placement = Automatic;
    int shape = Arrow;
    int size = 100;
    int height = 4; // feet within this many world units of each other count as level
    int inset = 10; // UI pixels
    int opacity = 100;
    int fade = 0; // distance to start fading, zero disables it
    int fade_span = 100;
    int fade_min = 25;
    int color_above = 0x82d2ff;
    int color_level = 0xb1efd8;
    int color_below = 0xffbd85;
    int color_text = 0xf1f7ff;
    int color_panel = 0x0e121b;

    static GroupIndicatorOptions load(const Config& config);
    std::optional<int> option(std::string_view key) const;
    bool set(Config& config, std::string_view key, int value);
    float alpha(float range) const;
};

} // namespace hailstone::app
