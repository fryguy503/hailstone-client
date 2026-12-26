#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "app/perf_ui.h"
#include "core/frame_sections.h"
#include "core/log.h"
#include "manual_clock.h"
#include "render/gpu_timer.h"
#include "render/renderer.h"

using namespace hailstone::app;

TEST_CASE("perf: a hitch is 1.5 times the typical frame, 10 ms at least") {
    CHECK_FALSE(is_hitch(60.0f, 0.0f)); // no typical time yet
    CHECK_FALSE(is_hitch(9.9f, 4.0f));
    CHECK(is_hitch(10.0f, 4.0f));
    CHECK_FALSE(is_hitch(10.0f, 6.94f)); // under one missed refresh at 144 Hz
    CHECK(is_hitch(13.9f, 6.94f));       // a missed refresh at 144 Hz
    CHECK_FALSE(is_hitch(24.0f, 16.7f));
    CHECK(is_hitch(25.1f, 16.7f));
}

TEST_CASE("perf: the typical frame follows ordinary frames and starts again after a long run of hitches") {
    HitchBaseline b;
    CHECK_FALSE(b.add(10.0f)); // the first frame sets it
    CHECK(b.typical_ms == doctest::Approx(10.0f));
    CHECK_FALSE(b.add(12.0f));
    CHECK(b.typical_ms == doctest::Approx(10.1f));
    // A short run of hitches leaves it alone; an ordinary frame ends the run.
    for (int i = 0; i < kHitchRunReset - 1; ++i) CHECK(b.add(50.0f));
    CHECK(b.typical_ms == doctest::Approx(10.1f));
    CHECK_FALSE(b.add(10.1f));
    CHECK(b.run == 0);
    // The frame time went up for good: after kHitchRunReset hitches in a row the slower frame is the typical one.
    for (int i = 0; i < kHitchRunReset; ++i) CHECK(b.add(50.0f));
    CHECK(b.typical_ms == doctest::Approx(50.0f));
    CHECK_FALSE(b.add(50.0f));
    // NaN and negative times are not frames.
    CHECK_FALSE(b.add(std::nanf("")));
    CHECK_FALSE(b.add(-1.0f));
    CHECK(b.typical_ms == doctest::Approx(50.0f));
}

TEST_CASE("perf: a hitch's log line lists its phases longest first") {
    PhaseTimes phases{};
    phases[static_cast<std::size_t>(FramePhase::Update)] = 50.0f;
    phases[static_cast<std::size_t>(FramePhase::Record)] = 3.0f;
    phases[static_cast<std::size_t>(FramePhase::Ui)] = 0.5f; // under 1 ms: left out
    CHECK(hitch_text(60.0f, 8.0f, phases) == "hitch 60.0 ms (typical 8.0): Update 50.0 other 6.5 Record 3.0");
}

TEST_CASE("perf: the sections of a hitch follow its phases") {
    PhaseTimes phases{};
    phases[static_cast<std::size_t>(FramePhase::Ui)] = 50.0f;
    CHECK(hitch_text(52.0f, 8.0f, phases, {{"draw_ui", 2.0f}, {"Lua UI frame", 47.5f}, {"perf window", 0.4f}}) ==
          "hitch 52.0 ms (typical 8.0): UI 50.0 other 2.0; in it: Lua UI frame 47.5, draw_ui 2.0");
}

TEST_CASE("perf: begin frame includes setup and reports the two waits as client sections") {
    PhaseTimes phases{};
    phases[static_cast<std::size_t>(FramePhase::Wait)] = 43.0f;
    CHECK(hitch_text(43.0f, 8.0f, phases, {{"Frame fence", 3.0f}, {"Acquire image", 38.0f}}) ==
          "hitch 43.0 ms (typical 8.0): Begin frame 43.0; in it: Acquire image 38.0, Frame fence 3.0");
    CHECK(section_shown(SectionShow::Client, "Frame fence"));
    CHECK(section_shown(SectionShow::Client, "Acquire image"));
}

