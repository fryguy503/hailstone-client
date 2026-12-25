#include <doctest/doctest.h>

#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/latest_jobs.h"
#include "core/worker_pool.h"
#include "platform/thread_name.h"

using namespace hailstone;

namespace {

// Whether `ready` came true within a time no healthy machine needs.
template <class Ready> bool comes(Ready ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!ready())
        if (std::chrono::steady_clock::now() > until) return false;
        else std::this_thread::yield();
    return true;
}

} // namespace

TEST_CASE("Thread names: a thread takes its name, cut to what Linux keeps") {
    const std::string before = platform::thread_name();
    std::string plain, cut;
    std::thread([&] {
        platform::name_thread("file writer");
        plain = platform::thread_name();
        platform::name_thread("a name longer than fifteen");
        cut = platform::thread_name();
    }).join();
    if (plain.empty()) return; // a Windows before 10 1607 has no names
    CHECK(plain == "file writer");
    CHECK(cut.starts_with("a name longer t"));
    CHECK(platform::thread_name() == before); // the caller keeps its own
}

TEST_CASE("Thread names: the worker pool's threads and a job thread have theirs") {
    core::WorkerPool pool(1);
    std::string worker;
    auto task = pool.run([&] { worker = platform::thread_name(); });
    REQUIRE(comes([&] { return task.ready(); })); // not wait(), which may run it here
    task.wait();
    core::LatestJobs<int, std::string> jobs("test jobs");
    jobs.submit(1, [] { return platform::thread_name(); });
    std::vector<std::pair<int, std::string>> done;
    REQUIRE(comes([&] {
        done = jobs.take();
        return !done.empty();
    }));
    if (worker.empty()) return; // as above
    CHECK(worker == "worker 1");
    CHECK(done.front().second == "test jobs");
}
