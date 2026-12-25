#pragma once

// The marks a profiler's timeline is made of (docs/dev-ui.md "A Tracy build"): frames, zones on a thread, plots and
// the GPU's passes. Only a build configured with HAILSTONE_TRACY=ON has a profiler, and only core/profile.cpp and
// core/gpu_memory.cpp know which one; in every other build all of this is empty and leaves nothing in the binary.
//
// With a profiler built in but no viewer connected, each call is one check. Any thread may use Zone and plot.

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace hailstone::core::profile {

#ifdef HAILSTONE_TRACY

inline constexpr bool kEnabled = true;

// A viewer is connected: what a caller would only gather for it is worth gathering.
bool connected();
// Says in the log that this build has the profiler, and what that means for sharing it, and gives a viewer that
// connects now or later the build's version. Once, at the start. With HAILSTONE_TRACY_WAIT=<seconds> in the environment
// it then waits for a viewer, that long at most, so that the start is recorded too.
void log_start();
// One frame of the main loop ends and the next begins.
void frame_mark();
// The calling thread's name on the timeline (platform::name_thread calls it).
void thread_name(const char* name);
// This frame may send the plots that need no point each frame (memory, counts): true for one frame in a tenth of a
// second while a viewer is connected. frame_mark's thread only.
bool sampling();
// Bytes over time; as plot otherwise. frame_mark's thread only.
void plot_memory(const char* name, std::uint64_t bytes);
// A value over time. `name` stays valid for the process's life (a literal or frame_sections::intern).
void plot(const char* name, float value);
// A line of text at this moment (core::log::write's lines). A line longer than Tracy takes is cut.
enum class Severity : std::uint8_t { Debug, Info, Warning, Error };
void message(Severity severity, std::string_view text);
// A GPU frame's passes: pass i, `names[i]`, ran from `times_ns[i]` to `times_ns[i + 1]` on the steady clock. On one
// thread, frame_mark's. A frame that began before the viewer connected is left out: Tracy cannot place it.
void gpu_passes(std::span<const char* const> names, std::span<const std::int64_t> times_ns);

// The time from its making to its end, on the calling thread, as `name` (copied; null: nothing). Zones nest.
class Zone {
public:
    explicit Zone(const char* name);
    ~Zone();
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;

private:
    std::uint64_t connection_ = 0;
    std::uint32_t id_ = 0;
    bool active_ = false;
};

// Zones one after the other in code that has no scopes of its own: next() ends the one before it, as end() and the
// scope's end do. Zones made in between must end first.
class Steps {
public:
    void next(const char* name) { zone_.emplace(name); }
    void end() { zone_.reset(); }

private:
    std::optional<Zone> zone_;
};

// What a section tells of: Tracy keeps the sections of one kind together.
enum class SectionKind : std::uint8_t { Stage = 1, ServerWait = 2 };

// A stretch of many frames, too long for a zone, that statistics and the comparison of two traces can be limited to:
// Tracy's sections. Sections of two objects may overlap. At its end a message gives the length, which Tracy's command
// line tools print for no section. Only what a viewer saw counts: one that connects halfway gets the section from the
// next set on. One thread at a time.
class Section {
public:
    explicit Section(SectionKind kind) : kind_(kind) {}
    ~Section() { set(nullptr); }
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
    // It is `name` (copied) from here on; null: nothing. Called each frame: the same name goes on.
    void set(const char* name);

private:
    std::string name_;
    std::int64_t start_ns_ = 0;
    std::uint64_t connection_ = 0;
    std::uint32_t id_ = 0; // Tracy's; 0: no section is open
    SectionKind kind_;
};

// Takes `mutex`, with a zone `what` ("wait for ...") only when another thread has it.
template <class Mutex>
void take(Mutex& mutex, const char* what) {
    if (mutex.try_lock()) return;
    const Zone zone(what);
    mutex.lock();
}

// std::lock_guard, and what makes a std::unique_lock, for a lock whose wait shows on the timeline.
template <class Mutex>
class LockGuard {
public:
    LockGuard(Mutex& mutex, const char* what) : lock_((take(mutex, what), mutex), std::adopt_lock) {}

private:
    std::lock_guard<Mutex> lock_;
};

template <class Mutex>
std::unique_lock<Mutex> unique_lock(Mutex& mutex, const char* what) {
    take(mutex, what);
    return std::unique_lock<Mutex>(mutex, std::adopt_lock);
}

#else

inline constexpr bool kEnabled = false;

inline constexpr bool connected() { return false; }
inline void log_start() {}
inline void frame_mark() {}
inline void thread_name(const char*) {}
inline constexpr bool sampling() { return false; }
inline void plot_memory(const char*, std::uint64_t) {}
inline void plot(const char*, float) {}
enum class Severity : std::uint8_t { Debug, Info, Warning, Error };
inline void message(Severity, std::string_view) {}
inline void gpu_passes(std::span<const char* const>, std::span<const std::int64_t>) {}

class [[maybe_unused]] Zone {
public:
    explicit Zone(const char*) {}
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;
};

class [[maybe_unused]] Steps {
public:
    void next(const char*) {}
    void end() {}
};

enum class SectionKind : std::uint8_t { Stage = 1, ServerWait = 2 };

class [[maybe_unused]] Section {
public:
    explicit Section(SectionKind) {}
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
    void set(const char*) {}
};

template <class Mutex>
class LockGuard {
public:
    LockGuard(Mutex& mutex, const char*) : lock_(mutex) {}

private:
    std::lock_guard<Mutex> lock_;
};

template <class Mutex>
std::unique_lock<Mutex> unique_lock(Mutex& mutex, const char*) {
    return std::unique_lock<Mutex>(mutex);
}

#endif

} // namespace hailstone::core::profile
