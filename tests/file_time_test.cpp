#include <doctest/doctest.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "core/file_time.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;

TEST_CASE("File time: a file's last write as calendar time") {
    hailstone::test::ScratchDir dir("file_time");
    const fs::path file = dir.path() / "a.txt";
    std::ofstream(file) << "x";
    const std::time_t before = std::time(nullptr);
    // Set explicitly: a time the file system stores, an hour ago, read back through the conversion.
    const auto hour_ago = fs::file_time_type::clock::now() - std::chrono::hours(1);
    fs::last_write_time(file, hour_ago);
    const std::time_t t = hailstone::file_time_to_time_t(fs::last_write_time(file));
    CHECK(t <= before - 3600 + 2);
    CHECK(t >= before - 3600 - 5);
    // The time_point form agrees with the time_t one.
    CHECK(std::chrono::system_clock::to_time_t(hailstone::file_time_to_system(fs::last_write_time(file))) == t);
}

TEST_CASE("File time: calendar time and back is the same second") {
    using namespace std::chrono;
    for (const std::time_t when : {std::time_t{0}, std::time_t{1000000000}, std::time_t{1704067200}}) {
        const auto file_time = hailstone::system_to_file_time(system_clock::from_time_t(when));
        CHECK(hailstone::file_time_to_time_t(file_time) == when);
    }
}

#if defined(_MSVC_STL_VERSION)
TEST_CASE("File time: MSVC's file times are FILETIME ticks from 1601") {
    // FILETIME counts 100 ns from 1601-01-01 UTC: 1970-01-01 and 2024-01-01 00:00 UTC.
    using Ticks = fs::file_time_type::duration;
    CHECK(hailstone::file_time_to_time_t(fs::file_time_type(Ticks(116444736000000000LL))) == 0);
    CHECK(hailstone::file_time_to_time_t(fs::file_time_type(Ticks(133485408000000000LL))) == 1704067200);
    CHECK(hailstone::system_to_file_time(std::chrono::system_clock::from_time_t(1704067200)).time_since_epoch() ==
          Ticks(133485408000000000LL));
}
#endif
