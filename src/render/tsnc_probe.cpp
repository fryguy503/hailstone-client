#include "render/tsnc_probe.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

#include "assets/tsnc_probe.h"
#include "render/gpu.h"
#include "render/gpu_timer.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"

namespace hailstone::render {
namespace {

struct ProbeResources {
    VkContext& vk;
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    VkSampler sampler{};
    std::array<Texture, 4> textures{};
    Buffer weights, output, staging;
    VkQueryPool queries{};

    ~ProbeResources() {
        vk.retire([d = vk.device(), a = vk.allocator(), pipeline = pipeline, layout = layout, pool = pool,
                   sampler = sampler, set_layout = set_layout, textures = textures, weights = weights,
                   output = output, staging = staging, queries = queries]() mutable {
            vkDestroyQueryPool(d, queries, nullptr);
            vkDestroyPipeline(d, pipeline, nullptr);
            vkDestroyPipelineLayout(d, layout, nullptr);
            vkDestroyDescriptorPool(d, pool, nullptr);
            vkDestroyDescriptorSetLayout(d, set_layout, nullptr);
            vkDestroySampler(d, sampler, nullptr);
            for (auto& texture : textures) texture.destroy(d, a);
            weights.destroy(a);
            output.destroy(a);
            staging.destroy(a);
        });
    }
};

struct Level {
    std::uint32_t width, height, offset, mip;
    std::array<float, 4> lod{};
    std::int32_t x = 0, y = 0;
    std::uint32_t full_width = width, full_height = height;
};
static_assert(sizeof(Level) == 48);

std::vector<Level> levels_for(std::span<const assets::Image> images) {
    const auto& base = images.front();
    if (!base.width || !base.height || base.width > 4096 || base.height > 4096 || base.mips.empty() ||
        base.mips.size() > static_cast<unsigned>(std::bit_width(std::max(base.width, base.height))))
        throw std::invalid_argument("Invalid probe dimensions");
    for (const auto& image : images) {
        if (image.mips.empty() || (images.size() == 3 &&
            (image.width != base.width || image.height != base.height || image.mips.size() != base.mips.size() ||
             image.format != assets::PixelFormat::BC7)))
            throw std::invalid_argument("Incompatible probe textures");
    }

    std::vector<Level> levels;
    unsigned offset = 0;
    for (unsigned m = 0; m < base.mips.size(); ++m) {
        Level level{std::max(1u, base.width >> m), std::max(1u, base.height >> m), offset, m};
        // Intel's decoder divides by the number of output levels, including the base.
        const float fraction = static_cast<float>(m) / static_cast<float>(base.mips.size());
        for (std::size_t i = 0; i < images.size(); ++i)
            level.lod[i] = fraction * static_cast<float>(images[i].mips.size() - 1);
        levels.push_back(level);
        offset += level.width * level.height;
    }
    return levels;
}

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 src, VkAccessFlags2 writes,
             VkPipelineStageFlags2 dst, VkAccessFlags2 access) {
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = src;
    memory.srcAccessMask = writes;
    memory.dstStageMask = dst;
    memory.dstAccessMask = access;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(cmd, &dep);
}

ProbeDecode run(VkContext& vk, const std::filesystem::path& shaders, std::span<const assets::Image> sources,
                std::span<const float> model, bool benchmark, TsncSamples* grid = nullptr,
                std::span<const VirtualPage> pages = {}) {
    const std::uint32_t mode = grid ? 0u : model.empty() ? 2u : 1u;
    auto levels = grid ? std::vector<Level>{{8, 8, 0, 0}} : levels_for(sources);
    if (!pages.empty()) {
        if (pages.size() > 128) throw std::invalid_argument("Page cache capacity exceeded");
        std::vector<Level> batch;
        for (auto page : pages) {
            if (page.mip >= levels.size()) throw std::invalid_argument("Invalid page mip");
            auto l = levels[page.mip];
            if (page.x > (l.width - 1) / 128 || page.y > (l.height - 1) / 128)
                throw std::invalid_argument("Page outside material");
            l.x = static_cast<std::int32_t>(page.x * 128) - 1;
            l.y = static_cast<std::int32_t>(page.y * 128) - 1;
            l.width = l.height = 130;
            l.offset = static_cast<unsigned>(batch.size()) * 130 * 130;
            batch.push_back(l);
        }
        levels.swap(batch);
    }
    const auto& last = levels.back();
    // Three independent descriptor ranges keep even a 4K chain below Vulkan's 128 MiB minimum per range.
    const VkDeviceSize bytes = grid ? sizeof(TsncSamples) : 4ull * (last.offset + last.width * last.height);
    const VkDeviceSize stride = (bytes + 255) & ~VkDeviceSize{255};
    ProbeDecode result;
    ProbeResources res{vk};
    const auto d = vk.device();
    constexpr auto compute = VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr auto sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, sampled, 4, compute, nullptr}, {1, storage, 1, compute, nullptr}, {2, storage, 3, compute, nullptr}};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = 3;
    si.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &si, nullptr, &res.set_layout), res.set_layout, "TSNC set layout");
    const VkDescriptorPoolSize sizes[] = {{sampled, 4}, {storage, 4}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &res.pool), res.pool, "TSNC pool");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = res.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &res.set_layout;
    VkDescriptorSet set{};
    vk_check(vkAllocateDescriptorSets(d, &ai, &set), "TSNC descriptors");
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkPushConstantRange range{compute, 0, sizeof(Level)};
    li.pPushConstantRanges = &range;
    li.pushConstantRangeCount = 1;
    li.setLayoutCount = 1;
    li.pSetLayouts = &res.set_layout;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &res.layout), res.layout, "TSNC layout");
    PipelineShader shader(d, shaders / "tsnc_probe.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, compute, shader, "main", nullptr};
    const VkSpecializationMapEntry entry{0, 0, sizeof(mode)};
    const VkSpecializationInfo spec{1, &entry, sizeof(mode), &mode};
    ci.stage.pSpecializationInfo = &spec;
    ci.layout = res.layout;
    check_created(make_pipeline(d, vk.pipeline_cache(), ci, &res.pipeline, "TSNC probe"), res.pipeline, "TSNC pipeline");

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU = sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    check_created(vkCreateSampler(d, &sampler, nullptr, &res.sampler), res.sampler, "TSNC point sampler");
    const auto allocation_bytes = [&](VmaAllocation allocation) {
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(vk.allocator(), allocation, &info);
        return info.size;
    };
    UploadBatch upload(vk);
    VkDescriptorImageInfo images[4]{};
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& src = sources[i];
        auto& texture = res.textures[i];
        texture = upload.texture(src);
        if (texture.width != src.width || texture.height != src.height)
            throw std::runtime_error("Probe requires full-size textures");
        result.source_bytes += allocation_bytes(texture.allocation);
        images[i] = {res.sampler, texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    if (sources.size() == 3) images[3] = images[0];
    if (!model.empty()) {
        res.weights = upload.buffer(std::as_bytes(model), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        result.source_bytes += allocation_bytes(res.weights.allocation);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = 3 * stride;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    vk_check(vmaCreateBuffer(vk.allocator(), &bi, &alloc, &res.output.buffer, &res.output.allocation, nullptr),
             "probe output");
    result.output_bytes = allocation_bytes(res.output.allocation);
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    vk_check(vmaCreateBuffer(vk.allocator(), &bi, &alloc, &res.staging.buffer, &res.staging.allocation, &info),
             "probe staging");
    const VkDescriptorBufferInfo outputs[] = {{res.output.buffer, 0, bytes}, {res.output.buffer, stride, bytes},
                                              {res.output.buffer, 2 * stride, bytes}};
    // In the BC specialization the model is unused. Keep its binding valid without a dummy allocation.
    const auto weights = model.empty() ? outputs[0] : VkDescriptorBufferInfo{res.weights.buffer, 0, VK_WHOLE_SIZE};
    const VkWriteDescriptorSet writes[] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 4, sampled, images, nullptr, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, storage, nullptr, &weights, nullptr},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 3, storage, nullptr, outputs, nullptr}};
    vkUpdateDescriptorSets(d, 3, writes, 0, nullptr);
    upload.submit();

    unsigned valid_bits = 0;
    float period = 0;
    if (benchmark && vk.timestamp_capable()) {
        const auto physical = vk.physical_device();
        std::uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> props(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, props.data());
        valid_bits = props.at(vk.queue_family()).timestampValidBits;
        VkPhysicalDeviceProperties device{};
        vkGetPhysicalDeviceProperties(physical, &device);
        period = device.limits.timestampPeriod;
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2;
        check_created(vkCreateQueryPool(d, &qi, nullptr, &res.queries), res.queries, "probe timestamps");
    }
    std::array<double, 9> times{};
    const auto runs = res.queries ? times.size() + 1 : 1;
    for (std::size_t run_index = 0; run_index < runs; ++run_index) {
        vk.immediate_submit([&](VkCommandBuffer cmd) {
            constexpr auto shader_stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            constexpr auto write = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            barrier(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                    shader_stage, VK_ACCESS_2_SHADER_READ_BIT | write);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, res.pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, res.layout, 0, 1, &set, 0, nullptr);
            if (res.queries) {
                vkCmdResetQueryPool(cmd, res.queries, 0, 2);
                vkCmdWriteTimestamp2(cmd, shader_stage, res.queries, 0);
            }
            for (const auto& level : levels) {
                vkCmdPushConstants(cmd, res.layout, compute, 0, sizeof(level), &level);
                vkCmdDispatch(cmd, (level.width + 7) / 8, (level.height + 7) / 8, 1);
            }
            if (res.queries) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, res.queries, 1);
            if (run_index + 1 == runs) {
                barrier(cmd, shader_stage, write, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                const VkBufferCopy copy{0, 0, bi.size};
                vkCmdCopyBuffer(cmd, res.output.buffer, res.staging.buffer, 1, &copy);
                barrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            }
        });
        vk.check_device("TSNC probe");
        if (run_index) {
            std::uint64_t ticks[2]{};
            vk_check(vkGetQueryPoolResults(d, res.queries, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]),
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "probe times");
            times[run_index - 1] = static_cast<double>(gpu_tick_delta(ticks[0], ticks[1], valid_bits)) * period / 1e6;
        }
    }
    if (res.queries) {
        std::sort(times.begin(), times.end());
        result.median_ms = times[times.size() / 2];
    }
    vk_check(vmaInvalidateAllocation(vk.allocator(), res.staging.allocation, 0, VK_WHOLE_SIZE), "probe invalidate");
    if (grid) {
        std::memcpy(grid->data(), info.pMappedData, sizeof(*grid));
    } else {
        for (std::size_t i = 0; i < result.rgba.size(); ++i) {
            auto& image = result.rgba[i];
            image.width = levels.front().width;
            image.height = levels.front().height;
            const auto* data = static_cast<const std::byte*>(info.pMappedData) + i * stride;
            for (const auto& level : levels) {
                const auto* first = data + 4 * level.offset;
                image.mips.emplace_back(first, first + 4 * level.width * level.height);
            }
        }
    }
    return result;
}

} // namespace

TsncSamples sample_tsnc(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle) {
    TsncSamples samples{};
    run(vk, shaders, bundle.latents, bundle.model, false, &samples);
    return samples;
}

ProbeDecode decode_tsnc(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle,
                        bool benchmark) {
    return run(vk, shaders, bundle.latents, bundle.model, benchmark);
}

ProbeDecode decode_pages(VkContext& vk, const std::filesystem::path& shaders, const assets::TsncProbe& bundle,
                         std::span<const VirtualPage> pages, bool benchmark) {
    if (pages.empty()) return {};
    return run(vk, shaders, bundle.latents, bundle.model, benchmark, nullptr, pages);
}

ProbeDecode sample_bc7(VkContext& vk, const std::filesystem::path& shaders, const MaterialMaps& maps, bool benchmark) {
    return run(vk, shaders, maps, {}, benchmark);
}

} // namespace hailstone::render
