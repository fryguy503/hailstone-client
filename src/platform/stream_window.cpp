#include "platform/stream_window.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "core/server_profile.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace hailstone::platform {
namespace {
constexpr char kOutput[] = "hailstone.stream_window";

#ifdef _WIN32
LRESULT CALLBACK stream_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    // SDL forwards the message after queuing our close request. The worker must join before DestroyWindow.
    if (message == WM_CLOSE) return 0;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

// A normal GDI window clips drawing at the desktop edges. A fully opaque layered window gets a complete
// backing image for Window Capture, even when Native is larger than the screen. WS_EX_LAYERED cannot be
// used on SDL's CS_OWNDC class, so give SDL an external HWND and keep its usual event handling.
SDL_Window* make_layered_window(int width, int height) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = stream_window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"HailstoneStreamOutput";
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;

    constexpr DWORD style = WS_OVERLAPPEDWINDOW;
    constexpr DWORD ex_style = WS_EX_LAYERED | WS_EX_NOACTIVATE;
    RECT rect{0, 0, width, height};
    if (!AdjustWindowRectEx(&rect, style, FALSE, ex_style)) return nullptr;
    HWND hwnd = CreateWindowExW(ex_style, wc.lpszClassName, L"", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return nullptr;
    SDL_Window* window = nullptr;
    const auto props = SDL_CreateProperties();
    if (props && SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA) &&
        SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, hwnd) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_NOT_FOCUSABLE | SDL_WINDOW_HIDDEN))
        window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (window && SDL_SetWindowTitle(window, kStreamWindowTitle) && SDL_SetWindowSize(window, width, height))
        return window;
    if (window) SDL_DestroyWindow(window);
    DestroyWindow(hwnd);
    return nullptr;
}
#endif

SDL_Window* make_stream_window(int width, int height) {
#ifdef _WIN32
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver && std::string_view(driver) == "windows") return make_layered_window(width, height);
#endif
    return SDL_CreateWindow(kStreamWindowTitle, width, height,
                            SDL_WINDOW_RESIZABLE | SDL_WINDOW_NOT_FOCUSABLE | SDL_WINDOW_HIDDEN);
}

bool SDLCALL keep_other_events(void* window, SDL_Event* event) {
    return SDL_GetWindowFromEvent(event) != window;
}

SDL_Rect fit_image(const SDL_Surface& dst, int width, int height) {
    const auto w = static_cast<std::int64_t>(dst.w) * height;
    const auto h = static_cast<std::int64_t>(dst.h) * width;
    const int fit_w = w <= h ? dst.w : std::max(1, static_cast<int>(h / height));
    const int fit_h = h <= w ? dst.h : std::max(1, static_cast<int>(w / width));
    return {(dst.w - fit_w) / 2, (dst.h - fit_h) / 2, fit_w, fit_h};
}

bool draw_vitals(SDL_Surface* dst, SDL_Rect image, const std::array<int, 3>& vitals) {
    if (image.w < 120 || image.h < 80) return true;
    constexpr SDL_Color colors[] = {{219, 64, 79, 255}, {72, 143, 255, 255}, {248, 194, 66, 255}};
    const int height = std::max(4, std::min(image.h / 80, image.w / 140));
    const int width = std::clamp(image.w / 6, 60, 1200);
    const int x = image.x + height * 2;
    int y = image.y + height * 2;
    for (std::size_t i = 0; i < vitals.size(); ++i) {
        if (vitals[i] < 0) continue;
        SDL_Rect border{x - 1, y - 1, width + 2, height + 2};
        SDL_Rect bar{x, y, width, height};
        if (!SDL_FillSurfaceRect(dst, &border, SDL_MapSurfaceRGB(dst, 9, 12, 18)) ||
            !SDL_FillSurfaceRect(dst, &bar, SDL_MapSurfaceRGB(dst, 41, 49, 65))) return false;
        bar.w = (width * std::min(100, vitals[i]) + 50) / 100;
        const auto color = colors[i];
        if (bar.w && !SDL_FillSurfaceRect(dst, &bar, SDL_MapSurfaceRGB(dst, color.r, color.g, color.b))) return false;
        y += height + std::max(3, height / 2);
    }
    return true;
}
} // namespace

