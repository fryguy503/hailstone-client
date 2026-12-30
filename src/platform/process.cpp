#include "platform/process.h"
#include "platform/file_lock.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>

#include <SDL3/SDL_platform.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#endif

namespace hailstone::platform {

bool loaded_dll(const wchar_t* name) {
#if defined(_WIN32)
    return GetModuleHandleW(name) != nullptr;
#else
    (void)name;
    return false;
#endif
}

unsigned long process_id() {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(::getpid());
#endif
}

void return_free_memory() {
#if defined(__GLIBC__)
    ::malloc_trim(0);
#endif
}

std::optional<std::uint64_t> resident_memory() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return pmc.WorkingSetSize;
    return std::nullopt;
#elif defined(__APPLE__)
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        return info.resident_size;
    return std::nullopt;
#elif defined(__linux__)
    std::FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return std::nullopt;
    char line[128] = {};
    bool ok = std::fgets(line, sizeof line, f) != nullptr;
    std::fclose(f);
    if (!ok) return std::nullopt;
    // "size resident shared ..." in pages.
    char* end = nullptr;
    std::strtoull(line, &end, 10);
    char* after = nullptr;
    unsigned long long resident = std::strtoull(end, &after, 10);
    if (after == end) return std::nullopt;
    return static_cast<std::uint64_t>(resident) * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
#else
    return std::nullopt;
#endif
}

std::optional<std::uint64_t> private_commit_memory() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = static_cast<DWORD>(sizeof counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             static_cast<DWORD>(sizeof counters)) &&
        counters.PrivateUsage > 0) // Wine reports 0: not measured there
        return static_cast<std::uint64_t>(counters.PrivateUsage);
#endif
    return std::nullopt;
}

void lower_current_thread_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#endif
}

bool hold_lock_file(const std::filesystem::path& lock) {
#if defined(_WIN32)
    // No sharing: a second open fails while this handle lives; the file goes when the process ends.
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h != INVALID_HANDLE_VALUE) return true; // kept open until the process ends
    // Only another holder makes it taken; any other failure (a read-only folder) is no lock possible, as on POSIX.
    return GetLastError() != ERROR_SHARING_VIOLATION;
#else
    int fd = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return true; // no lock possible (a read-only folder)
    if (lock_open_file(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    return true; // fd kept open: the lock lasts until the process ends
#endif
}

bool HeldLock::take(const std::filesystem::path& lock, std::string& error) {
    release();
#if defined(_WIN32)
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = GetLastError() == ERROR_SHARING_VIOLATION ? "another process holds it"
                                                          : std::format("cannot open it (error {})", GetLastError());
        return false;
    }
    handle_ = reinterpret_cast<std::intptr_t>(h);
#else
    const int fd = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        error = std::format("cannot open it (errno {})", errno);
        return false;
    }
    if (lock_open_file(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        error = "another process holds it";
        return false;
    }
    handle_ = fd;
#endif
    path_ = lock;
    return true;
}

void HeldLock::release() {
    if (handle_ == -1) return;
#if defined(_WIN32)
    CloseHandle(reinterpret_cast<HANDLE>(handle_)); // (the file goes with the handle: FILE_FLAG_DELETE_ON_CLOSE)
#else
    ::unlink(path_.c_str()); // before the lock goes: no other process takes a file that is about to vanish
    ::close(static_cast<int>(handle_));
#endif
    handle_ = -1;
    path_.clear();
}

