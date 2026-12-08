#include <doctest/doctest.h>

#include <string>

#include "app/debug_m2_spell.h"

using namespace hailstone::app;

TEST_CASE("/debug_m2_spell_change: the list, a spell or effect explained, tried, put back, and what is refused") {
    auto c = parse_spell_change("  ");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Recent);

    c = parse_spell_change("5345");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Describe);
    CHECK_FALSE(c->effect);
    CHECK(c->number == 5345);

    c = parse_spell_change("effect 13");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Describe);
    CHECK(c->effect);
    CHECK(c->number == 13);

    // Keys, a value running on over the words after it.
    c = parse_spell_change("5345 spell_visual=1007 cast_attach0_pitch=90 landing_offset=0 0 1 "
                           "cast_sound=a.wav 50, b.wav 50");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Try);
    CHECK(c->keys == "spell_visual = 1007\n"
                     "cast_attach0_pitch = 90\n"
                     "landing_offset = 0 0 1\n"
                     "cast_sound = a.wav 50, b.wav 50\n");
    c = parse_spell_change("effect 13 landing_m2model=Spells\\Glow.m2");
    REQUIRE(c);
    CHECK(c->effect);
    CHECK(c->keys == "landing_m2model = Spells\\Glow.m2\n");

    c = parse_spell_change("5345 off");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Off);
    c = parse_spell_change("effect 13 off");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::Off);
    CHECK(c->effect);
    c = parse_spell_change("off");
    REQUIRE(c);
    CHECK(c->action == SpellChange::Action::AllOff);

    std::string error;
    CHECK_FALSE(parse_spell_change("effect", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_spell_change("cone", &error));
    CHECK(error.find("a spell is its id") != std::string::npos);
    CHECK_FALSE(parse_spell_change("effect x", &error));
    CHECK(error.find("an effect is its number") != std::string::npos);
    CHECK_FALSE(parse_spell_change("0", &error));
    CHECK_FALSE(parse_spell_change("2147483648", &error));
    CHECK_FALSE(parse_spell_change("5345 big", &error));
    CHECK(error.find("key=value") != std::string::npos);
    CHECK_FALSE(parse_spell_change("5345 =2", &error));
    CHECK(error.find("a key before") != std::string::npos);
    CHECK_FALSE(parse_spell_change("5345 off now", &error));
    CHECK(error.find("usage") != std::string::npos);
}

TEST_CASE("/debug_m2_spell_play: a spell's cast and landing, one of them, and what is refused") {
    auto p = parse_spell_play("5345");
    REQUIRE(p);
    CHECK(p->spell == 5345);
    CHECK(p->casting);
    CHECK(p->landing);
    p = parse_spell_play("5345 casting");
    REQUIRE(p);
    CHECK(p->casting);
    CHECK_FALSE(p->landing);
    p = parse_spell_play(" 5345  landing ");
    REQUIRE(p);
    CHECK_FALSE(p->casting);
    CHECK(p->landing);

    std::string error;
    CHECK_FALSE(parse_spell_play("", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_spell_play("5345 flight", &error));
    CHECK(error.find("flight is not played by this command yet") != std::string::npos);
    CHECK_FALSE(parse_spell_play("5345 lasting", &error));
    CHECK_FALSE(parse_spell_play("5345 sideways", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_spell_play("5345 casting landing", &error));
    CHECK_FALSE(parse_spell_play("frost", &error));
    CHECK(error.find("a spell is its id") != std::string::npos);
}
