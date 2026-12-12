#pragma once

#include <filesystem>
#include <string>

#include "render/vk_context.h"

namespace hailstone::render {

// Use the same attachment decision as VkContext::scene_rendering. Only the stages listed in
// cmake/Shaders.cmake exchange temporal varyings or write the extra colour attachments.
inline std::filesystem::path scene_shader(const VkContext& vk, const std::filesystem::path& dir,
                                          const char* name, bool scene = true) {
    if (scene && vk.scene_motion()) return dir / (std::string("motion_") + name);
    return dir / name;
}

} // namespace hailstone::render
