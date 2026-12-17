#include <doctest/doctest.h>

#include "render/zone_light_pass.h"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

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
    c.light_in_view = true;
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
    CHECK_FALSE(without([](ZoneLightConditions& c) { c.light_in_view = false; }));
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