bool lock_file_held(const std::filesystem::path& lock) {
#if defined(_WIN32)
    HANDLE h = CreateFileW(lock.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return false;
#else
    const int fd = ::open(lock.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool held = lock_open_file(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    ::close(fd); // (and the lock with it, when this took it)
    return held;
#endif
}

std::FILE* open_c_file(const std::filesystem::path& path, const char* mode) {
#if defined(_WIN32)
    std::wstring wide_mode;
    for (const char* c = mode; *c; ++c) wide_mode += static_cast<wchar_t>(*c);
    wide_mode += L'N'; // _O_NOINHERIT: SDL starts the helpers with bInheritHandles, which passes on every other handle
    return _wfopen(path.c_str(), wide_mode.c_str());
#else
    std::string closed_on_exec = mode;
#if defined(__linux__)
    closed_on_exec += 'e'; // O_CLOEXEC at the open itself (glibc, musl)
#endif
    std::FILE* f = std::fopen(path.c_str(), closed_on_exec.c_str());
    // Elsewhere (and should the C library not know 'e') afterwards: SDL's posix_spawn closes nothing it is not told to.
    if (f)
        if (const int flags = ::fcntl(::fileno(f), F_GETFD); flags >= 0 && (flags & FD_CLOEXEC) == 0)
            ::fcntl(::fileno(f), F_SETFD, flags | FD_CLOEXEC);
    return f;
#endif
}

std::optional<std::string> take_environment_variable(const std::string& name) {
    if (name.empty() || name.find('=') != std::string::npos || name.find('\0') != std::string::npos) return std::nullopt;
#if defined(_WIN32)
    // The process's own block (GetEnvironmentVariableW, what CreateProcess hands a child), by wide names so any
    // character works; _wputenv_s with an empty value removes it from that block and the CRT's copy alike.
    const int wn = MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), nullptr, 0);
    if (wn <= 0) return std::nullopt;
    std::wstring wname(static_cast<std::size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, name.data(), static_cast<int>(name.size()), wname.data(), wn);
    const DWORD need = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (need == 0) return std::nullopt; // not set (an empty value reads as set, with need 1)
    std::wstring wvalue(need, L'\0');
    const DWORD got = GetEnvironmentVariableW(wname.c_str(), wvalue.data(), need);
    wvalue.resize(got < need ? got : 0);
    std::string value;
    if (!wvalue.empty()) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, wvalue.data(), static_cast<int>(wvalue.size()), nullptr, 0,
                                          nullptr, nullptr);
        if (n > 0) {
            value.resize(static_cast<std::size_t>(n));
            WideCharToMultiByte(CP_UTF8, 0, wvalue.data(), static_cast<int>(wvalue.size()), value.data(), n, nullptr,
                                nullptr);
        }
        SecureZeroMemory(wvalue.data(), wvalue.size() * sizeof(wchar_t));
    }
    _wputenv_s(wname.c_str(), L"");
    SetEnvironmentVariableW(wname.c_str(), nullptr);
    return value;
#else
    const char* found = std::getenv(name.c_str());
    if (!found) return std::nullopt;
    std::string value(found);
    ::unsetenv(name.c_str());
    return value;
#endif
}

std::string system_description() {
    std::string out = SDL_GetPlatform();
#if defined(_WIN32)
    // GetVersionEx answers what the manifest claims; ntdll's RtlGetVersion the real version.
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (auto get = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))) {
            OSVERSIONINFOW v{};
            v.dwOSVersionInfoSize = sizeof v;
            if (get(&v) == 0) out += std::format(" {}.{}.{}", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
        }
#else
    if (std::ifstream in("/etc/os-release", std::ios::binary); in) {
        std::stringstream text;
        text << in.rdbuf();
        const std::string release = text.str();
        const std::size_t at = release.find("PRETTY_NAME=");
        if (at != std::string::npos) {
            std::string name = release.substr(at + 12, release.find('\n', at) - at - 12);
            if (name.size() >= 2 && name.front() == '"') name = name.substr(1, name.size() - 2);
            out += ", " + name;
        }
    }
    if (utsname u{}; uname(&u) == 0) out += std::format(" (kernel {}, {})", u.release, u.machine);
    if (const char* session = std::getenv("XDG_SESSION_TYPE")) out += std::string(", ") + session;
#endif
    return out;
}

