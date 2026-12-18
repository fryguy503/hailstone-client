#pragma once

// The main loop's frame cap and whether a frame is drawn (app/client_app.cpp): display.max_fps, and
// display.background_fps while another window has the focus. Below kBackgroundTickHz in the background, the loop
// keeps going at kBackgroundTickHz (the game clock, the connection and the UI pack's scripts run on) and draws only
// as often as the setting says, or never at kBackgroundNoDraw. The game clock catches up at most 250 ms a frame
// (core/step_clock.h kMaxSteps), so a loop slower than 4 Hz would slow the rules down. On the login and loading screens
// (including the last stretch of a zone-in) an unlimited max_fps counts as kLightScreenCap, so they do not spin.

#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>
#include <optional>

namespace hailstone::app {

inline constexpr int kBackgroundNoDraw = -1; // display.background_fps: nothing drawn while unfocused
// The loop's floor in the background and minimised: the plugins' OnPulse, the scripts and the connection run this many
// times a second at least (a box set's other windows run their automation at it). Hailstone's own.
inline constexpr int kBackgroundTickHz = 30;
// display.background_fps when it is not set: a background window draws 30 frames a second. Hailstone's own.
inline constexpr int kBackgroundFpsDefault = 30;
inline constexpr int kLightScreenCap = 240; // display.max_fps 0 on a login/loading screen counts as this

struct FramePace {
    int cap = 0;      // updates per second, 0 for uncapped
    int draw_fps = 0; // 0 draws every update, kBackgroundNoDraw skips all
};

// Test the deadline after sleeping, and advance it only on a successful acquire. Retain fractions of an update
// across draws (24 FPS on a 30 Hz loop needs a mix of one and two ticks). Never catch up by drawing a burst.
class DrawCadence {
    using Time = std::chrono::steady_clock::time_point;

public:
    bool due(FramePace pace, Time now) {
        if (rate_ != pace.draw_fps) {
            rate_ = pace.draw_fps;
            next_ = now;
        }
        if (rate_ <= 0) return rate_ == 0;
        return now + std::chrono::microseconds(500000 / std::max(pace.cap, 1)) >= next_;
    }

    // A long pause makes even a stationary camera's motion and colour history stale.
    bool acquired(Time now) {
        const bool stale = have_last_ && now - last_ > std::chrono::milliseconds(250);
        have_last_ = true;
        last_ = now;
        if (rate_ > 0) {
            const std::chrono::microseconds period(1000000 / rate_);
            next_ += period;
            if (next_ <= now) next_ = now + period;
        }
        return stale;
    }

private:
    int rate_ = 0;
    Time next_{}, last_{};
    bool have_last_ = false;
};

// display.max_fps (and --max-fps auto): a cap just under the display's refresh rate (auto_frame_cap). Hailstone's own.
inline constexpr int kMaxFpsAuto = -1;

// The cap kMaxFpsAuto takes for a display refreshing `refresh_hz` times a second: refresh - refresh^2 / 3600, rounded
// down (59 at 60 Hz, 116 at 120, 138 at 144, 224 at 240). On a variable-refresh display that keeps every frame inside
// its range, a little longer than its shortest refresh, so vsync never takes over and its queue never fills; on a fixed
// one it is a frame rate that vsync shows with an occasional repeated frame. 0 (no cap) when the refresh is unknown.
inline int auto_frame_cap(float refresh_hz) {
    if (!(refresh_hz >= 10.0f) || !(refresh_hz <= 1000.0f)) return 0;
    return std::max(10, static_cast<int>(refresh_hz - refresh_hz * refresh_hz / 3600.0f));
}

// display.max_fps as it is kept: 0 (none), kMaxFpsAuto, or 10 .. 1000.
inline int max_fps_setting(int value) {
    return value == kMaxFpsAuto ? kMaxFpsAuto : value <= 0 ? 0 : std::clamp(value, 10, 1000);
}

// Only an explicit zero should lift a saved cap. Keep the older numeric spelling of auto.
inline std::optional<int> parse_max_fps(std::string_view text) {
    if (text == "auto" || text == "-1") return kMaxFpsAuto;
    if (text.empty() || text.front() == '-') return std::nullopt;
    int value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

// The cap a run keeps: --max-fps when it was given (0 too: no cap for this run, whatever display.max_fps says), else
// display.max_fps; below 0 other than kMaxFpsAuto is 0.
inline int max_fps_in_use(std::optional<int> flag, int setting) {
    const int value = flag ? *flag : setting;
    return value == kMaxFpsAuto ? kMaxFpsAuto : std::max(0, value);
}

// The cap this frame: display.max_fps, or under kMaxFpsAuto the cap for the window's display as it is now.
inline int effective_max_fps(int max_fps, float refresh_hz) {
    return max_fps == kMaxFpsAuto ? auto_frame_cap(refresh_hz) : std::max(max_fps, 0);
}

// display.background_fps as it is kept: 0 (as max_fps), kBackgroundNoDraw, or 1 .. 1000.
inline int background_fps_setting(int value) {
    return value < 0 ? kBackgroundNoDraw : value == 0 ? 0 : std::min(value, 1000);
}

// The light-screen condition, kept here so it is testable without the heavy client_app_internal.h. in_game is
// screen_ == Screen::InGame; settling is zone_settling(). The last stretch of a zone-in still draws the loading
// overlay while in_game is already true, so settling must keep the screen light.
inline bool is_light_screen(bool in_game, bool settling) {
    return !in_game || settling;
}

// max_fps 0: none. background_fps 0: as max_fps; kBackgroundNoDraw: none drawn; else drawn frames a second.
// light_screen: a login/loading screen, where an unlimited cap would spin; max_fps 0 counts as kLightScreenCap there.
// Callers pass false during normal play (so max_fps 0 stays unlimited); a set max_fps is followed exactly either way.
// minimized: the window is minimised, so no frame can be drawn; the loop runs at kBackgroundTickHz whatever
// background_fps says (with max_fps and background_fps 0 it would otherwise spin at once through every frame the GPU has no image for).
inline FramePace frame_pace(int max_fps, int background_fps, bool focused, bool light_screen = false,
                           bool minimized = false) {
    const int cap = light_screen && max_fps == 0 ? kLightScreenCap : max_fps;
    if (minimized)
        return {cap > 0 ? std::min(cap, kBackgroundTickHz) : kBackgroundTickHz, kBackgroundNoDraw};
    if (focused || background_fps == 0) return {cap, 0};
    const int loop = std::max(background_fps, kBackgroundTickHz);
    const int updates = cap > 0 ? std::min(cap, loop) : loop;
    return {updates, background_fps < updates ? background_fps : 0};
}

// The moment the next frame may start under a cap of one frame per `period`: one period after the last such moment,
// or `now` when that has passed (a frame that ran long). Timed from the deadline, not from when the wait ended, so the
// wait's own lateness is not added every frame; a late frame is not made up by running the next ones back to back,
// which sent the GPU frames faster than it presented them and made a later frame wait (worse 1 % lows).
template <class TimePoint, class Duration>
TimePoint next_frame_deadline(TimePoint last_deadline, TimePoint now, Duration period) {
    const TimePoint next = last_deadline + period;
    return next < now ? now : next;
}

} // namespace hailstone::app
