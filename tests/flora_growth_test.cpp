// render::FloraGrowth: which zone flora tiles are grown, growing or to grow, off the frame (FloraRenderer's
// bookkeeping, without Vulkan).
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "core/latest_jobs.h"
#include "render/flora_helpers.h"
#include "render/flora_growth.h"

using hailstone::core::LatestJobs;
using hailstone::render::FloraGrowth;
using hailstone::render::FloraHelpers;
using hailstone::render::flora_catching_up;
using hailstone::render::flora_helper_count;
using hailstone::render::flora_play_helper_count;
using hailstone::render::flora_tile_close;
using hailstone::render::kFloraCloseReach;
using hailstone::render::kFloraPlayHelpers;

namespace {

struct Tile {
    int made = 0; // which job made it
    bool stale = false;
};
using Growth = FloraGrowth<Tile>;
using Near = std::vector<std::pair<float, std::uint32_t>>;

// Holds the worker inside a job until released; counts the jobs that went in.
struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool open = false;
    int entered = 0;
    void pass() {
        std::unique_lock lock(m);
        ++entered;
        cv.notify_all();
        cv.wait(lock, [this] { return open; });
    }
    void release() {
        std::lock_guard lock(m);
        open = true;
        cv.notify_all();
    }
    bool wait_entered(int count, std::chrono::milliseconds timeout) {
        std::unique_lock lock(m);
        return cv.wait_for(lock, timeout, [&] { return entered >= count; });
    }
};

// Releases a gate however the test leaves its scope, before Growth's destructor joins the jobs inside it.
struct ReleaseOnExit {
    Gate& gate;
    ~ReleaseOnExit() { gate.release(); }
};

const auto kAll = [](std::uint32_t) { return true; };

Near near_of(std::initializer_list<std::uint32_t> tiles) {
    Near out;
    float d = 0.0f;
    for (std::uint32_t t : tiles) out.emplace_back(d += 1.0f, t);
    return out;
}

} // namespace

TEST_CASE("flora growth: the nearest tiles are queued a few at a time and kept once grown") {
    Growth growth(2);
    int jobs = 0;
    std::vector<std::uint32_t> asked;
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        asked.push_back(t);
        const int n = ++jobs;
        return [n] { return Tile{n}; };
    };
    const Near near = near_of({7, 3, 9});
    growth.update(near, kAll, make);
    CHECK(asked == std::vector<std::uint32_t>{7, 3}); // nearest first, two in flight
    CHECK(growth.growing(7));
    CHECK(growth.growing(3));
    CHECK_FALSE(growth.growing(9));
    growth.wait_idle();
    growth.update(near, kAll, make); // takes 7 and 3, queues 9
    CHECK(growth.grown().size() == 2);
    CHECK(asked == std::vector<std::uint32_t>{7, 3, 9});
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 3);
    CHECK(growth.growing_count() == 0);
    growth.update(near, kAll, make);
    CHECK(asked.size() == 3); // a grown tile is not grown again
}

TEST_CASE("flora growth: tiles out of keep are let go, growing or grown") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        return [&gate, t] {
            if (t == 2) gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    growth.update(near_of({1, 2}), kAll, make);
    // 1 grows; 2 is held in its job.
    std::set<std::uint32_t> keep{1, 2};
    const auto kept = [&](std::uint32_t t) { return keep.contains(t); };
    keep.erase(2); // 2 leaves keep while growing: its job is dropped
    growth.update(Near{}, kept, make);
    CHECK_FALSE(growth.growing(2));
    gate.release();
    growth.wait_idle();
    growth.update(Near{}, kept, make);
    CHECK(growth.grown().contains(1));
    CHECK_FALSE(growth.grown().contains(2)); // its result is never handed back
    keep.clear();
    growth.update(Near{}, kept, make);
    CHECK(growth.grown().empty());
}

