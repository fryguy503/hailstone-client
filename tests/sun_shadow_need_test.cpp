// render/sun_shadow_need.h: the sun's shadow map is only made where the modern lighting uses it.
#include <doctest/doctest.h>

#include "render/sun_shadow_need.h"

using namespace hailstone;

TEST_CASE("sun shadow map: needed in the open and over water, and kept until a zone's own type is known") {
    CHECK(render::sun_shadow_map_needed(true, true, true, false));        // an outdoor zone
    CHECK(render::sun_shadow_map_needed(true, true, true, true));
    CHECK(render::sun_shadow_map_needed(true, true, false, true));        // a dungeon with water: the water layer
    CHECK_FALSE(render::sun_shadow_map_needed(true, true, false, false)); // a dungeon without: nothing draws into it
    // The login, the character select and a zone's load, before the zone's own time type and water are known.
    for (const bool outdoor : {false, true})
        for (const bool water : {false, true})
            CHECK(render::sun_shadow_map_needed(true, false, outdoor, water));
    // The classic lighting asks for no map at all (lighting_budgets sets shadow_size 0).
    for (const bool known : {false, true})
        for (const bool outdoor : {false, true})
            for (const bool water : {false, true})
                CHECK_FALSE(render::sun_shadow_map_needed(false, known, outdoor, water));
}
