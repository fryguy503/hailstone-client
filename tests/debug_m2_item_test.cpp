#include <doctest/doctest.h>

#include <string>

#include "app/debug_m2_item.h"
#include "render/actor_renderer.h"

using namespace hailstone::app;

TEST_CASE("/debug_m2_item_change: a number or a hand, a look and its keys, off, and what is refused") {
    auto c = parse_item_change("12345 19019");
    REQUIRE(c);
    CHECK(c->which == ItemChange::Which::Number);
    CHECK(c->number == 12345u);
    CHECK_FALSE(c->off);
    CHECK(c->keys == "itemdbc = 19019\n");
    c = parse_item_change("primary Item\\ObjectComponents\\Weapon\\Sword_1H_Long_A_01.m2 scale=1.5 turn=90");
    REQUIRE(c);
    CHECK(c->which == ItemChange::Which::Primary);
    CHECK(c->keys == "m2model = Item\\ObjectComponents\\Weapon\\Sword_1H_Long_A_01.m2\nscale = 1.5\nturn = 90\n");
    // A value of several words runs on to the next key.
    c = parse_item_change("secondary 19019 offset=0 0.5 1 kind=shield");
    REQUIRE(c);
    CHECK(c->which == ItemChange::Which::Secondary);
    CHECK(c->keys == "itemdbc = 19019\noffset = 0 0.5 1\nkind = shield\n");
    c = parse_item_change("12345 off");
    REQUIRE(c);
    CHECK(c->off);
    CHECK(c->number == 12345u);
    c = parse_item_change("off");
    REQUIRE(c);
    CHECK(c->which == ItemChange::Which::All);
    CHECK(c->off);

    std::string error;
    CHECK_FALSE(parse_item_change("", &error));
    CHECK(error.find("usage") != std::string::npos);
    CHECK_FALSE(parse_item_change("12345", &error));
    CHECK_FALSE(parse_item_change("sword 19019", &error));
    CHECK(error.find("primary or secondary") != std::string::npos);
    CHECK_FALSE(parse_item_change("0 19019", &error));
    CHECK_FALSE(parse_item_change("12345 0", &error));
    CHECK(error.find("1 or more") != std::string::npos);
    CHECK_FALSE(parse_item_change("12345 scale=2", &error));
    CHECK(error.find("comes first") != std::string::npos);
    CHECK_FALSE(parse_item_change("12345 19019 1.5", &error));
    CHECK(error.find("key=value") != std::string::npos);
    CHECK_FALSE(parse_item_change("12345 19019 =2", &error));
    CHECK_FALSE(parse_item_change("12345 off now", &error));
}

TEST_CASE("/debug_m2_item_change: a spawn holding a swapped item number is drawn holding the look's") {
    hailstone::game::Appearance look;
    look.material[7] = 12345;
    look.material[8] = 200;
    look.material[3] = 12345; // an armour material of the same number: not an item model, left alone
    std::unordered_map<std::uint32_t, std::uint32_t> swaps;
    hailstone::render::ActorRenderer::swap_held_items(look, swaps);
    CHECK(look.material[7] == 12345u);
    swaps[12345] = 2000000000;
    hailstone::render::ActorRenderer::swap_held_items(look, swaps);
    CHECK(look.material[7] == 2000000000u);
    CHECK(look.material[8] == 200u);
    CHECK(look.material[3] == 12345u);
}
