// core::LatestJobs: background work keyed by spawn, where only a key's latest job counts.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/latest_jobs.h"

using hailstone::core::LatestJobs;
using hailstone::core::JobPriority;

namespace {

// Holds the worker inside a job until released, so a test can act while it runs.
struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool entered = false, open = false;
    void pass() {
        std::unique_lock lock(m);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [this] { return open; });
    }
    void wait_entered() {
        std::unique_lock lock(m);
        cv.wait(lock, [this] { return entered; });
    }
    void release() {
        std::lock_guard lock(m);
        open = true;
        cv.notify_all();
    }
};

} // namespace

TEST_CASE("latest jobs: results come back on take(), each once") {
    LatestJobs<int, std::string> jobs;
    jobs.submit(1, [] { return std::string("one"); });
    jobs.submit(2, [] { return std::string("two"); });
    CHECK(jobs.pending(1));
    jobs.wait_idle();
    auto out = jobs.take();
    REQUIRE(out.size() == 2);
    CHECK(out[0] == std::pair{1, std::string("one")});
    CHECK(out[1] == std::pair{2, std::string("two")});
    CHECK_FALSE(jobs.pending(1));
    CHECK(jobs.take().empty());
}

TEST_CASE("latest jobs: a target can promote queued work without duplicating or superseding it") {
    LatestJobs<int, int> jobs;
    Gate gate;
    jobs.submit(0, [&] { gate.pass(); return 0; });
    gate.wait_entered();
    jobs.submit(1, [] { return 1; });
    jobs.submit(2, [] { return 2; }, JobPriority::High);
    jobs.submit(3, [] { return 3; });
    jobs.submit(4, [] { return 4; });
    jobs.submit(5, [] { return 5; }, JobPriority::Highest);
    CHECK(jobs.prioritize_pending(0, JobPriority::Highest)); // running
    CHECK(jobs.prioritize_pending(3, JobPriority::High));
    CHECK(jobs.prioritize_pending(4, JobPriority::Highest));
    CHECK(jobs.prioritize_pending(4, JobPriority::Normal)); // another observer cannot demote it
    jobs.cancel(5);
    CHECK_FALSE(jobs.prioritize_pending(5, JobPriority::Highest));
    gate.release();
    jobs.wait_idle();
    CHECK(jobs.prioritize_pending(1, JobPriority::Highest)); // done but not yet taken
    auto out = jobs.take();
    REQUIRE(out.size() == 5);
    CHECK(out[0].second == 0);
    CHECK(out[1].second == 4);
    CHECK(out[2].second == 2);
    CHECK(out[3].second == 3);
    CHECK(out[4].second == 1);
    CHECK_FALSE(jobs.prioritize_pending(1, JobPriority::Highest));
}

TEST_CASE("latest jobs: a stream of higher priority requests leaves room for background work") {
    LatestJobs<int, int> jobs;
    Gate gate;
    jobs.submit(0, [&] { gate.pass(); return 0; });
    gate.wait_entered();
    jobs.submit(1, [] { return 1; });
    for (int id = 2; id <= 17; ++id) jobs.submit(id, [id] { return id; }, JobPriority::High);
    gate.release();
    jobs.wait_idle();
    auto out = jobs.take();
    REQUIRE(out.size() == 18);
    CHECK(out[1].second == 2);
    CHECK(out[9].second == 1);
    CHECK(out.back().second == 17);
}

TEST_CASE("latest jobs: a key's newer job supersedes the one before (the appearance changed again)") {
    LatestJobs<int, int> jobs;
    Gate gate;
    std::atomic<int> runs{0};
    jobs.submit(1, [&] { gate.pass(); return 10; });
    gate.wait_entered(); // running: its result must not come back
    jobs.submit(1, [&] { ++runs; return 11; });
    jobs.submit(1, [&] { ++runs; return 12; }); // the 11 is superseded before it starts: skipped
    gate.release();
    jobs.wait_idle();
    auto out = jobs.take();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second == 12);
    CHECK(runs == 1);
}

TEST_CASE("latest jobs: what a job dropped while it ran held is free before the next job starts") {
    // An appearance holds the textures it claimed (render::ClaimHold): the next one must find them free.
    LatestJobs<int, std::shared_ptr<int>> jobs;
    for (const bool cancelled : {false, true}) {
        CAPTURE(cancelled);
        Gate gate;
        std::weak_ptr<int> held;
        bool free = false;
        jobs.submit(1, [&] {
            auto result = std::make_shared<int>(10);
            held = result;
            gate.pass();
            return result;
        });
        gate.wait_entered();
        if (cancelled) jobs.cancel(1);
        jobs.submit(cancelled ? 2 : 1, [&] {
            free = held.expired();
            return std::make_shared<int>(11);
        });
        gate.release();
        jobs.wait_idle();
        CHECK(free);
        const auto out = jobs.take();
        REQUIRE(out.size() == 1);
        CHECK(*out[0].second == 11);
    }
}

TEST_CASE("latest jobs: a cancelled key's result is dropped (the spawn left)") {
    LatestJobs<int, int> jobs;
    Gate gate;
    jobs.submit(1, [&] { gate.pass(); return 1; });
    jobs.submit(2, [] { return 2; });
    gate.wait_entered();
    jobs.cancel(1); // running
    jobs.cancel(2); // not started
    CHECK_FALSE(jobs.pending(1));
    gate.release();
    jobs.wait_idle();
    CHECK(jobs.take().empty());

    // Done but not taken yet, then cancelled: still dropped.
    jobs.submit(3, [] { return 3; });
    jobs.wait_idle();
    jobs.cancel(3);
    CHECK(jobs.take().empty());
    // A key used again after its cancel gets its new result.
    jobs.submit(3, [] { return 4; });
    jobs.wait_idle();
    auto out = jobs.take();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second == 4);
}

