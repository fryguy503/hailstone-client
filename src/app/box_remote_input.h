#pragma once

// The remote windows' input (docs/research/headless-boxes.md "Which windows are the box's", the spike's piece 4):
// over a shown box's window the display's mouse goes to the box's ImGui, and the keys while the box's windows take
// them (a field typed in); elsewhere they stay the display's. Both ends speak ImGui's own input events
// (net::box::UiInputEvent), which the box puts into its context's input as a backend would.
//
// The display's side (BoxInputRouter) works on its ImGui context's queued events, after the window's events were
// polled and before its frame, and on the window's key and character events before its ImGui gets them
// (ImGuiLayer::set_key_takers), so the display's windows and the game never see what went to the box:
// - The mouse's place goes to the box while the pointer is over one of its windows that takes the mouse and none of
//   the display's windows covers it there (they are drawn over the box's), or while a press the box took is held (a
//   drag); otherwise the box is told the mouse is nowhere, once. (What the box holds on its cursor the display draws
//   at its own mouse: net::box::UiFrame::cursor.) The display keeps every place: over a box window it
//   hovers nothing of its own.
// - The box's menus, popups and tooltips (net::box::UiWindow::top) are drawn over the display's windows: over one the
//   box has the mouse even where a display window lies beneath, and the display is told the mouse is nowhere (its
//   queued places rewritten, or one added under a still pointer) until the pointer leaves it, so the window beneath
//   neither hovers nor takes the click.
// - A button goes to both: to the box on its window, or nowhere (its focus let go, as a click outside its windows
//   would), and to the display, for which a press over a box window is one on nothing (its own focus let go). The
//   game ignores it there: the box has the mouse (ImGuiLayer::set_box_input).
// - The wheel goes to whichever has the mouse.
// - Keys and characters go to the box, and not the display, while its last frame said its windows take the keys
//   (net::box::UiFrame::keyboard); a key's release goes where its press went. They are taken from the window's
//   events, not the queue: ImGui drops a release whose press it never had (its queue's duplicate filter), so a press
//   taken from the queue would leave its release unseen. Ctrl, Shift, Alt and Super go to both, from the queue (a
//   shift-click on a box window).
// - Not routed: the pad's pointer and keys (the Gamepad interface across the display's and the box's windows is
//   still open), and events ImGui's SDL backend adds in the display's NewFrame (the mouse outside the window while
//   a button is held), which stay the display's.

#include <cstdint>
#include <span>
#include <vector>

#include "net/box_stream.h"
#include "ui/remote_frame.h"

namespace hailstone::app {

// The box's side, in its ImGui context: the display's events added to its input, each checked against ImGui's own
// numbering (one that is not ImGui's is left out). How many were left out.
std::size_t apply_box_input(std::span<const net::box::UiInputEvent> events);
// The box's side, when the display goes (a detach): every key and button let go, the mouse nowhere.
void release_box_input();

class BoxInputRouter {
public:
    // Takes from the current ImGui context's queued input what is the box's (each event once: one ImGui keeps for its
    // next frame is not taken again) and gives it back as the box's events. `frame`: the box's last frame (null:
    // none, its windows gone). `display_holds`: the display keeps everything (mouse look, a modal of its own, the UI
    // hidden); what the box holds is let go.
    std::vector<net::box::UiInputEvent> route(const ui::RemoteFrame* frame, bool display_holds);
    // The window's key (an ImGuiKey, as ImGui's SDL backend makes it) and character events, offered before the
    // display's ImGui has them: true when the box takes it (sent with the next route). Modifiers are never taken.
    bool take_key(int key, bool down);
    bool take_text(std::uint32_t character);
    // The box has the mouse (the pointer over its window, or a press it took still held) or the keys.
    bool mouse() const { return mouse_; }
    bool keyboard() const { return keyboard_; }
    // The box let go of (hidden, or another shown): the events that let go of what it holds, and nothing routed after.
    std::vector<net::box::UiInputEvent> release();

private:
    bool on_box(const ui::RemoteFrame* frame, float x, float y) const;
    bool on_top(const ui::RemoteFrame* frame, float x, float y) const; // over one of its top windows
    // Whether the display's mouse is hidden now (the box has it on a top window, or a drag begun there is held).
    bool hide_from_display(const ui::RemoteFrame* frame) const;
    void point(std::vector<net::box::UiInputEvent>& out, const ui::RemoteFrame* frame, bool display_holds);

    std::uint32_t next_event_ = 0;  // the first of ImGui's event ids not yet routed
    bool started_ = false;
    float x_ = 0.0f, y_ = 0.0f;     // the display's mouse, as its events moved it
    bool pointing_ = false;         // the box was last told a place (else nowhere)
    float told_x_ = 0.0f, told_y_ = 0.0f;
    std::uint32_t box_buttons_ = 0;  // pressed on a box window and held: the box keeps the mouse
    std::uint32_t told_down_ = 0;    // buttons the box was told are down
    std::uint32_t display_buttons_ = 0; // pressed elsewhere and held
    std::vector<std::uint32_t> box_keys_; // keys pressed for the box and held
    std::vector<net::box::UiInputEvent> taken_; // keys and characters taken since the last route
    bool mouse_ = false, keyboard_ = false;
    bool hidden_ = false; // the display's ImGui was last told the mouse is nowhere (hide_from_display)
};

} // namespace hailstone::app
