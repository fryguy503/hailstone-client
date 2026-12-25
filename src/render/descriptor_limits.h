#pragma once

// How many textures a renderer's bindless array (sampler2D textures[], one combined image sampler each) may hold in
// the fragment stage, from the device's descriptor limits (render/vk_context.h DeviceCaps::max_sampled_images).
//
// Each element counts as a sampler, a sampled image and a resource. The stage and whole-layout limits both cover
// the shadow set's samplers (VkContext::shadow_set_layout). The stage also sees a few buffers
// and the colour attachment. Intel's Windows driver is the tight case: 64 samplers and 200 resources per stage,
// against 1048576 for sets made update-after-bind, which is why those sets are used where the device has them.

#include <algorithm>
#include <cstdint>

namespace hailstone::render {

// One kind of limit, either the plain ones (VkPhysicalDeviceLimits) or the update-after-bind ones
// (VkPhysicalDeviceVulkan12Properties).
struct DescriptorLimits {
    std::uint32_t per_stage_samplers = 0;
    std::uint32_t per_stage_sampled_images = 0;
    std::uint32_t per_stage_resources = 0;
    std::uint32_t set_samplers = 0;
    std::uint32_t set_sampled_images = 0;
};

// Five shadow-set samplers and the sky's projected cloud shade.
inline constexpr std::uint32_t kSharedFragmentSamplers = 6;
// Everything else the stage sees beside an array. The zone's ground is the most: 15 images and buffers in its sets 1
// to 3 and up to three colour attachments (the scene, motion and the reactive mask) make 18. Two to spare.
inline constexpr std::uint32_t kSharedFragmentResources = 20;

inline std::uint32_t texture_array_limit(const DescriptorLimits& l) {
    auto less = [](std::uint32_t v, std::uint32_t shared) { return v > shared ? v - shared : 0u; };
    // maxDescriptorSet* applies across pSetLayouts (VkPipelineLayoutCreateInfo, VUID 03028/03033).
    return std::min({less(l.per_stage_samplers, kSharedFragmentSamplers),
                     less(l.per_stage_sampled_images, kSharedFragmentSamplers),
                     less(l.per_stage_resources, kSharedFragmentResources),
                     less(l.set_samplers, kSharedFragmentSamplers),
                     less(l.set_sampled_images, kSharedFragmentSamplers)});
}

} // namespace hailstone::render
