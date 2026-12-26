#pragma once

// The minimum text size (game/accessibility.h min_text_size; docs/dev-ui.md "Accessibility"): no UI text drawn smaller
// than the floor, in ImGui's pixels (the points times the display scale). ImGui has no hook for it, so it is held at
// the places text gets its size:
//   - the UI font and the name plates' font are built no smaller (ImGuiLayer::build_fonts);
//   - the Lua bridge's ui.PushFont, ui.PushChatFont and ui.SetWindowFontScale raise a size below it, and ui.DrawText's
//     explicit size (ui/lua/lua_imgui.cpp);
//   - the C++ windows' own font pushes (app/chat_tab_bar.cpp) pass their size through floor_text_px.
//   - the map scales fonts in original map units, then applies the floor in screen pixels to drawing and measurement.
// Text may then be larger than a window's layout planned for.

#include <algorithm>

namespace hailstone::ui {

// `px` raised to `floor_px` (0 or less: no floor).
inline float floor_text_px(float px, float floor_px) { return floor_px > 0.0f ? std::max(px, floor_px) : px; }

// The multiplier that brings text now `size_px` tall (drawn with multiplier `scale`) up to `floor_px`; `scale` as it
// is when the text is already big enough, there is no floor, or the size is not known (0).
inline float floor_text_scale(float size_px, float scale, float floor_px) {
    if (floor_px <= 0.0f || size_px <= 0.0f || size_px >= floor_px) return scale;
    return scale * floor_px / size_px;
}

// The floor in force, in ImGui pixels (ImGuiLayer::set_min_text_size times the display scale); 0 none. The setter is
// ImGuiLayer's (and the tests', which have no layer).
float text_floor_px();
void set_text_floor_px(float px);

// The Font Size option (ui.font_size, docs/dev-ui.md "Font size"): a percent of the fonts' own sizes, 100 when 0 or
// absent, else held to 75..200.
inline constexpr int kFontSizeDefault = 100, kFontSizeLow = 75, kFontSizeHigh = 200;
inline int clamp_font_size_percent(int percent) {
    return percent == 0 ? kFontSizeDefault : std::clamp(percent, kFontSizeLow, kFontSizeHigh);
}
// The multiplier in force (ImGuiLayer::set_text_scale; 1 none). The fonts are built at it (build_ui_fonts), so a size
// taken from a font or ImGui::GetFontSize has it already; only a fixed design size (ui.PushFont's px, a chat font's
// number) is multiplied by it, once. The setter is ImGuiLayer's and the font build's (and the tests').
float text_scale();
void set_ui_text_scale(float scale);

} // namespace hailstone::ui
