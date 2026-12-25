#include "render/depth_tiles_pass.h"

#include <algorithm>
#include <cstring>
#include <span>

#include "render/debug_labels.h"
#include "render/pipeline_objects.h"

namespace hailstone::render {
namespace {

struct Push {
    glm::uvec2 size;
    std::uint32_t stamp;
};
constexpr std::uint32_t kBindings = 2; // the depth, the tiles
constexpr VkDeviceSize kStampBytes = sizeof(std::uint32_t);

// The stamp holds a frame's number cut to 32 bits; 0 is the cleared one.
std::uint32_t stamp_of(std::uint64_t number) { return static_cast<std::uint32_t>(number) | 0x80000000u; }

} // namespace

// Delegates first, so a failed build runs the destructor.
DepthTilesPass::DepthTilesPass(VkContext& vk, const std::filesystem::path& shaders) : DepthTilesPass(vk) {
    VkDevice d = vk_.device();
    constexpr std::uint32_t frames = VkContext::kFramesInFlight;
    const VkDescriptorSetLayoutBinding bindings[kBindings] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = kBindings;
    si.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &si, nullptr, &set_layout_), set_layout_, "depth tiles set");
    const VkDescriptorPoolSize sizes[kBindings] = {{bindings[0].descriptorType, frames},
                                                   {bindings[1].descriptorType, frames}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = frames;
    pi.poolSizeCount = kBindings;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "depth tiles pool");
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = li.pushConstantRangeCount = 1;
    li.pSetLayouts = &set_layout_;
    li.pPushConstantRanges = &range;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "depth tiles layout");
    PipelineShader shader(d, shaders / "depth_tiles.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                shader, "main", nullptr};
    ci.layout = layout_;
    check_created(make_pipeline(d, vk_.pipeline_cache(), ci, &pipeline_, "depth tiles"), pipeline_, "depth tiles");
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &set_layout_;
    for (auto& s : slots_) vk_check(vkAllocateDescriptorSets(d, &alloc, &s.set), "depth tiles descriptors");
}

DepthTilesPass::~DepthTilesPass() {
    vk_.retire([d = vk_.device(), a = vk_.allocator(), pipeline = pipeline_, layout = layout_, pool = pool_,
                set = set_layout_, slots = slots_]() mutable {
        vkDestroyPipeline(d, pipeline, nullptr);
        vkDestroyPipelineLayout(d, layout, nullptr);
        vkDestroyDescriptorPool(d, pool, nullptr);
        vkDestroyDescriptorSetLayout(d, set, nullptr);
        for (auto& s : slots) s.tiles.destroy(a);
    });
}

void DepthTilesPass::record(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj) {
    // The slot's last frame is done (its fence): its buffer and its set are free.
    auto& s = slots_[frame.frame_slot];
    s.number = 0;
    const VkDeviceSize bytes =
        kStampBytes + DepthTiles::count(frame.extent.width, frame.extent.height) * sizeof(float);
    if (s.tiles.size < bytes) {
        s.tiles.destroy(vk_.allocator());
        s.mapped = nullptr;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &s.tiles.buffer, &s.tiles.allocation, &info),
                      s.tiles.buffer, "depth tiles buffer");
        s.tiles.size = bytes;
        s.mapped = static_cast<const std::byte*>(info.pMappedData);
        name_buffer(vk_.device(), s.tiles.buffer, "depth tiles");
    }
    const std::uint32_t cleared = 0;
    std::memcpy(const_cast<std::byte*>(s.mapped), &cleared, sizeof(cleared));
    vk_check(vmaFlushAllocation(vk_.allocator(), s.tiles.allocation, 0, kStampBytes), "clear the depth tiles' stamp");
    s.extent = frame.extent;
    s.view_proj = view_proj;
    s.number = vk_.frames_begun();
    const VkDescriptorBufferInfo buffer{s.tiles.buffer, 0, bytes};
    VkWriteDescriptorSet writes[kBindings]{};
    for (std::uint32_t i = 0; i < kBindings; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = s.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
    }
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &depth;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &buffer;
    vkUpdateDescriptorSets(vk_.device(), kBindings, writes, 0, nullptr);

    vk_.gpu_pass(frame, "depth tiles");
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &s.set, 0, nullptr);
    const Push push{{frame.extent.width, frame.extent.height}, stamp_of(s.number)};
    vkCmdPushConstants(frame.cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(frame.cmd, DepthTiles::across(frame.extent.width), DepthTiles::across(frame.extent.height), 1);
    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(frame.cmd, &dependency);
    vk_.gpu_mark(frame, "depth tiles");
}

DepthTilesPass::Result DepthTilesPass::collect(const FrameInfo& frame, std::uint64_t number, DepthTiles& out) {
    const auto& s = slots_[frame.frame_slot];
    if (s.number != number || number == vk_.frames_begun()) {
        const bool recorded =
            std::any_of(slots_.begin(), slots_.end(), [&](const Slot& other) { return other.number == number; });
        return recorded ? Result::Waiting : Result::Failed;
    }
    vk_check(vmaInvalidateAllocation(vk_.allocator(), s.tiles.allocation, 0, VK_WHOLE_SIZE), "depth tiles");
    std::uint32_t stamp = 0;
    std::memcpy(&stamp, s.mapped, sizeof(stamp));
    if (stamp != stamp_of(number)) return Result::Failed;
    out.fill(s.extent.width, s.extent.height, s.view_proj,
             std::span(reinterpret_cast<const float*>(s.mapped + kStampBytes),
                       DepthTiles::count(s.extent.width, s.extent.height)));
    return Result::Taken;
}

} // namespace hailstone::render
