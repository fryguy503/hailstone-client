#include "render/readback.h"

#include <algorithm>
#include <utility>

namespace hailstone::render {

ImageExtent prepare_readback(std::vector<std::byte>& rgba, ImageExtent extent, bool bgra, std::uint32_t max_width,
                            bool preserve_alpha) {
    if (bgra)
        for (std::size_t i = 0; i < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
    if (!preserve_alpha)
        for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = std::byte{0xff};
    std::uint32_t width = extent.width, height = extent.height;
    if (max_width && width > max_width) {
        // Shrink by a whole factor, averaging the pixels in each block.
        const std::uint32_t factor = 1 + (width - 1) / max_width;
        const std::uint32_t w = width / factor, h = std::max(1u, height / factor);
        const std::uint32_t rows = std::min(factor, height);
        std::vector<std::byte> small(std::size_t{w} * h * 4);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x)
                for (std::uint32_t c = 0; c < 4; ++c) {
                    std::uint64_t sum = 0;
                    for (std::uint32_t dy = 0; dy < rows; ++dy)
                        for (std::uint32_t dx = 0; dx < factor; ++dx)
                            sum += std::to_integer<std::uint32_t>(
                                rgba[((std::size_t{y} * factor + dy) * width + std::size_t{x} * factor + dx) * 4 + c]);
                    small[(std::size_t{y} * w + x) * 4 + c] = static_cast<std::byte>(sum / (std::uint64_t{factor} * rows));
                }
        rgba = std::move(small);
        width = w;
        height = h;
    }
    return {width, height};
}

} // namespace hailstone::render
