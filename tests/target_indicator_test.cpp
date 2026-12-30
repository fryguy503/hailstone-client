// The 3D target indicator's rules (game/target_indicator.h).
#include <doctest/doctest.h>

#include "core/ini_file.h"
#include "game/target_indicator.h"
#include "render/target_ring_renderer.h"

using namespace hailstone;
using game::Con;

TEST_CASE("target indicators: four targets, a movement marker and a hover keep their own instances in order") {
    render::TargetRingBatch batch;
    CHECK(batch.view().empty());
    for (int i = 1; i <= 7; ++i) {
        render::TargetRing ring;
        ring.radius = static_cast<float>(i);
        batch.add(ring);
    }
    REQUIRE(batch.view().size() == 6);
    for (std::size_t i = 0; i < batch.view().size(); ++i)
        CHECK(batch.view()[i].radius == static_cast<float>(i + 1));
}

TEST_CASE("target indicator: the con picks the section, con 0 hides the ring") {
    CHECK_FALSE(game::target_ring_section(Con::None));
    CHECK(game::target_ring_section(Con::Gray) == 0);      // Trivial
    CHECK(game::target_ring_section(Con::Green) == 1);     // VeryEasy
    CHECK(game::target_ring_section(Con::LightBlue) == 2); // Easy
    CHECK(game::target_ring_section(Con::DarkBlue) == 3);  // FairlyEasy
    CHECK(game::target_ring_section(Con::White) == 4);     // FairMatch
    CHECK(game::target_ring_section(Con::Yellow) == 5);    // Difficult
    CHECK(game::target_ring_section(Con::Red) == 6);       // Deadly
}

TEST_CASE("target indicator: raid assist rings keep distinct live targets in slot order") {
    game::WorldState world;
    world.spawns[101].id = 101;
    world.spawns[102].id = 102;
    world.spawns[103].id = 103;
    world.spawns[104].id = 104;
    world.spawns[104].is_corpse = true;

    CHECK(game::raid_assist_ring_targets(world, {101, 102, 103, 102}) ==
          std::array<std::uint32_t, 3>{102, 103, 0});
    world.target_id = 102;
    CHECK(game::raid_assist_ring_targets(world, {101, 102, 103, 102}) ==
          std::array<std::uint32_t, 3>{102, 103, 0});
    CHECK(game::raid_assist_ring_targets(world, {101, 104, 105, 103}) ==
          std::array<std::uint32_t, 3>{0, 0, 103});
    CHECK(game::raid_assist_ring_targets(world, {101, 0, 0, 0}) == std::array<std::uint32_t, 3>{});
}

TEST_CASE("target indicator: TargetIndicator.ini's colours, LoadIndicatorSettings' defaults") {
    IniFile ini;
    ini.parse("[TargetIndicator]\nAdditive=1\nPointCount=64\n[Deadly]\nAlpha=255\nRed=255\nGreen=0\nBlue=0\n"
              "FloorOffset=0.5\t\n[Easy]\nRed=0\nGreen=100\nBlue=200\nAlpha=256\n");
    auto s = game::TargetIndicatorSettings::parse(ini);
    const auto& deadly = s.styles[6];
    CHECK(deadly.alpha == 255);
    CHECK(deadly.red == 255);
    CHECK(deadly.green == 0);
    CHECK(deadly.blue == 0);
    CHECK(deadly.floor_offset == doctest::Approx(0.5f));
    CHECK(s.styles[2].green == 100);
    CHECK(s.styles[2].alpha == 0); // kept as a byte
    const auto& trivial = s.styles[0]; // no section: the defaults
    CHECK(trivial.alpha == 0xc0);
    CHECK(trivial.red == 0xff);
    CHECK(trivial.floor_offset == doctest::Approx(1.0f));
}

TEST_CASE("target indicator: the ring's size") {
    CHECK(game::target_ring_radius(3.75f, 1.2f, true) == doctest::Approx(4.5f));
    CHECK(game::target_ring_radius(3.75f, 1.2f, false) == doctest::Approx(3.75f));
    CHECK(game::target_ring_radius(1.0f, 1.0f, true) == doctest::Approx(2.0f));
}

TEST_CASE("target indicator: the player's cap on the ring's size") {
    CHECK(game::cap_ring_radius(55.0f, game::kTargetRingMaxSizeOff) == doctest::Approx(55.0f)); // off: the original's
    CHECK(game::cap_ring_radius(55.0f, 12) == doctest::Approx(12.0f));
    CHECK(game::cap_ring_radius(6.0f, 12) == doctest::Approx(6.0f)); // a smaller ring is left alone
    CHECK(game::cap_ring_radius(55.0f, 1) == doctest::Approx(4.0f)); // below the range: its least
    CHECK(game::cap_ring_radius(55.0f, 41) == doctest::Approx(55.0f)); // past the most: off
    CHECK(game::clamp_ring_max_size(-3) == game::kTargetRingMaxSizeOff);
    CHECK(game::clamp_ring_max_size(2) == game::kTargetRingMaxSizeMin);
    CHECK(game::clamp_ring_max_size(20) == 20);
    CHECK(game::clamp_ring_max_size(game::kTargetRingMaxSizeMax + 1) == game::kTargetRingMaxSizeOff);
}

