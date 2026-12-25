#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <optional>
#include <format>
#include <string>
#include <system_error>
#include <vector>

#include "core/path_utf8.h"
#include "core/profile.h"
#include "core/server_profile.h"
#include "platform/local_time.h"
#include "platform/process.h"

namespace hailstone::log {

namespace {
std::atomic<Level> g_level{Level::Info};
std::atomic<bool> g_console{true};
std::mutex g_mutex;
std::FILE* g_file = nullptr; // guarded by g_mutex
std::filesystem::path g_path; // guarded by g_mutex: the file g_file writes
bool g_startup = false;       // guarded by g_mutex: g_file is the run's first, not switch_run_log's
std::filesystem::path g_run_dir; // guarded by g_mutex: open_run_log's folder (empty: open_file's plain file)
std::string g_run_prefix;        // guarded by g_mutex: "<YYYYMMDD-HHMMSS>-<pid>", every file of this run starts so
// guarded by g_mutex: the files this run has written, which a switch back to one of them goes on in
std::vector<std::filesystem::path> g_run_files;
constexpr std::uint64_t kDefaultFileLimit = 100ull * 1024 * 1024;
std::uint64_t g_file_limit = kDefaultFileLimit; // guarded by g_mutex
std::uint64_t g_file_written = 0;               // guarded by g_mutex: bytes in g_file

// The last lines, for a crash report: written under g_mutex, read without it.
constexpr std::size_t kRecentLines = 16;
constexpr std::size_t kRecentLength = 200;
char g_recent[kRecentLines][kRecentLength] = {};
std::atomic<std::size_t> g_recent_next{0}; // the slot the next line goes to (counts up; modulo kRecentLines)

// Each line starts with the time it was written, in the player's time zone, to the millisecond:
// "[2026-12-09 14:03:22.123] [info] ...". The date and second are broken down once a second, not once a line.
constexpr std::size_t kStampSize = 32;
std::time_t g_stamp_second = -1;    // guarded by g_mutex: the second g_stamp_text holds
char g_stamp_text[kStampSize] = {}; // guarded by g_mutex: "2026-12-09 14:03:22"

// The time now, as a line's stamp ("[2026-12-09 14:03:22.123] "), into `out`. Called under g_mutex, so the lines in
// the file stay in the order of their times.
void stamp(char (&out)[kStampSize]) {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto second = floor<seconds>(now);
    const auto ms = static_cast<unsigned>(duration_cast<milliseconds>(now - second).count());
    const std::time_t t = system_clock::to_time_t(second);
    if (t != g_stamp_second) {
        auto tm = platform::local_time(t);
        if (!tm) tm = platform::utc_time(t);
        const std::tm when = tm.value_or(std::tm{});
        std::snprintf(g_stamp_text, sizeof g_stamp_text, "%04d-%02d-%02d %02d:%02d:%02d",
                      (when.tm_year + 1900) % 10000, (when.tm_mon + 1) % 100, when.tm_mday % 100, when.tm_hour % 100,
                      when.tm_min % 100, when.tm_sec % 100);
        g_stamp_second = t;
    }
    std::snprintf(out, kStampSize, "[%.19s.%03u] ", g_stamp_text, ms % 1000); // 19: "2026-12-09 14:03:22"
}

void remember_line(const char* when, const char* tag, std::string_view message) {
    std::size_t n = g_recent_next.load(std::memory_order_relaxed);
    char* line = g_recent[n % kRecentLines];
    std::snprintf(line, kRecentLength, "%s[%s] %.*s", when, tag, static_cast<int>(message.size()), message.data());
    g_recent_next.store(n + 1, std::memory_order_release);
}

bool all_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// A run log's name taken apart: <prefix><name>.log, the prefix being <YYYYMMDD-HHMMSS>-<pid> and the name starting
// with '-' (the run's start-up file: -hailstone, -viewer, -box) or '_' (a character's: _Bob_server). '-' sorts
// before '_', so each run's start-up file comes first among its files.
struct RunLogName {
    std::string prefix; // "20261217-140322-12345"
    std::string name;   // "-hailstone", "_Bob_server"
};

std::optional<RunLogName> parse_run_log(const std::filesystem::path& file) {
    const std::string whole = path_utf8(file.filename());
    std::string_view s = whole;
    if (!s.ends_with(".log")) return std::nullopt;
    s.remove_suffix(4);
    // The start: 8 digits, '-', 6 digits, '-'.
    if (s.size() < 16 || !all_digits(s.substr(0, 8)) || s[8] != '-' || !all_digits(s.substr(9, 6)) || s[15] != '-')
        return std::nullopt;
    // The process id, up to the name's '-' or '_'.
    const std::size_t pid_end = s.find_first_of("-_", 16);
    if (pid_end == std::string_view::npos || pid_end + 1 >= s.size() || !all_digits(s.substr(16, pid_end - 16)))
        return std::nullopt;
    // Cleanup and report collection must leave other timestamped files alone.
    const auto suffix = s.substr(pid_end);
    if (suffix != "-hailstone" && suffix != "-viewer" && suffix != "-box") {
        const auto character = suffix.substr(1);
        const auto separator = character.find('_', 1);
        if (suffix.front() != '_' || separator == std::string_view::npos || separator + 1 == character.size() ||
            sanitize_file_name(character) != character)
            return std::nullopt;
    }
    return RunLogName{std::string(s.substr(0, pid_end)), std::string(suffix)};
}

struct RunLog {
    std::filesystem::path path;
    std::filesystem::file_time_type written;
    RunLogName name;
};

// The run logs in `dir`, the last written first.
std::vector<RunLog> list_run_logs(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::vector<RunLog> logs;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        auto name = parse_run_log(e.path());
        if (!name) continue;
        std::error_code t_ec;
        const auto when = fs::last_write_time(e.path(), t_ec);
        if (!t_ec && e.is_regular_file(t_ec)) logs.push_back({e.path(), when, std::move(*name)});
    }
    std::sort(logs.begin(), logs.end(), [](const RunLog& a, const RunLog& b) { return a.written > b.written; });
    return logs;
}

// Of each name (the start-up's, each character's, the viewer's, a headless box's), the newest few stay, and so does
// any written in the last day (its client may still be running; on Linux and macOS a removed file it writes would
// vanish with its lines). A file still open on Windows stays, and goes at a later start.
void remove_old_run_logs(const std::filesystem::path& dir) {
    constexpr std::size_t kKeptPerName = 5;
    const auto day_ago = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
    std::vector<std::pair<std::string, std::size_t>> seen; // each name, and how many newer ones there are
    for (const RunLog& l : list_run_logs(dir)) {
        auto it = std::find_if(seen.begin(), seen.end(), [&](const auto& n) { return n.first == l.name.name; });
        if (it == seen.end()) it = seen.insert(seen.end(), {l.name.name, 0});
        const std::size_t newer = it->second++;
        if (newer < kKeptPerName || l.written > day_ago) continue;
        std::error_code ec;
        std::filesystem::remove(l.path, ec);
    }
}

// "<YYYYMMDD-HHMMSS>-<process id>" for a run started at `start` (the player's time zone). Two runs of one id in one
// second (the id given again that soon) are not told apart: the second would write over the first's files.
std::string make_run_prefix(std::time_t start) {
    auto tm = platform::local_time(start);
    if (!tm) tm = platform::utc_time(start);
    const std::tm when = tm.value_or(std::tm{});
    char started[24];
    std::snprintf(started, sizeof started, "%04d%02d%02d-%02d%02d%02d-", (when.tm_year + 1900) % 10000,
                  (when.tm_mon + 1) % 100, when.tm_mday % 100, when.tm_hour % 100, when.tm_min % 100,
                  when.tm_sec % 100);
    return started + std::to_string(platform::process_id());
}

// <dir>/<prefix><separator><name>.log.
std::filesystem::path run_log_path(const std::filesystem::path& dir, std::string_view prefix, char separator,
                                   std::string_view name) {
    std::u8string file;
    for (char c : prefix) file.push_back(static_cast<char8_t>(c));
    file.push_back(static_cast<char8_t>(separator));
    for (char c : name) file.push_back(static_cast<char8_t>(c));
    file += u8".log";
    return dir / std::filesystem::path(file);
}

const char* tag(Level level) {
    switch (level) {
    case Level::Debug: return "debug";
    case Level::Info: return "info";
    case Level::Warn: return "warn";
    case Level::Error: return "error";
    }
    return "?";
}

// Opens `path` for this run (g_mutex held). A file this run wrote before (a switch back to a character) goes on where
// it was; any other is started empty.
std::FILE* open_run_file(const std::filesystem::path& path, std::uint64_t& written) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const bool again = std::find(g_run_files.begin(), g_run_files.end(), path) != g_run_files.end();
    written = again ? std::filesystem::file_size(path, ec) : 0;
    if (again && ec) {
        if (ec != std::errc::no_such_file_or_directory) return nullptr;
        written = 0;
    }
    // Read as well as written: switch_run_log copies the start-up file's lines out of it.
    std::FILE* file = platform::open_c_file(path, again ? "a+b" : "w+b");
    if (file && !again) g_run_files.push_back(path);
    return file;
}

