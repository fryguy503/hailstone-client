// render/depth_snapshot.h: which depth snapshot begin_translucent takes for each combination of its inputs.
#include <doctest/doctest.h>

#include "render/depth_snapshot.h"

using namespace hailstone::render;

TEST_CASE("depth snapshot: copy, in place or skip") {
    const auto check = [](bool tile_memory, bool single_sample, bool late_depth, bool unread, DepthSnapshot want) {
        INFO("tile_memory " << tile_memory << " single_sample " << single_sample << " late_depth " << late_depth
                            << " unread " << unread);
        CHECK(depth_snapshot(tile_memory, single_sample, late_depth, unread) == want);
    };
    // Tile memory or more than one sample: copy, whatever the other inputs say.
    for (bool tile : {false, true})
        for (bool single : {false, true})
            for (bool late : {false, true})
                for (bool unread : {false, true})
                    if (tile || !single) check(tile, single, late, unread, DepthSnapshot::Copy);
    // One sample away from tile memory: unread skips, no late depth goes in place, else copy.
    check(false, true, false, false, DepthSnapshot::InPlace);
    check(false, true, false, true, DepthSnapshot::Skip);
    check(false, true, true, false, DepthSnapshot::Copy);
    check(false, true, true, true, DepthSnapshot::Skip);
}
