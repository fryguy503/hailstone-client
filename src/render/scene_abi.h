#pragma once

#include <cstdint>

namespace hailstone::render {

// The Vulkan module also supplies native scene passes. Earlier modules
// exposed only the portable draw interface, with the same renderer ABI.
inline constexpr std::uint32_t kVulkanSceneV1 = 0x48565331; // HVS1
using VulkanSceneEntry = std::uint32_t (*)() noexcept;

} // namespace hailstone::render
