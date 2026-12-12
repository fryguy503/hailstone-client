#pragma once

// Minimal JPEG writer (the viewer's race images, screenshots named .jpg): baseline sequential DCT, YCbCr with the
// colour halved both ways (4:2:0), the example quantization and Huffman tables of the JPEG standard (ITU-T T.81
// Annex K), the quantization scaled for a quality as the IJG library scales it. Alpha is dropped.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace hailstone {

// Encodes width x height RGBA8 pixels (top row first) at `quality` (1 to 100, clamped; 85 a good default). A
// `comment` not empty goes in a COM segment (T.81 B.2.4.5: text image tools show as the picture's comment), cut at
// the segment's 65,533 bytes. Empty on failure (no pixels, or fewer bytes than the size needs).
std::vector<unsigned char> encode_jpeg_rgba(std::span<const std::byte> rgba, std::uint32_t width,
                                            std::uint32_t height, int quality = 85, std::string_view comment = {});

// Encodes and writes the file (its folder made first). False when it cannot be encoded or written.
bool write_jpeg_rgba(const std::filesystem::path& path, std::span<const std::byte> rgba, std::uint32_t width,
                     std::uint32_t height, int quality = 85, std::string_view comment = {});

} // namespace hailstone
