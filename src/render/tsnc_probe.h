#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>

#include "assets/texture.h"

namespace hailstone::assets { struct TsncProbe; }

namespace hailstone::render {

class VkContext;
// An 8 x 8 grid of probes. Twelve sampled input values and nine raw outputs per point.
// Synchronous readback for tests only, never called during play.
using TsncSamples = std::array<std::array<float, 21>, 64>;
TsncSamples sample_tsnc(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle);

using MaterialMaps = std::array<assets::Image, 3>;
struct ProbeDecode {
    MaterialMaps rgba;
    std::uint64_t source_bytes = 0, output_bytes = 0; // Vulkan allocations, excluding staging
    std::optional<double> median_ms; // GPU dispatches for the entire chain, when timed
};

ProbeDecode decode_tsnc(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle,
                        bool benchmark = false);
struct VirtualPage {
    unsigned x, y, mip;
    bool operator==(const VirtualPage&) const = default;
};

// One 128-square tile plus its one-texel gutter per request. Each map's
// vector of images holds tightly packed pages in request order.
ProbeDecode decode_pages(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle,
                         std::span<const VirtualPage> pages, bool benchmark = false);
ProbeDecode sample_bc7(VkContext& vk, const std::filesystem::path& shaders, const MaterialMaps& maps,
                       bool benchmark = false);

} // namespace hailstone::render
