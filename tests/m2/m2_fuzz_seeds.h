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
    std::vector<std::byte> chunked_model, chunked_anim; // the two in the chunked kind (MD21, AFM2)
    // A shared skeleton (fileid 40) whose parent is fileid 50, that parent, and a chunked model naming the first
    std::vector<std::byte> skeleton, skeleton_parent, skeleton_model;
    std::vector<std::byte> dbc;    // a table with strings
    std::vector<std::byte> db2;    // a WDC5 table: each way a field is stored, two sections, a copy and a parent
};

M2FuzzSeeds m2_fuzz_seeds();

} // namespace hailstone::test
