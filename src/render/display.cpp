#include "render/display.h"

#include <stdexcept>

#include "core/file_writer.h"
#include "render/readback.h"

namespace hailstone::render {

VkContext& Display::vulkan() const {
    if (!native_) throw std::logic_error("A Vulkan pass was requested on a portable renderer");
    return *native_;
}

void Display::set_vsync(VkContext::Vsync mode) {
    if (native_) native_->set_vsync(mode);
    else if ((mode == VkContext::Vsync::Off) != (vsync_ == VkContext::Vsync::Off)) reset_ = true;
    vsync_ = mode;
}

VkExtent2D Display::swapchain_extent() const {
    if (native_) return native_->swapchain_extent();
    VkExtent2D extent{};
    window_.framebuffer_size(extent.width, extent.height);
    return extent;
}

bool Display::request_screenshot(std::filesystem::path path, std::uint32_t max_width, VkContext::ScreenshotMode mode) {
    if (native_) return native_->request_screenshot(std::move(path), max_width, mode);
    screenshot_ = std::move(path);
    max_width_ = max_width;
    automatic_ = mode == VkContext::ScreenshotMode::Automatic;
    return !screenshot_.empty();
}

FrameOutcome Display::present(std::span<const rhi::Draw> draws, const float (&clear)[4],
                              const rhi::Effects* effects) {
    const auto [width, height] = swapchain_extent();
    if (!width || !height) return {};
    if (reset_) {
        renderer_->restart(vsync_ != VkContext::Vsync::Off);
        reset_ = false;
    }
    std::vector<std::byte> capture;
    if (!screenshot_.empty()) capture.resize(std::size_t(width) * height * 4);
    const auto pixels = std::span(reinterpret_cast<std::uint8_t*>(capture.data()), capture.size());
    if (!renderer_->present(width, height, draws, clear, pixels, effects)) return {};
    ++last_.count;
    last_.at = std::chrono::steady_clock::now();
    if (!capture.empty()) {
        auto path = std::exchange(screenshot_, {});
        core::file_writer().post(path, [path, width, height, rgba = std::move(capture), maximum = max_width_,
                                        automatic = automatic_, taken = std::time(nullptr)]() mutable {
            save_readback(path, std::move(rgba), {width, height}, false, maximum, automatic, taken, {});
        });
    }
    return {true, true};
}

} // namespace hailstone::render
