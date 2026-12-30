#include "ui/cursor_locator.h"

#include <algorithm>

#include <imgui.h>
#include <imgui_internal.h>

#include "game/accessibility.h"
#include "game/keymap.h"

namespace hailstone::ui {
namespace {

constexpr auto kDuration = std::chrono::milliseconds(1100);
constexpr ImU32 kInk = IM_COL32(10, 13, 19, 255);
constexpr ImU32 kYellow = IM_COL32(255, 226, 64, 255);

void draw_pulse(ImDrawList& list, ImVec2 pos, float scale, float size, float progress, float effects) {
    // Contract towards the hotspot and fade. At zero Screen Effects the marker stays still.
    const float remaining = 1.0f - progress;
    const float radius = 24.0f * size + (14.0f + 90.0f * remaining * remaining * effects) * scale;
    const int alpha = static_cast<int>(255.0f * std::min(1.0f, remaining * 3.0f));
    const ImU32 ink = IM_COL32(10, 13, 19, alpha);
    const ImU32 gold = IM_COL32(255, 226, 64, alpha);
    list.AddCircle(pos, radius, ink, 0, 7.0f * scale);
    list.AddCircle(pos, radius, gold, 0, 3.5f * scale);
    list.AddCircle(pos, radius - 7.0f * scale, ink, 0, 3.5f * scale);
    list.AddCircle(pos, radius - 7.0f * scale, IM_COL32(255, 255, 255, alpha), 0, 1.5f * scale);
    for (ImVec2 dir : {ImVec2(1, 0), ImVec2(-1, 0), ImVec2(0, 1), ImVec2(0, -1)}) {
        const auto point = [&](float d) {
            return ImVec2(pos.x + dir.x * (radius + d * scale), pos.y + dir.y * (radius + d * scale));
        };
        list.AddLine(point(5), point(21), ink, 7.0f * scale);
        list.AddLine(point(6), point(20), gold, 3.5f * scale);
    }
}

void draw_arrow(ImDrawList& list, ImVec2 pos, float size, bool outline) {
    // The arrow stays sharp even at triple size. The first point is the click position.
    ImVec2 arrow[] = {{0, 0}, {13, 12}, {7.6f, 12.4f}, {10.7f, 19}, {7.3f, 20.5f}, {4.3f, 14}, {0, 18}};
    for (auto& p : arrow) p = {pos.x + p.x * size, pos.y + p.y * size};
    if (outline) list.AddPolyline(arrow, 7, IM_COL32_WHITE, 4.5f * size, ImDrawFlags_Closed);
    list.AddPolyline(arrow, 7, kInk, (outline ? 2.7f : 1.6f) * size, ImDrawFlags_Closed);
    list.AddConcavePolyFilled(arrow, 7, outline ? kYellow : IM_COL32_WHITE);
}

void draw_shape(ImDrawList& list, ImVec2 pos, ImGuiMouseCursor shape, float size, bool outline) {
    if (shape == ImGuiMouseCursor_Arrow) return draw_arrow(list, pos, size, outline);

    // Keep the hand, I-beam and resize shapes. Scale their hotspots together with the atlas images.
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    ImVec2 offset, extent, fill[2], border[2];
    if (!ImFontAtlasGetMouseCursorTexData(atlas, shape, &offset, &extent, fill, border))
        return draw_arrow(list, pos, size, outline);
    const auto image = [&](const ImVec2* uv, ImU32 color, float x, float y) {
        const ImVec2 a(pos.x + (x - offset.x) * size, pos.y + (y - offset.y) * size);
        list.AddImage(atlas->TexRef, a, {a.x + extent.x * size, a.y + extent.y * size}, uv[0], uv[1], color);
    };
    if (outline) {
        image(border, IM_COL32_WHITE, -1, 0);
        image(border, IM_COL32_WHITE, 1, 0);
        image(border, IM_COL32_WHITE, 0, -1);
        image(border, IM_COL32_WHITE, 0, 1);
    }
    image(border, kInk, 0, 0);
    image(fill, outline ? kYellow : IM_COL32_WHITE, 0, 0);
    if (shape == ImGuiMouseCursor_Wait || shape == ImGuiMouseCursor_Progress) {
        const ImVec2 center(pos.x + 15 * size, pos.y);
        list.AddCircle(center, 5 * size, kInk, 0, 4 * size);
        list.AddCircle(center, 5 * size, IM_COL32_WHITE, 0, 2 * size);
    }
}

} // namespace

void CursorHotkey::request_capture(int command) {
    if (command == 0) capture_ = 0;
    if (command == 1) capture_ = 1;
    renewed_ = capture_ != 0;
}

void CursorHotkey::finish_frame() {
    if (!renewed_) capture_ = 0;
    renewed_ = false;
}

CursorHotkey::Action CursorHotkey::press(int combo, int binding, bool typing) {
    if (!capture_) return !typing && combo == binding ? Action::Pulse : Action::Pass;
    const auto code = game::KeyCombo::from_int(combo).code;
    // Leave modifiers down for the next key. Escape cancels without closing the enclosing settings window.
    if (code == 0x2a || code == 0x36 || code == 0x1d || code == 0x9d || code == 0x38 || code == 0xb8)
        return Action::Pass;
    if (code == 0x01) {
        request_capture(0);
        return Action::Consume;
    }
    if (!game::valid_cursor_hotkey(combo)) {
        capture_ = 2;
        return Action::Consume;
    }
    request_capture(0);
    return Action::Assign;
}

void CursorLocator::update(bool visible, bool pulse, Time now) {
    visible_ = visible;
    if (!visible || (started_ && now - *started_ >= kDuration)) started_.reset();
    if (visible && pulse) started_ = now;
}

ImVec2 CursorLocator::position() {
    // Over the world the HUD can keep its last paint. Its MousePos then predates the motion still queued for it.
    const auto& events = GImGui->InputEventsQueue;
    for (int i = events.Size - 1; i >= 0; --i) {
        const auto& e = events[i];
        if (e.Type == ImGuiInputEventType_MousePos) return {e.MousePos.PosX, e.MousePos.PosY};
    }
    return ImGui::GetIO().MousePos;
}

void CursorLocator::draw(ImDrawList& list, ImVec2 pos, const game::Accessibility& options, float display_scale, Time now) const {
    if (!visible_ || !options.find_cursor) return;
    const auto shape = ImGui::GetMouseCursor();
    const auto bounds = ImGui::GetIO().DisplaySize;
    if (shape == ImGuiMouseCursor_None || !(pos.x >= 0 && pos.y >= 0 && pos.x < bounds.x && pos.y < bounds.y))
        return;
    const float size = display_scale * static_cast<float>(options.cursor_size) / 100.0f;
    if (started_) {
        const float progress = std::chrono::duration<float>(now - *started_) / std::chrono::duration<float>(kDuration);
        draw_pulse(list, pos, display_scale, size, progress, game::screen_effect_scale(options.screen_effects));
    }
    draw_shape(list, pos, shape, size, options.cursor_outline);
}

} // namespace hailstone::ui
