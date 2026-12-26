// app/perf_gather.h: /debug_perf_gather's steps, their timing, sums and report; platform/gpu_power.h's sums.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <set>
#include <string>
#include <vector>

#include "app/perf_gather.h"
#include "platform/gpu_power.h"
#include "render/rhi.h"
#include "render/scene_options.h"
#include "render/temporal.h"

using namespace hailstone;
using namespace std::chrono_literals;

TEST_CASE("Perf gather: the steps, the module's passes left out only with a module, Apply's late, its own at both ends") {
    const auto vulkan = app::perf_gather_steps(false);
    const auto module = app::perf_gather_steps(true);
    REQUIRE_FALSE(vulkan.empty());
    CHECK(vulkan.front().name == "baseline");
    CHECK(vulkan.front().options.empty());
    CHECK(vulkan.front().skip == 0);
    CHECK(std::none_of(vulkan.begin(), vulkan.end(), [](const auto& s) { return s.skip != 0; }));
    CHECK(module.size() > vulkan.size());
    std::set<std::string> names;
    bool applying = false;
    for (const auto& step : module) {
        CHECK(names.insert(step.name).second); // each named once
        // The steps that need Apply come after every other but the last.
        if (step.apply) applying = true;
        else if (&step != &module.back()) CHECK_FALSE(applying);
    }
    CHECK(applying);
    // The last is the first again, so that what changed during the run shows.
    for (const auto& steps : {vulkan, module, app::perf_gather_steps(false, true, "Apple MetalFX")}) {
        const auto& last = steps.back();
        CHECK(last.name == "baseline, again");
        CHECK(last.options.empty());
        CHECK(last.skip == 0);
        CHECK(last.tile_parts_off == 0);
        CHECK(last.zone_light == render::ZoneLightForce::Auto);
        CHECK_FALSE(last.apply);
    }
    const auto actors = std::find_if(module.begin(), module.end(), [](const auto& s) { return s.name == "skip actors"; });
    REQUIRE(actors != module.end());
    CHECK(actors->skip == render::rhi::kSkipActors);
    // Coarse Lamp Light's pass forced on (with the option at 2 x 2) and off, with either renderer.
    for (const auto* steps : {&vulkan, &module}) {
        const auto on = std::find_if(steps->begin(), steps->end(),
                                     [](const auto& s) { return s.zone_light == render::ZoneLightForce::On; });
        REQUIRE(on != steps->end());
        REQUIRE(on->options.size() == 1);
        CHECK(on->options[0] == std::pair<std::string, int>{"zone_light", 2});
        CHECK(std::any_of(steps->begin(), steps->end(),
                          [](const auto& s) { return s.zone_light == render::ZoneLightForce::Off; }));
    }
    CHECK(vulkan.front().zone_light == render::ZoneLightForce::Auto);
}

TEST_CASE("Perf gather: a GPU with tile memory also gets each part of its drawing left out, right after the baseline") {
    const auto plain = app::perf_gather_steps(false);
    const auto tiles = app::perf_gather_steps(false, true);
    CHECK(std::none_of(plain.begin(), plain.end(), [](const auto& s) { return s.tile_parts_off != 0; }));
    REQUIRE(tiles.size() > render::tile_part::kNames.size() + 2);
    CHECK(tiles[0].name == "baseline");
    CHECK(tiles[0].tile_parts_off == 0);
    CHECK(tiles[1].tile_parts_off == render::tile_part::kAll);
    for (std::size_t i = 0; i < render::tile_part::kNames.size(); ++i)
        CHECK(tiles[2 + i].tile_parts_off == render::tile_part::kNames[i].second);
    std::set<std::string> names;
    bool applying = false;
    std::size_t samples = 0;
    for (const auto& step : tiles) {
        CHECK(names.insert(step.name).second);
        if (step.apply) applying = true;
        else if (&step != &tiles.back()) CHECK_FALSE(applying);
        // The sample count changes with Apply alone (client_app_perf_gather.cpp).
        for (const auto& [option, value] : step.options)
            if (option == "msaa") {
                ++samples;
                CHECK(step.apply);
            }
    }
    CHECK(samples == 4);
    // The render scale is read with an upscaler alone: its step turns one on first, and one that is there at once.
    const auto scaled = std::find_if(tiles.begin(), tiles.end(), [](const auto& s) {
        return std::any_of(s.options.begin(), s.options.end(), [](const auto& o) { return o.first == "render_scale"; });
    });
    REQUIRE(scaled != tiles.end());
    REQUIRE(scaled->options.size() == 2);
    CHECK(scaled->options[0].first == "upscaler");
    const std::string upscaler = render::upscaler_choice_name(scaled->options[0].second);
    CHECK_FALSE(render::upscaling_off(upscaler));
    CHECK(render::upscaler_from_setting(upscaler) == render::Upscaler::Fsr1);
    CHECK_FALSE(scaled->apply);
    // The temporal upscalers take Options' Apply: the client's FSR 3.1, and the renderer's own where it has one, which
    // is the first choice after the client's.
    const auto temporal = [](const std::vector<app::PerfGatherStep>& steps) {
        std::vector<std::string> out;
        for (const auto& s : steps)
            if (s.apply && !s.options.empty() && s.options[0].first == "upscaler")
                out.push_back(std::format("{} {}", render::upscaler_choice_name(s.options[0].second, {"metalfx"}),
                                          s.options.at(1).second));
        return out;
    };
    CHECK(temporal(plain).empty());
    CHECK(temporal(tiles) == std::vector<std::string>{"fsr3 67"});
    CHECK(temporal(app::perf_gather_steps(false, true, "Apple MetalFX")) ==
          std::vector<std::string>{"fsr3 67", "metalfx 100", "metalfx 67", "metalfx 50"});
    CHECK(tiles.size() == plain.size() + render::tile_part::kNames.size() + 2 + samples + 1);
}

