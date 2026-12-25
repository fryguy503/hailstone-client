#pragma once

// Names for the client's own threads, for whoever looks at the process from outside: a debugger, `top -H`, `perf`,
// a crash dump. The main thread keeps its own: on Linux its name is the process's.

#include <cstddef>
#include <string>

namespace hailstone::platform {

// The longest name Linux keeps (a longer one is cut there).
inline constexpr std::size_t kMaxThreadName = 15;

// Names the calling thread. Called first thing in the thread's function; `name` is copied.
void name_thread(const char* name);

// The calling thread's name as the system has it, empty where it cannot tell (the tests).
std::string thread_name();

} // namespace hailstone::platform
