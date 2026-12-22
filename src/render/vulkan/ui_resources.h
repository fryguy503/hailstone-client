#pragma once

#include <cstdint>
#include <span>

#include <volk.h>
#include <vk_mem_alloc.h>

namespace hailstone::render {

class VkContext;
struct Buffer;

// Keep all calls through Volk and VMA in the module that owns the device.
VkSampler create_ui_sampler(VkContext& vk, const char* usage = nullptr);
void destroy_ui_sampler(VkContext& vk, VkSampler sampler);

void create_web_image(VkContext& vk, std::uint16_t width, std::uint16_t height, VkImage& image,
                      VmaAllocation& allocation, VkImageView& view);
void destroy_web_image(VkContext& vk, VkImage image, VmaAllocation allocation, VkImageView view);
VkResult ensure_web_staging(VkContext& vk, VkDeviceSize bytes, Buffer& buffer, void*& mapped);
VkResult flush_web_staging(VkContext& vk, const Buffer& buffer, VkDeviceSize bytes);
void copy_web_pixels(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, bool ready,
                     std::span<const VkBufferImageCopy> regions);

} // namespace hailstone::render