TEST_CASE("perf: section averages are per frame over the last frames, longest first") {
    static const char* const a = "a";
    static const char* const b = "b";
    SectionAverages avg(3);
    CHECK(avg.rows().empty());
    avg.add({{a, 9.0f}});           // dropped: only the last 3 frames count
    avg.add({{a, 1.0f}, {b, 6.0f}});
    avg.add({{a, 2.0f}});           // b missing here: 0 ms for this frame
    avg.add({{a, 3.0f}, {b, 3.0f}});
    CHECK(avg.frames() == 3);
    auto rows = avg.rows();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == b);
    CHECK(rows[0].avg_ms == doctest::Approx(3.0f));
    CHECK(rows[0].max_ms == doctest::Approx(6.0f));
    CHECK(rows[1].name == a);
    CHECK(rows[1].avg_ms == doctest::Approx(2.0f));
    CHECK(rows[1].max_ms == doctest::Approx(3.0f));
    // b ran in 2 of the 3 frames: 4.5 ms in each, as against 3 over all of them.
    CHECK(rows[0].frames == 2);
    CHECK(rows[0].run_ms == doctest::Approx(4.5f));
    CHECK(rows[1].frames == 3);
    CHECK(rows[1].run_ms == doctest::Approx(2.0f));
}

TEST_CASE("perf: section averages carry the bytes each section allocated a frame") {
    static const char* const lua = "Lua window A";
    static const char* const draw = "draw_ui";
    SectionAverages avg(2);
    avg.add({{lua, 1.0f}, {draw, 1.0f}}, {{lua, 3000}});
    avg.add({{lua, 1.0f}}, {{lua, 1000}});
    auto rows = avg.rows();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == lua);
    CHECK(rows[0].has_bytes);
    CHECK(rows[0].avg_bytes == doctest::Approx(2000.0f));
    CHECK(rows[1].name == draw);
    CHECK_FALSE(rows[1].has_bytes); // no bytes counted for it: not the same as 0
}

TEST_CASE("perf: frame sections add up by name and are emptied when taken") {
    namespace fs = hailstone::core::frame_sections;
    fs::take();
    fs::add("a", 1.0f);
    fs::add("b", 2.0f);
    fs::add("a", 3.0f);
    auto taken = fs::take();
    REQUIRE(taken.size() == 2);
    CHECK(taken[0].second == doctest::Approx(4.0f));
    CHECK(taken[1].second == doctest::Approx(2.0f));
    CHECK(fs::take().empty());

    fs::take_bytes();
    fs::add_bytes("a", 100);
    fs::add_bytes("a", 50);
    auto bytes = fs::take_bytes();
    REQUIRE(bytes.size() == 1);
    CHECK(bytes[0].second == 150);
    CHECK(fs::take_bytes().empty());
}

TEST_CASE("perf: taking the frame sections recycles the vectors handed back") {
    // PerfUi takes each frame's sections into vectors the ring gives back, so a frame allocates nothing once warm.
    namespace fs = hailstone::core::frame_sections;
    static const char* const a = "a";
    fs::take();
    fs::take_bytes();
    SectionAverages::Sections taken;
    SectionAverages::Allocations bytes;
    taken.reserve(16);
    bytes.reserve(16);
    const auto* storage = taken.data();
    const auto* byte_storage = bytes.data();
    fs::add(a, 1.0f);
    fs::add_bytes(a, 10);
    fs::take_into(taken);
    fs::take_bytes_into(bytes);
    REQUIRE(taken.size() == 1);
    CHECK(taken[0].second == doctest::Approx(1.0f));
    REQUIRE(bytes.size() == 1);
    CHECK(fs::current().data() == storage); // the handed-in storage is now the next frame's, emptied
    CHECK(fs::current().empty());
    CHECK(fs::current_bytes().data() == byte_storage);

    SectionAverages avg(2);
    SectionAverages::Sections s{{a, 1.0f}};
    SectionAverages::Allocations b;
    avg.add_swap(s, b);
    CHECK(s.empty()); // still filling: nothing to give back
    s = {{a, 2.0f}};
    avg.add_swap(s, b);
    s = {{a, 3.0f}};
    const auto* third = s.data();
    avg.add_swap(s, b);
    REQUIRE(s.size() == 1); // the dropped (oldest) frame comes back
    CHECK(s[0].second == doctest::Approx(1.0f));
    auto rows = avg.rows();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].avg_ms == doctest::Approx(2.5f));
    s.clear();
    avg.add_swap(s, b);
    REQUIRE(s.size() == 1);
    CHECK(s[0].second == doctest::Approx(2.0f));
    s.clear();
    avg.add_swap(s, b);
    CHECK(s.data() == third); // the same storage goes round
    fs::take();
    fs::take_bytes();
}