TEST_CASE("latest jobs: a job that throws gives no result and is no longer pending") {
    LatestJobs<int, int> jobs;
    jobs.submit(1, []() -> int { throw std::runtime_error("bad archive"); });
    jobs.submit(2, [] { return 2; });
    jobs.wait_idle();
    CHECK_FALSE(jobs.pending(1));
    auto out = jobs.take();
    REQUIRE(out.size() == 1);
    CHECK(out[0].first == 2);
}

TEST_CASE("latest jobs: stop() waits for the running job, drops the rest and joins") {
    auto alive = std::make_shared<int>(7);
    std::weak_ptr<int> watch = alive;
    Gate gate;
    std::atomic<int> later{0};
    auto jobs = std::make_unique<LatestJobs<int, int>>();
    jobs->submit(1, [&gate, held = alive] { gate.pass(); return *held; });
    jobs->submit(2, [&later] { return ++later; });
    alive.reset(); // only the job holds it now
    gate.wait_entered();
    std::thread opener([&] {
        while (!jobs->stopping()) std::this_thread::yield();
        gate.release();
    });
    jobs->stop(); // returns only once the running job is done: what it held is released by then
    opener.join();
    CHECK(watch.expired());
    CHECK(later == 0);
    CHECK(jobs->take().empty());
    jobs->submit(3, [] { return 3; }); // ignored after stop
    CHECK_FALSE(jobs->pending(3));
    jobs->wait_idle();
    jobs.reset(); // stop() again in the destructor: harmless
}

TEST_CASE("latest jobs: with three helpers every job runs once and every result comes back") {
    LatestJobs<int, int> jobs;
    constexpr int kJobs = 500;
    std::vector<std::atomic<int>> runs(kJobs);
    for (int i = 0; i < kJobs; ++i)
        jobs.submit(i, [&runs, i] { return ++runs[static_cast<std::size_t>(i)] * 1000 + i; });
    std::vector<std::thread> helpers;
    for (int h = 0; h < 3; ++h) helpers.emplace_back([&] { while (jobs.run_one()) {} });
    for (auto& h : helpers) h.join();
    jobs.wait_idle();
    CHECK(jobs.queued() == 0);
    auto out = jobs.take();
    CHECK(out.size() == kJobs);
    for (const auto& [key, result] : out) CHECK(result == 1000 + key);
    for (const auto& n : runs) CHECK(n == 1);
    CHECK_FALSE(jobs.run_one());
}

TEST_CASE("latest jobs: a helper takes the urgent job first, then the oldest") {
    LatestJobs<int, int> jobs;
    Gate gate;
    jobs.submit(0, [&] { gate.pass(); return 0; });
    gate.wait_entered(); // the object's own thread is busy: what follows runs here alone
    std::vector<int> order;
    auto add = [&](int key, JobPriority priority) {
        jobs.submit(key, [&order, key] { order.push_back(key); return key; }, priority);
    };
    add(1, JobPriority::Normal);
    add(2, JobPriority::High);
    add(3, JobPriority::Highest);
    add(4, JobPriority::Normal);
    jobs.cancel(4);
    CHECK(jobs.queued() == 4);
    while (jobs.run_one()) {}
    CHECK(order == std::vector<int>{3, 2, 1});
    gate.release();
    jobs.wait_idle();
}

TEST_CASE("latest jobs: a key's older job still running beside the newer one gives no result") {
    LatestJobs<int, int> jobs;
    Gate old;
    jobs.submit(1, [&] { old.pass(); return 10; });
    old.wait_entered();
    jobs.submit(1, [] { return 11; });
    CHECK(jobs.run_one()); // the newer job, here, while the older one runs
    old.release();
    jobs.wait_idle();
    auto out = jobs.take();
    REQUIRE(out.size() == 1);
    CHECK(out[0].second == 11);
}

TEST_CASE("latest jobs: run_one leaves the job when it is not wanted") {
    LatestJobs<int, int> jobs;
    Gate gate;
    jobs.submit(1, [&] {
        gate.pass();
        return 1;
    });
    gate.wait_entered();
    jobs.submit(2, [] { return 2; });
    CHECK_FALSE(jobs.run_one([] { return false; }));
    CHECK(jobs.queued() == 1);
    CHECK(jobs.run_one([] { return true; }));
    CHECK(jobs.queued() == 0);
    gate.release();
    jobs.wait_idle();
    CHECK(jobs.take().size() == 2);
}

TEST_CASE("latest jobs: stop() waits for a helper's job too") {
    LatestJobs<int, int> jobs;
    Gate own, helped;
    std::atomic<bool> ended{false};
    jobs.submit(1, [&] { own.pass(); return 1; });
    own.wait_entered();
    jobs.submit(2, [&] { helped.pass(); ended = true; return 2; });
    std::thread helper([&] { while (jobs.run_one()) {} });
    helped.wait_entered();
    std::thread opener([&] {
        while (!jobs.stopping()) std::this_thread::yield();
        own.release();
        std::this_thread::sleep_for(std::chrono::milliseconds(20)); // stop() has joined its own thread by now
        helped.release();
    });
    jobs.stop();
    CHECK(ended);
    CHECK(jobs.take().empty());
    helper.join();
    opener.join();
}