void use_own_console_for_output() {
#if defined(_WIN32)
    if (!GetConsoleWindow()) return;
    // NUL is a character device that is not a console (GetConsoleMode fails on it); a missing handle the same.
    const auto goes_nowhere = [](DWORD which) {
        const HANDLE h = GetStdHandle(which);
        if (h == nullptr || h == INVALID_HANDLE_VALUE) return true;
        DWORD mode = 0;
        return GetFileType(h) == FILE_TYPE_CHAR && !GetConsoleMode(h, &mode);
    };
    FILE* f = nullptr;
    if (goes_nowhere(STD_OUTPUT_HANDLE)) freopen_s(&f, "CONOUT$", "w", stdout);
    if (goes_nowhere(STD_ERROR_HANDLE)) freopen_s(&f, "CONOUT$", "w", stderr);
#endif
}

void open_own_console() {
#if defined(_WIN32)
    if (!GetConsoleWindow()) {
        if (!AllocConsole()) return;
    }
    use_own_console_for_output();
#endif
}

void set_console_title(std::string_view title) {
#if defined(_WIN32)
    if (!GetConsoleWindow()) return;
    const int wn = MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(std::max(wn, 0)), L'\0');
    if (wn > 0) MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), wide.data(), wn);
    SetConsoleTitleW(wide.c_str());
#else
    if (!isatty(STDOUT_FILENO)) return;
    // OSC 0 (icon name and window title); control characters left out so the title cannot end the sequence.
    std::string out = "\033]0;";
    for (const char c : title)
        if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) out += c;
    out += '\a';
    std::fputs(out.c_str(), stdout);
    std::fflush(stdout);
#endif
}

std::optional<ConsoleSize> console_size() {
#if defined(_WIN32)
    if (!GetConsoleWindow()) return std::nullopt;
    // stdout must reach the console: a character device (a file or a pipe is not; NUL was reopened onto the console
    // by use_own_console_for_output). Its handle may be write-only (that reopen's "w"), and GetConsoleMode needs read
    // access, so the mode and size go through a handle of our own to the console's screen buffer, whose modes are
    // the buffer's: VT switched on there is on for stdout's writes too.
    const intptr_t os = _get_osfhandle(_fileno(stdout));
    if (os == -1 || GetFileType(reinterpret_cast<HANDLE>(os)) != FILE_TYPE_CHAR) return std::nullopt;
    static const HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (console == INVALID_HANDLE_VALUE) return std::nullopt;
    DWORD mode = 0;
    if (!GetConsoleMode(console, &mode)) return std::nullopt;
    if (!(mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) &&
        !SetConsoleMode(console, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING))
        return std::nullopt;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(console, &info)) return std::nullopt;
    return ConsoleSize{info.srWindow.Right - info.srWindow.Left + 1, info.srWindow.Bottom - info.srWindow.Top + 1};
#else
    if (!isatty(STDOUT_FILENO)) return std::nullopt;
    winsize w{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) != 0 || w.ws_col == 0 || w.ws_row == 0) return std::nullopt;
    return ConsoleSize{w.ws_col, w.ws_row};
#endif
}

bool attach_parent_console() {
#if defined(_WIN32)
    if (GetConsoleWindow()) return true; // (a console build has its own)
    // Output sent to a file or a pipe stays there. Asked before attaching, which can replace the handles.
    const auto redirected = [](DWORD which) {
        const HANDLE h = GetStdHandle(which);
        if (h == nullptr || h == INVALID_HANDLE_VALUE) return false;
        const DWORD type = GetFileType(h);
        return type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE;
    };
    const bool keep_out = redirected(STD_OUTPUT_HANDLE), keep_err = redirected(STD_ERROR_HANDLE);
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return false;
    FILE* f = nullptr;
    if (!keep_out) freopen_s(&f, "CONOUT$", "w", stdout);
    if (!keep_err) freopen_s(&f, "CONOUT$", "w", stderr);
    return true;
#else
    return true;
#endif
}

} // namespace hailstone::platform
