#pragma once

#include <algorithm>

namespace hailstone::app {

inline constexpr int kMinUiRefreshFps = 15;
inline constexpr int kMaxUiRefreshFps = 120;
inline constexpr int kDefaultUiRefreshFps = 30;

// A saved zero disables the cap. Recover from invalid negative values with the default.
inline constexpr int normalize_ui_refresh_fps(int value) {
    if (value < 0) return kDefaultUiRefreshFps;
    if (value == 0) return 0;
    return std::clamp(value, kMinUiRefreshFps, kMaxUiRefreshFps);
}

} // namespace hailstone::app