// Include the handoff lines in the same budget as ordinary messages. Only the line that
// crosses the limit gets a final notice, even if the character is played again later.
void count_line(std::FILE* file, std::uint64_t& written, int bytes, const char* when) {
    if (bytes <= 0) return;
    written += static_cast<std::uint64_t>(bytes);
    if (written >= g_file_limit)
        std::fprintf(file, "%s[warn] the log reached its limit of %llu bytes: nothing more is written to it in "
                           "this run\n",
                     when, static_cast<unsigned long long>(g_file_limit));
}

// The run's first file (g_mutex held).
bool open_first(const std::filesystem::path& path) {
    std::FILE* file = open_run_file(path, g_file_written);
    if (!file) return false;
    g_file = file;
    g_path = path;
    g_startup = true;
    return true;
}

// close_file's work, with g_mutex held.
void close_locked() {
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
    g_startup = false;
    g_run_dir.clear();
    g_run_prefix.clear();
    g_run_files.clear();
}
} // namespace

void set_level(Level level) { g_level = level; }
void set_console(bool on) { g_console = on; }
bool enabled(Level level) { return level >= g_level.load(); }

bool open_file(const std::filesystem::path& path) {
    std::lock_guard lock(g_mutex);
    close_locked();
    return open_first(path);
}

