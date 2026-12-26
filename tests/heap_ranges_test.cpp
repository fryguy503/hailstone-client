// render/heap_ranges.h: best-fit placement in a renderer module's texture heaps.
#include <doctest/doctest.h>

#include "render/heap_ranges.h"

using hailstone::render::HeapRanges;

TEST_CASE("Heap ranges: a texture goes in the smallest free range that holds it, over every heap") {
    HeapRanges ranges(8);
    CHECK_FALSE(ranges.take(1, 1)); // no heap yet
    const auto h0 = ranges.add_heap();
    // Heap 0: a hole of 4 at 0 and one of 1 at 6.
    const auto a = ranges.take(4, 1), b = ranges.take(2, 1), c = ranges.take(1, 1), d = ranges.take(1, 1);
    REQUIRE((a && b && c && d));
    CHECK(c->offset == 6);
    CHECK(ranges.give_back(*a) == false);
    CHECK(ranges.give_back(*c) == false);
    // First fit would put a 1 at 0; best fit takes the hole of 1.
    const auto e = ranges.take(1, 1);
    REQUIRE(e);
    CHECK(e->heap == h0);
    CHECK(e->offset == 6);
    // A second heap: a 3 goes in heap 0's hole of 4, the tighter one, not the new heap's 8.
    const auto h1 = ranges.add_heap();
    const auto f = ranges.take(3, 1);
    REQUIRE(f);
    CHECK(f->heap == h0);
    CHECK(f->offset == 0);
    const auto g = ranges.take(2, 1); // heap 0 has 1 left: heap 1
    REQUIRE(g);
    CHECK(g->heap == h1);
    CHECK(ranges.reserved() == 16);
    CHECK(ranges.used() == 9);
    CHECK_FALSE(ranges.take(9, 1)); // more than a heap
}

TEST_CASE("Heap ranges: alignment, joining ranges, and an empty heap released while another empty one is kept") {
    HeapRanges ranges(64);
    const auto h0 = ranges.add_heap();
    const auto a = ranges.take(10, 1);
    const auto b = ranges.take(8, 16); // aligned past a: 16, leaving 10..16 free
    REQUIRE((a && b));
    CHECK(b->offset == 16);
    CHECK(ranges.used() == 18);
    const auto c = ranges.take(6, 1); // the gap before b fits it exactly
    REQUIRE(c);
    CHECK(c->offset == 10);
    // Back in any order, the ranges join: the heap is empty but the only one, so it is kept.
    CHECK_FALSE(ranges.give_back(*b));
    CHECK_FALSE(ranges.give_back(*a));
    CHECK_FALSE(ranges.give_back(*c));
    CHECK(ranges.live(h0));
    CHECK(ranges.used() == 0);
    // A second heap emptied while heap 0 is empty too: released, and its index taken again.
    const auto h1 = ranges.add_heap();
    const auto big = ranges.take(64, 1); // both heaps empty: the lower one, heap 0
    REQUIRE(big);
    CHECK(big->heap == h0);
    const auto other = ranges.take(32, 1);
    REQUIRE(other);
    CHECK(other->heap == h1);
    CHECK_FALSE(ranges.give_back(*big)); // heap 0 empty, heap 1 not: kept
    CHECK(ranges.give_back(*other));     // heap 1 empty while heap 0 is: released
    CHECK_FALSE(ranges.live(h1));
    CHECK(ranges.live_count() == 1);
    CHECK(ranges.add_heap() == h1);
    // Ranges of a released heap or none are let be.
    CHECK_FALSE(ranges.give_back({HeapRanges::kNone, 0, 4}));
    CHECK_FALSE(ranges.give_back({7, 0, 4}));
}
