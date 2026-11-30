#pragma once

// A box set's launch (Hailstone's own): the queue of its windows and when each starts. ClientApp starts the
// processes and reads their status files (core/box_status.h); this decides, so it is tested without either.
//   BoxPacing::Delay  the next window `delay` seconds after the one before
//   BoxPacing::Ready  the next once fewer than max_loading are logging in or loading, `delay` seconds apart at the
//                     least. A window loading longer than kSlow no longer holds the queue (a hung login must not
//                     stop 70 others).
// A window that crashes (its process ends with an error while it was not asked to close) is started again when the
// set says so, kMaxRelaunches times at most.

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "core/box_sets.h"
#include "core/box_status.h"

namespace hailstone::app {

struct BoxRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool operator==(const BoxRect&) const = default;
};

// `count` windows laid out over the displays' usable areas: shared out by area (each display gets its share, in
// order), then on each a grid of the most 16:9 cells. Empty when there is no display or no window.
std::vector<BoxRect> arrange_box_windows(std::size_t count, const std::vector<BoxRect>& displays);

class BoxLauncher {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kSlow{180};
    static constexpr int kMaxRelaunches = 3;

    struct Window {
        BoxEntry entry;
        BoxWindowState state = BoxWindowState::Waiting;
        std::string character; // as its status says
        std::string note;
        bool self = false;  // this window plays it
        int process = -1;   // the caller's id for its process (-1 none)
        int launches = 0;
        bool quit_sent = false;
        bool skipped = false; // left out of this launch (Skip, Stop)
        std::optional<BoxRect> rect;
        Clock::time_point started{};
    };

    // A new launch of `set`'s entries that are on. With `self_plays`, the first is this window's (already logging
    // in: the caller does it). `rects` (when not empty) gives each entry's window its place, in order.
    void start(const BoxSet& set, bool self_plays, Clock::time_point now, std::vector<BoxRect> rects = {});
    void clear() { windows_.clear(); }

    const std::vector<Window>& windows() const { return windows_; }
    const BoxSet& set() const { return set_; }
    bool empty() const { return windows_.empty(); }
    // Something still waits to start.
    bool queued() const;
    // Windows logging in or loading now (those past kSlow do not count).
    int loading(Clock::time_point now) const;
    // The window to start now, if one is due; the caller starts it and calls started() or start_failed().
    std::optional<std::size_t> due(Clock::time_point now) const;
    void started(std::size_t i, int process, Clock::time_point now);
    void start_failed(std::size_t i, std::string why, Clock::time_point now);
    // What a window's status file (or, for this window, the client itself) says.
    void report(std::size_t i, const BoxStatus& status);
    // A process ended with `code`: true when it is started again (the set's relaunch).
    bool exited(int process, int code);
    // The windows' index by process id, or by account.
    std::optional<std::size_t> find_process(int process) const;
    std::optional<std::size_t> find_account(std::string_view username) const;

    void skip(std::size_t i);     // a waiting window is left out
    void stop();                  // every waiting window is left out
    bool relaunch(std::size_t i); // a window that ended (or was left out) waits to start again; false when running
    void note_quit(std::size_t i); // asked to close: its exit is not a crash

private:
    BoxSet set_;
    std::vector<Window> windows_;
    Clock::time_point last_start_{};
    bool any_started_ = false;
};

} // namespace hailstone::app