bool open_run_log(const std::filesystem::path& dir, std::string_view name, std::time_t start) {
    std::lock_guard lock(g_mutex);
    close_locked();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    remove_old_run_logs(dir);
    g_run_dir = dir;
    g_run_prefix = make_run_prefix(start);
    if (open_first(run_log_path(dir, g_run_prefix, '-', name))) return true;
    close_locked();
    return false;
}

bool open_run_log(const std::filesystem::path& dir, std::string_view name) {
    return open_run_log(dir, name, std::time(nullptr));
}

bool switch_run_log(std::string_view name) {
    namespace fs = std::filesystem;
    std::lock_guard lock(g_mutex);
    if (g_run_prefix.empty()) return false;
    const fs::path target = run_log_path(g_run_dir, g_run_prefix, '_', name);
    if (g_file && g_path == target) return true;
    std::uint64_t written = 0;
    std::FILE* next = open_run_file(target, written);
    if (!next) return false; // the log goes on in the file it was in
    char when[kStampSize];
    stamp(when);
    if (g_file) {
        // By file name: the files are side by side.
        const std::string from = path_utf8(g_path.filename()), to = path_utf8(target.filename());
        if (g_startup) {
            // The lines before the character entered the world (the start, the login, character select), so its
            // file stands alone. Read back from the start-up file (written and flushed line by line; at most the
            // size limit), once a run, during the zone-in.
            std::fflush(g_file);
            if (std::fseek(g_file, 0, SEEK_SET) == 0) {
                char buffer[64 * 1024];
                std::size_t n = 0;
                while ((n = std::fread(buffer, 1, sizeof buffer, g_file)) > 0)
                    written += std::fwrite(buffer, 1, n, next);
            }
        }
        if (written < g_file_limit) {
            const int n = g_startup
                ? std::fprintf(next, "%s[info] the lines above were copied from %s\n", when, from.c_str())
                : std::fprintf(next, "%s[info] this run logged to %s until now\n", when, from.c_str());
            count_line(next, written, n, when);
        }
        if (g_file_written < g_file_limit && std::fseek(g_file, 0, SEEK_END) == 0) {
            const int n = std::fprintf(g_file, "%s[info] this run's log goes on in %s\n", when, to.c_str());
            count_line(g_file, g_file_written, n, when);
        }
        std::fclose(g_file);
        g_file = nullptr;
    }
    std::fflush(next);
    g_file = next;
    g_path = target;
    g_startup = false;
    // The copy counts toward the file's size limit; a start-up file that reached it begins this one at it.
    g_file_written = written;
    return true;
}