TEST_CASE("perf: frame generation's rates count every image displayed against the real frames") {
    // Four real frames of 20 ms: three had an in-between frame.
    using hailstone::render::FrameOutcome;
    const FrameOutcome real{true, true}, generated{true, true, true}, repeat{true, true, false, true};
    const FrameRates r = frame_rates({20.0f, 20.0f, 20.0f, 20.0f}, {generated, generated, real, generated});
    CHECK(r.rendered_fps == doctest::Approx(50.0f));
    CHECK(r.displayed_fps == doctest::Approx(87.5f));
    CHECK(r.generated_share == doctest::Approx(0.75f));
    // Without frame generation both rates are the same.
    const FrameRates off = frame_rates({10.0f, 10.0f}, {real, real});
    CHECK(off.displayed_fps == doctest::Approx(off.rendered_fps));
    CHECK(off.generated_share == doctest::Approx(0.0f));
    // A cut's frame shows the real one twice: two images, but no in-between frame.
    const FrameRates cut = frame_rates({20.0f, 20.0f}, {generated, repeat});
    CHECK(cut.displayed_fps == doctest::Approx(100.0f));
    CHECK(cut.generated_share == doctest::Approx(0.5f));
    CHECK(cut.repeated_fps == doctest::Approx(25.0f));
    // Nothing yet, or histories that do not match: no rates.
    CHECK(frame_rates({}, {}).rendered_fps == 0.0f);
    CHECK(frame_rates({10.0f}, {}).displayed_fps == 0.0f);
}

TEST_CASE("perf: skipped updates count toward elapsed time and partial presents count independently") {
    using hailstone::render::FrameOutcome;
    std::vector<float> ms(30, 1000.0f / 30.0f);
    std::vector<FrameOutcome> outcomes(30);
    CHECK(frame_rates(ms, outcomes).displayed_fps == 0.0f);
    for (std::size_t i = 0; i < outcomes.size(); i += 6) outcomes[i] = {true, true};
    const auto bg = frame_rates(ms, outcomes);
    CHECK(bg.rendered_fps == doctest::Approx(5.0f));
    CHECK(bg.displayed_fps == doctest::Approx(5.0f));
    outcomes[0] = {true, false, true}; // generated accepted, real out of date
    outcomes[6] = {true, true};        // real accepted, extra image out of date
    outcomes[12] = {true, false};      // both out of date
    outcomes[18] = {true, true, false, true};
    const auto partial = frame_rates(ms, outcomes);
    CHECK(partial.rendered_fps == doctest::Approx(5.0f));
    CHECK(partial.real_fps == doctest::Approx(3.0f));
    CHECK(partial.displayed_fps == doctest::Approx(5.0f));
    CHECK(partial.repeated_fps == doctest::Approx(1.0f));
    CHECK(partial.generated_share == doctest::Approx(0.2f));
}

