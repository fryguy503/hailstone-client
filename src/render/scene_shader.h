#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <string_view>

#include "render/vk_context.h"

namespace hailstone::render {

// The shaders with a build for a GPU with tile memory: cmake/Shaders.cmake HAILSTONE_TILE_STAGES, and zone.frag's
// build without a sample mask.
inline constexpr std::array<std::string_view, 3> kTileShaders{"zone.frag.spv", "object.frag.spv", "zone_light.frag.spv"};

// Use the same attachment decision as VkContext::scene_rendering. Only the stages listed in
// cmake/Shaders.cmake exchange temporal varyings or write the extra colour attachments.
inline std::filesystem::path scene_shader(const VkContext& vk, const std::filesystem::path& dir,
                                          const char* name, bool scene = true) {
    if (scene && vk.scene_motion()) return dir / (std::string("motion_") + name);
    if (scene && vk.caps().tile_memory && std::ranges::find(kTileShaders, name) != kTileShaders.end())
        return dir / (std::string("tile_") + name);
    return dir / name;
}

} // namespace hailstone::render
