#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <optional>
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

TEST_CASE("file writer: a read-only folder's files are not written, others are, and the folder written again after") {
    // A window showing a headless box: the box's character's folder is the box's to write.
    test::ScratchDir dir("file_writer_read_only");
    core::FileWriter w;
    const auto box = dir.path() / "characters" / "Rekka";
    const auto own = dir.path() / "characters" / "Rekkan" / "UI.ini"; // (a name that starts the same, not under it)
    w.set_read_only_folder(box);
    w.replace(box / "UI.ini", "[GroupWindow]\nShow=1\n");
    w.append(box / "chat_history.txt", "a line\n");
    CHECK_FALSE(w.replace_now(box / "sub" / "hailstone.ini", "x=1\n"));
    bool ran = false;
    w.post(box / "hotbuttons.ini", [&] { ran = true; });
    w.replace(own, "own\n");
    w.flush();
    CHECK_FALSE(std::filesystem::exists(box / "UI.ini"));
    CHECK_FALSE(std::filesystem::exists(box / "chat_history.txt"));
    CHECK_FALSE(std::filesystem::exists(box / "sub" / "hailstone.ini"));
    CHECK_FALSE(ran);
    CHECK(read_file(own) == "own\n");
    // Its owner gone: written again.
    w.set_read_only_folder({});
    w.replace(box / "UI.ini", "[GroupWindow]\nShow=0\n");
    w.flush();
    CHECK(read_file(box / "UI.ini") == "[GroupWindow]\nShow=0\n");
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
    std::promise<void> release, started;
    std::shared_future<void> released = release.get_future().share();
    auto running = started.get_future();
    writer.post([released, &started] {
        started.set_value();
        released.wait();
    });
    running.wait(); // (the texts then queue behind it, not in its batch)
    writer.replace(path, "1\n");
    writer.replace(path, "2\n");
    writer.replace(path, "3\n");
    release.set_value();
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "3\n");
    CHECK(writer.stats().replaced == 1);
    CHECK(writer.stats().coalesced == 2);
}

