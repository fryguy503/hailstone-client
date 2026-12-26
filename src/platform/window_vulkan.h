#pragma once

#include <cstdint>
#include <vector>

#include <volk.h>

struct SDL_Window;

namespace hailstone::platform {

class Window;

// The host owns the window, SDL Vulkan loader and any Metal view for the lifetime of the context.
class VulkanWindowView {
public:
    VulkanWindowView(const Window& window) noexcept;
    explicit VulkanWindowView(SDL_Window* window) noexcept : window_(window), use_sdl_loader_(true) {}

    void framebuffer_size(std::uint32_t& width, std::uint32_t& height) const;
    bool minimized() const;
    bool hidden() const;
    float refresh_rate() const; // Window::refresh_rate
    void* metal_layer() const { return metal_layer_; } // borrowed CAMetalLayer, null for a Vulkan surface
    VkSurfaceKHR create_surface(VkInstance instance) const;
    PFN_vkGetInstanceProcAddr loader() const;

private:
    SDL_Window* window_;
    void* metal_layer_ = nullptr;
    bool use_sdl_loader_;
};

std::vector<const char*> required_instance_extensions();

} // namespace hailstone::platform
