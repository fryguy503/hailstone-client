// Single translation unit holding the Vulkan Memory Allocator implementation.
// VMA fetches Vulkan entry points through volk's function pointers.
#include <volk.h>

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION

// A profiler's build counts the memory by kind (core/gpu_memory.h): VMA's own four calls get another name here, and
// the ones below, which everyone calls, tell what they take and free.
#ifdef HAILSTONE_TRACY
#define vmaCreateBuffer vma_create_buffer
#define vmaCreateImage vma_create_image
#define vmaDestroyBuffer vma_destroy_buffer
#define vmaDestroyImage vma_destroy_image
#endif

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <vk_mem_alloc.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#ifdef HAILSTONE_TRACY
#undef vmaCreateBuffer
#undef vmaCreateImage
#undef vmaDestroyBuffer
#undef vmaDestroyImage

#include "core/gpu_memory.h"

namespace {

namespace profile = hailstone::core::profile;

void taken(VmaAllocator allocator, VmaAllocation allocation, profile::GpuMemory kind) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator, allocation, &info);
    VkMemoryPropertyFlags flags = 0;
    vmaGetMemoryTypeProperties(allocator, info.memoryType, &flags);
    const bool on_card = (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
    profile::gpu_memory_taken(allocation, info.size, on_card ? kind : profile::GpuMemory::Host);
}

} // namespace

extern "C" {

VkResult vmaCreateBuffer(VmaAllocator allocator, const VkBufferCreateInfo* create,
                         const VmaAllocationCreateInfo* memory, VkBuffer* buffer, VmaAllocation* allocation,
                         VmaAllocationInfo* info) {
    const VkResult result = vma_create_buffer(allocator, create, memory, buffer, allocation, info);
    if (result == VK_SUCCESS)
        taken(allocator, *allocation, profile::gpu_memory_kind(profile::GpuMemory::Buffers));
    return result;
}

VkResult vmaCreateImage(VmaAllocator allocator, const VkImageCreateInfo* create,
                        const VmaAllocationCreateInfo* memory, VkImage* image, VmaAllocation* allocation,
                        VmaAllocationInfo* info) {
    const VkResult result = vma_create_image(allocator, create, memory, image, allocation, info);
    if (result != VK_SUCCESS) return result;
    constexpr VkImageUsageFlags kDrawn = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    const bool drawn = (create->usage & kDrawn) != 0;
    taken(allocator, *allocation,
          profile::gpu_memory_kind(drawn ? profile::GpuMemory::Targets : profile::GpuMemory::Textures));
    return result;
}

void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer buffer, VmaAllocation allocation) {
    if (allocation) profile::gpu_memory_freed(allocation);
    vma_destroy_buffer(allocator, buffer, allocation);
}

void vmaDestroyImage(VmaAllocator allocator, VkImage image, VmaAllocation allocation) {
    if (allocation) profile::gpu_memory_freed(allocation);
    vma_destroy_image(allocator, image, allocation);
}

} // extern "C"
#endif
