#pragma once

// A frame's GPU time by pass, for the performance window and /debug_perf_gather. An Apple GPU runs the vertices of
// one encoder beside the pixels of another, so the encoders' own times overlap and do not add up to the frame. Here
// every moment counts once: for the first encoder in the frame's order that was drawing pixels (or computing, or
// copying), else for the first that was working on vertices, else as unattributed time.

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "render/gpu_timer.h"

namespace hailstone::render::metal {

// One encoder's stages in GPU ticks. A compute or copy encoder has only the second. A stage that did not run,
// or whose counter was not read, has an end that is not after its begin.
struct PassTimes {
    const char* name = nullptr; // static storage, as GpuSection's
    std::uint64_t vertex_begin = 0, vertex_end = 0;
    std::uint64_t pixel_begin = 0, pixel_end = 0;
    bool external_after = false; // MetalFX opens its own encoders after this one
};

inline constexpr const char* kWaitingRow = "unattributed between encoders";
inline constexpr const char* kExternalRow = "unattributed around MetalFX";

// MTLDevice.sampleTimestamps pairs GPU ticks with CPU nanoseconds. Reject backwards or unavailable samples.
struct ClockPair {
    std::uint64_t cpu = 0, gpu = 0;
    double tick_ns(ClockPair later) const {
        if (!cpu || !gpu || later.cpu <= cpu || later.gpu <= gpu) return 0.0;
        return static_cast<double>(later.cpu - cpu) / static_cast<double>(later.gpu - gpu);
    }
};

// The row of a pass's vertices, made once for each pass and kept: GpuSection's names are compared by address.
inline const char* vertex_row(const char* pass) {
    static std::vector<std::pair<const char*, std::unique_ptr<const std::string>>> rows;
    for (const auto& [name, row] : rows)
        if (name == pass) return row->c_str();
    rows.emplace_back(pass, std::make_unique<const std::string>(std::string(pass) + ": vertices"));
    return rows.back().second->c_str();
}

// The passes in the order they were encoded, into `out` (cleared first): the pixels' rows, each followed by its
// vertices', in that order. The rows add up to the time from the first stage's begin to the last one's end.
inline void share_pass_times(std::span<const PassTimes> passes, std::vector<GpuSection>& out, double tick_ns = 1.0) {
    out.clear();
    if (!(tick_ns > 0.0)) return;
    std::vector<std::uint64_t> edges;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> external;
    edges.reserve(passes.size() * 4);
    const auto ran = [](std::uint64_t begin, std::uint64_t end) { return end > begin; };
    const auto row = [&out](const char* name) -> float& {
        for (auto& s : out)
            if (s.name == name) return s.ms;
        return out.emplace_back(GpuSection{name, 0.0f}).ms;
    };
    const PassTimes* previous = nullptr;
    for (const auto& p : passes) {
        // Only the uncovered interval between adjacent sampled encoders brackets the provider. Other stages
        // overlapping it keep their time. A gap can include scheduling as well as the provider's own commands.
        if (previous && previous->external_after) {
            const auto begin = std::max(previous->pixel_end, previous->vertex_end);
            const auto end = ran(p.pixel_begin, p.pixel_end) ? p.pixel_begin : p.vertex_begin;
            if (begin && begin < end) external.emplace_back(begin, end);
        }
        previous = &p;
        if (ran(p.pixel_begin, p.pixel_end)) {
            edges.push_back(p.pixel_begin);
            edges.push_back(p.pixel_end);
            row(p.name);
        }
        if (ran(p.vertex_begin, p.vertex_end)) {
            edges.push_back(p.vertex_begin);
            edges.push_back(p.vertex_end);
            row(vertex_row(p.name));
        }
    }
    std::sort(edges.begin(), edges.end());
    for (std::size_t i = 1; i < edges.size(); ++i) {
        const std::uint64_t from = edges[i - 1], to = edges[i];
        if (from == to) continue;
        const char* name = kWaitingRow;
        const auto in = [&](std::uint64_t begin, std::uint64_t end) { return begin <= from && to <= end; };
        if (const auto p = std::ranges::find_if(passes, [&](const auto& s) { return in(s.pixel_begin, s.pixel_end); });
            p != passes.end())
            name = p->name;
        else if (const auto v =
                     std::ranges::find_if(passes, [&](const auto& s) { return in(s.vertex_begin, s.vertex_end); });
                 v != passes.end())
            name = vertex_row(v->name);
        else if (std::ranges::any_of(external, [&](const auto& span) { return in(span.first, span.second); }))
            name = kExternalRow;
        row(name) += static_cast<float>(static_cast<double>(to - from) * tick_ns / 1.0e6);
    }
}

} // namespace hailstone::render::metal
