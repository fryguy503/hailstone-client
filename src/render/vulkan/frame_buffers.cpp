#include "render/vulkan/frame_buffers.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "render/pipeline_objects.h"

namespace hailstone::render {

FrameBuffers::FrameBuffers(VkContext& vk, VkDeviceSize size, VkBufferUsageFlags usage) : FrameBuffers(vk) {
    size_ = size;
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = size;
        bi.usage = usage;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffers_[i].buffer, &buffers_[i].allocation, &info),
                      buffers_[i].buffer, "create per-frame buffer");
        buffers_[i].size = size;
        mapped_[i] = info.pMappedData;
        std::memset(mapped_[i], 0, static_cast<std::size_t>(size));
        // write() flushes only what it writes; the zeros past it must reach a GPU without coherent memory too.
        vk_check(vmaFlushAllocation(vk_.allocator(), buffers_[i].allocation, 0, VK_WHOLE_SIZE),
                 "flush initial per-frame buffer");
    }
}

FrameBuffers::~FrameBuffers() {
    for (auto& b : buffers_) b.destroy(vk_.allocator());
}

void FrameBuffers::write(std::uint32_t frame_slot, VkDeviceSize offset, const void* data, VkDeviceSize size) {
    if (offset >= size_) return;
    const VkDeviceSize n = std::min(size, size_ - offset);
    std::memcpy(static_cast<std::byte*>(mapped_[frame_slot]) + offset, data, static_cast<std::size_t>(n));
    vk_check(vmaFlushAllocation(vk_.allocator(), buffers_[frame_slot].allocation, offset, n), "flush per-frame buffer");
}

void FrameBuffers::write(std::uint32_t frame_slot, const void* data, VkDeviceSize size) {
    VkDeviceSize n = std::min(size, size_);
    std::memcpy(mapped_[frame_slot], data, static_cast<std::size_t>(n));
    vk_check(vmaFlushAllocation(vk_.allocator(), buffers_[frame_slot].allocation, 0, n), "flush per-frame buffer");
}

} // namespace hailstone::render