TEST_CASE("perf: timestamps wrap at the queue's valid bit count") {
    using hailstone::render::gpu_tick_delta;
    CHECK(gpu_tick_delta((std::uint64_t{1} << 36) - 10, 15, 36) == 25);
    CHECK(gpu_tick_delta(~std::uint64_t{0} - 9, 15, 64) == 25);
    CHECK(gpu_tick_delta(10, 15, 0) == 0);
}

TEST_CASE("perf: the GPU passes are the time between their timestamps, a wrapped counter included") {
    static const char* const kShadows = "shadows";
    static const char* const kZone = "zone";
    std::vector<hailstone::render::GpuSection> out{{"stale", 1.0f}};
    const char* const names[] = {kShadows, kZone, kShadows};
    const std::uint64_t ticks[] = {1000, 3000, 7000, 8000};
    hailstone::render::gpu_sections(names, ticks, 1000.0f, 64, out); // a microsecond a tick
    REQUIRE(out.size() == 2);
    CHECK(out[0].name == kShadows);
    CHECK(out[0].ms == doctest::Approx(3.0f)); // 2 + 1: the same name adds up
    CHECK(out[1].name == kZone);
    CHECK(out[1].ms == doctest::Approx(4.0f));

    // A 36-bit counter that wrapped between the marks.
    const std::uint64_t wrapped[] = {(std::uint64_t{1} << 36) - 500, 1500};
    const char* const one[] = {kZone};
    hailstone::render::gpu_sections(one, wrapped, 1.0f, 36, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].ms == doctest::Approx(0.002f));

    // Nothing for a device that cannot time, or ticks that do not match the names.
    hailstone::render::gpu_sections(one, wrapped, 0.0f, 36, out);
    CHECK(out.empty());
    hailstone::render::gpu_sections(names, wrapped, 1.0f, 64, out);
    CHECK(out.empty());
}

TEST_CASE("perf: the frame sections table is worked out again twice a second") {
    using T = std::chrono::steady_clock::time_point;
    using std::chrono::milliseconds;
    const T never{};
    const T at = never + milliseconds(10000);
    CHECK(refresh_due(never, at, kSectionsRefresh)); // never worked out: at once
    CHECK_FALSE(refresh_due(at, at, kSectionsRefresh));
    CHECK_FALSE(refresh_due(at, at + milliseconds(499), kSectionsRefresh));
    CHECK(refresh_due(at, at + milliseconds(500), kSectionsRefresh));
    CHECK(refresh_due(at, at + milliseconds(5000), kSectionsRefresh)); // the header was closed a while
}

TEST_CASE("perf: a phase marked twice in a frame adds up, as Prepare does before and after Wait") {
    hailstone::test::ManualClock clock;
    clock.hold();
    PerfUi ui;
    ui.set_clock(clock.source());
    ui.set_log_hitches(true);
    ui.begin_frame();
    for (int i = 0; i < 2; ++i) { // 1 ms baseline frames: a typical time of 0 never counts as a hitch
        clock.advance(std::chrono::milliseconds(1));
        ui.begin_frame();
    }
    clock.advance(std::chrono::milliseconds(15));
    ui.mark(FramePhase::Prepare);
    clock.advance(std::chrono::milliseconds(15));
    ui.mark(FramePhase::Prepare); // the second mark adds to the first, not overwrites it
    ui.begin_frame();
    char recent[4096];
    const std::size_t n = hailstone::log::copy_recent_lines(recent, sizeof recent);
    const std::string_view text(recent, n);
    const auto line = text.find("perf: hitch");
    REQUIRE(line != std::string_view::npos);
    constexpr std::string_view kPrepare = "Prepare ";
    const auto at = text.find(kPrepare, line);
    REQUIRE(at != std::string_view::npos);
    float ms = 0.0f;
    REQUIRE(std::sscanf(recent + at + kPrepare.size(), "%f", &ms) == 1);
    CHECK(ms == doctest::Approx(30.0f)); // both 15 ms marks: an overwrite would show 15 ms
}

