#include "render/zone_visibility.h"

#include <algorithm>
#include <cstring>

#include "core/gpu_memory.h"
#include "core/log.h"
#include "render/pipeline_objects.h"

namespace hailstone::render {
namespace {

struct Push {
    glm::mat4 vp;
    glm::vec4 eye;
    glm::uvec4 grid;
    glm::uvec4 pass;
};
static_assert(sizeof(Push) == 112);
// The depth, then the chunks, tiles, commands, counts, ground levels, early and seen bits.
constexpr unsigned kBindings = 8;

Buffer storage(VmaAllocator allocator, VkDeviceSize bytes, VkBufferUsageFlags extra, void** mapped = nullptr) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Zone);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | extra;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    if (mapped) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    Buffer b;
    vk_check(vmaCreateBuffer(allocator, &bi, &ai, &b.buffer, &b.allocation, &info), "zone visibility buffer");
    b.size = bytes;
    if (mapped) *mapped = info.pMappedData;
    return b;
}

void dependency(VkCommandBuffer cmd, VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = stages;
    barrier.dstAccessMask = access;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);
}

} // namespace

ZoneVisibility::~ZoneVisibility() {
    vk_.retire([d = vk_.device(), a = vk_.allocator(), pipeline = pipeline_, layout = layout_, pool = pool_,
                set = set_layout_, chunks = chunks_, slots = slots_]() mutable {
        vkDestroyPipeline(d, pipeline, nullptr);
        vkDestroyPipelineLayout(d, layout, nullptr);
        vkDestroyDescriptorPool(d, pool, nullptr);
        vkDestroyDescriptorSetLayout(d, set, nullptr);
        chunks.destroy(a);
        for (auto& s : slots) {
            s.tiles.destroy(a);
            s.commands.destroy(a);
            s.counts.destroy(a);
            s.levels.destroy(a);
            s.early.destroy(a);
            s.seen.destroy(a);
        }
    });
}

