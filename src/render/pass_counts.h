#pragma once

// The sums behind render/pass_counters.h, without Vulkan (tests/pass_counts_test.cpp).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace hailstone::render {

struct PassCount {
    const char* name; // static storage, compared by address (as GpuSection)
    std::uint64_t triangles = 0;
    std::uint64_t pixels = 0;
};

// What the device writes for each query: the statistics in the order of their bits, then whether it has them.
struct PassQueryResult {
    std::uint64_t triangles = 0;
    std::uint64_t pixels = 0;
    std::uint64_t available = 0;
};

// Adds up each pass's queries: query i belongs to `names[i]`. A query without a name or a result is left out. Into
// `out` (cleared first), in the order the passes first come.
inline void sum_pass_counts(std::span<const char* const> names, std::span<const PassQueryResult> results,
                            std::vector<PassCount>& out) {
    out.clear();
    for (std::size_t i = 0; i < std::min(names.size(), results.size()); ++i) {
        if (!names[i] || !results[i].available) continue;
        auto pass = std::ranges::find(out, names[i], &PassCount::name);
        if (pass == out.end()) pass = out.insert(out.end(), {names[i]});
        pass->triangles += results[i].triangles;
        pass->pixels += results[i].pixels;
    }
}

} // namespace hailstone::render
