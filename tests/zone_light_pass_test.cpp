#include <doctest/doctest.h>

#include "core/config.h"
#include "render/zone_light_pass.h"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

using namespace hailstone::render;

TEST_CASE("zone light pass: each rate's word names it, and parses back to it") {
    for (std::size_t i = 0; i < kZoneLightRateNames.size(); ++i) {
        const auto rate = static_cast<ZoneLightRate>(i);
        CHECK(zone_light_rate_name(rate) == kZoneLightRateNames[i]);
        const auto parsed = parse_zone_light_rate(kZoneLightRateNames[i]);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == rate);
    }
    CHECK(parse_zone_light_rate("off") == ZoneLightRate::Off);
    CHECK(parse_zone_light_rate("2x2") == ZoneLightRate::Quad);
}

TEST_CASE("zone light pass: other words name no rate") {
    CHECK_FALSE(parse_zone_light_rate("OFF").has_value()); // case matters
    CHECK_FALSE(parse_zone_light_rate("2x3").has_value());
    CHECK_FALSE(parse_zone_light_rate("1x2").has_value());
    CHECK_FALSE(parse_zone_light_rate("").has_value());
    CHECK_FALSE(parse_zone_light_rate("2x2 ").has_value());
}

TEST_CASE("zone light pass: the fragment size of each rate") {
    auto size = [](ZoneLightRate rate) {
        const FragmentSize s = zone_light_fragment_size(rate);
        return std::pair{s.width, s.height};
    };
    CHECK(size(ZoneLightRate::Off) == std::pair{1u, 1u});
    CHECK(size(ZoneLightRate::Full) == std::pair{1u, 1u});
    CHECK(size(ZoneLightRate::Wide) == std::pair{2u, 1u});
    CHECK(size(ZoneLightRate::Quad) == std::pair{2u, 2u});
}

TEST_CASE("zone light pass: the client's default is 2 x 2 and a saved value is kept") {
    CHECK(kZoneLightDefaultName == "2x2");
    CHECK(parse_zone_light_rate(kZoneLightDefaultName) == ZoneLightRate::Quad);
    CHECK(zone_light_choice(parse_zone_light_rate(kZoneLightDefaultName).value_or(ZoneLightRate::Off)) == 2);
    hailstone::Config config;
    CHECK(parse_zone_light_rate(config.get_string("display.zone_light", kZoneLightDefaultName)) ==
          ZoneLightRate::Quad);
    config.set("display.zone_light", "off");
    CHECK(parse_zone_light_rate(config.get_string("display.zone_light", kZoneLightDefaultName)) ==
          ZoneLightRate::Off);
    config.set("display.zone_light", "2x1");
    CHECK(parse_zone_light_rate(config.get_string("display.zone_light", kZoneLightDefaultName)) ==
          ZoneLightRate::Wide);
}

TEST_CASE("zone light pass: the Options window's choices") {
    CHECK(zone_light_choice(ZoneLightRate::Off) == 0);
    CHECK(zone_light_choice(ZoneLightRate::Wide) == 1);
    CHECK(zone_light_choice(ZoneLightRate::Quad) == 2);
    CHECK(zone_light_choice(ZoneLightRate::Full) == 0); // a developer's comparison, shown as Off
    for (int i = 0; i < static_cast<int>(kZoneLightChoices.size()); ++i)
        CHECK(zone_light_choice(zone_light_from_choice(i)) == i);
    CHECK(zone_light_from_choice(-1) == ZoneLightRate::Off);
    CHECK(zone_light_from_choice(7) == ZoneLightRate::Quad);
}

namespace {
ZoneLightConditions runnable() {
    ZoneLightConditions c;
    c.rate = ZoneLightRate::Quad;
    c.shading_rate = true;
    c.samples = 1;
    c.depth_prepass = true;
    c.modern_lighting = true;
    c.light_pays = true;
    return c;
}
} // namespace