TEST_CASE("flora growth: a regrown tile is drawn as it was until it has grown again") {
    Growth growth(3);
    int jobs = 0;
    const auto make = [&](std::uint32_t) -> Growth::Job {
        const int n = ++jobs;
        return [n] { return Tile{n}; };
    };
    const Near near = near_of({1, 2});
    growth.update(near, kAll, make);
    growth.wait_idle();
    growth.update(near, kAll, make);
    REQUIRE(growth.grown().size() == 2);
    const int first = growth.grown().at(1).made;
    growth.regrow([](std::uint32_t t) { return t == 1; });
    CHECK(growth.grown().at(1).stale); // still there, to be drawn
    CHECK_FALSE(growth.grown().at(2).stale);
    growth.update(near, kAll, make); // queued again
    CHECK(growth.growing(1));
    CHECK(growth.grown().contains(1));
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK_FALSE(growth.grown().at(1).stale);
    CHECK(growth.grown().at(1).made != first);
    CHECK(jobs == 3);
}

TEST_CASE("flora growth: a tile growing with the old cover is dropped by regrow and queued again") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    int jobs = 0;
    const auto make = [&](std::uint32_t) -> Growth::Job {
        const int n = ++jobs;
        return [&gate, n] {
            if (n == 1) gate.pass();
            return Tile{n};
        };
    };
    const Near near = near_of({5});
    growth.update(near, kAll, make);
    CHECK(growth.growing(5));
    growth.regrow([](std::uint32_t) { return true; });
    CHECK_FALSE(growth.growing(5));
    growth.update(near, kAll, make); // queued again with the new cover
    CHECK(growth.growing(5));
    gate.release();
    growth.wait_idle();
    growth.update(near, kAll, make);
    REQUIRE(growth.grown().contains(5));
    CHECK(growth.grown().at(5).made == 2); // the first job's result is never handed back
}

TEST_CASE("flora growth: restart lets go of every tile") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        return [&gate, t] {
            if (t == 2) gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    growth.update(near_of({1}), kAll, make);
    growth.wait_idle();
    growth.update(near_of({1, 2}), kAll, make);
    REQUIRE(growth.grown().contains(1));
    REQUIRE(growth.growing(2));
    growth.restart();
    CHECK(growth.grown().empty());
    CHECK(growth.growing_count() == 0);
    gate.release();
    growth.wait_idle();
    growth.update(Near{}, kAll, make);
    CHECK(growth.grown().empty()); // what grew from the old flora is dropped
}

TEST_CASE("flora growth: a tile whose growing throws waits for a change instead of being queued every frame") {
    Growth growth(3);
    int jobs = 0;
    bool fail = true;
    const auto make = [&](std::uint32_t) -> Growth::Job {
        ++jobs;
        return [fail]() -> Tile {
            if (fail) throw std::runtime_error("bad tile");
            return Tile{1};
        };
    };
    const Near near = near_of({4});
    growth.update(near, kAll, make);
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.failed(4));
    CHECK_FALSE(growth.growing(4));
    for (int frame = 0; frame < 5; ++frame) growth.update(near, kAll, make);
    CHECK(jobs == 1); // not queued again
    // The cover there changes: tried again.
    fail = false;
    growth.regrow([](std::uint32_t) { return true; });
    CHECK_FALSE(growth.failed(4));
    growth.update(near, kAll, make);
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(jobs == 2);
    CHECK(growth.grown().contains(4));
    // Failing again, then leaving reach and coming back: tried again.
    fail = true;
    growth.restart();
    growth.update(near, kAll, make);
    growth.wait_idle();
    growth.update(near, kAll, make);
    REQUIRE(growth.failed(4));
    growth.update(Near{}, [](std::uint32_t) { return false; }, make);
    CHECK_FALSE(growth.failed(4));
}

