#pragma once

// With vertical sync off the Metal module fetches images in advance. They come from
// CAMetalLayer.nextDrawable, which returns only once one is free, and an image the display itself shows is free at its
// next refresh: asked for in the frame, that holds the game to the display's rate. So a thread asks for the next image
// ahead of the frame (FetchAhead), and a frame that finds none there draws into one of the renderer's own, which is not
// shown, as long as the picture on the screen is no older than one refresh (image_wait). Interactive play can
// instead skip the draw, after giving the display up to a refresh to supply an image.

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace hailstone::render::metal {

// Keeps one T ready, made by `fetch` on a thread of its own. An empty T is nothing.
template <class T>
class FetchAhead {
public:
    explicit FetchAhead(std::function<T()> fetch) : fetch_(std::move(fetch)), thread_([this] { run(); }) {}
    // Waits for the fetch under way.
    ~FetchAhead() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }
    FetchAhead(const FetchAhead&) = delete;
    FetchAhead& operator=(const FetchAhead&) = delete;

    // What is ready, or becomes so within `wait`; else nothing. The next one is fetched from now on.
    T take(std::chrono::microseconds wait) {
        std::unique_lock lock(mutex_);
        wanted_ = true; // again, where the last fetch came back with nothing
        changed_.notify_all();
        if (wait.count() > 0) changed_.wait_for(lock, wait, [&] { return static_cast<bool>(ready_); });
        T out = std::exchange(ready_, T{});
        lock.unlock();
        if (out) changed_.notify_all();
        return out;
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        while (true) {
            changed_.wait(lock, [&] { return stop_ || (wanted_ && !ready_); });
            if (stop_) return;
            lock.unlock();
            T made = fetch_();
            lock.lock();
            // Nothing came: asked for again when somebody wants one, not in a loop of its own.
            wanted_ = static_cast<bool>(made);
            ready_ = std::move(made);
            changed_.notify_all();
        }
    }

    std::function<T()> fetch_;
    std::mutex mutex_;
    std::condition_variable changed_;
    T ready_{};
    bool wanted_ = true, stop_ = false;
    std::thread thread_; // last: it uses the others
};

// How long a frame waits for one of the display's images, `since` the last frame that got one began. Not at all within
// one refresh (`hertz`; 0: not known, 60): the display could not show both. After that it waits, so that frames slower
// than the display are all shown. Bounded, for a window the system shows nowhere gets none.
inline std::chrono::microseconds image_wait(std::chrono::microseconds since, float hertz, bool interactive = false) {
    const std::chrono::microseconds refresh(static_cast<long long>(1'000'000.0f / (hertz > 0.0f ? hertz : 60.0f)));
    if (interactive) return refresh < std::chrono::microseconds(25'000) ? refresh : std::chrono::microseconds(25'000);
    return since < refresh ? std::chrono::microseconds(0) : std::chrono::microseconds(100'000);
}

// A capture must get a readable image, and the second image of an interpolated frame follows its own pacing.
constexpr bool require_drawable(bool interactive, bool readback, bool frame_generation, bool benchmark) {
    return interactive && !readback && !frame_generation && !benchmark;
}

} // namespace hailstone::render::metal
