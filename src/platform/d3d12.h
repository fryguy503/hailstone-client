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

// An event a Direct3D 12 fence sets (ID3D12Fence::SetEventOnCompletion), so the thread waiting for the GPU sleeps.
// Without one (a null event) the runtime decides how the call blocks.
class FenceEvent {
public:
    FenceEvent() : handle_(CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS)) {}
    ~FenceEvent() {
        if (handle_) CloseHandle(handle_);
    }
    FenceEvent(const FenceEvent&) = delete;
    FenceEvent& operator=(const FenceEvent&) = delete;
    HANDLE handle() const { return handle_; }
    // After SetEventOnCompletion: returns once the fence reached its value.
    bool wait() const { return WaitForSingleObjectEx(handle_, INFINITE, FALSE) == WAIT_OBJECT_0; }

private:
    HANDLE handle_ = nullptr;
};

// A handle the renderer module was given and must close (a swap chain's frame-latency waitable object).
class OwnedHandle {
public:
    OwnedHandle() = default;
    explicit OwnedHandle(HANDLE handle) : handle_(handle) {}
    ~OwnedHandle() {
        if (handle_) CloseHandle(handle_);
    }
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    OwnedHandle(OwnedHandle&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    OwnedHandle& operator=(OwnedHandle&& other) noexcept {
        if (this != &other) {
            if (handle_) CloseHandle(handle_);
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }
    explicit operator bool() const { return handle_ != nullptr; }
    // Asleep until it is signalled or `timeout_ms` passed; true when signalled.
    bool wait(DWORD timeout_ms) const { return WaitForSingleObjectEx(handle_, timeout_ms, TRUE) == WAIT_OBJECT_0; }

private:
    HANDLE handle_ = nullptr;
};

} // namespace hailstone::platform
