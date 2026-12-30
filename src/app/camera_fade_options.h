#pragma once

#include <algorithm>
#include <optional>
#include <string_view>

#include "core/config.h"
#include "render/camera_fade.h"

namespace hailstone::app {

// The two Options pages and the character's Graphics profile share these camera settings.
struct CameraFadeSwitch {
    std::string_view option;
    std::string_view key;
    bool render::CameraFadeSettings::*field;
};
inline constexpr CameraFadeSwitch kCameraFadeSwitches[] = {
    {"camera_fade_enabled", "camera.fade_enabled", &render::CameraFadeSettings::enabled},
    {"camera_fade_equipment", "camera.fade_equipment", &render::CameraFadeSettings::equipment},
    {"camera_fade_self", "camera.fade_self", &render::CameraFadeSettings::self},
    {"camera_fade_allies", "camera.fade_allies", &render::CameraFadeSettings::allies},
    {"camera_fade_pets", "camera.fade_pets", &render::CameraFadeSettings::pets},
};
inline constexpr int kCameraFadeMinimumLow = 5, kCameraFadeMinimumHigh = 80;

inline render::CameraFadeSettings load_camera_fade_settings(const Config& config) {
    render::CameraFadeSettings settings;
    for (const auto& item : kCameraFadeSwitches)
        settings.*item.field = config.get_bool(item.key, settings.*item.field);
    settings.minimum = std::clamp(config.get_int("camera.fade_minimum", settings.minimum),
                                  kCameraFadeMinimumLow, kCameraFadeMinimumHigh);
    return settings;
}

inline std::optional<int> camera_fade_option(const render::CameraFadeSettings& settings, std::string_view name) {
    if (!name.starts_with("camera_fade_")) return std::nullopt;
    if (name == "camera_fade_minimum") return settings.minimum;
    for (const auto& item : kCameraFadeSwitches)
        if (item.option == name) return settings.*item.field ? 1 : 0;
    return std::nullopt;
}

inline bool set_camera_fade_option(render::CameraFadeSettings& settings, Config& config, std::string_view name, int value) {
    if (!name.starts_with("camera_fade_")) return false;
    if (name == "camera_fade_minimum") {
        settings.minimum = std::clamp(value, kCameraFadeMinimumLow, kCameraFadeMinimumHigh);
        config.set_int("camera.fade_minimum", settings.minimum);
        return true;
    }
    for (const auto& item : kCameraFadeSwitches) {
        if (item.option != name) continue;
        settings.*item.field = value != 0;
        config.set_bool(item.key, settings.*item.field);
        return true;
    }
    return false;
}

} // namespace hailstone::app
