// Keep each successful ImGui upload map paired with an unmap, even when another map or the flush fails.
#pragma once

#include <vulkan/vulkan.h>

namespace hailstone::ui {

class ImGuiVulkanMapping {
public:
    ImGuiVulkanMapping(VkDevice device, VkDeviceMemory memory, VkDeviceSize size, PFN_vkMapMemory map,
                       PFN_vkUnmapMemory unmap)
        : device_(device), memory_(memory), unmap_(unmap), result_(map(device, memory, 0, size, 0, &data_)) {}

    ~ImGuiVulkanMapping() {
        if (result_ == VK_SUCCESS) unmap_(device_, memory_);
    }

    ImGuiVulkanMapping(const ImGuiVulkanMapping&) = delete;
    ImGuiVulkanMapping& operator=(const ImGuiVulkanMapping&) = delete;

    VkResult result() const { return result_; }
    void* data() const { return data_; }

private:
    VkDevice device_;
    VkDeviceMemory memory_;
    PFN_vkUnmapMemory unmap_;
    void* data_ = nullptr;
    VkResult result_;
};

} // namespace hailstone::ui
