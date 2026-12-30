#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <string_view>

#include <SDL3/SDL.h>

#include "platform/stream_window.h"
#include "platform/window.h"

namespace {
using namespace hailstone::platform;

SDL_Window* output_window() {
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    SDL_Window* output = nullptr;
    for (int i = 0; i < count; ++i)
        if (std::string_view(SDL_GetWindowTitle(windows[i])) == "Hailstone Stream Output") output = windows[i];
    SDL_free(windows);
    return output;
}

#ifdef _WIN32
// Use the real video driver only in the opt-in GPU run. The dummy driver below cannot exercise the
// layered HWND or its lifetime when changing size with work still in progress.
TEST_CASE("Vulkan renderer: stream output keeps one native Windows capture target across resizes"
          * doctest::skip(!std::getenv("HAILSTONE_TEST_SHADER_DIR"))) {
    Window game({.hidden = true, .surface = WindowSurface::Native});
    StreamWindow stream;
    REQUIRE(stream.open());
    const auto native = [](SDL_Window* w) {
        return SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    };
    SDL_Window* target = output_window();
    REQUIRE(target);
    void* handle = native(target);
    REQUIRE(handle);
    REQUIRE((SDL_GetWindowFlags(target) & SDL_WINDOW_EXTERNAL) != 0);
    const std::array<std::byte, 4> color{std::byte{52}, std::byte{35}, std::byte{80}, std::byte{0}};
    for (int w : {1280, 1920, 2560, 1280}) {
        REQUIRE(stream.open(w, w * 9 / 16));
        REQUIRE(game.poll_events());
        REQUIRE(output_window() == target);
        CHECK(native(target) == handle);
        REQUIRE(stream.pump());
        REQUIRE(stream.can_capture());
        REQUIRE(stream.present(color, 1, 1, false));
    }
    REQUIRE(stream.blank());
    CHECK(native(target) == handle);
    stream.close();
    CHECK_FALSE(output_window());
    CHECK(game.poll_events());
}
#endif

using RGB = std::array<Uint8, 3>;
RGB pixel(SDL_Window* window, int x, int y) {
    RGB rgb{};
    Uint8 alpha = 0;
    REQUIRE(SDL_ReadSurfacePixel(SDL_GetWindowSurface(window), x, y, &rgb[0], &rgb[1], &rgb[2], &alpha));
    return rgb;
}

void finish_picture(StreamWindow& stream) {
    stream.wait_idle();
    REQUIRE(stream.pump());
    REQUIRE(stream.can_capture());
}

TEST_CASE("Stream window: only submitted pixels, optional vitals and black letterboxing reach the output") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    Window game({.hidden = true, .surface = WindowSurface::Native});
    StreamWindow stream;
    CHECK_FALSE(stream.is_open());
    CHECK_FALSE(stream.blank());
    REQUIRE(stream.open());
    REQUIRE(stream.is_open());
    SDL_Window* output = output_window();
    REQUIRE(output);
    CHECK((SDL_GetWindowFlags(output) & SDL_WINDOW_NOT_FOCUSABLE) != 0);
    const RGB black{};
    CHECK(pixel(output, 80, 80) == black);

    // A 320x180 window leaves 70 black pixels on each side of a square source image.
    REQUIRE(SDL_SetWindowSize(output, 320, 180));
    REQUIRE(game.poll_events());
    const std::array<std::byte, 4> rgba{std::byte{13}, std::byte{27}, std::byte{81}, std::byte{0}};
    const std::array<std::byte, 4> other{std::byte{38}, std::byte{90}, std::byte{33}, std::byte{0}};
    CHECK_FALSE(stream.present(rgba, 0, 1, false));
    CHECK_FALSE(stream.present(rgba, 1, -1, false));
    CHECK_FALSE(stream.present(rgba, std::numeric_limits<int>::max(), 2, false));
    CHECK_FALSE(stream.present(rgba, 2, 1, false));
    REQUIRE(stream.present(rgba, 1, 1, false));
    finish_picture(stream);
    CHECK(pixel(output, 69, 80) == black);
    CHECK(pixel(output, 70, 80) == RGB{13, 27, 81});
    CHECK(pixel(output, 250, 80) == black);
    REQUIRE(stream.present(other, 1, 1, false));
    finish_picture(stream);
    CHECK(pixel(output, 100, 80) == RGB{38, 90, 33});
    REQUIRE(stream.present(rgba, 1, 1, true, {50, 100, 0}));
    finish_picture(stream);
    CHECK(pixel(output, 100, 80) == RGB{81, 27, 13});
    CHECK(pixel(output, 80, 9) == RGB{219, 64, 79});
    CHECK(pixel(output, 120, 9) == RGB{41, 49, 65});
    CHECK(pixel(output, 120, 16) == RGB{72, 143, 255});
    CHECK(pixel(output, 80, 23) == RGB{41, 49, 65});
    REQUIRE(stream.present(rgba, 1, 1, true, {-1, -1, 100}));
    finish_picture(stream);
    CHECK(pixel(output, 80, 9) == RGB{248, 194, 66});
    CHECK(pixel(output, 80, 16) == RGB{81, 27, 13});
    REQUIRE(stream.blank());
    CHECK(pixel(output, 80, 9) == black);
    CHECK(pixel(output, 100, 80) == black);
}