TEST_CASE("file writer: a later snapshot stays after intervening appends and jobs") {
    test::ScratchDir dir("writer_order");
    const auto path = dir.path() / "history";
    core::FileWriter writer;
    std::promise<void> started, release;
    auto ready = started.get_future();
    writer.post([&] {
        started.set_value();
        release.get_future().wait();
    });
    ready.wait();
    writer.replace(path, "first");
    writer.append(path, "+middle");
    writer.close(path);
    writer.replace(path, "snapshot");
    auto observed = writer.run([&] { return read_file(path); });
    writer.replace(path, "final");

    // A failed snapshot must not be retried over a later successful one from the same batch.
    const auto blocked = dir.path() / "blocked";
    std::filesystem::create_directory(blocked);
    writer.replace(blocked, "obsolete");
    writer.post(blocked, [blocked] { std::filesystem::remove(blocked); });
    writer.replace(blocked, "current");
    release.set_value();
    CHECK(observed.get() == "snapshot");
    CHECK(writer.flush(path));
    CHECK(read_file(path) == "final");
    CHECK(writer.flush(blocked));
    writer.stop(); // forces any pending retries
    CHECK(read_file(blocked) == "current");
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

TEST_CASE("file writer: a read that stalls holds up neither the saves nor a wait for them") {
    test::ScratchDir dir("hailstone_file_writer_reader");
    const std::filesystem::path path = dir.path() / "a.ini";
    core::FileWriter writer;
    // A read that holds the reader thread (a folder listing on a slow disk), and one queued behind it.
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    auto stalled = writer.read([released] {
        released.wait();
        return 1;
    });
    auto queued = writer.read([&] { return writer.on_reader_thread(); });
    writer.replace(path, "saved\n");
    CHECK(writer.flush(path)); // returns while the read still waits
    CHECK(read_file(path) == "saved\n");
    CHECK(stalled.wait_for(std::chrono::seconds(0)) == std::future_status::timeout);
    auto job = writer.run([&] { return writer.on_file_thread() && !writer.on_reader_thread(); });
    CHECK(job.get());
    release.set_value();
    CHECK(stalled.get() == 1);
    CHECK(queued.get());
    CHECK_FALSE(writer.on_reader_thread());
    CHECK(writer.stats().reads == 2);
}

TEST_CASE("file writer: stop runs the reads still queued, and later reads run on the caller's thread") {
    core::FileWriter writer;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    auto first = writer.read([released] {
        released.wait();
        return 1;
    });
    auto second = writer.read([] { return 2; });
    std::thread stopper([&] { writer.stop(); });
    release.set_value();
    stopper.join();
    CHECK(first.get() == 1);
    CHECK(second.get() == 2); // drained, not dropped (a dropped one would throw broken_promise)
    const auto caller = std::this_thread::get_id();
    auto after = writer.read([caller] { return std::this_thread::get_id() == caller; });
    CHECK(after.get());
}

TEST_CASE("file writer: a save still queued is read from the queue, unless what follows it is not known") {
    test::ScratchDir dir("hailstone_file_writer_queued");
    const std::filesystem::path path = dir.path() / "a.ini";
    const std::filesystem::path other = dir.path() / "b.ini";
    core::FileWriter writer(std::chrono::hours(1));
    std::promise<void> release, started;
    std::shared_future<void> released = release.get_future().share();
    auto running = started.get_future();
    writer.post([released, &started] {
        started.set_value();
        released.wait();
    });
    running.wait();
    CHECK_FALSE(writer.queued_text(path)); // nothing pending: the disk's
    writer.replace(path, "1\n");
    writer.replace(path, "2\n");
    CHECK(writer.queued_text(path) == std::optional<std::string>("2\n")); // the latest, without waiting
    writer.replace(other, "b\n");
    writer.post(other, [] {}); // a job of its own after the text: not known
    CHECK_FALSE(writer.queued_text(other));
    writer.append(path, "line\n"); // lines to append after it: not known
    CHECK_FALSE(writer.queued_text(path));
    release.set_value();
    writer.flush();
    CHECK_FALSE(writer.queued_text(path)); // written: the disk's again
    CHECK(read_file(path) == "2\nline\n");
}

TEST_CASE("file writer: flush(path) waits for that file's jobs, not the ones after them or other files' lines") {
    test::ScratchDir dir("hailstone_file_writer_flush_path");
    const std::filesystem::path path = dir.path() / "a.ini";
    const std::filesystem::path idle = dir.path() / "idle.ini";
    const std::filesystem::path log = dir.path() / "log.txt";
    const std::filesystem::path other_log = dir.path() / "other.txt";
    core::FileWriter writer(std::chrono::hours(1));
    // The interval's first line goes out at once; the next one waits out the hour.
    writer.append(other_log, "first\n");
    CHECK(writer.flush(other_log));
    writer.append(other_log, "waits\n");
    // A save, then a job behind it that holds the thread.
    writer.replace(path, "saved\n");
    std::promise<void> release, started;
    std::shared_future<void> released = release.get_future().share();
    auto running = started.get_future();
    writer.post([released, &started] {
        started.set_value();
        released.wait();
    });
    CHECK(writer.flush(path)); // the save is out; the job after it still runs
    CHECK(read_file(path) == "saved\n");
    CHECK(writer.flush(idle)); // nothing for it: at once
    running.wait();
    release.set_value();
    // A file's own lines go out with its flush; another file's keep waiting out the interval.
    writer.append(log, "mine\n");
    CHECK(writer.flush(log));
    CHECK(read_file(log) == "mine\n");
    CHECK(read_file(other_log) == "first\n");
    writer.flush();
    CHECK(read_file(other_log) == "first\nwaits\n");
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