TEST_CASE("perf: a frame held back in the background is no hitch, a slow one there is") {
    using std::chrono::milliseconds;
    hailstone::test::ManualClock clock;
    clock.hold();
    PerfUi ui;
    ui.set_clock(clock.source());
    ui.set_log_hitches(true);
    const auto last_lines = [] {
        std::vector<char> recent(4096);
        return std::string(recent.data(), hailstone::log::copy_recent_lines(recent.data(), recent.size()));
    };
    // Whether one frame, its wait and then its work, was logged.
    const auto logged = [&](int cap, int wait, int work) {
        const std::string before = last_lines();
        ui.set_held_cap(cap);
        clock.advance(milliseconds(wait));
        ui.mark(FramePhase::Sleep);
        clock.advance(milliseconds(work));
        ui.mark(FramePhase::Update);
        ui.begin_frame();
        return last_lines() != before;
    };
    ui.begin_frame();
    for (int i = 0; i < 5; ++i) CHECK_FALSE(logged(0, 0, 7));
    for (int i = 0; i < 5; ++i) CHECK_FALSE(logged(30, 30, 3));
    for (int i = 0; i < 40; ++i) CHECK_FALSE(logged(30, 8, 25)); // drawn slower than in front, but in time
    CHECK(logged(30, 0, 60));     // work
    CHECK(logged(30, 90, 3));     // woken late
    CHECK(logged(0, 0, 18));      // to the front again: measured against the front's frames
    CHECK(logged(0, 30, 3));      // the player's own cap: as before
}

TEST_CASE("perf: a window that never had the focus logs its hitches against the cap") {
    CHECK_FALSE(is_held_hitch(34.0f, 30.0f, 33.0f, 0.0f));
    CHECK_FALSE(is_held_hitch(45.0f, 0.0f, 33.0f, 0.0f));
    CHECK(is_held_hitch(100.0f, 0.0f, 33.0f, 0.0f));
}

TEST_CASE("perf: a section's kind is its name's prefix, and a timed run is charged to it") {
    namespace fsec = hailstone::core::frame_sections;
    CHECK(fsec::kind_of("Plugin hsmono pulse") == fsec::Kind::Plugin);
    CHECK(fsec::kind_of("Script e3 imgui") == fsec::Kind::Script);
    CHECK(fsec::kind_of("Lua window TargetWindow") == fsec::Kind::LuaWindow);
    CHECK(fsec::kind_of("Lua UI frame") == fsec::Kind::Client);
    CHECK(fsec::kind_of("draw_ui") == fsec::Kind::Client);
    const char* name = fsec::named(fsec::kPluginPrefix, "hsmono", "pulse");
    CHECK(std::string(name) == "Plugin hsmono pulse");
    CHECK(fsec::named(fsec::kPluginPrefix, "hsmono", "pulse") == name); // interned: one address
    (void)fsec::take();
    { fsec::Timed timed(name); }
    { fsec::Timed nothing(nullptr); }
    const auto taken = fsec::take();
    REQUIRE(taken.size() == 1);
    CHECK(taken[0].first == name);
    CHECK(taken[0].second >= 0.0f);
}