TEST_CASE("flora growth: a tile within kFloraCloseReach of the player is close") {
    CHECK(kFloraCloseReach == 256.0f);
    const glm::vec2 player{0.0f, 0.0f};
    CHECK(flora_tile_close(player, {256.0f, 0.0f}, 128.0f));
    CHECK_FALSE(flora_tile_close(player, {256.5f, 0.0f}, 128.0f));
    CHECK(flora_tile_close(player, {181.0f, 181.0f}, 128.0f));
    CHECK_FALSE(flora_tile_close(player, {182.0f, 182.0f}, 128.0f));
    CHECK(flora_tile_close(player, {-64.0f, -64.0f}, 128.0f));
}

TEST_CASE("flora growth: a tile is ready once grown (stale too) or failed") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        return [&gate, t] {
            if (t == 2) gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    growth.update(near_of({1, 2}), kAll, make);
    REQUIRE(gate.wait_entered(1, std::chrono::seconds(5)));
    CHECK_FALSE(growth.ready(2));
    gate.release();
    growth.wait_idle();
    growth.update(near_of({1, 2}), kAll, make);
    CHECK(growth.ready(1));
    CHECK(growth.ready(2));
    growth.regrow([](std::uint32_t t) { return t == 1; });
    CHECK(growth.grown().at(1).stale);
    CHECK(growth.ready(1));
    CHECK(growth.ready(2));

    Growth failing(3);
    const auto make_fail = [](std::uint32_t) -> Growth::Job {
        return []() -> Tile { throw std::runtime_error("bad tile"); };
    };
    failing.update(near_of({4}), kAll, make_fail);
    failing.wait_idle();
    failing.update(near_of({4}), kAll, make_fail);
    CHECK(failing.failed(4));
    CHECK(failing.ready(4));
}

TEST_CASE("flora growth: the helper count follows the hardware threads") {
    for (unsigned hardware : {0u, 1u, 2u, 3u}) CHECK(flora_helper_count(hardware) == 0);
    for (unsigned hardware : {4u, 5u}) CHECK(flora_helper_count(hardware) == 1);
    for (unsigned hardware : {6u, 7u}) CHECK(flora_helper_count(hardware) == 2);
    for (unsigned hardware : {8u, 10u, 64u}) CHECK(flora_helper_count(hardware) == 3);
}

TEST_CASE("flora growth: the play helper needs eight hardware threads and a backlog of 24, and stops below 9") {
    CHECK(kFloraPlayHelpers == 1);
    for (unsigned hardware : {4u, 7u}) CHECK(flora_play_helper_count(hardware) == 0);
    for (unsigned hardware : {8u, 64u}) CHECK(flora_play_helper_count(hardware) == 1);
    CHECK_FALSE(flora_catching_up(false, std::size_t{23}));
    CHECK(flora_catching_up(false, std::size_t{24}));
    CHECK(flora_catching_up(true, std::size_t{9}));
    CHECK_FALSE(flora_catching_up(true, std::size_t{8}));
}

TEST_CASE("flora growth: during play the play helper engages at a backlog of 24 and not at 23") {
    const auto twenty_three = [] {
        Near near;
        for (std::uint32_t t = 1; t <= 23; ++t) near.emplace_back(static_cast<float>(t), t);
        return near;
    };
    {
        Gate gate;
        Growth growth(3);
        ReleaseOnExit open_gate{gate};
        growth.set_thread_counts(0, 1);
        int made = 0;
        const auto make = [&](std::uint32_t t) -> Growth::Job {
            ++made;
            return [&gate, t] {
                gate.pass();
                return Tile{static_cast<int>(t)};
            };
        };
        growth.update(twenty_three(), kAll, make);
        CHECK(growth.growing_count() == 3);
        CHECK(made == 3);
        CHECK_FALSE(gate.wait_entered(2, std::chrono::milliseconds(200))); // the growth thread alone
    }
    {
        Gate gate;
        Growth growth(3);
        ReleaseOnExit open_gate{gate};
        growth.set_thread_counts(0, 1);
        int made = 0;
        const auto make = [&](std::uint32_t t) -> Growth::Job {
            ++made;
            return [&gate, t] {
                gate.pass();
                return Tile{static_cast<int>(t)};
            };
        };
        Near near = twenty_three();
        near.emplace_back(24.0f, 24u);
        growth.update(near, kAll, make);
        CHECK(growth.growing_count() == 4);
        CHECK(made == 4);
        REQUIRE(gate.wait_entered(2, std::chrono::seconds(5))); // the growth thread and the play helper
    }
}

