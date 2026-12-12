#include <doctest/doctest.h>

#include <array>
#include <string>
#include <vector>

#include "app/debug_m2_creature.h"
#include "assets/actor_model_hooks.h"

using namespace hailstone::app;

TEST_CASE("/debug_m2_creature_change: a row and a scale, off, and what is refused") {
    auto c = parse_creature_change("16880 1");
    REQUIRE(c);
    CHECK_FALSE(c->off);
    CHECK(c->display == 16880);
    CHECK(c->scale == doctest::Approx(1.0f));
    c = parse_creature_change("  165   0.65 ");
    REQUIRE(c);
    CHECK(c->display == 165);
    CHECK(c->scale == doctest::Approx(0.65f));
    c = parse_creature_change("165");
    REQUIRE(c);
    CHECK(c->scale == doctest::Approx(1.0f));
    c = parse_creature_change("off");
    REQUIRE(c);
    CHECK(c->off);

    // Nothing: print the race's block.
    c = parse_creature_change("  ");
    REQUIRE(c);
    CHECK(c->show);

    std::string error;
    CHECK_FALSE(parse_creature_change("1 2 3", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_creature_change("wolf", &error));
    CHECK(error.find("creaturedisplay") != std::string::npos);
    CHECK_FALSE(parse_creature_change("0", &error));
    CHECK_FALSE(parse_creature_change("-5", &error));
    CHECK_FALSE(parse_creature_change("165 0", &error));
    CHECK(error.find("scale") != std::string::npos);
    CHECK_FALSE(parse_creature_change("165 -1", &error));
    CHECK_FALSE(parse_creature_change("165 big", &error));
    CHECK_FALSE(parse_creature_change("165 nan", &error));
    // Skin files after the row and the scale, or after the row alone.
    c = parse_creature_change("60074 1.5 skin1=fileid\\4036661.blp skin3=fileid\\4036662.blp");
    REQUIRE(c);
    CHECK(c->scale == doctest::Approx(1.5f));
    CHECK(c->skins == std::array<std::string, 3>{"fileid\\4036661.blp", "", "fileid\\4036662.blp"});
    c = parse_creature_change("60074 skin2=a.blp");
    REQUIRE(c);
    CHECK(c->scale == doctest::Approx(1.0f));
    CHECK(c->skins[1] == "a.blp");
    CHECK_FALSE(parse_creature_change("60074 skin1=a.blp 2", &error)); // the scale comes first
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_creature_change("60074 skin4=a.blp", &error));
    CHECK_FALSE(parse_creature_change("60074 1 skin1=", &error));
    // held=<factor>: its held items' size over its scale's, after the row and the scale.
    c = parse_creature_change("28911 0.5 held=3 skin1=a.blp");
    REQUIRE(c);
    CHECK(c->scale == doctest::Approx(0.5f));
    CHECK(c->held_scale == doctest::Approx(3.0f));
    CHECK(c->skins[0] == "a.blp");
    c = parse_creature_change("28911 HELD=2");
    REQUIRE(c);
    CHECK(c->scale == doctest::Approx(1.0f));
    CHECK(c->held_scale == doctest::Approx(2.0f));
    CHECK(parse_creature_change("28911")->held_scale == 1.0f);
    for (const char* bad : {"28911 held=0", "28911 held=-1", "28911 held=big", "28911 held=nan", "28911 held="}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_creature_change(bad, &error));
    }
    CHECK_FALSE(parse_creature_change("28911 held=2 1.5", &error)); // the scale comes first
}

