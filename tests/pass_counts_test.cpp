#include <doctest/doctest.h>

#include <array>
#include <vector>

#include "render/pass_counts.h"

using namespace hailstone::render;

TEST_CASE("Pass counts: a pass is the sum of its queries") {
    constexpr const char* kZone = "zone";
    constexpr const char* kSky = "sky";
    const std::array<const char*, 6> names{kZone, kSky, nullptr, kZone, kSky, kZone};
    const std::array<PassQueryResult, 6> results{{
        {10, 1'000, 1}, {2, 7'883'520, 1}, {5, 5, 1}, {30, 500, 1}, {9, 9, 0}, {1, 0, 1}}};
    std::vector<PassCount> out{{"old", 1, 1}};
    sum_pass_counts(names, results, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].name == kZone);
    CHECK(out[0].triangles == 41);
    CHECK(out[0].pixels == 1'500);
    CHECK(out[1].name == kSky);
    CHECK(out[1].triangles == 2); // the one the device did not write is left out
    CHECK(out[1].pixels == 7'883'520);
    sum_pass_counts(names, {}, out);
    CHECK(out.empty());
}
