#include "platform/window_vulkan.h"

#include <stdexcept>
#include <string>

#include <SDL3/SDL_metal.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_vulkan.h>

#include "platform/window.h"

namespace hailstone::platform {

std::vector<const char*> required_instance_extensions() {
    Uint32 count = 0;
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (!names) throw std::runtime_error(std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError());
    return {names, names + count};
}

VulkanWindowView::VulkanWindowView(const Window& window) noexcept
    : window_(window.sdl_window()),
      metal_layer_(window.metal_view() ? SDL_Metal_GetLayer(window.metal_view()) : nullptr),
      use_sdl_loader_(window.uses_bundled_vulkan()) {}

void VulkanWindowView::framebuffer_size(std::uint32_t& width, std::uint32_t& height) const {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    width = static_cast<std::uint32_t>(w);
    height = static_cast<std::uint32_t>(h);
}

bool VulkanWindowView::minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }
bool VulkanWindowView::hidden() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) != 0; }

float VulkanWindowView::refresh_rate() const {
    const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
    return m && m->refresh_rate > 0.0f ? m->refresh_rate : 0.0f;
}

VkSurfaceKHR VulkanWindowView::create_surface(VkInstance instance) const {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(window_, instance, nullptr, &surface))
        throw std::runtime_error(std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError());
    return surface;
}

PFN_vkGetInstanceProcAddr VulkanWindowView::loader() const {
    if (!use_sdl_loader_) return nullptr;
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
}

} // namespace hailstone::platform