TEST_CASE("zone light pass: runs only where every condition holds") {
    CHECK(zone_light_pass_runs(runnable()));
    for (ZoneLightRate rate : {ZoneLightRate::Full, ZoneLightRate::Wide}) {
        ZoneLightConditions c = runnable();
        c.rate = rate;
        CHECK(zone_light_pass_runs(c));
    }
    auto without = [](auto change) {
        ZoneLightConditions c = runnable();
        change(c);
        return zone_light_pass_runs(c);
    };
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.rate = ZoneLightRate::Off; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.shading_rate = false; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.samples = 4; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.samples = 2; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.depth_prepass = false; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.modern_lighting = false; }));
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.light_pays = false; }));
}

namespace {
// A camera at the origin looking down -y, a quarter turn of field of view, square: one unit of x / w is half the
// screen's width.
glm::mat4 camera_view_proj() {
    const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.5f, 1000.0f);
    return proj * glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
}
} // namespace

TEST_CASE("zone light pass: a sphere's share of the screen") {
    const glm::mat4 vp = camera_view_proj();
    // Round the camera, or reaching its plane: all of it.
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, -10.0f, 0.0f), 135.0f) == doctest::Approx(1.0f));
    CHECK(sphere_screen_share(vp, glm::vec3(3.0f, 2.0f, 0.0f), 4.0f) == doctest::Approx(1.0f));
    // Behind the camera, beside the screen, or no radius: none.
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, 20.0f, 0.0f), 5.0f) == 0.0f);
    CHECK(sphere_screen_share(vp, glm::vec3(100.0f, -10.0f, 0.0f), 5.0f) == 0.0f);
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, -10.0f, 0.0f), 0.0f) == 0.0f);
    // Ahead, small: at least its true outline (a radius of tan(asin(1 / 10)) of half the screen), at most the
    // rectangle the nearest point bounds (1 / 9).
    const float small = sphere_screen_share(vp, glm::vec3(0.0f, -10.0f, 0.0f), 1.0f);
    const float outline = std::tan(std::asin(0.1f));
    CHECK(small >= outline * outline);
    CHECK(small <= (1.0f / 9.0f) * (1.0f / 9.0f) + 1e-6f);
    // Nearer, more; off to one side, the part on the screen.
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, -5.0f, 0.0f), 1.0f) > small);
    const float edge = sphere_screen_share(vp, glm::vec3(10.0f, -10.0f, 0.0f), 1.0f);
    CHECK(edge > 0.0f);
    CHECK(edge < small);
}

TEST_CASE("zone light pass: a sphere's share under an orthographic projection") {
    const glm::mat4 vp = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.0f, 100.0f);
    // Radius 5 spans half the width and half the height: a quarter of the screen.
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, 0.0f, -20.0f), 5.0f) == doctest::Approx(0.25f));
    CHECK(sphere_screen_share(vp, glm::vec3(0.0f, 0.0f, -20.0f), 50.0f) == doctest::Approx(1.0f));
}

TEST_CASE("zone light pass: a choice holds for a while after it changed") {
    const float soon = kZoneLightHoldSeconds * 0.5f;
    CHECK_FALSE(zone_light_pays(kZoneLightWorkOn * 4.0f, false, 0.0f, soon));
    CHECK(zone_light_pays(0.0f, true, 0.0f, soon));
    CHECK(zone_light_pays(kZoneLightWorkOn * 4.0f, false, 0.0f, kZoneLightHoldSeconds));
    CHECK_FALSE(zone_light_pays(0.0f, true, 0.0f, kZoneLightHoldSeconds));
}

TEST_CASE("zone light pass: a dynamic light weighs less than a zone lamp") {
    CHECK(zone_light_work(0.0f, 0.0f) == 0.0f);
    CHECK(zone_light_work(3.5f, 0.0f) == doctest::Approx(3.5f));
    CHECK(zone_light_work(0.0f, 1.0f) == doctest::Approx(kZoneLightDynamicWeight));
    CHECK(zone_light_work(1.0f, 1.0f) < zone_light_work(2.0f, 0.0f));
    // Umbral Plains' forest with its carried lights stays off; the Bazaar's lamps alone turn it on.
    CHECK_FALSE(zone_light_pays(zone_light_work(0.56f, 5.0f), false, 0.0f));
    CHECK_FALSE(zone_light_pays(zone_light_work(0.56f, 5.0f), true, 0.0f));
    CHECK(zone_light_pays(zone_light_work(3.5f, 0.0f), false, 0.0f));
}

