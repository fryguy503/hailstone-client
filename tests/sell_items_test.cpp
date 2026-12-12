// The Sell marks the client keeps for both UI packs (net/sell_items.h): the file's format.

#include <doctest/doctest.h>

#include "net/sell_items.h"

using namespace hailstone;

TEST_CASE("sell items: set, unset and the file's lines") {
    net::SellItems s;
    CHECK(s.set(13005, "Iron Ration", true));
    CHECK_FALSE(s.set(13005, "Iron Ration", true)); // no change
    CHECK_FALSE(s.set(13005, "", true));            // a mark without a name keeps the name the file has
    CHECK(s.items().at(13005) == "Iron Ration");
    CHECK(s.set(9990, "", true));                   // (an old pack setting: the id alone)
    CHECK_FALSE(s.set(0, "Nothing", true));
    CHECK(s.marked(13005));
    CHECK_FALSE(s.marked(0));
    CHECK(s.format() == "# Items marked Sell (the merchant's Sell marked sells them): <item id> <name>\n"
                        "9990\n13005 Iron Ration\n");
    CHECK(s.set(13005, "", false));
    CHECK_FALSE(s.set(13005, "", false));
    CHECK_FALSE(s.marked(13005));
}

TEST_CASE("sell items: what format writes, parse reads back") {
    net::SellItems s;
    s.parse("# a comment\r\n\n  42 Cloth Cap\r\nnot a number\n0 Zero\n7\n13005\tIron Ration\n");
    REQUIRE(s.items().size() == 3);
    CHECK(s.items().at(42) == "Cloth Cap");
    CHECK(s.items().at(7).empty());
    net::SellItems again;
    again.parse(s.format());
    CHECK(again.items() == s.items());
}
