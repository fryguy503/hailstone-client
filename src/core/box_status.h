#pragma once

// How a box set's windows and the window that started them talk (Hailstone's own): through small files in
// cache/box/<server id>/, one set per account, so it works the same on every system and survives the launcher
// being closed and opened again.
//   <account>.lock     held (platform::HeldLock) by the window that plays the account, for as long as it runs: the
//                      system lets it go when the process ends, a crash included (the actors' presence does the
//                      same, net/actor_mesh.h)
//   <account>.status   written by that window when its state changes, and only then: state, the character it plays,
//                      a note (the login's error, the retry's wait), the time
//   <account>.cmd      written by the launcher, taken (read and deleted) by the box window: "focus" (raise the
//                      window), "quit" (close it: in the world it camps to the desktop)
//   display.lock       held by the display (the window that keeps the headless boxes' copies) while it runs
//   display.stream     written by the display: the port its stream link publishes on (net/box_link.h). A headless
//                      box's status says its own port and epoch; each connects to the other's.
// A status whose lock no process holds is a window that is gone: the settings copy then takes the character as
// logged out. (A hung window still holds it, and counts as running.) The windows write these files on the file
// thread and read them on its reader thread (core/file_writer.h), never on the frame.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone {

enum class BoxWindowState {
    Waiting,         // in the launcher's queue, not started yet (never written by a window)
    Starting,        // started, nothing heard yet (never written by a window)
    LoggingIn,       // at the login server
    Retrying,        // the login server did not answer: trying again after a wait (note says when)
    ServerSelect,    // picking the world
    CharacterSelect, // at character select (its character not entered, or none set)
    Entering,        // entering the world or zoning
    InWorld,
    Camping,         // in the world, camping out (to character select or the desktop)
    AtLogin,         // back at the login screen (disconnected, camped to it, or the login failed: note says why)
    Exited,          // the window closed itself (the launcher saw its process end; never written by a window)
    Crashed,         // its process ended with an error (never written by a window)
};

const char* box_state_name(BoxWindowState state); // "waiting", "loggingIn" ... (the Lua API's words)
std::optional<BoxWindowState> parse_box_state(std::string_view name);
// Whether a window in this state is still logging in or loading (what BoxPacing::Ready counts).
bool box_state_loading(BoxWindowState state);

struct BoxStatus {
    BoxWindowState state = BoxWindowState::Starting;
    std::string character; // the character it plays ("" none yet)
    std::string note;
    std::int64_t beat = 0; // seconds since 1970 (UTC) when it was written
    // A headless box's stream link (net/box_link.h): the port it publishes on and its epoch's 32 hexadecimal digits;
    // 0 and "" for a box window or a box without one.
    std::uint16_t stream_port = 0;
    std::string epoch;
    // The build it runs (core/build_info.h build_version), with the port: a display attaches only to a box of its own
    // build, since both decode the same packets.
    std::string build;
    // The world it plays (its login's), with the port: a display showing the box finds the character's folder by it
    // (core/character_files.h).
    std::string world;
};

std::int64_t box_now_seconds(); // the time a status is written with

std::filesystem::path box_status_dir(std::string_view server_id, const std::filesystem::path& root);
std::filesystem::path box_status_dir(std::string_view server_id); // under platform::cache_dir()

std::string box_status_text(const BoxStatus& status);
std::optional<BoxStatus> parse_box_status(std::string_view text);

bool write_box_status(const std::filesystem::path& dir, std::string_view username, const BoxStatus& status);
std::optional<BoxStatus> read_box_status(const std::filesystem::path& dir, std::string_view username);
void remove_box_status(const std::filesystem::path& dir, std::string_view username);

// The account's lock file, and whether a running window holds it.
std::filesystem::path box_lock_file(const std::filesystem::path& dir, std::string_view username);
bool box_window_running(const std::filesystem::path& dir, std::string_view username);
// The status of the account's running window: nullopt when no window holds its lock (or it wrote none).
std::optional<BoxStatus> read_running_box_status(const std::filesystem::path& dir, std::string_view username);

// The display's files: its lock, and the port in display.stream, which read_display_stream gives only while a display
// holds the lock (nullopt: none runs, or it wrote no port).
std::filesystem::path display_lock_file(const std::filesystem::path& dir);
bool write_display_stream(const std::filesystem::path& dir, std::uint16_t port);
std::optional<std::uint16_t> read_display_stream(const std::filesystem::path& dir);
void remove_display_stream(const std::filesystem::path& dir);
// The same two on the file thread, for the frame.
void save_display_stream_later(const std::filesystem::path& dir, std::uint16_t port);
void remove_display_stream_later(const std::filesystem::path& dir);

bool write_box_command(const std::filesystem::path& dir, std::string_view username, std::string_view command);

// The same writes handed to the file thread (core/file_writer.h), for the frame.
void save_box_status_later(const std::filesystem::path& dir, std::string_view username, const BoxStatus& status);
void remove_box_status_later(const std::filesystem::path& dir, std::string_view username);
void send_box_command_later(const std::filesystem::path& dir, std::string_view username, std::string_view command);
// Before launching a new window, discard both pending and already claimed commands from the old one.
void clear_box_commands(const std::filesystem::path& dir, std::string_view username);
// The command waiting for this account, deleted once read; nullopt when there is none.
std::optional<std::string> take_box_command(const std::filesystem::path& dir, std::string_view username);

// The frame's view of other windows' statuses: update() starts a read of the accounts on the reader thread (one at a
// time, `interval` apart at most), and live() answers from the last read that came back.
class BoxStatusWatch {
public:
    using Clock = std::chrono::steady_clock;
    // True when a read came back since the last call.
    bool update(const std::filesystem::path& dir, std::vector<std::string> usernames, Clock::time_point now,
                Clock::duration interval);
    // The account's running window's status in `dir` as last read; nullopt when none runs (or not read yet).
    std::optional<BoxStatus> live(const std::filesystem::path& dir, std::string_view username) const;
    // Forgets what was read (a window started again: its old status is not the new one's); the next update() reads.
    void clear() {
        last_.clear();
        next_ = {};
    }

private:
    struct Entry {
        std::filesystem::path dir;
        std::string username;
        std::optional<BoxStatus> status;
    };
    std::vector<Entry> last_;
    std::future<std::vector<Entry>> reading_;
    Clock::time_point next_{};
};

} // namespace hailstone
