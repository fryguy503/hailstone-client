#pragma once

// Well-formed files of the M2 models extension for the fuzz tests (tests/fuzz_assets_test.cpp) to mutate: made by
// m2_test.cpp's builders, so the fuzz tests need not repeat them.

#include <cstddef>
#include <vector>

namespace hailstone::test {

struct M2FuzzSeeds {
    std::vector<std::byte> model;  // bones and tracks (one sequence's keys in `anim`), an emitter, a ribbon
    std::vector<std::byte> skin;   // the model's skin
    std::vector<std::byte> anim;   // sequence 1's .anim file
    std::vector<std::byte> dbc;    // a table with strings
};

M2FuzzSeeds m2_fuzz_seeds();

} // namespace hailstone::test
