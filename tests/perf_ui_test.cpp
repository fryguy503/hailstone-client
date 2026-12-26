#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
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
    r.gpu_frames = 60;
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
          "50 % of frames acquired a drawable, the rest rendered offscreen (running mean)");
    // Nothing measured yet.
    const auto empty = perf_report_lines({});
    REQUIRE(empty.size() == 2);
    CHECK(empty[0] == "renderer ?, zone none, 0 spawns");
    CHECK(empty[1] == "no frames measured yet");
}

TEST_CASE("Perf report: GPU samples follow completed frames without a HUD redraw and expire on close") {
    hailstone::test::ManualClock clock;
    clock.hold();
    PerfUi ui;
    ui.set_clock(clock.source());
    ui.set_open(true);
    ui.begin_frame();
    const hailstone::render::GpuSection passes[] = {{"scene", 1.0f}, {"unattributed around MetalFX", 2.0f}};
    using Split = hailstone::render::SceneSplits;
    MetalProfile profile{3, {1280, 720}, {1920, 1080}, 1, "metalfx", "off", 0.3f, false, true, 60, 60};
    ui.begin_metal_sample(77, profile);
    ui.record_gpu(passes, 13.0f, Split{76, 600}); // still in flight when timing began
    Split split{77, 600};
    split.mark(Split::Snapshot);
    split.mark(Split::Color);
    split.mark(Split::Water);
    split.mark(Split::Particles);
    ui.record_gpu(passes, 3.0f, split);
    ui.begin_metal_sample(79, profile);
    split = Split{78, 500};
    split.mark(Split::Snapshot);
    split.mark(Split::Particles);
    ui.record_gpu(passes, 5.0f, split);
    for (int i = 0; i < 3; ++i) {
        clock.advance(std::chrono::milliseconds(5));
        ui.begin_frame();
    }
    auto lines = ui.report("metal", "test", 0);
    const auto has = [&](std::string_view text) {
        return std::ranges::any_of(lines, [&](const std::string& s) { return s.starts_with(text); });
    };
    CHECK(has("GPU samples: 2, last readback 3 updates ago"));
    CHECK(has("CPU update IDs 1..3, sections 1..3, last sample 0 updates ago"));
    CHECK(has("Metal scene 1280x720 to 1920x1080, upscaler metalfx, samples 1, SMAA off, sharpness 0.30"));
    CHECK(has("GPU passes over the last 2 frames"));
    CHECK(has("Metal command buffer elapsed: 4.000 ms"));
    CHECK(has("Metal stage span: 3.000 ms, 1.000 attributed, 2.000 uncovered"));
    CHECK(has("Metal scene splits over 2 samples (frame IDs 77..78)"));
    CHECK(has("  translucent snapshot (depth copy): 2 frames (100.0 %), 1100 scene pixels total"));
    CHECK(has("    color copy: 1 frame (50.0 %), 600 scene pixels total"));
    CHECK(has("    particles: 2 frames (100.0 %), 1100 scene pixels total"));
    ui.toggle();
    ui.record_gpu(passes, 8.0f);
    ui.set_open(true);
    ui.begin_metal_sample(81, profile);
    ui.record_gpu(passes, 8.0f, Split{80, 500});
    lines = ui.report("metal", "test", 0);
    CHECK(has("GPU passes: awaiting current Metal samples"));
    CHECK_FALSE(has("Metal command buffer elapsed"));
    CHECK_FALSE(has("Metal scene splits"));
    ui.record_gpu(passes, 9.0f, Split{81, 500});
    const hailstone::render::GpuSection fallback[] = {{"Metal frame", 5.0f}};
    ui.record_gpu(fallback, 5.0f, Split{82, 500});
    lines = ui.report("metal", "test", 0);
    CHECK(has("Metal command buffer elapsed: 7.000 ms"));
    CHECK(has("Metal stage span unavailable"));
    CHECK_FALSE(has("Metal stage span:"));
    profile.upscaler = "taa";
    ui.begin_metal_sample(84, profile);
    ui.record_gpu(passes, 9.0f, Split{83, 500});
    lines = ui.report("metal", "test", 0);
    CHECK(has("GPU passes: awaiting current Metal samples"));
    CHECK_FALSE(has("slowest GPU passes"));
    ui.record_gpu(passes, 9.0f, Split{84, 500});
    ++profile.world;
    ui.begin_metal_sample(87, profile);
    lines = ui.report("metal", "other", 0);
    CHECK_FALSE(has("Metal scene splits"));
    ui.record_gpu(passes, 9.0f, Split{87, 500});
    ui.reset_gpu_history();
    lines = ui.report("metal", "test", 0);
    CHECK_FALSE(has("slowest GPU passes"));
}

