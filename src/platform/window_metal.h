#pragma once

// The SDL window belongs to the client. The Metal renderer owns this view
// and removes it before a device restart or window destruction.
#include <SDL3/SDL_metal.h>
#include <SDL3/SDL_video.h>
#import <QuartzCore/CAMetalLayer.h>

namespace hailstone::platform {

class MetalWindow {
public:
    explicit MetalWindow(void* window) : window_(static_cast<SDL_Window*>(window)),
        view_(window_ ? SDL_Metal_CreateView(window_) : nullptr) {}
    ~MetalWindow() {
        if (view_) SDL_Metal_DestroyView(view_);
    }
    MetalWindow(const MetalWindow&) = delete;
    MetalWindow& operator=(const MetalWindow&) = delete;

    CAMetalLayer* layer() const {
        return view_ ? (__bridge CAMetalLayer*)SDL_Metal_GetLayer(view_) : nil;
    }
    bool hidden() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) != 0; }
    bool minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }

private:
    SDL_Window* window_;
    SDL_MetalView view_;
};

} // namespace hailstone::platform