void ZoneVisibility::create(std::span<const VisibilityChunk> chunks, const std::filesystem::path& shaders,
                            std::span<const glm::uvec2> ranges, std::size_t cells) {
    count_ = static_cast<unsigned>(chunks.size());
    cells_ = cells;
    std::vector<VisibilityChunk> packed;
    const auto limit = visibility_batch_limit(vk_.caps().indirect_count);
    const auto batches = visibility_batches(ranges, count_, limit);
    if (vk_.caps().compact_indirect && batches) {
        // Split long material runs across workgroups. Each range writes only its own
        // commands and count. Submit in the same order to preserve depth ties.
        packed.reserve(chunks.size() + batches);
        packed.assign(chunks.begin(), chunks.end());
        group_for_first_.resize(count_);
        unsigned largest = 0;
        for (auto range : ranges) {
            largest = std::max(largest, range.y);
            while (range.y) {
                const unsigned size = std::min(range.y, limit);
                group_for_first_[range.x] = groups_++;
                VisibilityChunk header{};
                header.draw = {range.x, size, 0, 0};
                packed.push_back(header);
                range.x += size;
                range.y -= size;
            }
        }
        log::debug("zone dispatch: {} materials, {} max chunks, {} batches", ranges.size(), largest, groups_);
        chunks = packed;
    }
    list_size_ = static_cast<unsigned>(chunks.size());
    VkDevice d = vk_.device();
    constexpr unsigned frames = VkContext::kFramesInFlight;
    VkDescriptorSetLayoutBinding bindings[kBindings]{};
    for (unsigned i = 0; i < kBindings; ++i)
        bindings[i] = {i, i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                       1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = kBindings;
    si.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &si, nullptr, &set_layout_), set_layout_, "visibility set");
    const VkDescriptorPoolSize sizes[] = {{bindings[0].descriptorType, frames}, {bindings[1].descriptorType, (kBindings - 1) * frames}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = frames;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "visibility pool");
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = li.pushConstantRangeCount = 1;
    li.pSetLayouts = &set_layout_;
    li.pPushConstantRanges = &range;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "visibility layout");
    PipelineShader shader(d, shaders / "zone_visibility.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                shader, "main", nullptr};
    ci.layout = layout_;
    check_created(make_pipeline(d, vk_.pipeline_cache(), ci, &pipeline_, "zone visibility"), pipeline_, "visibility");
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &set_layout_;
    for (auto& s : slots_) {
        vk_check(vkAllocateDescriptorSets(d, &alloc, &s.set), "visibility descriptors");
        // The main list and the late one.
        s.commands = storage(vk_.allocator(), 2 * chunks.size() * sizeof(VkDrawIndexedIndirectCommand),
                             VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        void *early = nullptr, *seen = nullptr;
        s.early = storage(vk_.allocator(), bit_words() * sizeof(std::uint32_t), 0, &early);
        s.seen = storage(vk_.allocator(), bit_words() * sizeof(std::uint32_t), 0, &seen);
        s.mapped_early = static_cast<std::uint32_t*>(early);
        s.mapped_seen = static_cast<std::uint32_t*>(seen);
        s.counts = storage(vk_.allocator(), sizeof(VisibilityCounts), 0, &s.mapped);
        void* levels = nullptr;
        s.levels = storage(vk_.allocator(), std::max<std::size_t>(cells, 1) * sizeof(std::uint32_t), 0, &levels);
        s.mapped_levels = static_cast<std::uint32_t*>(levels);
        std::memset(s.mapped_levels, 0, static_cast<std::size_t>(s.levels.size));
    }
    UploadBatch upload(vk_);
    chunks_ = upload.buffer(std::as_bytes(chunks), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    upload.submit();
}

VisibilityResult ZoneVisibility::collect(const FrameInfo& frame) {
    auto& s = slots_[frame.frame_slot];
    // The frame fence already covered this slot. Never wait for this frame's counts.
    if (!s.written) return s.last;
    auto a = vk_.allocator();
    vk_check(vmaInvalidateAllocation(a, s.counts.allocation, 0, VK_WHOLE_SIZE), "visibility counters");
    std::memcpy(&s.last.counts, s.mapped, sizeof(s.last.counts));
    s.last.sent = s.sent;
    s.last.frame = s.frame;
    vk_check(vmaInvalidateAllocation(a, s.seen.allocation, 0, VK_WHOLE_SIZE), "visibility seen bits");
    seen_.assign(s.mapped_seen, s.mapped_seen + bit_words());
    s.written = false;
    return s.last;
}

VisibilityResult ZoneVisibility::dispatch(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& vp,
                                          glm::vec3 eye, float scale, unsigned flags, std::uint64_t sent,
                                          std::uint64_t stamp, std::span<const std::uint8_t> levels,
                                          std::span<const std::uint32_t> early) {
    const VisibilityResult last = collect(frame);
    auto& s = slots_[frame.frame_slot];
    auto a = vk_.allocator();
    for (std::size_t i = 0; i < bit_words(); ++i) s.mapped_early[i] = i < early.size() ? early[i] : 0u;
    vk_check(vmaFlushAllocation(a, s.early.allocation, 0, VK_WHOLE_SIZE), "early blocks");
    std::memset(s.mapped_seen, 0, bit_words() * sizeof(std::uint32_t));
    vk_check(vmaFlushAllocation(a, s.seen.allocation, 0, VK_WHOLE_SIZE), "reset visibility seen bits");
    std::memset(s.mapped, 0, sizeof(last.counts));
    s.sent = sent;
    s.frame = stamp;
    vk_check(vmaFlushAllocation(a, s.counts.allocation, 0, VK_WHOLE_SIZE), "reset visibility counters");
    s.written = true;
    // Written before the submit, so the queue sees it without a barrier. A block not named stays at level 0.
    for (std::size_t i = 0; i < cells_; ++i) s.mapped_levels[i] = i < levels.size() ? levels[i] : 0u;
    vk_check(vmaFlushAllocation(a, s.levels.allocation, 0, VK_WHOLE_SIZE), "ground levels");
    const auto w = frame.extent.width, h = frame.extent.height;
    const auto x = (w + 7) / 8, y = (h + 7) / 8;
    const auto cx = (x + 7) / 8, cy = (y + 7) / 8;
    const auto bytes = sizeof(float) * (x * y + cx * cy);
    if (s.tiles.size < bytes) {
        s.tiles.destroy(a);
        s.tiles = storage(a, bytes, 0);
    }
    VkDescriptorBufferInfo buffers[] = {{chunks_.buffer, 0, chunks_.size}, {s.tiles.buffer, 0, bytes},
                                        {s.commands.buffer, 0, s.commands.size}, {s.counts.buffer, 0, s.counts.size},
                                        {s.levels.buffer, 0, s.levels.size}, {s.early.buffer, 0, s.early.size},
                                        {s.seen.buffer, 0, s.seen.size}};
    VkWriteDescriptorSet writes[kBindings]{};
    for (unsigned i = 0; i < kBindings; ++i) {
        auto& write = writes[i];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = s.set;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if (i) write.pBufferInfo = &buffers[i - 1];
        else write.pImageInfo = &depth;
    }
    vkUpdateDescriptorSets(vk_.device(), kBindings, writes, 0, nullptr);
    const auto cmd = frame.cmd;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &s.set, 0, nullptr);
    // kLate in the shader.
    constexpr unsigned kLate = 4u;
    Push pc{vp, glm::vec4(eye, scale), {w, h, x, y}, {0, count_, flags | (early.empty() ? 0u : kLate), groups_}};
    auto run = [&](unsigned pass, unsigned gx, unsigned gy) {
        pc.pass.x = pass;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cmd, gx, gy, 1);
    };
    vk_.gpu_mark(frame, "visibility setup");
    vk_.gpu_pass(frame, "visibility reduction");
    run(0, x, y);
    dependency(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    run(1, cx, cy);
    dependency(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    vk_.gpu_mark(frame, "visibility reduction");
    vk_.gpu_pass(frame, "visibility selection");
    run(2, groups_ ? groups_ : (count_ + 63) / 64, 1);
    dependency(cmd, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
               VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_HOST_READ_BIT);
    vk_.gpu_mark(frame, "visibility selection");
    return last;
}

unsigned ZoneVisibility::draw_list(const FrameInfo& frame, unsigned base, unsigned first,
                                   unsigned count) const {
    unsigned calls = 0;
    constexpr unsigned stride = sizeof(VkDrawIndexedIndirectCommand);
    const auto buffer = slots_[frame.frame_slot].commands.buffer;
    const unsigned limit = groups_ ? visibility_batch_limit(vk_.caps().indirect_count) : vk_.caps().indirect_count;
    while (count) {
        const unsigned n = std::min(count, limit);
        if (groups_) {
            const auto offset = VkDeviceSize{base + count_ + group_for_first_[first]} * stride;
            vkCmdDrawIndexedIndirectCount(frame.cmd, buffer, VkDeviceSize{base + first} * stride, buffer, offset,
                                          n, stride);
        } else {
            vkCmdDrawIndexedIndirect(frame.cmd, buffer, VkDeviceSize{base + first} * stride, n, stride);
        }
        first += n;
        count -= n;
        ++calls;
    }
    return calls;
}

unsigned ZoneVisibility::draw(const FrameInfo& frame, unsigned first, unsigned count) const {
    return draw_list(frame, 0, first, count);
}

unsigned ZoneVisibility::draw_late(const FrameInfo& frame, unsigned first, unsigned count) const {
    return draw_list(frame, list_size_, first, count);
}

} // namespace hailstone::render
