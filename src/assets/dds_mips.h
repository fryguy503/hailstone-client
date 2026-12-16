#pragma once

#include "assets/texture.h"

namespace hailstone::assets {

// A private pack texture keeps a 256-texel or smaller chain resident. Four skipped
// levels cover a 4096-texel source. The renderer has a fixed sampler array for these.
inline constexpr unsigned kMaxPackDrop = 4;
inline constexpr std::size_t kMaxDdsHeader = 148;

struct DdsMipTail {
    PixelFormat format;
    std::uint32_t width, height; // first retained level
    unsigned levels, drop;
    std::size_t header_bytes, offset;
};

// Only ordinary tightly packed 2D chains qualify. Other files go through decode_texture.
std::optional<DdsMipTail> dds_mip_tail(std::span<const std::byte> header, std::size_t file_size,
                                       std::uint32_t max_side);

} // namespace hailstone::assets