TEST_CASE("Perf gather: a turned-over option goes off where it was on, else to its step's value") {
    CHECK(app::perf_gather_value(app::kPerfGatherFlip, 1) == 0);
    CHECK(app::perf_gather_value(app::kPerfGatherFlip, 0) == 1);
    CHECK(app::perf_gather_value(-2, 2) == 0); // Coarse Lamp Light at 2 x 2: off
    CHECK(app::perf_gather_value(-2, 1) == 0); // at 2 x 1: off
    CHECK(app::perf_gather_value(-2, 0) == 2); // off: 2 x 2
    CHECK(app::perf_gather_value(3, 0) == 3);  // a plain value as it is
    CHECK(app::perf_gather_value(0, 1) == 0);
}

TEST_CASE("Perf gather: each step settles, is measured, and its sums become a row") {
    using Clock = app::PerfGather::Clock;
    using Event = app::PerfGather::Event;
    std::vector<app::PerfGatherStep> steps{{"first", {}, 0, false}, {"applied", {{"world_light", 1}}, 0, true},
                                           {"after", {}, 0, false}};
    app::PerfGather gather;
    const Clock::time_point t0{};
    gather.start(steps, t0, {4s, 10s, 6s});
    REQUIRE(gather.active());
    CHECK(gather.tick(t0) == Event::Enter);
    CHECK(gather.step() == 0);
    CHECK(gather.tick(t0 + 3s) == Event::None);
    gather.add_frame(10.0f); // settling: not counted
    CHECK(gather.tick(t0 + 4s) == Event::Measure);
    CHECK(gather.measuring());
    for (int i = 0; i < 4; ++i) gather.add_frame(5.0f);
    gather.add_frame(-1.0f); // nonsense: not counted
    const std::array<render::GpuSection, 2> a{{{"zone", 1.0f}, {"sky", 0.5f}}};
    const std::array<render::GpuSection, 2> b{{{"zone", 2.0f}, {"actors", 1.0f}}};
    gather.add_gpu(a);
    gather.add_gpu(b);
    gather.add_waits(3.0f, 0.5f);
    gather.add_waits(4.0f, 0.0f);
    CHECK(gather.tick(t0 + 9s) == Event::None);
    CHECK(gather.tick(t0 + 10s) == Event::EndStep);
    CHECK(gather.tick(t0 + 11s) == Event::None); // waiting for end_step
    platform::GpuPowerAverage power;
    power.samples = 10;
    power.mean.board_watts = 280.0;
    power.board_min = 270.0;
    power.board_max = 290.0;
    CHECK(gather.last_step().empty());
    gather.end_step(power);
    REQUIRE(gather.results().size() == 1);
    // Told as soon as it is measured: its row as the report has it, and its passes.
    const auto told = gather.last_step();
    REQUIRE(told.size() == 2);
    CHECK(told[0] == gather.report({})[1]);
    CHECK(told[1].starts_with("passes, first: zone 1.50;"));
    const auto& r = gather.results()[0];
    CHECK(r.step == "first");
    CHECK(r.frames == 4);
    CHECK(r.mean_ms == doctest::Approx(5.0));
    CHECK(r.fps == doctest::Approx(200.0));
    CHECK(r.gpu_ms == doctest::Approx(2.25)); // (1.5 + 3.0) / 2
    CHECK(r.gpu_wait_ms == doctest::Approx(3.5));
    CHECK(r.display_wait_ms == doctest::Approx(0.25));
    REQUIRE(r.passes.size() == 3);
    CHECK(r.passes[0].first == "zone");
    CHECK(r.passes[0].second == doctest::Approx(1.5));
    CHECK(r.passes[2].first == "actors");
    CHECK(r.passes[2].second == doctest::Approx(0.5));

    // A step that needs Apply settles longer, and so does the one after it (its change put back with Apply).
    const auto t1 = t0 + 20s;
    CHECK(gather.tick(t1) == Event::Enter);
    CHECK(gather.step() == 1);
    CHECK(gather.tick(t1 + 9s) == Event::None);
    CHECK(gather.tick(t1 + 10s) == Event::Measure);
    CHECK(gather.tick(t1 + 16s) == Event::EndStep);
    gather.end_step({}, true); // its settings did not work: the row says what was measured is not theirs
    CHECK(gather.last_step().size() == 1);
    const auto t2 = t1 + 20s;
    CHECK(gather.tick(t2) == Event::Enter);
    CHECK(gather.tick(t2 + 9s) == Event::None);
    CHECK(gather.tick(t2 + 10s) == Event::Measure);
    CHECK(gather.tick(t2 + 16s) == Event::EndStep);
    gather.end_step({});
    CHECK(gather.tick(t2 + 17s) == Event::Finish);
    CHECK_FALSE(gather.active());
    CHECK(gather.tick(t2 + 18s) == Event::None);
    CHECK(gather.results().size() == 3);
    CHECK(gather.results()[1].frames == 0);
    CHECK(gather.results()[1].gpu_ms < 0.0); // no GPU frame read back

    // The report: the header, a row a step against the first's power, then the passes.
    const std::array<std::string, 1> header{"renderer test"};
    const auto lines = gather.report(header);
    REQUIRE(lines.size() >= 5);
    CHECK(lines[0] == "renderer test");
    CHECK(lines[2].starts_with("first | 200.0 | 5.00 / 5.00 | 2.25 | 280 (270-290) | +0 | - |"));
    CHECK(lines[2].ends_with("| 3.50 / 0.25"));
    CHECK(lines[3].starts_with("applied (NOT APPLIED: it does not work here) | 0.0 |"));
    CHECK(lines[3].find("| - | - |") != std::string::npos); // no power read: no figure, no difference
    CHECK(lines.back().starts_with("passes, first: zone 1.50; sky 0.25; actors 0.50;"));
}

