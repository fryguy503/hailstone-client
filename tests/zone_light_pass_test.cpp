#include <doctest/doctest.h>

#include "render/zone_light_pass.h"

#include <cmath>
#include <cstddef>
#include <fstream>
#include <iterator>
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
    CHECK_FALSE(zone_light_pays(kZoneLightWorkOn * 4.0f, false, soon));
    CHECK(zone_light_pays(0.0f, true, soon));
    CHECK(zone_light_pays(kZoneLightWorkOn * 4.0f, false, kZoneLightHoldSeconds));
    CHECK_FALSE(zone_light_pays(0.0f, true, kZoneLightHoldSeconds));
}

TEST_CASE("zone light pass: a dynamic light weighs less than a zone lamp") {
    CHECK(zone_light_work(0.0f, 0.0f) == 0.0f);
    CHECK(zone_light_work(3.5f, 0.0f) == doctest::Approx(3.5f));
    CHECK(zone_light_work(0.0f, 1.0f) == doctest::Approx(kZoneLightDynamicWeight));
    CHECK(zone_light_work(1.0f, 1.0f) < zone_light_work(2.0f, 0.0f));
    // Umbral Plains' forest with its carried lights stays off; the Bazaar's lamps alone turn it on.
    CHECK_FALSE(zone_light_pays(zone_light_work(0.56f, 5.0f), false));
    CHECK_FALSE(zone_light_pays(zone_light_work(0.56f, 5.0f), true));
    CHECK(zone_light_pays(zone_light_work(3.5f, 0.0f), false));
}

TEST_CASE("zone light pass: pays above a threshold, and holds between the two") {
    static_assert(kZoneLightWorkOff < kZoneLightWorkOn);
    const float between = (kZoneLightWorkOn + kZoneLightWorkOff) * 0.5f;
    CHECK_FALSE(zone_light_pays(0.0f, false));
    CHECK_FALSE(zone_light_pays(between, false));
    CHECK(zone_light_pays(kZoneLightWorkOn, false));
    CHECK(zone_light_pays(kZoneLightWorkOn * 4.0f, false));
    // Once running, it stops only below the lower threshold.
    CHECK(zone_light_pays(between, true));
    CHECK(zone_light_pays(kZoneLightWorkOff, true));
    CHECK_FALSE(zone_light_pays(kZoneLightWorkOff * 0.5f, true));
    CHECK_FALSE(zone_light_pays(0.0f, true));
}

TEST_CASE("zone light pass: both UI packs' Options windows offer the choice") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"zone_light\"") != std::string::npos);
    }
}