TEST_CASE("flora growth: a play helper keeps going above a backlog of 8 and stops at 8") {
    Gate first, later;
    std::atomic<int> phase{1};
    Growth growth(3);
    ReleaseOnExit open_first{first};
    ReleaseOnExit open_later{later};
    growth.set_thread_counts(0, 1);
    int made = 0;
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        ++made;
        return [&, t] {
            if (phase.load() == 1) first.pass();
            if (phase.load() == 4) later.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    Near near24;
    for (std::uint32_t t = 1; t <= 24; ++t) near24.emplace_back(static_cast<float>(t), t);
    growth.update(near24, kAll, make); // backlog 24: catching up
    CHECK(growth.growing_count() == 4);
    CHECK(made == 4);
    REQUIRE(first.wait_entered(2, std::chrono::seconds(5)));
    phase = 2;
    first.release();
    growth.wait_idle();
    // Backlog 9 (the nine missing tiles 10..18): still catching up, so four in the queue.
    phase = 3;
    growth.update(near_of({1, 2, 3, 4, 10, 11, 12, 13, 14, 15, 16, 17, 18}), kAll, make);
    CHECK(growth.growing_count() == 4);
    CHECK(made == 8);
    growth.wait_idle();
    // Backlog 8 (tiles 20..27): play's helper stops, three in the queue; nothing more while three are queued.
    phase = 4;
    const Near near_four = near_of({1, 2, 3, 4, 10, 11, 12, 13, 20, 21, 22, 23, 24, 25, 26, 27});
    growth.update(near_four, kAll, make);
    CHECK(growth.growing_count() == 3);
    CHECK(made == 11);
    CHECK_FALSE(later.wait_entered(2, std::chrono::milliseconds(200))); // the play helper stopped: one worker
    growth.update(near_four, kAll, make);
    CHECK(growth.growing_count() == 3);
    CHECK(made == 11);
    phase = 5;
    later.release();
    growth.wait_idle();
    growth.update(near_four, kAll, make); // three grown, five missing: the next three queue
    CHECK(growth.growing_count() == 3);
    CHECK(made == 14);
}

TEST_CASE("flora growth: with play 0 the queue stays at three however large the backlog") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    growth.set_thread_counts(0, 0);
    int made = 0;
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        ++made;
        return [&gate, t] {
            gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    Near near;
    for (std::uint32_t t = 1; t <= 24; ++t) near.emplace_back(static_cast<float>(t), t);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 3);
    CHECK(made == 3);
    CHECK_FALSE(gate.wait_entered(2, std::chrono::milliseconds(200)));
}

TEST_CASE("flora growth: helpers queue more tiles at once, and set_helpers(0) keeps the queue as it was") {
    Gate gate;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    int made = 0;
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        ++made;
        return [&gate, t] {
            gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    Near near;
    for (std::uint32_t t = 1; t <= 20; ++t) near.emplace_back(static_cast<float>(t), t);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 3);
    CHECK(made == 3);
    growth.set_helpers(1);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 8);
    CHECK(made == 8);
    growth.set_helpers(3);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 16);
    CHECK(made == 16);
    REQUIRE(gate.wait_entered(4, std::chrono::seconds(5))); // the growth thread and all three helpers
    growth.set_helpers(0);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 16);
    CHECK(made == 16);
    gate.release();
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 16);
    CHECK(growth.growing_count() == 3); // the four not grown yet: three queued
    CHECK(made == 19);
    CHECK_FALSE(growth.growing(20));
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 19);
    CHECK(growth.growing_count() == 1);
    CHECK(made == 20);
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 20);
    CHECK(growth.growing_count() == 0);
}

