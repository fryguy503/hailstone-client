#include "render/lawn_cull_pass.h"

#include <algorithm>
#include <cstring>

#include <glm/gtc/type_ptr.hpp>

#include "core/gpu_memory.h"
#include "render/debug_labels.h"
#include "render/pipeline_objects.h"

namespace hailstone::render {
namespace {

constexpr std::uint32_t kBindings = 5; // the depth, the tiles, the plants, those kept, the commands
constexpr VkDeviceSize kCommandBytes = sizeof(LawnCommand) * rhi::Flora::kMaxDraws;

Buffer make(VkContext& vk, VkDeviceSize bytes, VkBufferUsageFlags usage, const char* name, const void** mapped = nullptr) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Plants);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    if (mapped) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    Buffer b;
    check_created(vmaCreateBuffer(vk.allocator(), &bi, &ai, &b.buffer, &b.allocation, &info), b.buffer, name);
    b.size = bytes;
    if (mapped) *mapped = info.pMappedData;
    name_buffer(vk.device(), b.buffer, name);
    return b;
}

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 from, VkAccessFlags2 wrote, VkPipelineStageFlags2 to,
             VkAccessFlags2 reads) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = from;
    b.srcAccessMask = wrote;
    b.dstStageMask = to;
    b.dstAccessMask = reads;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dependency);
}

} // namespace

// Delegates first, so a failed build runs the destructor.
LawnCullPass::LawnCullPass(VkContext& vk, const std::filesystem::path& shaders) : LawnCullPass(vk) {
    VkDevice d = vk_.device();
    constexpr std::uint32_t frames = VkContext::kFramesInFlight;
    VkDescriptorSetLayoutBinding bindings[kBindings]{};
    for (std::uint32_t i = 0; i < kBindings; ++i)
        bindings[i] = {i, i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                       VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = kBindings;
    si.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &si, nullptr, &set_layout_), set_layout_, "lawn cull set");
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, frames},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, (kBindings - 1) * frames}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = frames;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "lawn cull pool");
    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(LawnCullPush)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = li.pushConstantRangeCount = 1;
    li.pSetLayouts = &set_layout_;
    li.pPushConstantRanges = &range;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "lawn cull layout");
    PipelineShader shader(d, shaders / "lawn_cull.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                shader, "main", nullptr};
    ci.layout = layout_;
    check_created(make_pipeline(d, vk_.pipeline_cache(), ci, &pipeline_, "lawn cull"), pipeline_, "lawn cull");
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &set_layout_;
    for (auto& s : slots_) {
        vk_check(vkAllocateDescriptorSets(d, &alloc, &s.set), "lawn cull descriptors");
        s.commands = make(vk_, kCommandBytes,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          "lawn cull commands");
        s.read = make(vk_, kCommandBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, "lawn cull counts", &s.mapped);
    }
}

LawnCullPass::~LawnCullPass() {
    vk_.retire([d = vk_.device(), a = vk_.allocator(), pipeline = pipeline_, layout = layout_, pool = pool_,
                set = set_layout_, slots = slots_]() mutable {
        vkDestroyPipeline(d, pipeline, nullptr);
        vkDestroyPipelineLayout(d, layout, nullptr);
        vkDestroyDescriptorPool(d, pool, nullptr);
        vkDestroyDescriptorSetLayout(d, set, nullptr);
        for (auto& s : slots)
            for (Buffer* b : {&s.tiles, &s.kept, &s.commands, &s.read}) b->destroy(a);
    });
}

