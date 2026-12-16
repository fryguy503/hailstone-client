#include "render/visibility_probe.h"

#include "render/ray_scene.h"

namespace hailstone::render {

void probe_visibility(VkContext& vk, const std::filesystem::path& shaders, std::span<VisibilitySample> samples) {
    if (!vk.caps().ray_light || samples.size() < 2 || samples.size() > 65536)
        throw std::invalid_argument("Visibility probe needs ray queries and a bounded grid");
    RayScene test(vk);
    const glm::vec4 plane[]{{-24, -24, 0, 0}, {24, -24, 0, 0}, {24, 24, 0, 0},
                            {-24, -24, 0, 0}, {24, 24, 0, 0}, {-24, 24, 0, 0}};
    test.geometry(plane);
    auto& data = test.buffer(samples.size_bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, samples.data());
    constexpr auto compute = VK_SHADER_STAGE_COMPUTE_BIT;
    test.create_pipeline(shaders / "visibility_probe.comp.spv", 1, 8);
    auto set = test.bind(data);
    vk.immediate_submit([&](VkCommandBuffer cmd) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, test.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, test.layout, 0, 1, &set, 0, nullptr);
        const auto count = static_cast<unsigned>(samples.size() - 2);
        for (unsigned frame = 0; frame < 2; ++frame) {
            const unsigned step[]{count, frame};
            vkCmdPushConstants(cmd, test.layout, compute, 0, sizeof(step), step);
            vkCmdDispatch(cmd, 2 + (count + 63) / 64, 1, 1);
            VkMemoryBarrier ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            ready.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                                 0, 1, &ready, 0, nullptr, 0, nullptr);
        }
    });
    vk_check(vmaInvalidateAllocation(vk.allocator(), data.allocation, 0, VK_WHOLE_SIZE), "probe readback");
    VmaAllocationInfo memory{};
    vmaGetAllocationInfo(vk.allocator(), data.allocation, &memory);
    std::memcpy(samples.data(), memory.pMappedData, samples.size_bytes());
}
} // namespace hailstone::render
