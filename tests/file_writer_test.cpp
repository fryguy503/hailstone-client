#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>

#include "core/file_writer.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {
std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("file writer: a line after a quiet spell goes out at once, the lines after it together, the rest at the "
          "end") {
    test::ScratchDir dir("hailstone_file_writer_append");
    const std::filesystem::path path = dir.path() / "log.txt";
    {
        // An interval no test waits out: whatever is in the file before it ends was written at once.
        core::FileWriter writer(std::chrono::hours(1));
        writer.append(path, "one\n");
        for (int i = 0; i < 500 && read_file(path) != "one\n"; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(read_file(path) == "one\n");
        writer.append(path, "two\n");
        writer.append(path, "three\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(read_file(path) == "one\n"); // waiting out the interval
        writer.flush();
        CHECK(read_file(path) == "one\ntwo\nthree\n");
        writer.append(path, "four\n");
    } // the writer's end writes out what is left
    CHECK(read_file(path) == "one\ntwo\nthree\nfour\n");
}

TEST_CASE("file writer: close lets the file go once its lines are out, and a later line opens it again") {
    test::ScratchDir dir("hailstone_file_writer_close");
    const std::filesystem::path path = dir.path() / "sub" / "log.txt";
    core::FileWriter writer(std::chrono::hours(1));
    writer.append(path, "a\n");
    writer.flush();
    CHECK(writer.stream_for_test(path) != nullptr);
    writer.append(path, "b\n");
    writer.close(path);
    writer.flush();
    CHECK(writer.stream_for_test(path) == nullptr);
    CHECK(read_file(path) == "a\nb\n");
    writer.append(path, "c\n");
    writer.flush();
    CHECK(read_file(path) == "a\nb\nc\n");
}

TEST_CASE("file writer: replace saves the latest text, and does not save text the file already holds") {
    test::ScratchDir dir("hailstone_file_writer_replace");
    const std::filesystem::path path = dir.path() / "settings" / "a.ini";
    core::FileWriter writer;
    writer.replace(path, "x=1\n");
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "x=1\n");
    CHECK(writer.stats().replaced == 1);

    // The same text again: nothing written.
    writer.replace(path, "x=1\n");
    CHECK(writer.flush(path));
    CHECK(writer.stats().replaced == 1);
    CHECK(writer.stats().unchanged == 1);

    // Another program changed the file: our text goes back in.
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "x=9\n";
    }
    writer.replace(path, "x=1\n");
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "x=1\n");
    CHECK(writer.stats().replaced == 2);

    // A file this writer never saved, holding the text already: read and left alone.
    const std::filesystem::path other = dir.path() / "b.ini";
    {
        std::ofstream out(other, std::ios::binary);
        out << "y=2\n";
    }
    writer.replace(other, "y=2\n");
    CHECK(writer.flush(other));
    CHECK(writer.stats().replaced == 2);
    CHECK(writer.stats().unchanged == 2);
}

TEST_CASE("file writer: texts handed over before the thread gets to them are saved once, the latest") {
    test::ScratchDir dir("hailstone_file_writer_coalesce");
    const std::filesystem::path path = dir.path() / "a.ini";
    core::FileWriter writer;
    // A job that holds the thread while the texts queue behind it.
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    writer.post([released] { released.wait(); });
    writer.replace(path, "1\n");
    writer.replace(path, "2\n");
    writer.replace(path, "3\n");
    release.set_value();
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "3\n");
    CHECK(writer.stats().replaced == 1);
    CHECK(writer.stats().coalesced == 2);
}

TEST_CASE("file writer: jobs run in order with the writes, and their results come back") {
    test::ScratchDir dir("hailstone_file_writer_jobs");
    const std::filesystem::path path = dir.path() / "a.txt";
    core::FileWriter writer;
    writer.replace(path, "hello");
    auto read = writer.run([&] { return read_file(path); });
    CHECK(read.get() == "hello");
    auto on_thread = writer.run([&] { return writer.on_file_thread(); });
    CHECK(on_thread.get());
    CHECK_FALSE(writer.on_file_thread());
    // A job that throws is logged; the thread goes on.
    writer.post([] { throw std::runtime_error("boom"); });
    auto after = writer.run([] { return 7; });
    CHECK(after.get() == 7);
}

TEST_CASE("file writer: after stop, calls write on the caller's thread") {
    test::ScratchDir dir("hailstone_file_writer_stop");
    const std::filesystem::path path = dir.path() / "a.ini";
    const std::filesystem::path log = dir.path() / "log.txt";
    core::FileWriter writer(std::chrono::hours(1));
    writer.append(log, "first\n");
    writer.append(log, "second\n");
    writer.replace(path, "before\n");
    writer.stop();
    CHECK(writer.stopped());
    CHECK(read_file(path) == "before\n");
    CHECK(read_file(log) == "first\nsecond\n");
    writer.replace(path, "after\n");
    CHECK(read_file(path) == "after\n");
    writer.append(log, "third\n");
    CHECK(read_file(log) == "first\nsecond\nthird\n");
    bool ran = false;
    writer.post([&] { ran = true; });
    CHECK(ran);
}

TEST_CASE("file writer: a save that fails reports it, and a newer text replaces the retry") {
    test::ScratchDir dir("hailstone_file_writer_fail");
    // A folder where the file should be: the rename over it fails.
    const std::filesystem::path path = dir.path() / "blocked";
    std::filesystem::create_directories(path / "inside");
    core::FileWriter writer;
    writer.replace(path, "text\n");
    CHECK_FALSE(writer.flush(path));
    CHECK(writer.stats().failed >= 1);
    std::filesystem::remove_all(path);
    writer.replace(path, "newer\n");
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "newer\n");
}