TEST_CASE("zone light pass: pays above a threshold, and holds down to a share of it") {
    static_assert(kZoneLightStay < 1.0f);
    const float stay = kZoneLightWorkOn * kZoneLightStay;
    const float between = (kZoneLightWorkOn + stay) * 0.5f;
    CHECK(zone_light_needed(0.0f, false) == kZoneLightWorkOn);
    CHECK(zone_light_needed(0.0f, true) == doctest::Approx(stay));
    CHECK_FALSE(zone_light_pays(0.0f, false, 0.0f));
    CHECK_FALSE(zone_light_pays(between, false, 0.0f));
    CHECK(zone_light_pays(kZoneLightWorkOn, false, 0.0f));
    CHECK(zone_light_pays(kZoneLightWorkOn * 4.0f, false, 0.0f));
    // Once running, it stops only below the lower threshold.
    CHECK(zone_light_pays(between, true, 0.0f));
    CHECK(zone_light_pays(stay, true, 0.0f));
    CHECK_FALSE(zone_light_pays(stay * 0.5f, true, 0.0f));
    CHECK_FALSE(zone_light_pays(0.0f, true, 0.0f));
}

TEST_CASE("zone light pass: the switch keeps its choice from frame to frame, as zone_light_pays makes it") {
    using namespace std::chrono_literals;
    ZoneLightSwitch light;
    const ZoneLightSwitch::Clock::time_point t0{};
    CHECK_FALSE(light.pays);
    float needed = 0.0f;
    // A first weighing above the threshold turns it on (no change since the clock's start counts as long ago).
    const auto start = t0 + 10s;
    CHECK(light.weigh(kZoneLightWorkOn * 2.0f, 0.0f, start, &needed));
    CHECK(light.pays);
    CHECK(needed == doctest::Approx(kZoneLightWorkOn)); // what turning on needed
    CHECK(light.work == doctest::Approx(kZoneLightWorkOn * 2.0f));
    // Within the hold nothing changes, however little light is left.
    CHECK_FALSE(light.weigh(0.0f, 0.0f, start + 500ms));
    CHECK(light.pays);
    CHECK(light.work == 0.0f);
    // After it, between the thresholds it stays on; below the lower one it goes off.
    const float between = kZoneLightWorkOn * (1.0f + kZoneLightStay) * 0.5f;
    CHECK_FALSE(light.weigh(between, 0.0f, start + 2s));
    CHECK(light.pays);
    CHECK(light.weigh(0.0f, 0.0f, start + 3s, &needed));
    CHECK_FALSE(light.pays);
    CHECK(needed == doctest::Approx(kZoneLightWorkOn * kZoneLightStay)); // what staying on needed
    // A frame where the pass cannot run: off, and the next must reach the upper threshold.
    CHECK(light.weigh(kZoneLightWorkOn, 0.0f, start + 5s));
    light.reset();
    CHECK_FALSE(light.pays);
    CHECK_FALSE(light.weigh(between, 0.0f, start + 7s));
    CHECK_FALSE(light.pays);
}

TEST_CASE("zone light pass: the Direct3D 12 module's heavier weight turns it on with less lamp light") {
    // Freeport's temple at about 2 lamps a pixel and few triangles: Vulkan's weighing keeps it off, the module's on.
    const float lamps = 2.0f, triangles = 0.01f;
    CHECK_FALSE(zone_light_pays(lamps, false, triangles));
    CHECK(zone_light_pays(kZoneLightModuleWeight * lamps, false, triangles));
    // Umbral Plains' forest stays off either way.
    CHECK_FALSE(zone_light_pays(kZoneLightModuleWeight * 0.56f, false, 0.0f));
}

