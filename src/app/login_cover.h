#pragma once

// The login cover: an even, nearly black picture over the window while the login screen's 3D scene is prepared, so the
// window shows at once and the login screen and the character appear together. Its time counts from the first black
// frame presented (app/client_app_login_scene.cpp). Starts with the option off, the first-start setup or no saved look
// never show it, and neither does an interface that gives the scene no free area: that is known after the interface's
// first draw, before any frame is presented.

#include <algorithm>
#include <chrono>

namespace hailstone::app {

// The cover shows "Loading..." after this many seconds, faded in over kLoginCoverTextFadeSeconds.
inline constexpr double kLoginCoverTextAfterSeconds = 1.0;
inline constexpr double kLoginCoverTextFadeSeconds = 0.3;
// The wait ends after this, counted from the first black frame; the cover then fades out over kLoginCoverFadeSeconds.
inline constexpr double kLoginCoverMaxSeconds = 2.0;
inline constexpr double kLoginCoverFadeSeconds = 0.2;
// After a timeout or a skipped wait the login picture fades out over the scene over this many seconds, once the scene
// is ready.
inline constexpr double kLoginSceneLateFadeSeconds = 0.4;

// Steady clock in seconds: the time base LoginCover's methods take.
inline double login_cover_now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Whether a launch shows the cover at all (the scene is prepared before the window is made).
inline constexpr bool login_cover_start(bool normal_start, bool option_on, bool has_look, bool setup) {
    return normal_start && option_on && has_look && !setup;
}

// Whether a frame shows the scene: drawn, and under an interface painted with the scene shown. The frame the scene
// first stands in still has the login picture over it.
inline constexpr bool login_scene_complete(bool in_ui, bool shown) { return in_ui && shown; }

struct LoginCoverWish {
    bool normal_start = false;
    bool option_on = false;
    bool has_look = false;
    bool setup = false;
    bool area = false; // the interface gives the scene a free area (LoginView::scene_area)
    bool scene_shown = false;
    bool scene_failed = false;
    bool device_lost = false;
    bool skipped = false;
};

enum class LoginCoverEnd {
    None,        // still holding, or never started
    NotWanted,   // not a normal start, option off, no saved look or setup/test start
    NoRoom,      // the interface gives the scene no free area
    SceneShown,  // the first complete login frame has the scene
    SceneFailed, // the scene cannot appear
    DeviceLost,
    Skipped, // a click, key or pad button while waiting
    Timeout, // the wait lasted kLoginCoverMaxSeconds
    LeftLogin, // left the login screen
};

class LoginCover {
public:
    void start() { holding_ = true; }

    // The first black frame presented: sets t0. False before start, after the first frame, or when not holding.
    bool presented(double now);

    // Ends the wait when its reason is there; does nothing unless holding.
    void update(const LoginCoverWish& wish, double now);

    // Leaves the login screen or lost the device while holding; always clears the fade and the late transition.
    void stop(LoginCoverEnd why);

    bool holding() const { return holding_; }
    LoginCoverEnd end() const { return end_; }

    float cover_alpha(double now) const;
    float text_alpha(double now) const;
    // The login picture's opacity over the scene, after a timeout or a skipped wait (not const: it starts the fade).
    float picture_alpha(bool scene_complete, double now);

private:
    bool holding_ = false;
    bool has_t0_ = false;
    double t0_ = 0.0;
    double end_time_ = 0.0;
    bool fade_ = false;        // fading out after SceneShown, Skipped or Timeout
    bool late_ = false;        // the late picture fade is waiting for the scene (Timeout or Skipped)
    bool late_started_ = false;
    double late_start_ = 0.0;
    LoginCoverEnd end_ = LoginCoverEnd::None;
};

inline bool LoginCover::presented(double now) {
    if (!holding_ || has_t0_) return false;
    t0_ = now;
    has_t0_ = true;
    return true;
}

inline void LoginCover::update(const LoginCoverWish& wish, double now) {
    if (!holding_) return;
    const auto finish = [&](LoginCoverEnd why, bool fade, bool late) {
        holding_ = false;
        end_ = why;
        end_time_ = now;
        fade_ = fade;
        late_ = late;
    };
    if (!login_cover_start(wish.normal_start, wish.option_on, wish.has_look, wish.setup))
        return finish(LoginCoverEnd::NotWanted, false, false);
    if (!wish.area) return finish(LoginCoverEnd::NoRoom, false, false);
    if (wish.scene_shown) return finish(LoginCoverEnd::SceneShown, true, false);
    if (wish.scene_failed) return finish(LoginCoverEnd::SceneFailed, false, false);
    if (wish.device_lost) return finish(LoginCoverEnd::DeviceLost, false, false);
    if (wish.skipped) return finish(LoginCoverEnd::Skipped, true, true);
    if (has_t0_ && now - t0_ >= kLoginCoverMaxSeconds) return finish(LoginCoverEnd::Timeout, true, true);
}

inline void LoginCover::stop(LoginCoverEnd why) {
    if (holding_ && (why == LoginCoverEnd::LeftLogin || why == LoginCoverEnd::DeviceLost)) {
        holding_ = false;
        end_ = why;
    }
    fade_ = false;
    late_ = false;
    late_started_ = false;
}

inline float LoginCover::cover_alpha(double now) const {
    if (holding_) return 1.0f;
    if (!fade_ || !has_t0_) return 0.0f;
    return static_cast<float>(std::clamp(1.0 - (now - end_time_) / kLoginCoverFadeSeconds, 0.0, 1.0));
}

inline float LoginCover::text_alpha(double now) const {
    if (!has_t0_) return 0.0f;
    const double e = (holding_ ? now : end_time_) - t0_;
    const double fade_in = std::clamp((e - kLoginCoverTextAfterSeconds) / kLoginCoverTextFadeSeconds, 0.0, 1.0);
    return static_cast<float>(fade_in) * cover_alpha(now);
}

inline float LoginCover::picture_alpha(bool scene_complete, double now) {
    if (!late_) return 0.0f;
    if (!late_started_) {
        if (!scene_complete) return 0.0f;
        late_started_ = true;
        late_start_ = now;
        return 1.0f;
    }
    return static_cast<float>(std::clamp(1.0 - (now - late_start_) / kLoginSceneLateFadeSeconds, 0.0, 1.0));
}

} // namespace hailstone::app