TEST_CASE("perf: the sections table shows one kind, totals the kinds that do not nest and sorts by a column") {
    using Row = SectionAverages::Row;
    const std::vector<Row> rows = {
        {"Plugin hsmono pulse", 2.0f, 5.0f},
        {"Script e3 pulse", 1.0f, 9.0f},
        {"Lua window Target", 0.5f, 1.0f, 2048.0f, true},
        {"draw_ui", 3.0f, 4.0f},
        {"Plugin hsmono imgui", 0.25f, 0.5f},
    };
    auto shown = [&](SectionShow show) {
        std::vector<std::string> out;
        for (const auto& r : rows)
            if (section_shown(show, r.name)) out.emplace_back(r.name);
        return out;
    };
    CHECK(shown(SectionShow::All).size() == rows.size());
    CHECK(shown(SectionShow::Plugins) == std::vector<std::string>{"Plugin hsmono pulse", "Plugin hsmono imgui"});
    CHECK(shown(SectionShow::Scripts) == std::vector<std::string>{"Script e3 pulse"});
    CHECK(shown(SectionShow::LuaWindows) == std::vector<std::string>{"Lua window Target"});
    CHECK(shown(SectionShow::Client) == std::vector<std::string>{"draw_ui"});

    const std::vector<Row> plugins = {rows[0], rows[4]};
    REQUIRE(section_total_ms(SectionShow::Plugins, plugins));
    CHECK(*section_total_ms(SectionShow::Plugins, plugins) == doctest::Approx(2.25f));
    // A plugin's parts are inside its own rows: not added again.
    const std::vector<Row> with_parts = {rows[0], {"Plugin hsmono/e3 pulse", 1.5f, 3.0f}};
    CHECK(*section_total_ms(SectionShow::Plugins, with_parts) == doctest::Approx(2.0f));
    CHECK(hailstone::core::frame_sections::is_plugin_part("Plugin hsmono/e3 pulse"));
    CHECK_FALSE(hailstone::core::frame_sections::is_plugin_part("Plugin hsmono pulse"));
    CHECK_FALSE(hailstone::core::frame_sections::is_plugin_part("Lua window MQ2Nav/Settings"));
    CHECK_FALSE(section_total_ms(SectionShow::All, rows));
    CHECK_FALSE(section_total_ms(SectionShow::Client, rows));

    auto order = [](const std::vector<Row>& v) {
        std::vector<std::string> out;
        for (const auto& r : v) out.emplace_back(r.name);
        return out;
    };
    std::vector<Row> sorted = rows;
    sort_section_rows(sorted, 1, false);
    CHECK(order(sorted).front() == "draw_ui");
    CHECK(order(sorted).back() == "Plugin hsmono imgui");
    sort_section_rows(sorted, 3, false);
    CHECK(order(sorted).front() == "Script e3 pulse");
    sort_section_rows(sorted, 5, false);
    CHECK(order(sorted).front() == "Lua window Target");
    sort_section_rows(sorted, 0, true);
    CHECK(order(sorted) == std::vector<std::string>{"Lua window Target", "Plugin hsmono imgui", "Plugin hsmono pulse",
                                                    "Script e3 pulse", "draw_ui"});
}

TEST_CASE("Perf report: the frame rate and 1% low, each phase, and every section by average, in one go") {
    PerfReport r;
    r.renderer = "dx12";
    r.zone = "poknowledge";
    r.spawns = 42;
    for (int i = 0; i < 100; ++i) {
        const float ms = i == 99 ? 40.0f : 10.0f; // one slow frame in a hundred
        r.frame_ms.push_back(ms);
        PhaseTimes phases{};
        phases[static_cast<std::size_t>(FramePhase::Record)] = ms - 2.0f;
        phases[static_cast<std::size_t>(FramePhase::Present)] = 1.0f;
        r.phases.push_back(phases);
    }
    static const char* kZone = "zone finish";
    r.sections.push_back({kZone, 3.5f, 9.0f, 0.0f, false, 100, 3.5f});
    r.section_frames = 60;
    const auto lines = perf_report_lines(r);
    REQUIRE(lines.size() >= 4);
    CHECK(lines[0] == "renderer dx12, zone poknowledge, 42 spawns");
    CHECK(lines[1].find("100 frames: 97.1 FPS average") == 0);
    CHECK(lines[1].find("1% low 25.0 FPS") != std::string::npos); // the slowest frame alone
    const auto has = [&](std::string_view text) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l == text; });
    };
    CHECK(has("  Record: 8.300 / 38.000"));
    CHECK(has("  Present: 1.000 / 1.000"));
    CHECK(has("  other: 1.000 / 1.000")); // the frame's time no phase took
    CHECK(has("frame sections over the last 60 frames, ms (average / slowest, frames it ran in):"));
    CHECK(has("  zone finish: 3.500 / 9.000, 100"));
    CHECK(lines.back() == "GPU passes: not timed (they are while the performance window, /perf, is open)");
    static const char* kScene = "scene";
    r.gpu_sections.push_back({kScene, 2.0f, 3.0f, 0.0f, false, 60, 2.0f});
    CHECK(perf_report_lines(r).back() == "  scene: 2.000 / 3.000, 60");
    // How it was presented, and what the frames waited for: a display's wait is vertical sync's, not the GPU's.
    r.present_mode = "FIFO (vsync), vertical sync on";
    r.waits.add(3.25f, 5.0f);
    CHECK(perf_report_lines(r)[1] == "present mode FIFO (vsync), vertical sync on; a frame waits 3.25 ms for the GPU "
                                     "and 5.00 ms for the display (mean of the last frames)");
    // Without vertical sync on Metal some frames are drawn and not shown.
    CHECK(perf_report_lines(r)[2].find("100 frames: ") == 0);
    r.waits.add(0.0f, 0.0f, false);
    CHECK(perf_report_lines(r)[2] ==
          "the display shows 50 % of the frames; the others are drawn between two of its refreshes");
    // Nothing measured yet.
    const auto empty = perf_report_lines({});
    REQUIRE(empty.size() == 2);
    CHECK(empty[0] == "renderer ?, zone none, 0 spawns");
    CHECK(empty[1] == "no frames measured yet");
}

