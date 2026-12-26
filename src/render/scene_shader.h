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

// The attachment interface and the tile specializations are independent. A motion vertex shader is shared
// between the tile and ordinary builds, while e.g. motion_tile_zone.frag writes both motion and the ring mark.
inline std::string scene_shader_name(std::string_view name, bool motion, bool tile_memory) {
    std::string file;
    if (motion) file = "motion_";
    if (tile_memory && std::ranges::find(kTileShaders, name) != kTileShaders.end()) file += "tile_";
    file += name;
    return file;
}

inline std::filesystem::path scene_shader(const VkContext& vk, const std::filesystem::path& dir,
                                          const char* name, bool scene = true) {
    return dir / scene_shader_name(name, scene && vk.scene_motion(), scene && vk.caps().tile_memory);
}

// On a tile GPU, ground and objects can paint a ring before the characters are drawn. Replace its reactive
// mark with the nearest opaque surface's, just like its motion. MAX blending is for the see-through passes.
inline SceneBlends scene_opaque_blends(const VkPipelineColorBlendAttachmentState& color, bool motion, bool tile_memory) {
    SceneBlends result = make_scene_blends(color, SceneOutput::Motion, motion);
    if (motion && tile_memory) result.states[2].colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    return result;
}

} // namespace hailstone::render
