#pragma once

// Private to the Windows renderer module. The host retains ownership of the SDL window.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>

namespace hailstone::platform {

inline HWND d3d12_window(void* window) {
    if (!window) return nullptr;
    const auto properties = SDL_GetWindowProperties(static_cast<SDL_Window*>(window));
    return static_cast<HWND>(SDL_GetPointerProperty(properties, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
}

} // namespace hailstone::platform
