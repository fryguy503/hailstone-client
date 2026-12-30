#pragma once

#include <chrono>
#include <optional>

struct ImDrawList;
struct ImVec2;

namespace hailstone::game { struct Accessibility; }

namespace hailstone::ui {

// The login screen and the game share this shortcut. Only a visible settings row can keep a capture open.
class CursorHotkey {
public:
    enum class Action { Pass, Consume, Assign, Pulse };
    Action press(int combo, int binding, bool typing);
    int capture_status() const { return capture_; }
    void request_capture(int command);
    void finish_frame();

private:
    int capture_ = 0; // idle, waiting, waiting after a reserved key
    bool renewed_ = false;
};

// Drawn above the cached HUD. The pointer can move and a pulse can end without another ImGui frame.
class CursorLocator {
public:
    using Time = std::chrono::steady_clock::time_point;
    void update(bool visible, bool pulse, Time now);
    static ImVec2 position();
    void draw(ImDrawList& list, ImVec2 pos, const game::Accessibility& options, float display_scale, Time now) const;

private:
    bool visible_ = false;
    std::optional<Time> started_;
};

} // namespace hailstone::ui