std::filesystem::path file_path() {
    std::lock_guard lock(g_mutex);
    return g_file ? g_path : std::filesystem::path();
}

std::vector<std::filesystem::path> files_of_run(const std::filesystem::path& file) {
    std::vector<std::filesystem::path> files;
    const auto name = parse_run_log(file);
    if (!name) return files;
    for (const RunLog& l : list_run_logs(file.parent_path()))
        if (l.name.prefix == name->prefix) files.push_back(l.path);
    // `file` first.
    if (auto it = std::find(files.begin(), files.end(), file); it != files.end())
        std::rotate(files.begin(), it, it + 1);
    return files;
}

std::filesystem::path previous_run_file(const std::filesystem::path& file) {
    const auto name = parse_run_log(file);
    if (!name) return {};
    for (const RunLog& l : list_run_logs(file.parent_path()))
        if (l.name.name == name->name && l.name.prefix != name->prefix) return l.path;
    return {};
}

std::vector<std::filesystem::path> run_files() {
    std::lock_guard lock(g_mutex);
    std::vector<std::filesystem::path> files;
    if (!g_file) return files;
    files.push_back(g_path);
    for (const auto& f : g_run_files)
        if (f != g_path) files.push_back(f);
    return files;
}

void set_file_limit(std::uint64_t bytes) {
    std::lock_guard lock(g_mutex);
    g_file_limit = bytes == 0 ? kDefaultFileLimit : bytes;
}

void close_file() {
    std::lock_guard lock(g_mutex);
    close_locked();
}

std::size_t copy_recent_lines(char* out, std::size_t size) {
    if (size == 0) return 0;
    std::size_t at = 0;
    const std::size_t next = g_recent_next.load(std::memory_order_acquire);
    const std::size_t first = next > kRecentLines ? next - kRecentLines : 0;
    for (std::size_t i = first; i < next; ++i) {
        const char* line = g_recent[i % kRecentLines];
        for (std::size_t k = 0; k < kRecentLength && line[k] && at + 1 < size; ++k) out[at++] = line[k];
        if (at + 1 < size) out[at++] = '\n';
    }
    out[at] = '\0';
    return at;
}

std::string_view escape_controls(std::string_view message, std::string& scratch) {
    // A line break goes on over an indented line (a Lua traceback stays readable), which no "[level] " line starts
    // as (app/bug_report.cpp redact_chat takes such lines with the chat line they follow).
    static constexpr std::string_view kContinuation = "\n  ";
    auto control = [](char c) {
        const auto b = static_cast<unsigned char>(c);
        return (b < 0x20 && b != '\t') || b == 0x7f;
    };
    auto first = std::find_if(message.begin(), message.end(), control);
    if (first == message.end()) return message;
    scratch.assign(message.begin(), first);
    static constexpr char kHex[] = "0123456789abcdef";
    for (auto it = first; it != message.end(); ++it) {
        const char c = *it;
        if (!control(c)) scratch.push_back(c);
        else if (c == '\n') scratch += kContinuation;
        else if (c == '\r' && it + 1 != message.end() && it[1] == '\n') {
            scratch += kContinuation; // "\r\n" is one line break
            ++it;
        } else if (c == '\r') scratch += "\\r";
        else {
            const auto b = static_cast<unsigned char>(c);
            scratch += "\\x";
            scratch.push_back(kHex[b >> 4]);
            scratch.push_back(kHex[b & 0xf]);
        }
    }
    return scratch;
}

namespace {
// The console's rows and the status lines the region was set for (0: none); under g_mutex.
ConsoleStatusRegion g_status_region;
} // namespace

