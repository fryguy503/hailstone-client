// --bench's frame timing and its log line (app/frame_bench.h), which tools/perf_track.py reads.

#include <doctest/doctest.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "app/frame_bench.h"
#include "core/frame_sections.h"

using namespace hailstone;

TEST_CASE("Frame bench: zone population, actor instances and draw calls stay separate") {
    app::BenchCrowd crowd{802, 45, 692, 9, 301, 1};
    CHECK(crowd.line(2) == "bench-crowd: mean_spawns=401.0 mean_instances=22.5 mean_actor_draws=346.0 "
                           "mean_hidden=4.5 mean_hidden_draws=150.5 hidden_tested_pct=50.0");
    CHECK(app::BenchCrowd{}.line(0) == "bench-crowd: mean_spawns=0.0 mean_instances=0.0 mean_actor_draws=0.0 "
                                        "mean_hidden=0.0 mean_hidden_draws=0.0 hidden_tested_pct=0.0");
}

TEST_CASE("Frame bench: percentiles by nearest rank, mean and max") {
    std::vector<float> ms;
    for (int i = 100; i >= 1; --i) ms.push_back(static_cast<float>(i)); // 1..100, out of order
    const app::BenchStats s = app::bench_stats(ms);
    CHECK(s.frames == 100);
    CHECK(s.mean_ms == doctest::Approx(50.5));
    CHECK(s.p50_ms == doctest::Approx(50.0));
    CHECK(s.p95_ms == doctest::Approx(95.0));
    CHECK(s.p99_ms == doctest::Approx(99.0));
    CHECK(s.max_ms == doctest::Approx(100.0));

    const app::BenchStats one = app::bench_stats({7.0f});
    CHECK(one.p50_ms == doctest::Approx(7.0));
    CHECK(one.p99_ms == doctest::Approx(7.0));
    CHECK(app::bench_stats({}).frames == 0);
}

TEST_CASE("Frame bench: a long frame among steady ones is a hitch") {
    std::vector<float> ms(200, 5.0f);
    ms[150] = 60.0f;
    CHECK(app::bench_stats(ms).hitches == 1);
    CHECK(app::bench_stats(std::vector<float>(200, 5.0f)).hitches == 0);
}

TEST_CASE("Frame bench: frames are timed only after the scene has been ready for the settle time") {
    app::FrameBench b(3, 2.0);
    CHECK_FALSE(b.add(false, 0.0, 9.0f)); // loading
    CHECK_FALSE(b.add(true, 1.0, 9.0f));  // ready from 1.0
    CHECK_FALSE(b.add(true, 2.5, 9.0f));  // still settling
    CHECK(b.times().empty());
    CHECK_FALSE(b.add(true, 3.0, 4.0f));
    // Another zone-in: the settle and the frames start over.
    CHECK_FALSE(b.add(false, 3.1, 4.0f));
    CHECK(b.times().empty());
    CHECK_FALSE(b.add(true, 4.0, 4.0f));
    CHECK_FALSE(b.add(true, 6.0, 1.0f));
    CHECK_FALSE(b.add(true, 6.1, 2.0f));
    CHECK(b.add(true, 6.2, 3.0f));
    CHECK(b.done());
    CHECK(b.add(false, 7.0, 99.0f)); // done stays done
    CHECK(b.times() == std::vector<float>{1.0f, 2.0f, 3.0f});

    app::FrameBench off(0, 0.0);
    CHECK_FALSE(off.add(true, 0.0, 1.0f));
    CHECK_FALSE(off.done());
}

TEST_CASE("Frame bench: a loop with no new present times nothing") {
    app::FrameBench b(2, 0.0);
    CHECK_FALSE(b.add(true, 0.0, 5.0f)); // ready from here
    CHECK_FALSE(b.add(true, 1.0, std::nullopt));
    CHECK(b.times().empty());
    CHECK_FALSE(b.add(true, 1.1, 6.0f));
    CHECK(b.add(true, 1.2, 7.0f));
    CHECK(b.times() == std::vector<float>{6.0f, 7.0f});
}

