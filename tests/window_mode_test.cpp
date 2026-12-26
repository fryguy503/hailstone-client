// The window's modes (platform/window.h): when Fullscreen takes the desktop's mode instead of naming one, and
// which mode a window over the whole screen is in.
#include <doctest/doctest.h>

#include "platform/window.h"

using hailstone::platform::DisplayMode;
using hailstone::platform::fullscreen_at_desktop_mode;
using hailstone::platform::is_desktop_pixels;
using hailstone::platform::window_mode_of;
using hailstone::platform::WindowMode;

namespace {
constexpr DisplayMode kPoints175{2194, 1234, 60.0f}; // a 3840x2160 screen's desktop at 175 %, in points
constexpr DisplayMode k4k{3840, 2160, 60.0f};
} // namespace

TEST_CASE("Window mode: Fullscreen without a size takes a scaled Wayland desktop's own mode") {
    CHECK(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, {}));
    CHECK(fullscreen_at_desktop_mode("wayland", {1920, 1080, 60.0f}, 2.0f, {}));
    CHECK(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, {2560, 0, 0.0f})); // half a size is none
    CHECK_FALSE(fullscreen_at_desktop_mode("wayland", k4k, 1.0f, {})); // not scaled: naming its mode gives every pixel
}

TEST_CASE("Window mode: Fullscreen at all of a scaled Wayland desktop's pixels takes its own mode") {
    CHECK(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, k4k));
    CHECK(fullscreen_at_desktop_mode("wayland", {2844, 1600, 60.0f}, 1.35f, k4k)); // 3839.4 x 2160
    CHECK(fullscreen_at_desktop_mode("wayland", {2560, 1440, 60.0f}, 1.5f, k4k));
    CHECK(fullscreen_at_desktop_mode("wayland", {1920, 1080, 60.0f}, 2.0f, k4k));
    CHECK_FALSE(fullscreen_at_desktop_mode("wayland", k4k, 1.0f, k4k));
}

TEST_CASE("Window mode: Fullscreen at another size names a mode on a scaled Wayland desktop") {
    CHECK_FALSE(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, {2560, 1440, 0.0f}));
    CHECK_FALSE(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, {3840, 1600, 0.0f})); // one side alone
    CHECK_FALSE(fullscreen_at_desktop_mode("wayland", kPoints175, 1.75f, kPoints175)); // the points taken as pixels
}

TEST_CASE("Window mode: Fullscreen names the desktop's mode on other systems") {
    for (const char* driver : {"x11", "windows", "cocoa", ""}) {
        CAPTURE(driver);
        CHECK_FALSE(fullscreen_at_desktop_mode(driver, k4k, 1.0f, {}));
        CHECK_FALSE(fullscreen_at_desktop_mode(driver, {1920, 1080, 60.0f}, 2.0f, {}));
        CHECK_FALSE(fullscreen_at_desktop_mode(driver, {1920, 1080, 60.0f}, 2.0f, k4k));
    }
}

TEST_CASE("Window mode: the desktop's resolution is found by its pixels") {
    CHECK(is_desktop_pixels(k4k, kPoints175, 1.75f));
    CHECK_FALSE(is_desktop_pixels(kPoints175, kPoints175, 1.75f));
    CHECK(is_desktop_pixels(k4k, k4k, 1.0f));
    CHECK_FALSE(is_desktop_pixels({3839, 2160, 60.0f}, k4k, 1.0f)); // not scaled: the size itself
}

TEST_CASE("Window mode: Fullscreen without a mode of its own is told from Borderless by what was asked") {
    CHECK(window_mode_of(true, false, true) == WindowMode::Fullscreen);
    CHECK(window_mode_of(true, false, false) == WindowMode::Borderless);
    CHECK(window_mode_of(true, true, false) == WindowMode::Fullscreen);
    CHECK(window_mode_of(false, false, true) == WindowMode::Windowed);
    CHECK(window_mode_of(false, true, false) == WindowMode::Windowed); // SDL keeps a mode's name in a window
}

TEST_CASE("Window: one held back until its first full frame is shown at once on Wayland") {
    // A hidden window gets no frame callbacks there: with vertical sync the client stood waiting in each acquire.
    CHECK_FALSE(hailstone::platform::can_draw_hidden("wayland"));
    CHECK(hailstone::platform::can_draw_hidden("x11"));
    CHECK(hailstone::platform::can_draw_hidden("windows"));
    CHECK(hailstone::platform::can_draw_hidden("cocoa"));
}