TEST_CASE("target indicator: Hailstone's look, the band's width follows the radius within bounds") {
    CHECK(game::target_ring_width(2.0f) == doctest::Approx(0.15f));  // small: kept readable
    CHECK(game::target_ring_width(5.0f) == doctest::Approx(0.3f));
    CHECK(game::target_ring_width(40.0f) == doctest::Approx(0.5f));  // a dragon's: not a stripe
}

TEST_CASE("target indicator: the cues, a sweep on a new target and a pulse while attacking") {
    auto idle = game::target_ring_look(4.0f, 10.0, 5.0, false, true);
    CHECK(idle.pulse == 0.0f);
    CHECK(idle.flash == 0.0f);
    CHECK(game::target_ring_spin_rate(false, true) == doctest::Approx(game::kTargetRingSpinIdle));

    auto fresh = game::target_ring_look(4.0f, 10.0, 0.0, false, true);
    CHECK(fresh.flash == doctest::Approx(1.0f));
    auto half = game::target_ring_look(4.0f, 10.0, game::kTargetRingFlashSeconds / 2.0, false, true);
    CHECK(half.flash == doctest::Approx(0.5f));
    CHECK(game::target_ring_look(4.0f, 10.0, game::kTargetRingFlashSeconds, false, true).flash == 0.0f);
    CHECK(game::target_ring_look(4.0f, 10.0, -1.0, false, true).flash == 0.0f); // unknown: no sweep

    // The pulse: down at a whole beat, up half a beat later.
    const double beat = 1.0 / game::kTargetRingPulseHz;
    CHECK(game::target_ring_look(4.0f, 8.0 * beat, 5.0, true, true).pulse == doctest::Approx(0.0f).epsilon(1e-3));
    CHECK(game::target_ring_look(4.0f, 8.5 * beat, 5.0, true, true).pulse == doctest::Approx(1.0f).epsilon(1e-3));
    CHECK(game::target_ring_spin_rate(true, true) == doctest::Approx(game::kTargetRingSpinAttack));
}

TEST_CASE("target indicator: with the cues off the ring keeps still") {
    auto look = game::target_ring_look(4.0f, 8.5 / game::kTargetRingPulseHz, 0.0, true, false);
    CHECK(look.pulse == 0.0f);
    CHECK(look.flash == 0.0f);
    CHECK(look.width == doctest::Approx(game::target_ring_width(4.0f)));
    CHECK(game::target_ring_spin_rate(true, false) == doctest::Approx(game::kTargetRingSpinIdle));
}

TEST_CASE("target indicator: the player's ring colours, read and written as RRGGBB") {
    CHECK(game::parse_ring_rgb("ff8000") == 0xff8000u);
    CHECK(game::parse_ring_rgb("#00A0ff") == 0x00a0ffu);
    CHECK_FALSE(game::parse_ring_rgb(""));
    CHECK_FALSE(game::parse_ring_rgb("fff"));
    CHECK_FALSE(game::parse_ring_rgb("12345g"));
    CHECK_FALSE(game::parse_ring_rgb("-12345"));
    CHECK(game::format_ring_rgb(0x00a0ffu) == "00a0ff");
    CHECK(game::format_ring_rgb(0xff123456u) == "123456"); // the alpha byte dropped
}

TEST_CASE("target indicator: the player's colour replaces the ini's, the opacity scales its alpha") {
    game::TargetRingStyle ini;
    ini.alpha = 0xc0;
    ini.red = 0x10;
    ini.green = 0x20;
    ini.blue = 0x30;
    game::TargetRingColors colors;
    auto same = game::apply_ring_colors(ini, 3, colors);
    CHECK(same.red == 0x10);
    CHECK(same.alpha == 0xc0);

    colors.rgb[3] = 0xff8000u;
    auto mine = game::apply_ring_colors(ini, 3, colors);
    CHECK(mine.red == 0xff);
    CHECK(mine.green == 0x80);
    CHECK(mine.blue == 0x00);
    CHECK(game::apply_ring_colors(ini, 4, colors).red == 0x10); // another section keeps the ini's
    CHECK(game::apply_ring_colors(ini, 7, colors).red == 0x10); // the free target's sections are not the player's

    colors.opacity = 50;
    CHECK(game::apply_ring_colors(ini, 3, colors).alpha == 0x60);
    colors.opacity = 200;
    CHECK(game::apply_ring_colors(ini, 3, colors).alpha == 255); // at most opaque
    colors.opacity = 0;                                          // below the range: its least
    CHECK(game::apply_ring_colors(ini, 3, colors).alpha == 48);
}

