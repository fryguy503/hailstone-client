#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

// One host-visible, mapped buffer per frame in flight.
class FrameBuffers {
public:
    FrameBuffers(VkContext& vk, VkDeviceSize size, VkBufferUsageFlags usage);
    ~FrameBuffers();
    FrameBuffers(const FrameBuffers&) = delete;
    FrameBuffers& operator=(const FrameBuffers&) = delete;

    void write(std::uint32_t frame_slot, const void* data, VkDeviceSize size);
    // `size` bytes at `offset` (what lies past the buffer's end is left out), the rest of the buffer as it was.
    void write(std::uint32_t frame_slot, VkDeviceSize offset, const void* data, VkDeviceSize size);
    VkBuffer buffer(std::size_t frame_slot) const { return buffers_[frame_slot].buffer; }
    VkDeviceSize size() const { return size_; }

private:
    VkContext& vk_;
    VkDeviceSize size_;
    explicit FrameBuffers(VkContext& vk) : vk_(vk), size_(0) {}
    std::array<Buffer, VkContext::kFramesInFlight> buffers_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
};

} // namespace hailstone::render
