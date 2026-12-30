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
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/box_sets.h"
#include "core/box_status.h"

namespace hailstone::app {

// The command line that starts an entry's process: its window (`hailstone`), or with BoxEntry::headless a box
// (`hailstone_box`, app/box_app.h), which takes the same arguments (--minimized and --background-fps it ignores).
// `exe_suffix`: ".exe" on Windows, else "". Element 0 is the executable's path in `install_dir`.
struct BoxStartArgs {
    std::filesystem::path install_dir;
    std::string exe_suffix;
    std::string server_id;
    std::string game_dir, classic_dir; // the launching window's --game-dir / --classic-dir; "" none
};
std::vector<std::string> box_start_args(const BoxEntry& e, const BoxSet& set, const BoxStartArgs& a);

class BoxLauncher {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kSlow{180};
    static constexpr int kMaxRelaunches = 3;

    struct Window {
        BoxEntry entry;
        std::string set; // the name of the set it was started from, whose options it goes by (set_of)
        BoxWindowState state = BoxWindowState::Waiting;
        std::string character; // as its status says
        std::string note;
        bool self = false;  // this window plays it
        int process = -1;   // the caller's id for its process (-1 none)
        int launches = 0;
        bool quit_sent = false;
        bool skipped = false; // left out of this launch (Skip, Stop)
        Clock::time_point started{};
        bool running() const { return process >= 0; }
    };

    // A new launch of `set`'s entries that are on. With `self_plays`, the first that is not a box (headless) is this
    // window's, first in windows() (already logging in: the caller does it); the others keep the set's order. True
    // when this window plays one: a set of boxes alone leaves this window the launcher (it shows them).
    bool start(const BoxSet& set, bool self_plays, Clock::time_point now);
    // Adds the entries of `set` at `entries` (indices into set.entries) from a window already playing (the in-game
    // Box Set window). The entry whose account is `self_account` is this window's: shown, never started. With no
    // launch yet this becomes one of `set`; an entry already in the launch waits to start again (as relaunch()). A
    // launch takes entries of any number of sets: each window goes by its own set's pacing, background_fps and
    // relaunch, as that set was last added. Returns how many now wait to start.
    std::size_t add(const BoxSet& set, const std::vector<std::size_t>& entries, std::string_view self_account);
    void clear();

    const std::vector<Window>& windows() const { return windows_; }
    // The set window i was started from.
    const BoxSet& set_of(std::size_t i) const;
    bool has_set(std::string_view name) const;
    // The launch's sets as one, for the view: their names joined with ", ", and each account's entry once. The
    // options are the first set's.
    BoxSet all_sets() const;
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
    void keep_set(const BoxSet& set); // in sets_, in place of an older one of its name

    std::vector<BoxSet> sets_;        // in the order they joined
    std::vector<Window> windows_;
    Clock::time_point last_start_{};
    bool any_started_ = false;
};

} // namespace hailstone::app
