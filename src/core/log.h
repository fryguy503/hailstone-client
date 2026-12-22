#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::log {

enum class Level { Debug, Info, Warn, Error };

void set_level(Level level);
// Whether a line at `level` is written at the level set now.
bool enabled(Level level);
// Writes "[2026-12-09 14:03:22.123] [info] message": the time (the player's time zone, to the millisecond), the
// level's tag and the message, escaped (escape_controls). The file, the console and the recent lines all have the
// time.
void write(Level level, std::string_view message);
// Whether write() also prints each line to stdout (debug, info) and stderr (warn, error); on by default. The file,
// and the recent lines a crash report copies, are written either way. hailstone_tests turns it off, so a run's
// thousands of expected warnings do not bury its report (tests/test_main.cpp).
void set_console(bool on);
// A line for the console alone (stdout, as write's info lines look, when the console is on): never the file nor the
// recent lines a crash or bug report copies. For what has no place in a log, as other players' words (a headless
// box's chat, app/box_console.h).
void console_line(std::string_view message);
// Lines kept on the console's last rows while the log scrolls above them (a headless box's status, app/
// box_console_stats.h), in a console of `columns` x `rows` characters (platform::console_size: VT sequences on). The
// scrolling region is every row above them (DECSTBM), set again when `rows` or their count changes; each is cut to
// the width, its colour codes (SGR) kept and other control characters left out. None takes them and the region away (at exit). Nothing while the console
// is off (set_console).
void console_status(std::span<const std::string> lines, int columns, int rows);
// What console_status writes (tests): `region` is what the region was last set for (rows 0: none), updated.
struct ConsoleStatusRegion {
    int rows = 0, lines = 0;
};
std::string console_status_text(std::span<const std::string> lines, int columns, int rows, ConsoleStatusRegion& region);
// Also writes every line to `path` itself from now on (started empty), as well as to stdout and stderr; for tests
// and tools. A file stops at a size limit (100 MiB), with a last line saying so; the lines after it go to stdout and
// stderr only. False when the file cannot be created: the log then goes to stdout and stderr only.
bool open_file(const std::filesystem::path& path);
// The run's log in `dir` (the client's logs/): <YYYYMMDD-HHMMSS>-<process id>-<name>.log, the time being `start`'s
// in the player's time zone, so a run's files sit together (this one first) and the runs come in the order they
// started. Old run logs go first: of each name the newest 5 stay, and any written in the last day. False as
// open_file.
bool open_run_log(const std::filesystem::path& dir, std::string_view name, std::time_t start);
bool open_run_log(const std::filesystem::path& dir, std::string_view name); // started now
// Moves the log to the run's file <prefix>_<name>.log (`name` <character>_<server>, at a character's zone-in); nothing
// happens when it already writes that file. From the run's first file, the lines written so far are copied into the
// new one, so it holds the whole run, and the first file gets a last line naming it. From another switch's file (a
// second character or server in one run), nothing is copied: each file gets a line naming the other. A file this run
// already wrote (back to the first character) is written on. False, and the log stays where it was, when the file
// cannot be created or no run log is open (open_file).
bool switch_run_log(std::string_view name);
// The size at which the file stops (0: the default, 100 MiB); for tests.
void set_file_limit(std::uint64_t bytes);
// The file the log writes to (empty when none).
std::filesystem::path file_path();
// The files this run's log is in, the one written now first, then the others it wrote (the start-up file, earlier
// characters'); empty when none.
std::vector<std::filesystem::path> run_files();
// The run logs of the run that wrote `file` (the files beside it with its <YYYYMMDD-HHMMSS>-<pid> prefix), `file`
// first and then the last written first; empty when `file` is not named as a run log.
std::vector<std::filesystem::path> files_of_run(const std::filesystem::path& file);
// The last written run log beside `file` of the same name from another run (the character's last run); empty when
// there is none.
std::filesystem::path previous_run_file(const std::filesystem::path& file);
// Closes the file.
void close_file();
// The last lines written (at most 16, each cut to 199 characters), oldest first, one per line, into `out` (always
// NUL-terminated); the length written. It takes no lock and allocates nothing, so a crash handler may call it
// (platform/crash_log.h); a line written meanwhile may come out mixed.
std::size_t copy_recent_lines(char* out, std::size_t size);
// The message as write() puts it: a line break ("\n" or "\r\n") goes on over a line indented two spaces, and the
// other control characters (C0 but tab, and DEL) are written \r or \xHH, so a server's text with a line break or a
// NUL in it cannot make a "[level] ..." line of its own or cut one short. UTF-8 is left as it is, and so is a
// backslash. Without a control character it is `message` itself (`scratch` is not touched, so
// nothing is allocated); else the escaped text, in `scratch`.
std::string_view escape_controls(std::string_view message, std::string& scratch);

// Debug lines are not formatted while the level leaves them out: the per-frame paths log a few (spawn appearances,
// animations), and formatting them cost every frame.
template <typename... Args> void debug(std::format_string<Args...> fmt, Args&&... args) {
    if (!enabled(Level::Debug)) return;
    write(Level::Debug, std::format(fmt, std::forward<Args>(args)...));
}
template <typename... Args> void info(std::format_string<Args...> fmt, Args&&... args) {
    write(Level::Info, std::format(fmt, std::forward<Args>(args)...));
}
template <typename... Args> void warn(std::format_string<Args...> fmt, Args&&... args) {
    write(Level::Warn, std::format(fmt, std::forward<Args>(args)...));
}
template <typename... Args> void error(std::format_string<Args...> fmt, Args&&... args) {
    write(Level::Error, std::format(fmt, std::forward<Args>(args)...));
}

} // namespace hailstone::log
