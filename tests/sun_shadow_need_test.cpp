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

TEST_CASE("sun shadow map: a renderer module lets its atlas and the water's copy go behind the loading screen") {
    using render::module_let_go;
    constexpr auto sun = render::rhi::kLetGoSunAtlas, copy = render::rhi::kLetGoWaterCopy;
    // Befallen after the Temple of Marr: indoors, no water, behind the loading screen: both go.
    CHECK(module_let_go(0, true, false, false, true) == (sun | copy));
    // The same in play: nothing goes, the wait would show.
    CHECK(module_let_go(0, true, false, false, false) == 0);
    // A dungeon with water: the sun's atlas draws its water layer and the water reads the copy, so both stay.
    CHECK(module_let_go(0, true, false, true, true) == 0);
    // Outdoors without water: the sun is needed, the copy is not.
    CHECK(module_let_go(0, true, true, false, true) == copy);
    // What the next zone needs is kept again at once, covered or not.
    CHECK(module_let_go(sun | copy, true, true, true, false) == 0);
    CHECK(module_let_go(sun | copy, true, false, true, false) == 0);
    // Water not known (no GPU path): both kept.
    CHECK(module_let_go(0, true, false, std::nullopt, true) == 0);
    // The classic lighting uses neither; they go behind the loading screen, and a switch in play keeps what was.
    CHECK(module_let_go(0, false, true, true, true) == (sun | copy));
    CHECK(module_let_go(0, false, true, true, false) == 0);
    CHECK(module_let_go(sun | copy, false, true, true, false) == (sun | copy));
}

TEST_CASE("sun shadow map: what a renderer module makes ahead behind the loading screen") {
    using render::module_warm;
    namespace rhi = render::rhi;
    // The Temple of Marr: outdoors, water, every effect on, behind the cover: all of it.
    CHECK(module_warm(true, true, true, true, true, true, true, true) ==
          (rhi::kWarmReflection | rhi::kWarmSunAtlas | rhi::kWarmLampShadows | rhi::kWarmZoneLight));
    // In play nothing is made ahead, nor with the classic lighting.
    CHECK(module_warm(false, true, true, true, true, true, true, true) == 0);
    CHECK(module_warm(true, false, true, true, true, true, true, true) == 0);
    // Befallen: indoors, no water: neither the reflection nor the sun's atlas.
    CHECK(module_warm(true, true, false, false, true, true, true, true) == (rhi::kWarmLampShadows | rhi::kWarmZoneLight));
    // Water not known: neither, as the let-go keeps what it has.
    CHECK(module_warm(true, true, true, std::nullopt, true, true, false, false) == 0);
    // Each only where asked for.
    CHECK(module_warm(true, true, true, true, false, false, false, false) == 0);
    CHECK(module_warm(true, true, true, false, true, true, false, false) == rhi::kWarmSunAtlas);
}
