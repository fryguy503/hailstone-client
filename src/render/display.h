#pragma once

#include <memory>
#include <string>
#include <utility>

#include "render/renderer_choice.h"
#include "render/vk_context.h"

namespace hailstone::render {

// The client keeps one active graphics device. During migration the existing
// Vulkan passes run only on the full path. A module never needs a second GPU API.
class Display {
public:
    template<class Create>
    Display(RendererChoice& choice, platform::Window& window, bool validation, Create create)
        : window_(window) {
        if (choice.portable()) {
            renderer_ = choice.start(window, true, validation);
            description_ = std::string(renderer_->name());
        } else {
            full_.reset(new VkContext(create()));
        }
    }

    Renderer* portable() const { return renderer_.get(); }
    VkContext& vulkan() const;
    template<class T, class... Args>
    std::unique_ptr<T> make(Args&&... args) {
        if (renderer_) return std::make_unique<T>(*renderer_, std::forward<Args>(args)...);
        return std::make_unique<T>(*full_, std::forward<Args>(args)...);
    }

    bool device_lost() const { return full_ && full_->device_lost(); }
    void wait_idle() { if (full_) full_->wait_idle(); }
    void simulate_device_lost() {
        if (full_) full_->simulate_device_lost();
        else reset_ = true;
    }
    void set_vsync(VkContext::Vsync mode);
    VkContext::Vsync vsync() const { return full_ ? full_->vsync() : vsync_; }
    void set_scene_options(const SceneOptions& options, const std::filesystem::path& shaders) {
        if (full_) full_->set_scene_options(options, shaders);
        else options_ = options;
    }
    const SceneOptions& scene_options() const { return full_ ? full_->scene_options() : options_; }
    const UpscalerProvider* upscaler_provider() const { return full_ ? full_->upscaler_provider() : nullptr; }
    const UpscalerProvider* active_upscaler_provider() const { return full_ ? full_->active_upscaler_provider() : nullptr; }
    const std::string& gpu_description() const { return full_ ? full_->gpu_description() : description_; }
    GpuProfile gpu_profile() const { return full_ ? full_->gpu_profile() : GpuProfile{}; }
    VkExtent2D swapchain_extent() const;
    VkContext::PresentStamp last_present() const { return full_ ? full_->last_present() : last_; }
    bool request_screenshot(std::filesystem::path path, std::uint32_t max_width = 0,
                            VkContext::ScreenshotMode mode = VkContext::ScreenshotMode::File);
    FrameOutcome present(std::span<const rhi::Draw> draws, const float (&clear)[4],
                         const rhi::Effects* effects = nullptr);

private:
    platform::Window& window_;
    std::unique_ptr<VkContext> full_;
    std::unique_ptr<Renderer> renderer_;
    SceneOptions options_;
    VkContext::Vsync vsync_ = VkContext::Vsync::On;
    VkContext::PresentStamp last_;
    std::string description_;
    bool reset_ = false;
    std::filesystem::path screenshot_;
    std::uint32_t max_width_ = 0;
    bool automatic_ = false;
};

} // namespace hailstone::render