TEST_CASE("Frame waits: a plain mean of the first frames, then a running one that follows a change") {
    hailstone::render::FrameWaits waits;
    waits.add(2.0f, 0.0f);
    waits.add(4.0f, 1.0f);
    CHECK(waits.gpu_ms == 4.0f);
    CHECK(waits.display_ms == 1.0f);
    CHECK(waits.gpu_mean_ms == doctest::Approx(3.0));
    CHECK(waits.display_mean_ms == doctest::Approx(0.5));
    for (std::uint64_t i = 0; i < 20 * hailstone::render::FrameWaits::kFrames; ++i) waits.add(0.0f, 8.0f);
    CHECK(waits.gpu_mean_ms < 0.01f);
    CHECK(waits.display_mean_ms == doctest::Approx(8.0).epsilon(0.001));
    CHECK(waits.shown_mean == 1.0f);
    waits = {};
    for (int i = 0; i < 4; ++i) waits.add(0.0f, 0.0f, i == 2);
    CHECK(waits.shown_mean == doctest::Approx(0.25));
}

TEST_CASE("Present report: the rate and 1% low of the intervals between presents, and the frames held") {
    hailstone::render::PresentStats p;
    for (int i = 0; i < 99; ++i) {
        ++p.presents;
        ++p.intervals[69]; // 6.9 ms
        p.total_ms += 6.95;
    }
    ++p.presents;
    ++p.intervals[139]; // one held for a second refresh
    p.total_ms += 13.95;
    p.slowest_ms = 13.9f;
    p.held = 1;
    p.most_refreshes = 2.0f;
    p.gpu_slowest_ms = 5.4f;
    p.slowest[0] = {13.9f, 0.1f, 0.1f, 0.2f, 12.5f, 5.0f, 2.0f};
    p.slow_count = 1;
    const auto lines = present_report_lines(p);
    REQUIRE(lines.size() == 4);
    CHECK(lines[3] == "    13.90: 0.10, 0.10, 0.20, 12.50; 5.00; 2.00");
    CHECK(lines[0].find("presents since the last dump: 100 over 0.7 s, 142.5 FPS average, 1% low 71.7 FPS") == 0);
    CHECK(lines[0].find("intervals p99 6.95 ms, slowest 13.90 ms, 1 of 10 ms or more") != std::string::npos);
    CHECK(lines[1] == "  shown for more than one refresh: 1 (most 2.00 refreshes); the GPU's slowest frame 5.40 ms");
    CHECK(present_report_lines({}) == std::vector<std::string>{"presents since the last dump: none timed"});
}
