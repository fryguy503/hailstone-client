#pragma once

// A file's last-write time (std::filesystem::file_time_type) as calendar time, and back. std::chrono::clock_cast does
// it in libstdc++ and MSVC's library; libc++ (Apple's) has no clock_cast, but its file_clock converts itself (to_sys,
// from_sys).

#include <chrono>
#include <ctime>
#include <filesystem>

namespace hailstone {

inline std::chrono::system_clock::time_point file_time_to_system(std::filesystem::file_time_type t) {
#if defined(_LIBCPP_VERSION)
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        std::filesystem::file_time_type::clock::to_sys(t));
#else
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        std::chrono::clock_cast<std::chrono::system_clock>(t));
#endif
}

inline std::time_t file_time_to_time_t(std::filesystem::file_time_type t) {
    return std::chrono::system_clock::to_time_t(file_time_to_system(t));
}

// The other way: calendar time as a file's last-write time (the scripts' lfs.touch).
inline std::filesystem::file_time_type system_to_file_time(std::chrono::system_clock::time_point t) {
#if defined(_LIBCPP_VERSION)
    return std::chrono::time_point_cast<std::filesystem::file_time_type::duration>(
        std::filesystem::file_time_type::clock::from_sys(t));
#else
    return std::chrono::time_point_cast<std::filesystem::file_time_type::duration>(
        std::chrono::clock_cast<std::filesystem::file_time_type::clock>(t));
#endif
}

} // namespace hailstone