TEST_CASE("target indicator: color vision and the difficulty band leave saved colors and opacity intact") {
    game::TargetRingColors colors;
    colors.rgb.fill(0x123456u);
    colors.opacity = 50;
    game::Accessibility aids;
    aids.vision_ring = aids.vision_patterns = true;
    const auto style = [&](int section) { return game::apply_ring_colors({}, section, colors, aids); };
    const auto rgb = [](const game::TargetRingStyle& s) {
        return (static_cast<unsigned>(s.red) << 16) | (static_cast<unsigned>(s.green) << 8) | s.blue;
    };
    CHECK(rgb(style(6)) == 0x123456u);
    CHECK(style(6).pattern == 0); // the master switch is off
    for (int mode = 1; mode < game::kColourVisionModes; ++mode) {
        aids.colour_vision = static_cast<game::ColourVision>(mode);
        for (int section = 0; section < game::kTargetRingConSections; ++section) {
            CAPTURE(mode);
            CAPTURE(section);
            const auto shown = style(section);
            CHECK(rgb(shown) == game::con_rgb(static_cast<Con>(section + 1), aids.colour_vision));
            CHECK(shown.alpha == 0x60);
            CHECK(shown.pattern == section + 1);
        }
    }
    for (int section : {7, 8}) { // the two free targets
        CHECK(rgb(style(section)) == 0xffffffu);
        CHECK(style(section).pattern == 0);
    }
    aids.colour_vision = game::ColourVision::Deuteranopia;
    aids.vision_ring = false;
    CHECK(rgb(style(6)) == 0x123456u);
    CHECK(style(6).pattern == 7);
    aids.vision_ring = true;
    aids.vision_patterns = false;
    CHECK(rgb(style(6)) == game::con_rgb(Con::Red, aids.colour_vision));
    CHECK(style(6).pattern == 0);
    aids.colour_vision = game::ColourVision::Off;
    CHECK(rgb(style(6)) == 0x123456u);
}

TEST_CASE("target ring: the pattern shares the dashes' turn without changing attack or facing cues") {
    render::TargetRing ring;
    ring.facing = -0.5f;
    ring.flash = 0.7f;
    ring.pulse = 1.0f;
    const auto plain = render::ring_instance(ring);
    for (int pattern = 0; pattern <= game::kTargetRingConSections; ++pattern) {
        ring.pattern = pattern;
        for (float spin : {0.0f, 3.14f, 6.283185f}) {
            ring.spin = spin;
            const auto packed = render::ring_instance(ring);
            const int code = static_cast<int>(packed.shape[1] / 8.0f);
            CHECK(code == pattern);
            CHECK(packed.shape[1] - static_cast<float>(code) * 8.0f == doctest::Approx(spin));
            CHECK(packed.shape[2] == plain.shape[2]);
            CHECK(packed.cues[0] == plain.cues[0]);
            CHECK(packed.cues[1] == plain.cues[1]);
        }
    }
}

TEST_CASE("target indicator: the glow") {
    CHECK(game::target_ring_core_boost(0) == 0.0f);
    CHECK(game::target_ring_core_boost(game::kTargetRingGlowDefault) == doctest::Approx(0.7f));
    CHECK(game::target_ring_core_boost(100) == doctest::Approx(1.4f));
    CHECK(game::target_ring_core_boost(500) == doctest::Approx(1.4f));
}

TEST_CASE("target ring: the ground paints it only where all of it lies on ground near the feet") {
    render::TargetRing ring;
    ring.feet = {10.0f, 20.0f, 5.0f};
    ring.radius = 3.0f;
    ring.width = 0.2f;
    const auto on = [&](auto&& height) {
        return render::ring_on_ground(ring, [&](const glm::vec3& at) -> std::optional<float> {
            CHECK(at.z > ring.feet.z); // asked from the top of the ring's height range
            const std::optional<float> z = height(at.x - ring.feet.x, at.y - ring.feet.y);
            return z && *z <= at.z ? z : std::nullopt;
        });
    };
    using Height = std::optional<float>;
    const auto level = [](float, float) -> Height { return 5.0f; };
    CHECK(on(level));
    CHECK(on([](float x, float) -> Height { return 5.0f + 0.4f * x; }));            // a slope
    CHECK_FALSE(on([](float x, float) -> Height { return 5.0f + 1.9f * x; }));      // too steep for the decal's ground
    CHECK_FALSE(on([](float x, float) -> Height { return x > 2.0f ? -40.0f : 5.0f; })); // a ledge
    CHECK_FALSE(on([](float x, float) -> Height { return x > 2.0f ? Height{} : 5.0f; })); // a hole
    CHECK_FALSE(on([](float x, float) -> Height { return x > 2.0f ? 6.5f : 5.0f; })); // a step taller than it is wide
    CHECK_FALSE(on([](float, float) -> Height { return -3.0f; }));                  // in the air
    // The sweep on a new target reaches further out.
    const auto near_ledge = [](float x, float) -> Height { return x > 4.5f ? -40.0f : 5.0f; };
    CHECK(on(near_ledge));
    ring.flash = 0.5f;
    CHECK_FALSE(on(near_ledge));
    ring.flash = 0.0f;
    ring.xray = 0.2f; // the hidden part shows through: only the decal draws that
    CHECK_FALSE(on(level));
}
