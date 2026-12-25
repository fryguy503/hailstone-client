#include "render/vulkan/ui_resources.h"

#include <algorithm>
#include <string>

#include "core/gpu_memory.h"
#include "render/gpu.h"
#include "render/vk_context.h"
#include "render/vk_util.h"

namespace hailstone::render {

VkSampler create_ui_sampler(VkContext& vk, const char* usage) {
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxLod = 0.0f; // Sample only the base level so adjacent atlas cells cannot bleed together.
    VkSampler sampler = VK_NULL_HANDLE;
    const auto result = vkCreateSampler(vk.device(), &info, nullptr, &sampler);
    if (result != VK_SUCCESS) {
        std::string operation = "vkCreateSampler";
        if (usage) operation += std::string(" (") + usage + ")";
        vk_check(result, operation.c_str());
    }
    return sampler;
}

void destroy_ui_sampler(VkContext& vk, VkSampler sampler) {
    if (sampler) vkDestroySampler(vk.device(), sampler, nullptr);
}

void create_web_image(VkContext& vk, std::uint16_t width, std::uint16_t height, VkImage& image,
                      VmaAllocation& allocation, VkImageView& view) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Interface);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_B8G8R8A8_UNORM; // CEF's pixels as they come, a format every device samples.
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    vk_check(vmaCreateImage(vk.allocator(), &info, &ai, &image, &allocation, nullptr), "create web image");
    try {
        view = create_image_view(vk.device(), image, info.format, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    } catch (...) {
        vmaDestroyImage(vk.allocator(), image, allocation);
        image = VK_NULL_HANDLE;
        allocation = VK_NULL_HANDLE;
        throw;
    }
}

void destroy_web_image(VkContext& vk, VkImage image, VmaAllocation allocation, VkImageView view) {
    if (view) vkDestroyImageView(vk.device(), view, nullptr);
    if (image) vmaDestroyImage(vk.allocator(), image, allocation);
}

VkResult ensure_web_staging(VkContext& vk, VkDeviceSize bytes, Buffer& buffer, void*& mapped) {
    if (buffer.size >= bytes) return VK_SUCCESS;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = std::max<VkDeviceSize>(bytes, VkDeviceSize{4} << 20);
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo out{};
    Buffer next;
    const auto result = vmaCreateBuffer(vk.allocator(), &info, &ai, &next.buffer, &next.allocation, &out);
    if (result != VK_SUCCESS) return result;
    buffer.destroy(vk.allocator());
    buffer = next;
    buffer.size = info.size;
    mapped = out.pMappedData;
    return VK_SUCCESS;
}

VkResult flush_web_staging(VkContext& vk, const Buffer& buffer, VkDeviceSize bytes) {
    return vmaFlushAllocation(vk.allocator(), buffer.allocation, 0, bytes);
}

void copy_web_pixels(VkCommandBuffer cmd, VkBuffer buffer, VkImage image, bool ready,
                     std::span<const VkBufferImageCopy> regions) {
    // Earlier frames may still sample this page. Order the copy after those reads.
    image_barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                  ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_NONE,
                  VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(cmd, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           static_cast<std::uint32_t>(regions.size()), regions.data());
    image_barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

} // namespace hailstone::render
