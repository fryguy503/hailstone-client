#include "render/vulkan/backend.h"

#include "render/scene_abi.h"

#if defined(_WIN32)
#define HAILSTONE_RENDER_EXPORT extern "C" __declspec(dllexport)
#else
#define HAILSTONE_RENDER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

HAILSTONE_RENDER_EXPORT const hailstone::render::rhi::Backend* hailstone_renderer_v2() noexcept {
    return &hailstone::render::rhi::vulkan_backend();
}

HAILSTONE_RENDER_EXPORT std::uint32_t hailstone_vulkan_scene_v1() noexcept {
    return hailstone::render::kVulkanSceneV1;
}
