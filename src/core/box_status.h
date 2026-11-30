#pragma once

// How a box set's windows and the window that started them talk (Hailstone's own): through small files in
// cache/box/<server id>/, one pair per account, so it works the same on every system and survives the launcher
// being closed and opened again.
//   <account>.status   written by the box window when its state changes, and every few seconds as a heartbeat:
//                      state, the character it plays, a note (the login's error, the retry's wait), the time
//   <account>.cmd      written by the launcher, taken (read and deleted) by the box window: "focus" (raise the
//                      window), "quit" (close it: in the world it camps to the desktop)
// A status whose heartbeat is older than kBoxStatusStale is a window that is gone (or hung): the settings copy then
// takes the character as logged out.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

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
};

inline constexpr std::chrono::seconds kBoxStatusBeat{5};   // a window writes its status at least this often
inline constexpr std::chrono::seconds kBoxStatusStale{20}; // older than this: the window is gone

std::int64_t box_now_seconds(); // the time a status is written with
bool box_status_fresh(const BoxStatus& status, std::int64_t now = box_now_seconds());

std::filesystem::path box_status_dir(std::string_view server_id, const std::filesystem::path& root);
std::filesystem::path box_status_dir(std::string_view server_id); // under platform::cache_dir()

std::string box_status_text(const BoxStatus& status);
std::optional<BoxStatus> parse_box_status(std::string_view text);

bool write_box_status(const std::filesystem::path& dir, std::string_view username, const BoxStatus& status);
std::optional<BoxStatus> read_box_status(const std::filesystem::path& dir, std::string_view username);
void remove_box_status(const std::filesystem::path& dir, std::string_view username);

bool write_box_command(const std::filesystem::path& dir, std::string_view username, std::string_view command);
// The command waiting for this account, deleted once read; nullopt when there is none.
std::optional<std::string> take_box_command(const std::filesystem::path& dir, std::string_view username);

} // namespace hailstone