TEST_CASE("Perf gather: stopped, it asks for nothing more") {
    app::PerfGather gather;
    gather.start({{"only", {}, 0, false}}, {});
    CHECK(gather.tick({}) == app::PerfGather::Event::Enter);
    gather.stop();
    CHECK_FALSE(gather.active());
    CHECK(gather.tick(app::PerfGather::Clock::time_point{} + 60s) == app::PerfGather::Event::None);
    app::PerfGather empty;
    empty.start({}, {});
    CHECK_FALSE(empty.active());
}

TEST_CASE("Perf gather: a run that is not held says so while it lasts and in its report") {
    using Clock = app::PerfGather::Clock;
    using Event = app::PerfGather::Event;
    const std::array<std::string, 1> header{"renderer test"};
    const Clock::time_point t0{};
    app::PerfGather gather;
    CHECK_FALSE(gather.unheld());
    gather.start({{"only", {}, 0, false}}, t0, {1s, 1s, 1s});
    CHECK_FALSE(gather.unheld()); // as the player has it, unless asked for
    CHECK(gather.report(header).at(1).starts_with("step | fps |"));

    gather.start({{"only", {}, 0, false}}, t0, {1s, 1s, 1s}, true);
    CHECK(gather.unheld());
    CHECK(gather.tick(t0) == Event::Enter);
    CHECK(gather.tick(t0 + 1s) == Event::Measure);
    CHECK(gather.tick(t0 + 2s) == Event::EndStep);
    gather.end_step({});
    CHECK(gather.unheld());
    CHECK(gather.tick(t0 + 3s) == Event::Finish);
    CHECK_FALSE(gather.unheld()); // over: the player's own again
    // The report, written after it, still tells.
    CHECK(gather.report(header).at(1).starts_with("vertical sync, the frame cap and frame generation off"));
    CHECK(gather.report(header).at(2).starts_with("step | fps |"));

    gather.start({{"only", {}, 0, false}}, t0, {1s, 1s, 1s}, true);
    gather.stop();
    CHECK_FALSE(gather.unheld());
    gather.start({}, t0, {1s, 1s, 1s}, true);
    CHECK_FALSE(gather.unheld()); // nothing to run
}

TEST_CASE("GPU power: the readings' means, each over the readings that had it, and the board's range") {
    platform::GpuPowerAccumulator sums;
    CHECK(sums.take().samples == 0);
    sums.add({200.0, 150.0, 2500.0, 60.0});
    sums.add({300.0, -1.0, 2700.0, -1.0}); // no chip power, no load
    sums.add({-1.0, -1.0, -1.0, -1.0});    // nothing read
    const auto a = sums.take();
    CHECK(a.samples == 3);
    CHECK(a.mean.board_watts == doctest::Approx(250.0));
    CHECK(a.mean.chip_watts == doctest::Approx(150.0));
    CHECK(a.mean.clock_mhz == doctest::Approx(2600.0));
    CHECK(a.mean.load_percent == doctest::Approx(60.0));
    CHECK(a.board_min == doctest::Approx(200.0));
    CHECK(a.board_max == doctest::Approx(300.0));
    // Taken: started again.
    const auto b = sums.take();
    CHECK(b.samples == 0);
    CHECK(b.mean.board_watts < 0.0);
    CHECK(b.board_min < 0.0);
}
