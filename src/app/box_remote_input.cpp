#include "app/box_remote_input.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/imgui_layer.h"

namespace hailstone::app {

namespace {

using net::box::UiInputEvent;
using net::box::UiInputType;

constexpr float kNowhere = -FLT_MAX; // ImGui's "no mouse"
constexpr std::uint32_t kMaxCodepoint = 0x10FFFF;

bool modifier(ImGuiKey key) {
    return key == ImGuiMod_Ctrl || key == ImGuiMod_Shift || key == ImGuiMod_Alt || key == ImGuiMod_Super ||
           ImGui::IsLRModKey(key);
}
bool pad_key(ImGuiKey key) { return key >= ImGuiKey_GamepadStart && key <= ImGuiKey_GamepadRStickDown; }

UiInputEvent button(int b, bool down) {
    return {UiInputType::MouseButton, static_cast<std::uint32_t>(b), down, 0.0f, 0.0f};
}
UiInputEvent key_event(std::uint32_t code, bool down) { return {UiInputType::Key, code, down, 0.0f, 0.0f}; }

} // namespace

std::size_t apply_box_input(std::span<const UiInputEvent> events) {
    ImGuiIO& io = ImGui::GetIO();
    std::size_t left_out = 0;
    for (const UiInputEvent& e : events) {
        switch (e.type) {
        case UiInputType::MousePos:
            if (std::isnan(e.x) || std::isnan(e.y)) {
                ++left_out;
                break;
            }
            io.AddMousePosEvent(e.x, e.y);
            break;
        case UiInputType::MouseButton:
            if (e.code >= ImGuiMouseButton_COUNT) {
                ++left_out;
                break;
            }
            io.AddMouseButtonEvent(static_cast<int>(e.code), e.down);
            break;
        case UiInputType::MouseWheel:
            if (!std::isfinite(e.x) || !std::isfinite(e.y)) {
                ++left_out;
                break;
            }
            io.AddMouseWheelEvent(e.x, e.y);
            break;
        case UiInputType::Key: {
            // ImGui's own keys only: a named key or a modifier, never a mouse key (ImGui makes those itself).
            const auto key = static_cast<ImGuiKey>(e.code <= 0xffff ? static_cast<int>(e.code) : 0);
            if (!ImGui::IsNamedKeyOrMod(key) || ImGui::IsAliasKey(key)) {
                ++left_out;
                break;
            }
            io.AddKeyEvent(key, e.down);
            break;
        }
        case UiInputType::Text:
            if (e.code == 0 || e.code > kMaxCodepoint) {
                ++left_out;
                break;
            }
            io.AddInputCharacter(e.code);
            break;
        case UiInputType::Focus:
            io.AddFocusEvent(e.down);
            break;
        }
    }
    return left_out;
}

void release_box_input() {
    ImGuiIO& io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    ImGui::ClearActiveID(); // (a field typed in would take the next display's keys)
    io.AddMousePosEvent(kNowhere, kNowhere);
}

namespace {
// Whether (x, y) is on box window `w`: its resize borders reach past it as the display's do (the same style: the box
// was given its scale).
bool over_window(const net::box::UiWindow& w, float x, float y) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float pad = std::max({style.TouchExtraPadding.x, style.TouchExtraPadding.y, style.WindowBorderHoverPadding});
    return w.mouse && w.w > 0.0f && w.h > 0.0f && x >= w.x - pad && x < w.x + w.w + pad && y >= w.y - pad &&
           y < w.y + w.h + pad;
}
} // namespace

bool BoxInputRouter::on_top(const ui::RemoteFrame* frame, float x, float y) const {
    if (!frame || x <= kNowhere || y <= kNowhere) return false;
    return std::ranges::any_of(frame->windows,
                               [&](const net::box::UiWindow& w) { return w.top && over_window(w, x, y); });
}

bool BoxInputRouter::on_box(const ui::RemoteFrame* frame, float x, float y) const {
    if (!frame || x <= kNowhere || y <= kNowhere) return false;
    if (on_top(frame, x, y)) return true; // (drawn over the display's windows)
    if (ui::window_under(x, y)) return false; // (the display's windows are drawn over the box's)
    return std::ranges::any_of(frame->windows, [&](const net::box::UiWindow& w) { return over_window(w, x, y); });
}

bool BoxInputRouter::hide_from_display(const ui::RemoteFrame* frame) const {
    return mouse_ && (on_top(frame, x_, y_) || (hidden_ && box_buttons_ != 0));
}

void BoxInputRouter::point(std::vector<UiInputEvent>& out, const ui::RemoteFrame* frame, bool display_holds) {
    mouse_ = !display_holds && (box_buttons_ != 0 || (display_buttons_ == 0 && on_box(frame, x_, y_)));
    if (mouse_) {
        if (pointing_ && told_x_ == x_ && told_y_ == y_) return;
        out.push_back({UiInputType::MousePos, 0, false, x_, y_});
        pointing_ = true;
        told_x_ = x_;
        told_y_ = y_;
    } else if (pointing_) {
        out.push_back({UiInputType::MousePos, 0, false, kNowhere, kNowhere});
        pointing_ = false;
    }
}