TEST_CASE("zone light pass: /debug_zone_light's force overrides the weighing, and survives a reset") {
    ZoneLightSwitch light;
    CHECK_FALSE(light.runs());
    light.force = ZoneLightForce::On;
    CHECK(light.runs()); // nothing weighed, still on
    light.reset();
    CHECK(light.runs());
    light.force = ZoneLightForce::Off;
    light.pays = true;
    CHECK_FALSE(light.runs());
    light.force = ZoneLightForce::Auto;
    CHECK(light.runs());
}

TEST_CASE("zone light pass: the triangles it draws count against it") {
    constexpr float kPixels4k = 3840.0f * 2053.0f, kPixels1080 = 1920.0f * 1026.0f;
    // Jaggedpine's live view, all its triangles, then those the GPU kept; the Bazaar; Umbral's forest.
    CHECK(zone_light_needed(3286341.0f / kPixels4k, false) == doctest::Approx(27.5f).epsilon(0.01));
    CHECK_FALSE(zone_light_pays(8.57f, false, 3286341.0f / kPixels4k));
    CHECK(zone_light_pays(8.57f, false, 548418.0f / kPixels4k));
    CHECK(zone_light_pays(3.5f, false, 60000.0f / kPixels4k));
    CHECK_FALSE(zone_light_pays(0.56f, false, 0.0f));
    // At a quarter of the pixels a lamp saves a quarter and the triangles cost the same.
    CHECK(zone_light_needed(548418.0f / kPixels1080, false) == doctest::Approx(19.2f).epsilon(0.01));
    CHECK_FALSE(zone_light_pays(8.57f, false, 548418.0f / kPixels1080));
    // More triangles never turn it on, more pixels never turn it off.
    for (float triangles = 1.0e5f; triangles < 1.0e7f; triangles *= 2.0f) {
        CHECK(zone_light_needed(triangles * 2.0f / kPixels4k, false) >= zone_light_needed(triangles / kPixels4k, false));
        CHECK(zone_light_needed(triangles / (kPixels4k * 2.0f), false) <= zone_light_needed(triangles / kPixels4k, false));
    }
    CHECK(zone_light_needed(-1.0f, false) == kZoneLightWorkOn);
    CHECK(zone_light_needed(std::numeric_limits<float>::quiet_NaN(), false) == kZoneLightWorkOn);
}

TEST_CASE("zone light pass: both UI packs' Options windows offer the choice") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"zone_light\"") != std::string::npos);
        CHECK(text.find("Automatic, fine (2 x 1)") != std::string::npos);
        CHECK(text.find("Automatic (2 x 2)") != std::string::npos);
    }
    std::ifstream modern(std::string(HAILSTONE_SOURCE_DIR "/ui/modern/options.lua"), std::ios::binary);
    REQUIRE(modern);
    const std::string text{std::istreambuf_iterator<char>(modern), std::istreambuf_iterator<char>()};
    CHECK(text.find("where many lamps shine") != std::string::npos);
    CHECK(text.find("the depth pre-pass") != std::string::npos);
}

TEST_CASE("zone light pass: Direct3D 12's build takes every output of zone.vert") {
    // Direct3D 12 refuses the pipeline otherwise (docs/graphics.md), and this build leaves the classic lighting out,
    // which alone reads v_light and v_fog. Only the source is looked at: the module is built on Windows.
    const auto read = [](const char* path) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/") + path, std::ios::binary);
        REQUIRE(in);
        return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    };
    const std::string cmake = read("cmake/D3D12Shaders.cmake");
    const auto build = cmake.find("hailstone_compile_shader(zone_light_portable.frag");
    REQUIRE(build != std::string::npos);
    CHECK(cmake.substr(build, cmake.find(')', build) - build).find("-DHAILSTONE_ALL_ZONE_INPUTS=1") != std::string::npos);
    const std::string frag = read("shaders/zone.frag");
    const auto named = frag.find("#ifdef HAILSTONE_ALL_ZONE_INPUTS");
    REQUIRE(named != std::string::npos);
    const std::string block = frag.substr(named, frag.find("#endif", named) - named);
    CHECK(block.find("v_light.x") != std::string::npos);
    CHECK(block.find("v_fog") != std::string::npos);
}
