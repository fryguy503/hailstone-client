#pragma once

// Hailstone's Light Tweaks presets (the Options window's Lighting page; docs/graphics.md "Light tweaks"): one choice
// that sets the modern lighting's darkness and light sliders together. "Default" is each slider's default; a preset
// is a row of kLightTweakPresets, so a new one is one line here. The sliders that match no preset show as Custom.

#include <array>
#include <charconv>
#include <cstddef>
#include <string_view>

namespace hailstone::app {

enum class DebugCarriedLight { Above, Even, Old };

inline bool parse_carried_light(std::string_view args, DebugCarriedLight& mode, int& share_percent) {
    auto next_mode = mode;
    auto next = [&args]() {
        const auto first = args.find_first_not_of(" \t");
        if (first == std::string_view::npos) return std::string_view{};
        args.remove_prefix(first);
        const std::string_view w = args.substr(0, args.find_first_of(" \t"));
        args.remove_prefix(w.size());
        return w;
    };
    const std::string_view word = next(), share = next();
    if (!next().empty() || (!share.empty() && word != "above")) return false;
    if (word == "even") next_mode = DebugCarriedLight::Even;
    else if (word == "above") next_mode = DebugCarriedLight::Above;
    else if (word == "old") next_mode = DebugCarriedLight::Old;
    else if (!word.empty()) return false;
    if (!share.empty()) {
        int value = -1;
        const auto r = std::from_chars(share.data(), share.data() + share.size(), value);
        if (r.ec != std::errc{} || r.ptr != share.data() + share.size() || value < 0 || value > 100)
            return false;
        share_percent = value;
    }
    mode = next_mode;
    return true;
}

// The sliders a preset sets, as the display.* keys save them (percent, or units for the distance).
struct LightTweaks {
    int ambient_light = 100;          // display.ambient_light
    int baked_lamp_light = 100;       // display.baked_lamp_light
    int lamp_light_distance = 600;    // display.lamp_light_distance (render::kLampLightDistance)
    int carried_light = 100;          // display.carried_light
    int carried_light_reach = 100;    // display.carried_light_reach
    int carried_light_stacking = 0;   // display.carried_light_stacking: the brightest carried light alone
    int infravision_strength = 100;   // display.infravision_strength
    int ultravision_strength = 100;   // display.ultravision_strength
    bool operator==(const LightTweaks&) const = default;
};

struct LightTweakPreset {
    std::string_view name;
    LightTweaks values;
};

// The presets, in the dropdown's order; the first is the defaults.
inline constexpr std::array<LightTweakPreset, 2> kLightTweakPresets{{
    {"Default", LightTweaks{}},
    {"True Dark", LightTweaks{40, 300, 700, 90, 80, 0, 10, 10}},
}};

// The dropdown's entry for `values`: the first preset they match, else kLightTweakPresets.size() (Custom).
inline std::size_t light_tweak_preset(const LightTweaks& values) {
    for (std::size_t i = 0; i < kLightTweakPresets.size(); ++i)
        if (kLightTweakPresets[i].values == values) return i;
    return kLightTweakPresets.size();
}

} // namespace hailstone::app
