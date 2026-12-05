#pragma once

#include <algorithm>

namespace hailstone::app {

inline constexpr int kMinUiRefreshFps = 15;
inline constexpr int kMaxUiRefreshFps = 120;
inline constexpr int kDefaultUiRefreshFps = 30;
// ui.skip_unchanged_refreshes: whether a cached HUD skips a routine refresh that would show nothing new (docs/dev-ui.md
// "Kept windows"). Off, every refresh of the rate paints, as before refreshes could be skipped, and keeps the Lua
// windows whose inputs did not change; on, it may also not paint at all. Off by default until measured on its own.
inline constexpr bool kDefaultSkipUnchangedRefreshes = false;

// A saved zero disables the cap. Recover from invalid negative values with the default.
inline constexpr int normalize_ui_refresh_fps(int value) {
    if (value < 0) return kDefaultUiRefreshFps;
    if (value == 0) return 0;
    return std::clamp(value, kMinUiRefreshFps, kMaxUiRefreshFps);
}

} // namespace hailstone::app