TEST_CASE("Stream window: one owned copy, no backlog, clear wins even with a frame in flight") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    Window game({.hidden = true, .surface = WindowSurface::Native});
    StreamWindow stream;
    CHECK_FALSE(stream.can_capture());
    REQUIRE(stream.open(320, 180));
    SDL_Window* output = output_window();
    REQUIRE(output);
    REQUIRE(stream.can_capture());
    std::array<std::byte, 4> source{std::byte{65}, std::byte{21}, std::byte{0}, std::byte{0}};
    REQUIRE(stream.present(source, 1, 1, false));
    source[0] = std::byte{88}; // the mapped slot may be reused immediately
    CHECK_FALSE(stream.can_capture());
    REQUIRE(stream.present(source, 1, 1, false)); // dropped, even if work has finished before pump
    finish_picture(stream);
    CHECK(pixel(output, 160, 90) == RGB{65, 21, 0});
    REQUIRE(stream.present(source, 1, 1, false));
    REQUIRE(stream.blank());
    finish_picture(stream);
    CHECK(pixel(output, 160, 90) == RGB{});
    REQUIRE(stream.present(source, 1, 1, false));
    REQUIRE(stream.open(640, 360));
    REQUIRE(output_window() == output);
    REQUIRE(game.poll_events());
    finish_picture(stream);
    CHECK(SDL_GetWindowSurface(output)->w == 640);
    CHECK(pixel(output, 320, 180) == RGB{});
    REQUIRE(SDL_SetWindowSize(output, 400, 200));
    REQUIRE(game.poll_events());
    REQUIRE(stream.open(640, 360)); // no change of preset, keep the user's size
    CHECK(SDL_GetWindowSurface(output)->w == 400);
    REQUIRE(stream.present(source, 1, 1, false));
    stream.close();
    CHECK_FALSE(stream.can_capture());
    REQUIRE(stream.open());
    finish_picture(stream);
    CHECK(pixel(output_window(), 640, 360) == RGB{});
}

TEST_CASE("Stream window: a new or exposed surface needs a fresh frame or black even while capture is paused") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    Window game({.hidden = true, .surface = WindowSurface::Native});
    StreamWindow stream;
    REQUIRE(stream.open());
    SDL_Window* output = output_window();
    REQUIRE(output);
    REQUIRE(game.poll_events());
    REQUIRE(stream.blank());
    bool reached_ui = false;
    game.set_event_listener([&](const SDL_Event& event) {
        if (SDL_GetWindowFromEvent(&event) == output) reached_ui = true;
    });
    const auto invalidate = [&](SDL_EventType type) {
        CHECK_FALSE(stream.needs_repaint());
        SDL_Event ev{};
        ev.type = type;
        ev.window.windowID = SDL_GetWindowID(output);
        REQUIRE(SDL_PushEvent(&ev));
        REQUIRE(game.poll_events());
        CHECK(stream.needs_repaint());
        CHECK_FALSE(stream.close_requested());
    };
    invalidate(SDL_EVENT_WINDOW_RESIZED);
    const std::array<std::byte, 4> rgba{std::byte{13}, std::byte{27}, std::byte{81}, std::byte{0}};
    CHECK_FALSE(stream.present(rgba, 2, 1, false));
    CHECK(stream.needs_repaint());
    REQUIRE(stream.present(rgba, 1, 1, false));
    finish_picture(stream);
    CHECK(pixel(output, 640, 360) == RGB{13, 27, 81});
    invalidate(SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED);
    REQUIRE(stream.blank());
    CHECK(pixel(output, 640, 360) == RGB{});
    invalidate(SDL_EVENT_WINDOW_EXPOSED);
    REQUIRE(stream.blank());
    invalidate(SDL_EVENT_WINDOW_RESTORED);
    CHECK_FALSE(reached_ui);
    game.set_event_listener({});
    stream.close();
    CHECK_FALSE(stream.needs_repaint());
}

TEST_CASE("Stream window: closing the output and interacting with it do not reach the game or UI") {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    Window game({.hidden = true, .surface = WindowSurface::Native});
    game.set_hold_close_requests(true);
    StreamWindow stream;
    REQUIRE(stream.open());
    SDL_Window* output = output_window();
    REQUIRE(output);
    const SDL_WindowID id = SDL_GetWindowID(output);
    bool reached_ui = false;
    game.set_event_listener([&](const SDL_Event& event) {
        if (SDL_GetWindowFromEvent(&event) == output) reached_ui = true;
    });
    SDL_Event ev{};
    ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    ev.button.windowID = id;
    ev.button.button = SDL_BUTTON_LEFT;
    REQUIRE(SDL_PushEvent(&ev));
    ev = {};
    ev.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window.windowID = id;
    REQUIRE(SDL_PushEvent(&ev));
    REQUIRE(game.poll_events());
    CHECK_FALSE(reached_ui);
    CHECK_FALSE(game.input().left_clicked);
    CHECK_FALSE(game.take_close_request());
    CHECK(stream.close_requested());
    game.set_event_listener({});
    REQUIRE(SDL_PushEvent(&ev));
    game.push_key(SDL_SCANCODE_W, true);
    stream.close();
    CHECK_FALSE(stream.is_open());
    CHECK_FALSE(stream.close_requested());
    CHECK_FALSE(output_window());
    REQUIRE(game.poll_events());
    CHECK_FALSE(game.take_close_request());
    CHECK(game.input().key_events.size() == 1);
    REQUIRE(stream.open());
    CHECK_FALSE(stream.close_requested());
    game.push_close_request();
    REQUIRE(game.poll_events());
    CHECK(game.take_close_request());
    CHECK_FALSE(stream.close_requested());
}
} // namespace