std::vector<UiInputEvent> BoxInputRouter::route(const ui::RemoteFrame* frame, bool display_holds) {
    std::vector<UiInputEvent> out = std::exchange(taken_, {});
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx) return out;
    ImGuiContext& g = *ctx;
    if (!started_) {
        started_ = true;
        x_ = g.IO.MousePos.x;
        y_ = g.IO.MousePos.y;
    }
    keyboard_ = !display_holds && frame && frame->keyboard;
    if (display_holds) {
        // What the box holds is let go: its presses and keys end here (their releases are the display's).
        for (int b = 0; b < 32; ++b)
            if (told_down_ & (1u << b)) out.push_back(button(b, false));
        told_down_ = box_buttons_ = 0;
        for (const std::uint32_t k : box_keys_) out.push_back(key_event(k, false));
        box_keys_.clear();
    }
    ImVector<ImGuiInputEvent>& q = g.InputEventsQueue;
    for (int i = 0; i < q.Size;) {
        const ImGuiInputEvent& e = q[i];
        // (ImGui keeps an event its frame did not take yet, trickled to the next: it was routed when it came)
        if (e.EventId < next_event_) {
            ++i;
            continue;
        }
        next_event_ = e.EventId + 1;
        bool take = false;
        switch (e.Type) {
        case ImGuiInputEventType_MousePos:
            x_ = e.MousePos.PosX;
            y_ = e.MousePos.PosY;
            point(out, frame, display_holds);
            hidden_ = hide_from_display(frame);
            if (hidden_) q[i].MousePos.PosX = q[i].MousePos.PosY = kNowhere; // (on a box menu: the display's is nowhere)
            break;
        case ImGuiInputEventType_MouseButton: {
            const int b = e.MouseButton.Button;
            if (b < 0 || b >= 32) break;
            const std::uint32_t bit = 1u << b;
            if (e.MouseButton.Down) {
                if (display_holds) {
                    display_buttons_ |= bit;
                    break;
                }
                point(out, frame, display_holds); // (the place it is pressed at first)
                (mouse_ ? box_buttons_ : display_buttons_) |= bit;
                out.push_back(button(b, true)); // (on its window, or nowhere: its focus let go)
                told_down_ |= bit;
            } else {
                box_buttons_ &= ~bit;
                display_buttons_ &= ~bit;
                if (told_down_ & bit) out.push_back(button(b, false));
                told_down_ &= ~bit;
            }
            point(out, frame, display_holds); // (a drag ended: the box may lose the mouse)
            break;
        }
        case ImGuiInputEventType_MouseWheel:
            if (mouse_) {
                out.push_back({UiInputType::MouseWheel, 0, false, e.MouseWheel.WheelX, e.MouseWheel.WheelY});
                take = true;
            }
            break;
        case ImGuiInputEventType_Key: // (the modifiers alone: other keys are taken before they are queued)
            if (modifier(e.Key.Key)) out.push_back(key_event(static_cast<std::uint32_t>(e.Key.Key), e.Key.Down));
            break;
        case ImGuiInputEventType_Focus:
            out.push_back({UiInputType::Focus, 0, e.AppFocused.Focused, 0.0f, 0.0f});
            break;
        default:
            break;
        }
        if (take) q.erase(q.Data + i);
        else ++i;
    }
    point(out, frame, display_holds); // (the box's windows moved, or came, under a still mouse)
    // A box menu came under, or went from, a still pointer: the display's mouse hidden or given back, an event of its
    // own (already routed: its place is not the display's mouse moving).
    if (const bool hide = hide_from_display(frame); hide != hidden_) {
        hidden_ = hide;
        g.IO.AddMousePosEvent(hide ? kNowhere : x_, hide ? kNowhere : y_);
        next_event_ = g.InputEventsNextEventId;
    }
    return out;
}

bool BoxInputRouter::take_key(int key, bool down) {
    const auto k = static_cast<ImGuiKey>(key);
    if (modifier(k) || pad_key(k)) return false;
    const auto code = static_cast<std::uint32_t>(key);
    const auto held = std::ranges::find(box_keys_, code);
    if (down && keyboard_) {
        if (held == box_keys_.end()) box_keys_.push_back(code);
        taken_.push_back(key_event(code, true));
        return true;
    }
    if (!down && held != box_keys_.end()) {
        box_keys_.erase(held);
        taken_.push_back(key_event(code, false));
        return true;
    }
    return false;
}

bool BoxInputRouter::take_text(std::uint32_t character) {
    if (!keyboard_) return false;
    taken_.push_back({UiInputType::Text, character, false, 0.0f, 0.0f});
    return true;
}

std::vector<UiInputEvent> BoxInputRouter::release() {
    std::vector<UiInputEvent> out = std::exchange(taken_, {});
    for (int b = 0; b < 32; ++b)
        if (told_down_ & (1u << b)) out.push_back(button(b, false));
    for (const std::uint32_t k : box_keys_) out.push_back(key_event(k, false));
    if (pointing_) out.push_back({UiInputType::MousePos, 0, false, kNowhere, kNowhere});
    told_down_ = box_buttons_ = display_buttons_ = 0;
    box_keys_.clear();
    pointing_ = mouse_ = keyboard_ = false;
    if (std::exchange(hidden_, false))
        if (ImGuiContext* ctx = ImGui::GetCurrentContext()) { // (the display's mouse given back)
            ctx->IO.AddMousePosEvent(x_, y_);
            next_event_ = ctx->InputEventsNextEventId;
        }
    return out;
}

} // namespace hailstone::app
