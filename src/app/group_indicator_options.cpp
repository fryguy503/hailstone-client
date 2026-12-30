#include "app/group_indicator_options.h"

#include <algorithm>
#include <string>

namespace hailstone::app {
namespace {

using Options = GroupIndicatorOptions;

struct Switch {
    std::string_view key;
    bool Options::*field;
};
constexpr Switch switches[] = {
    {"group_indicators", &Options::enabled},
    {"group_indicator_all", &Options::all},
    {"group_indicator_name", &Options::name},
    {"group_indicator_elevation", &Options::elevation},
    {"group_indicator_numbers", &Options::numbers},
    {"group_indicator_compact", &Options::compact},
    {"group_indicator_rear", &Options::rear},
    {"group_indicator_distance", &Options::distance},
    {"group_indicator_health", &Options::health},
    {"group_indicator_background", &Options::background},
};

struct Setting {
    std::string_view key;
    int Options::*field;
    int low;
    int high;

    int checked(int value) const {
        // The colour picker uses -1 for reset. Invalid RGB values in a hand-edited file also get the default.
        if (key.starts_with("group_indicator_color_") && (value < low || value > high)) return Options{}.*field;
        return std::clamp(value, low, high);
    }
};
constexpr Setting settings[] = {
    {"group_indicator_placement", &Options::placement, Options::Automatic, Options::Bottom},
    {"group_indicator_shape", &Options::shape, Options::Arrow, Options::Triangle},
    {"group_indicator_size", &Options::size, 60, 180},
    {"group_indicator_height", &Options::height, 0, 30},
    {"group_indicator_inset", &Options::inset, 4, 80},
    {"group_indicator_opacity", &Options::opacity, 20, 100},
    {"group_indicator_fade", &Options::fade, 0, 2000},
    {"group_indicator_fade_span", &Options::fade_span, 10, 1000},
    {"group_indicator_fade_min", &Options::fade_min, 0, 100},
    {"group_indicator_color_above", &Options::color_above, 0, 0xffffff},
    {"group_indicator_color_level", &Options::color_level, 0, 0xffffff},
    {"group_indicator_color_below", &Options::color_below, 0, 0xffffff},
    {"group_indicator_color_text", &Options::color_text, 0, 0xffffff},
    {"group_indicator_color_panel", &Options::color_panel, 0, 0xffffff},
};

std::string display_key(std::string_view key) {
    return std::string("display.").append(key);
}

} // namespace

GroupIndicatorOptions GroupIndicatorOptions::load(const Config& config) {
    GroupIndicatorOptions out;
    for (const auto& s : switches)
        out.*s.field = config.get_bool(display_key(s.key), out.*s.field);
    for (const auto& s : settings)
        out.*s.field = s.checked(config.get_int(display_key(s.key), out.*s.field));
    return out;
}

std::optional<int> GroupIndicatorOptions::option(std::string_view key) const {
    if (!key.starts_with("group_indicator")) return std::nullopt;
    for (const auto& s : switches)
        if (s.key == key) return this->*s.field ? 1 : 0;
    for (const auto& s : settings)
        if (s.key == key) return this->*s.field;
    return std::nullopt;
}

bool GroupIndicatorOptions::set(Config& config, std::string_view key, int value) {
    if (!key.starts_with("group_indicator")) return false;
    for (const auto& s : switches) {
        if (s.key != key) continue;
        this->*s.field = value != 0;
        config.set_bool(display_key(key), this->*s.field);
        return true;
    }
    for (const auto& s : settings) {
        if (s.key != key) continue;
        this->*s.field = s.checked(value);
        config.set_int(display_key(key), this->*s.field);
        return true;
    }
    return false;
}

float GroupIndicatorOptions::alpha(float range) const {
    const float base = static_cast<float>(opacity) * 0.01f;
    if (fade == 0) return base;
    const float t = std::clamp((range - static_cast<float>(fade)) / static_cast<float>(fade_span), 0.0f, 1.0f);
    return base * (1.0f - t * (1.0f - static_cast<float>(fade_min) * 0.01f));
}

} // namespace hailstone::app
