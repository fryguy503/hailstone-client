#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <span>

union SDL_Event;
struct SDL_Window;

namespace hailstone::platform {

// The main thread still owns SDL windows and events. A single worker owns the stream picture.
class StreamWindow {
public:
    StreamWindow();
    ~StreamWindow();
    StreamWindow(const StreamWindow&) = delete;
    StreamWindow& operator=(const StreamWindow&) = delete;

    // Reapply the requested size only when it changes, so the viewer may resize the window by hand.
    bool open(int width = 1280, int height = 720);
    void close();
    bool is_open() const { return window_ != nullptr; }
    bool close_requested() const { return close_requested_; }
    // The window surface can be lost even while the output should stay black.
    bool needs_repaint() const { return needs_repaint_; }
    bool minimized() const;
    // Poll once per game loop, even on a frame without a new picture. Never queue behind a slow output.
    bool pump();
    bool can_capture() const;
    // Wait for the one outstanding picture. Only for a privacy transition, teardown or a test.
    void wait_idle();
    bool blank();
    // Copies borrowed Vulkan pixels before the slot is reused. Busy submissions are dropped successfully.
    // Optional HP, mana and endurance percentages (-1 hides a bar).
    bool present(std::span<const std::byte> pixels, int width, int height, bool bgra,
                 std::array<int, 3> vitals = {-1, -1, -1});

private:
    friend class Window;
    static void handle_event(SDL_Window* window, const SDL_Event& event);
    struct Output;
    SDL_Window* window_ = nullptr;
    std::unique_ptr<Output> output_;
    int requested_width_ = 0, requested_height_ = 0;
    bool busy_ = false;
    bool close_requested_ = false;
    bool needs_repaint_ = false;
};

} // namespace hailstone::platform
