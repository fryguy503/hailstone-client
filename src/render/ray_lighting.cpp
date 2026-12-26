#include "render/ray_lighting.h"

#include <algorithm>

#include "core/log.h"

namespace hailstone::render {
namespace {

// std430, shaders/ray_lighting.comp. Pack the closest dynamic lights first.
struct Block {
    glm::vec4 origin{}, sun{}, color{}, sky{};
    std::array<GpuPointLight, 8> lights{};
    decltype(SceneLighting::ray_samples) samples{};
};
static_assert(sizeof(Block) == (4 + 16 + 225) * 16);

} // namespace

RayLighting::RayLighting(VkContext& vk, const std::filesystem::path& shaders, std::span<const glm::vec4> vertices)
    : rays_(vk) {
    rays_.geometry(vertices);
    rays_.create_pipeline(shaders / "ray_lighting.comp.spv", VkContext::kFramesInFlight, sizeof(unsigned));
    const Block empty{};
    for (auto& slot : slots_) {
        slot.buffer = &rays_.buffer(sizeof(Block), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &empty);
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(vk.allocator(), slot.buffer->allocation, &info);
        slot.mapped = info.pMappedData;
        slot.set = rays_.bind(*slot.buffer);
    }
    log::info("ray lighting: {} static triangles, 75 probes", vertices.size() / 3);
}

void RayLighting::update(const FrameInfo& frame, SceneLighting& lighting) {
    auto& slot = slots_.at(frame.frame_slot);
    const auto allocator = rays_.vk.allocator();
    Block block{};
    if (slot.pending) {
        vk_check(vmaInvalidateAllocation(allocator, slot.buffer->allocation, 0, sizeof(Block)), "read ray lighting");
        std::memcpy(&block, slot.mapped, sizeof(Block));
        // Only accumulate radiance at identical world positions. Visibility
        // comes from the latest trace so a wall can reject light immediately.
        if (block.origin == origin_) {
            for (std::size_t i = 0; i < history_.size(); i += 3)
                block.samples[i] = glm::mix(history_[i], block.samples[i], 0.2f);
        }
        origin_ = block.origin;
        history_ = block.samples;
        lighting.ray_origin = origin_;
        lighting.ray_samples = history_;
    }

    constexpr float spacing = 12.0f;
    const auto cell = glm::floor(glm::vec3(lighting.camera) / spacing + 0.5f);
    block.origin = {(cell - glm::vec3(2, 2, 1)) * spacing, 1.0f / spacing};
    block.sun = lighting.to_light;
    block.color = lighting.light;
    block.sky = lighting.sky;
    const auto count = static_cast<unsigned>(std::clamp(lighting.params.y, 0.0f, 8.0f));
    block.sky.w = static_cast<float>(count);
    std::copy_n(lighting.lights.begin(), count, block.lights.begin());
    constexpr auto inputs = offsetof(Block, samples);
    std::memcpy(slot.mapped, &block, inputs);
    vk_check(vmaFlushAllocation(allocator, slot.buffer->allocation, 0, inputs), "update ray lighting");
    rays_.vk.gpu_pass(frame, "ray lighting");
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rays_.pipeline);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rays_.layout, 0, 1, &slot.set, 0, nullptr);
    vkCmdPushConstants(frame.cmd, rays_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(phase_), &phase_);
    ++phase_;
    vkCmdDispatch(frame.cmd, 75, 1, 1);
    rays_.vk.gpu_mark(frame, "ray lighting");
    VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    ready.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(frame.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &ready, 0, nullptr, 0, nullptr);
    slot.pending = true;
}

} // namespace hailstone::render