TEST_CASE("Frame bench: frames are timed from one present to the next") {
    using std::chrono::milliseconds;
    const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(100);
    app::PresentInterval p;
    CHECK_FALSE(p.update(0, {}));             // nothing presented yet
    CHECK_FALSE(p.update(1, t0));             // the first present: nothing before it
    CHECK_FALSE(p.update(1, t0));             // no new present this loop
    const auto two = p.update(2, t0 + milliseconds(7));
    REQUIRE(two);
    CHECK(*two == doctest::Approx(7.0f));
    const auto late = p.update(3, t0 + milliseconds(23)); // a late frame under a cap shows whole
    REQUIRE(late);
    CHECK(*late == doctest::Approx(16.0f));
    CHECK_FALSE(p.update(5, t0 + milliseconds(30))); // two presents since the last look: starts over
    const auto after = p.update(6, t0 + milliseconds(37));
    REQUIRE(after);
    CHECK(*after == doctest::Approx(7.0f));
    CHECK_FALSE(p.update(1, t0 + milliseconds(50))); // a new device counts from 1 again
    CHECK(p.update(2, t0 + milliseconds(57)));
}

TEST_CASE("Frame bench: the viewer's sections average over the timed frames, largest mean first") {
    app::BenchSections sections;
    static const char* const tiles = "grass tiles";
    static const char* const draw = "grass draw";
    static const char* const upload = "grass upload";
    const core::frame_sections::Entry first[] = {{tiles, 0.25f}, {upload, 0.05f}};
    const core::frame_sections::Entry second[] = {{tiles, 0.75f}, {draw, 0.50f}, {upload, 0.15f}};
    sections.add(first);
    sections.add(second);
    const auto lines = sections.lines();
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "bench-section: mean_ms=0.5000 name=grass tiles");
    CHECK(lines[1] == "bench-section: mean_ms=0.2500 name=grass draw"); // missing first frame counts 0
    CHECK(lines[2] == "bench-section: mean_ms=0.1000 name=grass upload");
    CHECK(app::BenchSections{}.lines().empty());
}

TEST_CASE("Frame bench: the log line is key=value pairs, memory only where known") {
    app::BenchStats s;
    s.frames = 2;
    s.mean_ms = 1.5;
    s.p50_ms = 1.0;
    s.p95_ms = s.p99_ms = s.max_ms = 2.0;
    app::BenchMemory m;
    m.resident = 512ull * 1024 * 1024;
    m.gpu = 3ull * 1024 * 1024 / 2;
    CHECK(app::bench_line("qeynos hills=2", s, m) ==
          "bench: label=qeynos_hills_2 frames=2 mean_ms=1.500 p50_ms=1.000 p95_ms=2.000 p99_ms=2.000 "
          "max_ms=2.000 hitches=0 resident_mib=512.0 gpu_mib=1.5");
    CHECK(app::bench_line("", s, {}).starts_with("bench: label=unnamed frames=2 "));
}

TEST_CASE("Soak meter: settled frame windows exclude loads and resume after a transfer") {
    app::SoakMeter meter;
    CHECK_FALSE(meter.add(false, 5, 5000, true, true));
    CHECK_FALSE(meter.add(true, 10, 4000, false, false));
    CHECK_FALSE(meter.add(true, 11, 15, false, true));
    CHECK_FALSE(meter.add(false, 12, 1000, false, true));
    CHECK_FALSE(meter.add(true, 69, 5000, false, true));
    const auto first = meter.add(true, 70, 20, true, false);
    REQUIRE(first);
    CHECK(first->stats.frames == 2);
    CHECK(first->stats.max_ms == 20);
    CHECK(first->cursor_frames == 1);
    CHECK(first->background_frames == 1);
    CHECK(first->elapsed == 60);
    CHECK(first->visits == 2);
    CHECK_FALSE(meter.add(true, 71, 10, false, false));
    const auto next = meter.add(true, 130, 8, false, false);
    REQUIRE(next);
    CHECK(next->stats.frames == 2);
    CHECK(next->stats.max_ms == 10);
    CHECK(next->visits == 2);
    CHECK(next->elapsed == 120);
    CHECK(next->cursor_frames == 0);
    CHECK(next->background_frames == 0);
}