TEST_CASE("flora growth: a helper works beside the growth thread, and stops once set_helpers(0)") {
    Gate gate;
    std::mutex m;
    std::condition_variable cv;
    int active = 0, peak = 0, arrived = 0;
    bool both = true; // the first two jobs meet inside their work
    bool gated = false; // the next jobs wait in the gate, so one worker alone cannot pass two
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    growth.set_helpers(1);
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        return [&, t] {
            {
                std::unique_lock lock(m);
                ++active;
                peak = std::max(peak, active);
                ++arrived;
                cv.notify_all();
                if (both) cv.wait_for(lock, std::chrono::seconds(5), [&] { return arrived >= 2; });
            }
            if (gated) gate.pass();
            {
                std::lock_guard lock(m);
                --active;
            }
            return Tile{static_cast<int>(t)};
        };
    };
    const Near first = near_of({1, 2});
    growth.update(first, kAll, make);
    growth.wait_idle();
    growth.update(first, kAll, make);
    {
        std::lock_guard lock(m);
        CHECK(peak == 2);
        both = false;
        gated = true;
        active = peak = arrived = 0;
    }
    growth.set_helpers(0);
    CHECK(growth.grown().size() == 2);
    const Near next = near_of({1, 2, 3, 4});
    growth.update(next, kAll, make);
    CHECK_FALSE(gate.wait_entered(2, std::chrono::milliseconds(200))); // one worker: a second job cannot start
    gate.release();
    growth.wait_idle();
    growth.update(next, kAll, make);
    {
        std::lock_guard lock(m);
        CHECK(peak == 1);
    }
    CHECK(growth.grown().size() == 4);
}

TEST_CASE("flora growth: destroying stops its helpers and never starts the queued jobs") {
    Gate gate;
    std::atomic<int> started{0};
    auto growth = std::make_unique<Growth>(3);
    ReleaseOnExit open_gate{gate};
    growth->set_helpers(2);
    const auto make = [&](std::uint32_t t) -> Growth::Job {
        return [&gate, &started, t] {
            ++started;
            gate.pass();
            return Tile{static_cast<int>(t)};
        };
    };
    Near near;
    for (std::uint32_t t = 1; t <= 20; ++t) near.emplace_back(static_cast<float>(t), t);
    growth->update(near, kAll, make);
    REQUIRE(growth->growing_count() == 12);
    REQUIRE(gate.wait_entered(3, std::chrono::seconds(5))); // the growth thread and its two helpers
    Growth* raw = growth.get();
    std::atomic<bool> destroying{false};
    std::thread destroyer([&] {
        destroying = true;
        growth.reset();
    });
    while (!destroying.load()) std::this_thread::yield();
    while (raw->queued() != 0) std::this_thread::yield(); // stop() dropped the queue before the gate opens
    gate.release();
    destroyer.join();
    CHECK(started.load() == 3); // one per worker; the nine others never ran
    CHECK(growth == nullptr);
}

TEST_CASE("flora growth: with helpers a throwing job fails its tile") {
    Growth growth(3);
    growth.set_helpers(2);
    int jobs = 0;
    const auto make = [&](std::uint32_t) -> Growth::Job {
        ++jobs;
        return []() -> Tile { throw std::runtime_error("bad tile"); };
    };
    const Near near = near_of({4});
    growth.update(near, kAll, make);
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.failed(4));
    CHECK_FALSE(growth.growing(4));
    for (int frame = 0; frame < 5; ++frame) growth.update(near, kAll, make);
    CHECK(jobs == 1); // not queued again
}