TEST_CASE("/debug_m2_creature_change: sounds, and a sound kind to play") {
    std::string error;
    auto c = parse_creature_change("sounds");
    REQUIRE(c);
    CHECK(c->sounds);
    CHECK_FALSE(c->sound);
    c = parse_creature_change("SOUND Death");
    REQUIRE(c);
    CHECK(c->sound == hailstone::assets::race_sound_kind("death"));
    CHECK_FALSE(c->sound_eq);
    c = parse_creature_change("sound hit1 eq");
    REQUIRE(c);
    CHECK(c->sound == hailstone::assets::race_sound_kind("hit1"));
    CHECK(c->sound_eq);
    CHECK_FALSE(parse_creature_change("sound", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_creature_change("sound roar", &error));
    CHECK(error.find("roar") != std::string::npos);
    CHECK_FALSE(parse_creature_change("sound death loud", &error));
    CHECK_FALSE(parse_creature_change("sounds 2", &error)); // not a row either
}

TEST_CASE("/debug_m2_creature_grip: show, none, a point's grip, and what is refused") {
    auto c = parse_creature_grip("");
    REQUIRE(c);
    CHECK(c->show);
    c = parse_creature_grip(" none ");
    REQUIRE(c);
    CHECK(c->none);
    c = parse_creature_grip("right 0 90 0");
    REQUIRE(c);
    CHECK_FALSE(c->show);
    CHECK(c->points == std::array<bool, 3>{true, false, false});
    CHECK(c->grip == hailstone::assets::HandGrip{0.0f, 90.0f, 0.0f, glm::vec3(0.0f)});
    c = parse_creature_grip("all 90 -45 180 0.5 0 -1");
    REQUIRE(c);
    CHECK(c->points == std::array<bool, 3>{true, true, true});
    CHECK(c->grip.offset == glm::vec3(0.5f, 0.0f, -1.0f));
    c = parse_creature_grip("shield 0 0 0");
    REQUIRE(c);
    CHECK(c->points[hailstone::assets::kGripShield]);

    std::string error;
    CHECK_FALSE(parse_creature_grip("right 0 90", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_creature_grip("right 0 90 0 1", &error));
    CHECK_FALSE(parse_creature_grip("foot 0 0 0", &error));
    CHECK(error.find("right, left, shield or all") != std::string::npos);
    CHECK_FALSE(parse_creature_grip("left 0 x 0", &error));
    CHECK(error.find("degrees") != std::string::npos);
    CHECK_FALSE(parse_creature_grip("left 0 nan 0", &error));

    // The race block's lines: the offset only when it is not 0.
    hailstone::assets::HandGrips grips{};
    CHECK(grip_lines(grips) == std::vector<std::string>{"no grips"});
    grips[hailstone::assets::kGripRight] = {0.0f, 90.0f, 0.0f, glm::vec3(0.0f)};
    grips[hailstone::assets::kGripShield] = {0.0f, 0.0f, 0.0f, glm::vec3(0.0f, 0.25f, 0.0f)};
    CHECK(grip_lines(grips) ==
          std::vector<std::string>{"grip_right = 0 90 0", "grip_left = 0 0 0", "grip_shield = 0 0 0 0 0.25 0"});
}

TEST_CASE("/debug_m2_creature_change with nothing: the race's block for the look drawn") {
    hailstone::assets::CharacterModel model;
    // No extension's look: nothing to print.
    CHECK(race_block_lines(42, 0xff, model).empty());
    model.look = 165;
    CHECK(race_block_lines(42, 0xff, model) == std::vector<std::string>{"[race 42]", "creaturedisplay = 165"});
    // An NPC's body texture named for a block of that texture alone; the scale and grips when not the defaults.
    model.look_scale = 1.5f;
    model.grips[hailstone::assets::kGripRight].tilt = 90.0f;
    CHECK(race_block_lines(75, 2, model) ==
          std::vector<std::string>{"[race 75]", "creaturedisplay = 165",
                                   "# or texture2 = 165, for EQ body texture 2 alone", "scale = 1.5",
                                   "grip_right = 0 90 0", "grip_left = 0 0 0", "grip_shield = 0 0 0"});
    // Skins given, after the scale.
    model.grips = {};
    model.look_skins = {"", "fileid\\4036661.blp", ""};
    CHECK(race_block_lines(75, 0xff, model) ==
          std::vector<std::string>{"[race 75]", "creaturedisplay = 165", "scale = 1.5", "skin2 = fileid\\4036661.blp"});
    // A held_scale tried, after the scale.
    model.look_skins = {};
    model.look_held_scale = 2.5f;
    CHECK(race_block_lines(75, 0xff, model) ==
          std::vector<std::string>{"[race 75]", "creaturedisplay = 165", "scale = 1.5", "held_scale = 2.5"});
}
