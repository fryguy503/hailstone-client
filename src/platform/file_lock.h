#pragma once

#if !defined(_WIN32)
#include <sys/file.h>

namespace hailstone::platform {

// flock(), held at once in a browser: it has none, and the page lets one tab at a time use its files (web/hailstone.js).
inline int lock_open_file([[maybe_unused]] int fd, [[maybe_unused]] int operation) {
#ifdef __EMSCRIPTEN__
    return 0;
#else
    return ::flock(fd, operation);
#endif
}

} // namespace hailstone::platform
#endif
