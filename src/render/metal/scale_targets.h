#pragma once

#include <algorithm>
#include <volk.h>

namespace hailstone::render::metal {

// A per-window cap matters when several clients share the same GPU. Keep no
// alternate targets when already using three quarters of its working set.
inline VkDeviceSize target_budget(VkDeviceSize recommended, VkDeviceSize allocated) {
    const auto ceiling = recommended - recommended / 4;
    if (allocated >= ceiling) return 0;
    return std::min<VkDeviceSize>({256u << 20, recommended / 32, ceiling - allocated});
}

bool matches_target(VkImage image, VkFormat format, VkImageUsageFlags usage, VkExtent2D extent);
VkDeviceSize target_bytes(VkImage image);
VkDeviceSize scale_budget(VkDevice device);

} // namespace hailstone::render::metal