std::string console_status_text(std::span<const std::string> lines, int columns, int rows, ConsoleStatusRegion& region) {
    std::string out;
    const int n = static_cast<int>(lines.size());
    if (n == 0 || rows < n + 2 || columns < 10) {
        if (region.rows == 0) return out;
        // The region back to the whole console (DECSTBM homes the cursor: saved and restored), the lines cleared.
        out = "\033" "7\033[r";
        for (int i = 0; i < region.lines; ++i) out += std::format("\033[{};1H\033[2K", region.rows - region.lines + 1 + i);
        out += "\033" "8";
        region = {};
        return out;
    }
    if (rows != region.rows || n != region.lines) {
        // Rows made free below the cursor (line feeds, then back up: at the bottom they scroll), then the region:
        // every row above the status lines.
        out = std::string(static_cast<std::size_t>(n), '\n') +
              std::format("\033[{}A\033" "7\033[1;{}r\033" "8", n, rows - n);
        region = {rows, n};
    }
    out += "\033" "7";
    for (int i = 0; i < n; ++i) {
        // Colour codes (SGR, ESC [ digits and ; ... m) are kept and take no column; any other control character is left
        // out. The colour is reset at the end, so a line cut short leaves none behind.
        const std::string_view text = lines[static_cast<std::size_t>(i)];
        std::string line;
        int width = 0;
        for (std::size_t at = 0; at < text.size(); ++at) {
            const char c = text[at];
            if (c == '\033' && at + 1 < text.size() && text[at + 1] == '[') {
                std::size_t end = at + 2;
                while (end < text.size() && ((text[end] >= '0' && text[end] <= '9') || text[end] == ';')) ++end;
                if (end < text.size() && text[end] == 'm') {
                    line.append(text.substr(at, end - at + 1));
                    at = end;
                    continue;
                }
            }
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) continue;
            if (width >= columns - 1) break;
            line += c;
            ++width;
        }
        out += std::format("\033[{};1H\033[2K{}\033[0m", rows - n + 1 + i, line);
    }
    out += "\033" "8";
    return out;
}

void console_status(std::span<const std::string> lines, int columns, int rows) {
    if (!g_console.load()) return;
    std::lock_guard lock(g_mutex);
    const std::string out = console_status_text(lines, columns, rows, g_status_region);
    if (out.empty()) return;
    std::fputs(out.c_str(), stdout);
    std::fflush(stdout);
}

void console_line(std::string_view message) {
    if (!g_console.load()) return;
    std::string escaped;
    message = escape_controls(message, escaped);
    std::lock_guard lock(g_mutex);
    char when[kStampSize];
    stamp(when);
    std::fprintf(stdout, "%s[%s] %.*s\n", when, tag(Level::Info), static_cast<int>(message.size()), message.data());
    std::fflush(stdout);
}

static core::profile::Severity severity(Level level) {
    switch (level) {
    case Level::Debug: return core::profile::Severity::Debug;
    case Level::Info: return core::profile::Severity::Info;
    case Level::Warn: return core::profile::Severity::Warning;
    case Level::Error: break;
    }
    return core::profile::Severity::Error;
}

void write(Level level, std::string_view message) {
    if (level < g_level.load()) return;
    std::string escaped; // empty, so no allocation, unless the message has a control character
    message = escape_controls(message, escaped);
    core::profile::message(severity(level), message); // before the lock: it needs none
    const core::profile::LockGuard lock(g_mutex, "wait for the log");
    char when[kStampSize];
    stamp(when);
    remember_line(when, tag(level), message);
    if (g_console.load())
        std::fprintf(level >= Level::Warn ? stderr : stdout, "%s[%s] %.*s\n", when, tag(level),
                     static_cast<int>(message.size()), message.data());
    if (g_file && g_file_written < g_file_limit) {
        // Flushed at once, so the file holds everything up to a crash.
        const int n = std::fprintf(g_file, "%s[%s] %.*s\n", when, tag(level), static_cast<int>(message.size()),
                                   message.data());
        count_line(g_file, g_file_written, n, when);
        std::fflush(g_file);
    }
}

} // namespace hailstone::log
