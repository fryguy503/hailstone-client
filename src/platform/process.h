#pragma once

// This process and its threads as the operating system sees them: its id, its memory, a background thread's
// priority, lock files (held for the process's life, held for an object's, and asked about), a C file opened by
// path, an environment variable taken out of the environment, and the system's name for bug reports.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone::platform {

// Whether this process already has the named Windows DLL loaded. Always false elsewhere.
bool loaded_dll(const wchar_t* name);

// This process's id.
unsigned long process_id();

// The process's resident memory (the working set on Windows) in bytes; nullopt where it cannot be read.
std::optional<std::uint64_t> resident_memory();

// Hands the heap's free pages back to the system: glibc keeps what many small blocks leave behind. For after a load
// frees a lot at once; some 40 ms for 1 GB. Does nothing elsewhere.
void return_free_memory();

// Windows PROCESS_MEMORY_COUNTERS_EX::PrivateUsage (private committed bytes, not working set). Returns nullopt
// on other systems, when the query fails or when it reports 0 (Wine); virtual size and RSS are not substitutes for
// private commit.
std::optional<std::uint64_t> private_commit_memory();

// Lowers the calling thread's scheduling priority (nice 10 on Linux, THREAD_PRIORITY_BELOW_NORMAL on Windows), for a
// background loader: the frame and the network come first. Elsewhere it does nothing.
void lower_current_thread_priority();

// Takes `lock` (created when missing) for this process until it ends; on Windows the file goes with it. False only
// when another process holds it; a lock that cannot be made at all (a read-only folder) counts as taken by us.
bool hold_lock_file(const std::filesystem::path& lock);

// A lock file held while this object lives (the actors' presence, net/actor_mesh.h): an exclusive flock on POSIX, a
// handle that shares nothing on Windows. The system lets it go when the process ends, a crash included, so another
// process that can take it knows the holder is gone. Another HeldLock on the same file, in this process too, cannot.
class HeldLock {
public:
    HeldLock() = default;
    ~HeldLock() { release(); }
    HeldLock(const HeldLock&) = delete;
    HeldLock& operator=(const HeldLock&) = delete;

    // Creates `lock` when missing and takes it; false (and `error`) when another holds it or it cannot be made.
    bool take(const std::filesystem::path& lock, std::string& error);
    // Removes the file and lets the lock go.
    void release();
    bool held() const { return handle_ != -1; }

private:
    std::intptr_t handle_ = -1; // a HANDLE on Windows, a descriptor elsewhere
    std::filesystem::path path_;
};

// Whether a live process holds `lock` (a HeldLock, or hold_lock_file): false when the file is missing or the lock
// can be taken, which this lets go again at once.
bool lock_file_held(const std::filesystem::path& lock);

// std::fopen for a path; on Windows by its wide name, so any character in it works. The file is not passed on to the
// processes this one starts (the browser helper and, through it, CEF's): closed across exec on POSIX, a handle that
// is not inheritable on Windows.
std::FILE* open_c_file(const std::filesystem::path& path, const char* mode);

// Windows: a GUI program (no console of its own) started from a console writes its stdout and stderr there from
// now on (a tool's command-line mode). True when it did; elsewhere, where the streams already go to the terminal,
// it does nothing and returns true.
bool attach_parent_console();

// Windows: a console program started with its standard output and error sent to NUL (the box set's launcher starts
// every program so, platform/child_processes.h) still gets a console window of its own, which then stays black. Sends
// both to that console instead. A stream redirected to a file or a pipe, or already the console, is left as it is;
// without a console window, and elsewhere, nothing is done.
void use_own_console_for_output();

// Windows: allocates a console window when this process has none (a GUI-subsystem hailstone_box started with
// --console) and sends stdout and stderr to it. Does nothing if a console already exists or on other platforms.
void open_own_console();

// The title of the console this process writes to (a headless box's window: its character): SetConsoleTitleW on
// Windows; elsewhere the terminal's title escape, written only when stdout is a terminal. Nothing without a console.
void set_console_title(std::string_view title);

// The console stdout writes to, in characters (its window, not its scrollback), with VT sequences on (Windows:
// ENABLE_VIRTUAL_TERMINAL_PROCESSING, Windows 10 1809 and later): for a line kept on its last row (log::
// console_status). Nullopt when stdout is no console (redirected to a file or a pipe) or VT cannot be switched on.
struct ConsoleSize {
    int columns = 0, rows = 0;
};
std::optional<ConsoleSize> console_size();

// Reads the environment variable `name` and removes it from this process's environment, so that the processes it
// starts afterwards do not inherit it (a launcher's ticket: --ticket-env). Nullopt when it is not set. The copy is the
// caller's to wipe (core/wipe.h). Not thread-safe, like the environment itself: call it before threads start.
std::optional<std::string> take_environment_variable(const std::string& name);

// The system, for bug reports: "Linux, CachyOS (kernel 7.3.0-4-cachyos), wayland", "Windows 10.0.26100".
std::string system_description();

} // namespace hailstone::platform
