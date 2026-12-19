#pragma once

#include <optional>

namespace hailstone {

// The stock UCS minimum is four attempts per minute, including the player's chat.
// A server extension can recommend its own allowance only for an unlocked default.
inline constexpr int kDefaultAddonUcsPerMinute = 3;
inline constexpr int kMaxAddonUcsPerMinute = 1000;

constexpr int normalized_addon_ucs_per_minute(int value) {
    return value >= 0 && value <= kMaxAddonUcsPerMinute ? value : kDefaultAddonUcsPerMinute;
}

struct AddonUcsSettings {
    std::optional<int> per_minute; // absent means automatic. Even an explicit 3 is a player decision.
    bool locked = false;

    int limit() const { return normalized_addon_ucs_per_minute(per_minute.value_or(kDefaultAddonUcsPerMinute)); }
    bool accepts_override() const { return !locked && !per_minute; }
    void use_default(bool on) {
        if (on) per_minute.reset();
        else per_minute = limit();
    }
};

} // namespace hailstone