// One owned buffer. Only the game thread submits, and it cannot reuse the buffer until it has
// consumed the completion. No worker ever holds a mapped Vulkan pointer or an SDL window surface.
struct StreamWindow::Output {
    std::vector<std::byte> pixels;
    int width = 0, height = 0, out_width = 0, out_height = 0;
    bool bgra = false;
    std::array<int, 3> vitals{};
    SDL_Surface* picture = nullptr;
#ifdef _WIN32
    HWND hwnd = nullptr;
#endif
    std::mutex mutex;
    std::condition_variable wake;
    bool pending = false, stop = false;
    std::atomic<bool> done{false};
    bool success = false;
    std::thread worker;

    explicit Output(SDL_Window* window) {
#ifdef _WIN32
        hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                       SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
#else
        (void)window;
#endif
        worker = std::thread([this] {
            name_thread("stream output");
            CrashStack stack;
            std::unique_lock lock(mutex);
            for (;;) {
                wake.wait(lock, [this] { return pending || stop; });
                if (stop) return;
                pending = false;
                lock.unlock();
                success = draw();
                lock.lock();
                done.store(true, std::memory_order_release);
                wake.notify_all();
            }
        });
    }

    ~Output() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        wake.notify_one();
        worker.join();
        SDL_DestroySurface(picture);
    }

    bool draw() {
        if (!picture || picture->w != out_width || picture->h != out_height) {
            SDL_DestroySurface(picture);
            picture = SDL_CreateSurface(out_width, out_height, SDL_PIXELFORMAT_BGRX32);
            if (!picture) return false;
        }
        const auto image = fit_image(*picture, width, height);
        if ((image.w != picture->w || image.h != picture->h) &&
            !SDL_FillSurfaceRect(picture, nullptr, SDL_MapSurfaceRGB(picture, 0, 0, 0))) return false;
        // Ignore the alpha byte. In particular it must never blend in a previous picture.
        const auto format = bgra ? SDL_PIXELFORMAT_BGRX32 : SDL_PIXELFORMAT_RGBX32;
        auto* source = SDL_CreateSurfaceFrom(width, height, format, pixels.data(), width * 4);
        if (!source) return false;
        const bool copied = SDL_BlitSurfaceScaled(source, nullptr, picture, &image, SDL_SCALEMODE_NEAREST);
        SDL_DestroySurface(source);
        if (!copied || !draw_vitals(picture, image, vitals)) return false;
#ifdef _WIN32
        // SDL_UpdateWindowSurface is main-thread only. Publish the top-down DIB directly on Windows.
        // Both GetDC and ReleaseDC run on this thread. close() joins it before destroying the HWND.
        if (hwnd) {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = picture->pitch / 4;
            info.bmiHeader.biHeight = -out_height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            HDC dc = GetDC(hwnd);
            if (!dc) return false;
            const int lines = StretchDIBits(dc, 0, 0, out_width, out_height, 0, 0, out_width, out_height,
                                            picture->pixels, &info, DIB_RGB_COLORS, SRCCOPY);
            ReleaseDC(hwnd, dc);
            // An obscured or minimized window may have an empty visible region.
            return lines != -1;
        }
#endif
        return true;
    }

    bool publish(SDL_Window* window) const {
#ifdef _WIN32
        if (hwnd) return true;
#endif
        // On SDL-only drivers the main thread does just the final surface transfer, never scaling.
        SDL_Surface* dst = SDL_GetWindowSurface(window);
        if (!dst) return false;
        if (dst->w != out_width || dst->h != out_height) return true; // resized during preparation
        return SDL_BlitSurface(picture, nullptr, dst, nullptr) && SDL_UpdateWindowSurface(window);
    }
};

StreamWindow::StreamWindow() = default;
StreamWindow::~StreamWindow() { close(); }

bool StreamWindow::open(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (window_ && requested_width_ == width && requested_height_ == height) return true;
    requested_width_ = width;
    requested_height_ = height;
    if (window_) {
        wait_idle();
        return SDL_SetWindowSize(window_, width, height) && blank();
    }
    window_ = make_stream_window(width, height);
    if (!window_) return false;
    try {
        output_ = std::make_unique<Output>(window_);
    } catch (const std::exception&) {
        close();
        return false;
    }
    if (!SDL_SetPointerProperty(SDL_GetWindowProperties(window_), kOutput, this) || !blank() ||
        !SDL_ShowWindow(window_)) {
        close();
        return false;
    }
    return true;
}