bool LawnCullPass::record(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj,
                          VkBuffer plants, std::uint32_t plant_count, std::span<const rhi::FloraDraw> draws) {
    // The slot's last frame is done (its fence): its buffers and its set are free.
    auto& s = slots_[frame.frame_slot];
    s.asked = {};
    LawnCullPush push;
    if (draws.size() > rhi::Flora::kMaxDraws || !plant_count ||
        !lawn_cull_view(glm::value_ptr(view_proj), false, frame.extent.width, frame.extent.height, 1, push))
        return false;
    const auto room = [&](Buffer& b, VkDeviceSize bytes, VkBufferUsageFlags usage, const char* name) {
        if (b.size >= bytes) return;
        constexpr VkDeviceSize kStep = 1 << 20; // a moving camera's changing count does not make it again each frame
        b.destroy(vk_.allocator());
        b = {};
        b = make(vk_, (bytes + kStep - 1) / kStep * kStep, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | usage, name);
    };
    const VkDeviceSize plant_bytes = VkDeviceSize{plant_count} * rhi::Flora::kPlantBytes;
    room(s.tiles, sizeof(float) * VkDeviceSize{lawn_cull_tile_count(frame.extent.width, frame.extent.height)}, 0,
         "lawn cull tiles");
    room(s.kept, plant_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, "lawn squares kept");

    const VkDescriptorBufferInfo buffers[kBindings - 1] = {{s.tiles.buffer, 0, VK_WHOLE_SIZE},
                                                           {plants, 0, plant_bytes},
                                                           {s.kept.buffer, 0, VK_WHOLE_SIZE},
                                                           {s.commands.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[kBindings]{};
    for (std::uint32_t i = 0; i < kBindings; ++i) {
        auto& w = writes[i];
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = s.set;
        w.dstBinding = i;
        w.descriptorCount = 1;
        w.descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (i) w.pBufferInfo = &buffers[i - 1];
        else w.pImageInfo = &depth;
    }
    vkUpdateDescriptorSets(vk_.device(), kBindings, writes, 0, nullptr);

    const VkCommandBuffer cmd = frame.cmd;
    constexpr auto kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto kWrite = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    constexpr auto kReadWrite = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    vk_.gpu_pass(frame, "flora hidden test");
    std::array<LawnCommand, rhi::Flora::kMaxDraws> commands{};
    for (std::size_t i = 0; i < draws.size(); ++i) commands[i].vertices = draws[i].vertices;
    vkCmdUpdateBuffer(cmd, s.commands.buffer, 0, kCommandBytes, commands.data());
    barrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCompute, kReadWrite);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &s.set, 0, nullptr);
    const auto run = [&](std::uint32_t job, std::uint32_t x, std::uint32_t y) {
        push.job[0] = job;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, x, y, 1);
    };
    const std::uint32_t across = push.grid[2], down = push.grid[3];
    run(kLawnCullFine, lawn_cull_groups(across), lawn_cull_groups(down));
    barrier(cmd, kCompute, kWrite, kCompute, kReadWrite);
    run(kLawnCullCoarse, lawn_cull_groups(lawn_cull_tiles(across)), lawn_cull_groups(lawn_cull_tiles(down)));
    barrier(cmd, kCompute, kWrite, kCompute, kReadWrite);
    for (std::uint32_t i = 0; i < draws.size(); ++i) {
        const auto& d = draws[i];
        if (!d.lawn || !d.count) continue;
        push.job[1] = d.first;
        push.job[2] = d.count;
        push.job[3] = i;
        push.rule[0] = d.wide;
        run(kLawnCullSquares, lawn_cull_square_groups(d.count), 1);
        s.asked.draws[i] = {d.number, d.vertices, d.count, 0};
    }
    s.asked.count = static_cast<std::uint32_t>(draws.size());
    barrier(cmd, kCompute, kWrite,
            VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    const VkBufferCopy all{0, 0, kCommandBytes};
    vkCmdCopyBuffer(cmd, s.commands.buffer, s.read.buffer, 1, &all);
    barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
            VK_ACCESS_2_HOST_READ_BIT);
    vk_.gpu_mark(frame, "flora hidden test");
    return true;
}

void LawnCullPass::draw(const FrameInfo& frame, std::uint32_t index, const rhi::FloraDraw& draw) const {
    const auto& s = slots_[frame.frame_slot];
    const VkDeviceSize from = VkDeviceSize{draw.first} * rhi::Flora::kPlantBytes;
    vkCmdBindVertexBuffers(frame.cmd, 0, 1, &s.kept.buffer, &from);
    const VkDeviceSize command = VkDeviceSize{index} * sizeof(LawnCommand);
    if (draw.indexed) vkCmdDrawIndexedIndirect(frame.cmd, s.commands.buffer, command, 1, sizeof(LawnCommand));
    else vkCmdDrawIndirect(frame.cmd, s.commands.buffer, command, 1, sizeof(LawnCommand));
}

rhi::FloraCounts LawnCullPass::collect(const FrameInfo& frame) {
    auto& s = slots_[frame.frame_slot];
    if (!s.asked.count) return {};
    vk_check(vmaInvalidateAllocation(vk_.allocator(), s.read.allocation, 0, VK_WHOLE_SIZE), "lawn cull counts");
    std::array<LawnCommand, rhi::Flora::kMaxDraws> commands;
    std::memcpy(commands.data(), s.mapped, sizeof(commands));
    rhi::FloraCounts out = s.asked;
    for (std::uint32_t i = 0; i < out.count; ++i) out.draws[i].kept = commands[i].instances;
    return out;
}

} // namespace hailstone::render
