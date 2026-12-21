#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace hailstone::render {

struct ImageExtent {
    std::uint32_t width, height;
};
ImageExtent prepare_readback(std::vector<std::byte>& rgba, ImageExtent extent, bool bgra,
                             std::uint32_t max_width, bool preserve_alpha = false);
void save_readback(std::filesystem::path path, std::vector<std::byte> rgba, ImageExtent extent, bool bgra,
                   std::uint32_t max_width, bool automatic, std::time_t taken, const std::string& comment);

} // namespace hailstone::render