void StreamWindow::handle_event(SDL_Window* window, const SDL_Event& event) {
    if (event.type < SDL_EVENT_WINDOW_FIRST || event.type > SDL_EVENT_WINDOW_LAST) return;
    auto* stream = static_cast<StreamWindow*>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), kOutput, nullptr));
    if (!stream) return;
    switch (event.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: stream->close_requested_ = true; break;
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_RESTORED: stream->needs_repaint_ = true; break;
    default: break;
    }
}

void StreamWindow::close() {
    if (!window_) return;
    // Once the window is destroyed SDL can no longer route its queued input by window ID.
    SDL_FilterEvents(keep_other_events, window_);
    output_.reset();
    busy_ = false;
#ifdef _WIN32
    HWND external = nullptr;
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_EXTERNAL)
        external = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window_),
                                                           SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
#endif
    SDL_DestroyWindow(window_);
#ifdef _WIN32
    if (external) DestroyWindow(external);
#endif
    window_ = nullptr;
    close_requested_ = false;
    needs_repaint_ = false;
}

bool StreamWindow::minimized() const {
    return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0;
}

bool StreamWindow::can_capture() const {
    return window_ && !close_requested_ && !busy_ && !minimized();
}

bool StreamWindow::pump() {
    if (!busy_ || !output_->done.load(std::memory_order_acquire)) return true;
    busy_ = false;
    if (!output_->success || !output_->publish(window_)) return false;
    // One resized while its picture was made still shows no picture of that size.
    int w = 0, h = 0;
    if (!SDL_GetWindowSizeInPixels(window_, &w, &h)) return false;
    needs_repaint_ = w != output_->out_width || h != output_->out_height;
    return true;
}

void StreamWindow::wait_idle() {
    if (!busy_) return;
    std::unique_lock lock(output_->mutex);
    output_->wake.wait(lock, [this] { return output_->done.load(std::memory_order_acquire); });
}

bool StreamWindow::blank() {
    // A previously accepted frame must never overwrite this clear, including after a zone change.
    wait_idle();
    busy_ = false;
#ifdef _WIN32
    // Keep this HWND on the same presentation path for its lifetime. Asking SDL for an accelerated
    // window surface can recreate the underlying native window, invalidating both the worker and OBS.
    if (output_ && output_->hwnd) {
        RECT area{};
        if (!GetClientRect(output_->hwnd, &area)) return false;
        HDC dc = GetDC(output_->hwnd);
        if (!dc) return false;
        const bool cleared = !area.right || !area.bottom || PatBlt(dc, 0, 0, area.right, area.bottom, BLACKNESS);
        ReleaseDC(output_->hwnd, dc);
        if (!cleared) return false;
        needs_repaint_ = false;
        return true;
    }
#endif
    SDL_Surface* dst = window_ ? SDL_GetWindowSurface(window_) : nullptr;
    if (!dst || !SDL_FillSurfaceRect(dst, nullptr, SDL_MapSurfaceRGB(dst, 0, 0, 0)) ||
        !SDL_UpdateWindowSurface(window_)) return false;
    needs_repaint_ = false;
    return true;
}

bool StreamWindow::present(std::span<const std::byte> pixels, int width, int height, bool bgra, std::array<int, 3> vitals) {
    if (!window_ || close_requested_ || width <= 0 || height <= 0 || width > std::numeric_limits<int>::max() / 4 ||
        static_cast<std::uint64_t>(width) * height * 4 != pixels.size()) return false;
    if (!can_capture()) return true;
    Output& out = *output_;
    if (!SDL_GetWindowSizeInPixels(window_, &out.out_width, &out.out_height)) return false;
    if (out.out_width <= 0 || out.out_height <= 0) return true;
    try {
        out.pixels.resize(pixels.size());
    } catch (const std::exception&) {
        return false;
    }
    std::memcpy(out.pixels.data(), pixels.data(), pixels.size());
    out.width = width;
    out.height = height;
    out.bgra = bgra;
    out.vitals = vitals;
    busy_ = true;
    {
        std::lock_guard lock(out.mutex);
        out.done.store(false, std::memory_order_relaxed);
        out.pending = true;
    }
    out.wake.notify_one();
    return true;
}

} // namespace hailstone::platform
