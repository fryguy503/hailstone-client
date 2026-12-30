#pragma once

// Swallows the input that would otherwise reach the interface and the game while a screen of its own covers the
// window (the login cover, app/login_cover.h). A key, mouse button or gamepad button held when blocking starts stays
// swallowed until it is released; a new press while blocked is remembered and counts as one press for take_press().
// `id`: an SDL scancode for a key, 0x10000 + the button for a mouse button, 0x20000 + the button for a pad button.

#include <cstdint>
#include <set>

namespace hailstone::platform {

class InputSwallow {
public:
    void set_blocked(bool blocked) { blocked_ = blocked; }
    bool active() const { return blocked_ || !held_.empty(); }

    // `repeat`: an auto-repeat of a key. A new press while blocked sets take_press()'s flag.
    bool press(std::uint32_t id, bool repeat) {
        if (blocked_) {
            held_.insert(id);
            if (!repeat) press_ = true;
            return true;
        }
        return held_.contains(id); // a repeat of a press swallowed while blocked
    }

    bool release(std::uint32_t id) {
        if (held_.erase(id) > 0) return true;
        return blocked_;
    }

    // The focus or the pad is gone: what was held will send no release.
    void release_all() { held_.clear(); }

    bool take_press() {
        const bool pressed = press_;
        press_ = false;
        return pressed;
    }

private:
    bool blocked_ = false;
    bool press_ = false;
    std::set<std::uint32_t> held_;
};

} // namespace hailstone::platform
