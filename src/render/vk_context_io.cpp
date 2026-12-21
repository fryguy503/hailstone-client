#include "render/vk_context.h"

#include <utility>

#include "core/file_writer.h"
#include "core/jpeg_write.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/png_write.h"
#include "platform/paths.h"

namespace hailstone::render {
namespace {

void post_screenshot(std::filesystem::path path, std::vector<std::byte> rgba, ImageExtent extent, bool bgra,
                     std::uint32_t max_width, bool automatic, std::time_t taken, const std::string& comment) {
    core::file_writer().post(path, [path, rgba = std::move(rgba), extent, bgra, max_width, automatic, taken,
                                    comment]() mutable {
        save_readback(std::move(path), std::move(rgba), extent, bgra, max_width, automatic, taken, comment);
    });
}

} // namespace

VkContextIO default_vk_context_io() {
    return {platform::pipeline_cache_file(), load_pipeline_cache, save_pipeline_cache, post_screenshot};
}

// Runs on the file thread, with no references to the renderer.
void save_readback(std::filesystem::path path, std::vector<std::byte> rgba, ImageExtent extent, bool bgra,
                   std::uint32_t max_width, bool automatic, std::time_t taken, const std::string& comment) {
    if (automatic) path = platform::new_screenshot_path(path, taken);
    const auto size = prepare_readback(rgba, extent, bgra, max_width);
    std::string extension = path_utf8(path.extension());
    for (char& c : extension) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    const bool jpeg = extension == ".jpg" || extension == ".jpeg";
    if (jpeg ? write_jpeg_rgba(path, rgba, size.width, size.height, 90, comment)
             : write_png_rgba(path, rgba, size.width, size.height))
        log::info("screenshot saved to {}", path_utf8(path));
    else
        log::error("could not write screenshot {}", path_utf8(path));
}

} // namespace hailstone::render
