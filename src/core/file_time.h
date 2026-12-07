#pragma once

// A file's last-write time (std::filesystem::file_time_type) as calendar time, and back. std::chrono::clock_cast does
// it in libstdc++; libc++ (Apple's) has no clock_cast, but its file_clock converts itself (to_sys, from_sys).
//
// MSVC's file_clock counts FILETIME's ticks, 100 ns from 1601-01-01 UTC. Its clock_cast goes through utc_clock, adding
// 27 leap seconds and taking them away again, and utc_clock's leap second table loads icu.dll: under a Wine without
// one (Wine 9) every conversion threw "Module not found". The fixed offset between the two epochs is what clock_cast
// gives while no leap second has been added since 2016, and what Windows' own conversions (_stat's st_mtime) use.

#include <chrono>
#include <ctime>
#include <filesystem>

namespace hailstone {

#if defined(_MSVC_STL_VERSION)
// 1601-01-01 to 1970-01-01.
inline constexpr std::chrono::seconds kFiletimeToUnixEpoch{11644473600};
#endif

inline std::chrono::system_clock::time_point file_time_to_system(std::filesystem::file_time_type t) {
#if defined(_LIBCPP_VERSION)
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        std::filesystem::file_time_type::clock::to_sys(t));
#elif defined(_MSVC_STL_VERSION)
    return std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(t.time_since_epoch() - kFiletimeToUnixEpoch));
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
#elif defined(_MSVC_STL_VERSION)
    return std::filesystem::file_time_type(std::chrono::duration_cast<std::filesystem::file_time_type::duration>(
        t.time_since_epoch() + kFiletimeToUnixEpoch));
#else
    return std::chrono::time_point_cast<std::filesystem::file_time_type::duration>(
        std::chrono::clock_cast<std::filesystem::file_time_type::clock>(t));
#endif
}

} // namespace hailstone
