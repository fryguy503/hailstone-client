#pragma once

#include <cstdint>
#include <vector>

#include <volk.h>

struct SDL_Window;

namespace hailstone::platform {

class Window;

// The host owns the window and its SDL Vulkan loader for the lifetime of the context.
// A renderer module needs only the borrowed SDL handle, never the host's Window object.
class VulkanWindowView {
public:
    VulkanWindowView(const Window& window) noexcept;
    explicit VulkanWindowView(SDL_Window* window) noexcept : window_(window), use_sdl_loader_(true) {}

    void framebuffer_size(std::uint32_t& width, std::uint32_t& height) const;
    bool minimized() const;
    VkSurfaceKHR create_surface(VkInstance instance) const;
    PFN_vkGetInstanceProcAddr loader() const;

private:
    SDL_Window* window_;
    bool use_sdl_loader_;
};

std::vector<const char*> required_instance_extensions();

} // namespace hailstone::platform