TEST_CASE("Perf report: Metal measures displayed drawables separately from draws and skipped frames") {
    PerfReport r;
    r.waits.presentation.add(1.0);
    r.waits.presentation.add(0.0);
    r.waits.presentation.add(1.01);
    r.waits.no_drawable = 4;
    const auto lines = perf_report_lines(r);
    REQUIRE(lines.size() == 5);
    CHECK(lines[1] == "frames skipped without a drawable since device start: 4");
    CHECK(lines[2] == "Metal drawable callbacks this timing session: 2 displayed, 1 dropped");
    CHECK(lines[3] == "Metal display cadence: 100.0 FPS (10.000 ms between displays, running mean)");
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

TEST_CASE("Perf report: the view, so two dumps can be told to have seen the same scene") {
    ViewTraits v;
    v.x = 12.3f;
    v.y = -340.0f;
    v.z = 5.0f;
    v.yaw = 90.0f;
    v.pitch = -12.5f;
    v.fov_units = 112.0f;
    v.width = 2560;
    v.height = 1440;
    CHECK(view_traits_line(v) ==
          "view: camera at 12.3, -340.0, 5.0, yaw 90.0, pitch -12.5, field of view 112, window 2560 x 1440");
}

TEST_CASE("Perf report: the zone's time type, its water and whether the sun's shadow map is needed there") {
    ZoneTraits z;
    z.time_type = 1;
    z.outdoor = true;
    z.modern = true;
    CHECK(zone_traits_line(z) == "zone: time type 1 (outdoors), water unknown, sun shadow map needed yes");
    z = {};
    z.time_type = 0;
    z.water = false;
    z.modern = true;
    CHECK(zone_traits_line(z) == "zone: time type 0 (indoors), water no, sun shadow map needed no");
    z.water = true;
    CHECK(zone_traits_line(z) == "zone: time type 0 (indoors), water yes, sun shadow map needed yes");
    z.water.reset(); // a module without the GPU path cannot tell
    CHECK(zone_traits_line(z) == "zone: time type 0 (indoors), water unknown, sun shadow map needed unknown");
    z.modern = false;
    CHECK(zone_traits_line(z) == "zone: time type 0 (indoors), water unknown, sun shadow map needed no (classic lighting)");
}

TEST_CASE("Perf report: the renderer's heaps and named parts, in MiB") {
    CHECK(memory_report_lines({}) == std::vector<std::string>{"memory: the renderer reports none"});
    constexpr std::uint64_t mib = 1024 * 1024;
    hailstone::render::MemoryReport m;
    m.budget_known = true;
    m.heaps.push_back({true, 300 * mib, 8192 * mib, 280 * mib, 12}); // Vulkan's: its allocations counted
    m.heaps.push_back({false, 64 * mib, 4096 * mib, 0, 0});          // a module's: the driver's figures alone
    m.items.push_back({"sun shadow map", 32 * mib});
    m.items.push_back({"kept unused", mib / 2});
    const auto lines = memory_report_lines(m);
    REQUIRE(lines.size() == 5);
    CHECK(lines[0] == "memory, MiB (the driver's figures):");
    CHECK(lines[1] == "  heap 0 (VRAM): 300.0 of 8192.0 budget; 280.0 in 12 allocations");
    CHECK(lines[2] == "  heap 1 (system): 64.0 of 4096.0 budget");
    CHECK(lines[3] == "  sun shadow map: 32.0");
    CHECK(lines[4] == "  kept unused: 0.5");
    m.budget_known = false;
    CHECK(memory_report_lines(m)[0] == "memory, MiB (estimated):");
}

TEST_CASE("Module memory: an rhi::Memory read as the window shows it, its counts and names kept in bounds") {
    namespace rhi = hailstone::render::rhi;
    rhi::Memory memory;
    memory.from_driver = 1;
    memory.heap_count = 7; // more than the array holds
    memory.heaps[0] = {1, 0, 100, 200, 0};
    memory.heaps[1] = {0, 0, 10, 20, 0};
    memory.item_count = 2;
    std::snprintf(memory.names[0], rhi::Memory::kNameBytes, "%s", "sun shadow map");
    memory.bytes[0] = 64;
    std::fill(std::begin(memory.names[1]), std::end(memory.names[1]), 'x'); // no zero: cut at the array's end
    memory.bytes[1] = 5;
    const auto report = hailstone::render::module_memory_report(memory);
    CHECK(report.budget_known);
    REQUIRE(report.heaps.size() == rhi::Memory::kMaxHeaps);
    CHECK(report.heaps[0].device_local);
    CHECK(report.heaps[0].usage == 100);
    CHECK(report.heaps[0].budget == 200);
    CHECK_FALSE(report.heaps[1].device_local);
    REQUIRE(report.items.size() == 2);
    CHECK(report.items[0].name == "sun shadow map");
    CHECK(report.items[0].bytes == 64);
    CHECK(report.items[1].name == std::string(rhi::Memory::kNameBytes, 'x'));
    memory.item_count = 1000;
    CHECK(hailstone::render::module_memory_report(memory).items.size() == rhi::Memory::kMaxItems);
}

TEST_CASE("Perf report: /debug_perfdump's file is named by the renderer, the zone and the time") {
    using namespace std::chrono;
    const sys_seconds at = sys_days{year{2026} / 12 / 24} + hours{20} + minutes{44} + seconds{59};
    CHECK(perf_dump_file_name("dx12", "freeporttemple", at + milliseconds{317}) ==
          "perfdump-dx12-freeporttemple-20261224-204459.txt");
    CHECK(perf_dump_file_name("vulkan", "", at) == "perfdump-vulkan-none-20261224-204459.txt");
}

TEST_CASE("Perf report: each section's slowest since the last dump, a rare one too, then counted afresh") {
    static const char* const kRecord = "module record";
    static const char* const kOccluder = "light shadow occluder";
    SectionPeaks peaks;
    for (int f = 0; f < 600; ++f) {
        SectionAverages::Sections frame{{kRecord, 0.5f}};
        if (f == 17) frame.emplace_back(kOccluder, 2.0f); // once, long before the last 60 frames
        peaks.add(frame);
    }
    CHECK(peaks.frames() == 600);
    const auto rows = peaks.take();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == kOccluder); // slowest first
    CHECK(rows[0].max_ms == 2.0f);
    CHECK(rows[0].frames == 1);
    CHECK(rows[1].name == kRecord);
    CHECK(rows[1].frames == 600);
    CHECK(rows[1].total_ms == doctest::Approx(300.0f));
    // Counted afresh: a name that did not run since is left out.
    CHECK(peaks.frames() == 0);
    peaks.add({{kRecord, 0.25f}});
    const auto again = peaks.take();
    REQUIRE(again.size() == 1);
    CHECK(again[0].max_ms == 0.25f);

    PerfReport r;
    r.renderer = "dx12";
    r.frame_ms = {3.0f};
    r.peaks = rows;
    r.peak_frames = 600;
    const auto lines = perf_report_lines(r);
    const auto title = std::find(lines.begin(), lines.end(),
                                 "slowest frame sections since the last dump, over 600 frames, ms (slowest / average in "
                                 "the frames it ran in, frames it ran in):");
    REQUIRE(title != lines.end());
    REQUIRE(lines.end() - title >= 3);
    CHECK(*(title + 1) == "  light shadow occluder: 2.000 / 2.000, 1");
    CHECK(*(title + 2) == "  module record: 0.500 / 0.500, 600");
}