TEST_CASE("flora growth: with helpers a regrown tile keeps only its new result") {
    Gate gate, second;
    Growth growth(3);
    ReleaseOnExit open_gate{gate};
    ReleaseOnExit open_second{second};
    growth.set_helpers(2);
    int jobs = 0;
    const auto make = [&](std::uint32_t) -> Growth::Job {
        const int n = ++jobs;
        return [&gate, &second, n] {
            if (n == 1) gate.pass();
            else second.pass();
            return Tile{n};
        };
    };
    const Near near = near_of({5});
    growth.update(near, kAll, make);
    REQUIRE(growth.growing(5));
    REQUIRE(gate.wait_entered(1, std::chrono::seconds(5)));
    growth.regrow([](std::uint32_t) { return true; });
    CHECK_FALSE(growth.growing(5));
    growth.update(near, kAll, make); // queued again while the first job still runs
    CHECK(growth.growing(5));
    CHECK(jobs == 2);
    REQUIRE(second.wait_entered(1, std::chrono::seconds(5))); // on a helper, the first job still in its gate
    second.release();
    gate.release();
    growth.wait_idle();
    growth.update(near, kAll, make);
    REQUIRE(growth.grown().contains(5));
    CHECK(growth.grown().at(5).made == 2); // the first job's result is never handed back
}

TEST_CASE("flora growth: a helper stopped before it takes a job leaves it") {
    Gate own, before_take;
    LatestJobs<int, int> jobs;
    FloraHelpers helpers(
        [&](const FloraHelpers::Wanted& wanted) {
            before_take.pass();
            return jobs.run_one(wanted);
        });
    ReleaseOnExit open_own{own};
    ReleaseOnExit open_before_take{before_take};
    jobs.submit(1, [&] {
        own.pass();
        return 1;
    });
    REQUIRE(own.wait_entered(1, std::chrono::seconds(5)));
    helpers.set_limit(1);
    REQUIRE(before_take.wait_entered(1, std::chrono::seconds(5)));
    helpers.set_limit(0);
    jobs.submit(2, [] { return 2; });
    before_take.release();
    helpers.stop();
    CHECK(jobs.queued() == 1);
}

TEST_CASE("flora growth: a helper that cannot start is not tried again") {
    Gate started;
    started.release(); // the helper that does start passes straight through
    int calls = 0;
    FloraHelpers helpers(
        [&](const FloraHelpers::Wanted&) {
            started.pass();
            return false;
        },
        [&](std::function<void()> body) {
            if (++calls == 1) return std::thread(std::move(body));
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        });
    CHECK_NOTHROW(helpers.set_limit(3));
    CHECK(calls == 2); // the first started, the second failed, no third try
    REQUIRE(started.wait_entered(1, std::chrono::seconds(5)));
    helpers.set_limit(0);
    helpers.set_limit(3);
    helpers.kick();
    CHECK(calls == 2);
    helpers.stop();
}

TEST_CASE("flora growth: without helpers the loading screen's queue still grows") {
    int start_calls = 0;
    const auto start_dies = [&](std::function<void()>) -> std::thread {
        ++start_calls;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    Growth growth(3, start_dies);
    const auto make = [](std::uint32_t t) -> Growth::Job {
        return [t] { return Tile{static_cast<int>(t)}; };
    };
    Near near;
    for (std::uint32_t t = 1; t <= 20; ++t) near.emplace_back(static_cast<float>(t), t);
    growth.set_helpers(3);
    growth.update(near, kAll, make);
    CHECK(growth.growing_count() == 16);
    CHECK(start_calls == 1);
    growth.wait_idle();
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 16);
    CHECK(growth.growing_count() == 4);
    growth.wait_idle();
    growth.set_helpers(0);
    growth.update(near, kAll, make);
    CHECK(growth.grown().size() == 20);
    CHECK(growth.growing_count() == 0);
    growth.set_helpers(3);
    growth.update(near, kAll, make);
    CHECK(start_calls == 1);
}
