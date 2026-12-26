#include "render/metal/native.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <memory>
#include <string_view>

#include "core/env.h"
#include "metal_shaders.h"

namespace hailstone::render::metal {

struct Resource {
    id<MTLTexture> texture = nil;
    id<MTLSamplerState> sampler = nil;
    id<MTLBuffer> buffer = nil;
    NSUInteger offset = 0;
    std::uint32_t bytes = 0;
};

struct Binding {
    VkDescriptorType type{};
    bool immutable_sampler = false;
    std::vector<Resource> slots;
    // The only indirect resources are the scene's arrays of combined
    // texture/sampler pairs. All other slots bind directly on the encoder.
    id<MTLBuffer> arguments = nil;
    std::vector<__unsafe_unretained id<MTLResource>> resident;
    std::uint64_t resident_encoder = 0;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    id residency = nil; // MTLResidencySet on macOS 15
    std::shared_ptr<std::atomic<bool>> uploaded;
    __weak id<MTLCommandBuffer> resident_commands = nil;
#endif
};

struct LayoutBinding {
    std::uint32_t binding, count;
    VkDescriptorType type;
    std::vector<id<MTLSamplerState>> immutable;
};

} // namespace hailstone::render::metal

struct VkDescriptorSetLayout_T {
    std::vector<hailstone::render::metal::LayoutBinding> entries;
};

struct VkDescriptorSet_T {
    std::unordered_map<std::uint32_t, hailstone::render::metal::Binding> bindings;
    std::uint64_t revision = 1;
    bool dynamic = false;
};

struct VkDescriptorPool_T {
    std::uint32_t capacity;
    std::unordered_map<VkDescriptorSet, std::unique_ptr<VkDescriptorSet_T>> sets;
};

namespace hailstone::render::metal {
namespace {

VkResult layout(VkDevice, const VkDescriptorSetLayoutCreateInfo* info, const VkAllocationCallbacks*,
                VkDescriptorSetLayout* out) {
    auto result = std::make_unique<VkDescriptorSetLayout_T>();
    for (std::uint32_t i = 0; i < info->bindingCount; ++i) {
        const auto& b = info->pBindings[i];
        auto& entry = result->entries.emplace_back(LayoutBinding{b.binding, b.descriptorCount, b.descriptorType, {}});
        if (b.pImmutableSamplers)
            for (std::uint32_t j = 0; j < b.descriptorCount; ++j)
                entry.immutable.push_back(b.pImmutableSamplers[j]->sampler);
    }
    *out = result.release();
    return VK_SUCCESS;
}

VkResult allocate(VkDevice, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* out) {
    auto& pool = *info->descriptorPool;
    if (info->descriptorSetCount > pool.capacity - pool.sets.size()) return VK_ERROR_OUT_OF_POOL_MEMORY;
    for (std::uint32_t i = 0; i < info->descriptorSetCount; ++i) {
        auto set = std::make_unique<VkDescriptorSet_T>();
        for (const auto& entry : info->pSetLayouts[i]->entries) {
            Binding& b = set->bindings[entry.binding];
            b.type = entry.type;
            b.immutable_sampler = !entry.immutable.empty();
            set->dynamic |= entry.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            // Texture arrays can be partly populated. Grow only as the
            // actor or zone actually writes descriptors.
            b.slots.resize(b.immutable_sampler ? entry.count : std::min(entry.count, 1u));
            for (std::size_t j = 0; j < entry.immutable.size(); ++j) b.slots[j].sampler = entry.immutable[j];
        }
        out[i] = set.get();
        pool.sets.emplace(out[i], std::move(set));
    }
    return VK_SUCCESS;
}

constexpr bool is_buffer(VkDescriptorType type) {
    return type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
           type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
}

void update(VkDevice, std::uint32_t count, const VkWriteDescriptorSet* writes, std::uint32_t copies,
            const VkCopyDescriptorSet* copy) {
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& w = writes[i];
        ++w.dstSet->revision;
        Binding& b = w.dstSet->bindings.at(w.dstBinding);
        const auto end = w.dstArrayElement + w.descriptorCount;
        if (end > b.slots.size()) b.slots.resize(end);
        for (std::uint32_t j = 0; j < w.descriptorCount; ++j) {
            auto& slot = b.slots[w.dstArrayElement + j];
            if (is_buffer(b.type)) {
                const auto& src = w.pBufferInfo[j];
                slot.buffer = src.buffer->buffer;
                slot.offset = src.offset;
                slot.bytes = static_cast<std::uint32_t>(std::min<VkDeviceSize>(
                    std::min<VkDeviceSize>(src.range, slot.buffer.length - src.offset), UINT32_MAX));
            } else {
                const auto& src = w.pImageInfo[j];
                if (b.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                    id<MTLTexture> texture = src.imageView ? src.imageView->texture : nil;
                    if (slot.texture != texture) b.arguments = nil;
                    slot.texture = texture;
                }
                if (!b.immutable_sampler && (b.type == VK_DESCRIPTOR_TYPE_SAMPLER ||
                                             b.type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) {
                    id<MTLSamplerState> sampler = src.sampler ? src.sampler->sampler : nil;
                    if (slot.sampler != sampler) b.arguments = nil;
                    slot.sampler = sampler;
                }
            }
        }
    }
    for (std::uint32_t i = 0; i < copies; ++i) {
        const auto& c = copy[i];
        ++c.dstSet->revision;
        auto& dst = c.dstSet->bindings.at(c.dstBinding);
        const auto& src = c.srcSet->bindings.at(c.srcBinding);
        if (c.dstArrayElement + c.descriptorCount > dst.slots.size())
            dst.slots.resize(c.dstArrayElement + c.descriptorCount);
        for (std::uint32_t j = 0; j < c.descriptorCount; ++j) {
            const auto from = c.srcArrayElement + j;
            auto& slot = dst.slots[c.dstArrayElement + j];
            auto sampler = slot.sampler;
            slot = from < src.slots.size() ? src.slots[from] : Resource{};
            if (dst.immutable_sampler) slot.sampler = sampler;
        }
        dst.arguments = nil;
    }
}

// Immutable material textures only. Unlike useResources, a residency set alone doesn't
// track hazards. Keep declaring reads through the first completed use (uploads and mip
// generation), for mutable images and whenever an argument buffer changes.
void prepare_residency(Binding& binding, Bindings::State& state) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    if (@available(macOS 15.0, *)) {
        binding.residency = nil;
        binding.uploaded.reset();
        binding.resident_commands = nil;
        static const bool enabled = [] {
            const char* value = core::env("METAL_RESIDENCY");
            return value && std::string_view(value) == "1";
        }();
        if (!enabled || binding.resident.size() < 64 || !state.commands) return;
        for (const auto& slot : binding.slots)
            if (slot.texture.usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)) return;
        auto descriptor = [MTLResidencySetDescriptor new];
        descriptor.initialCapacity = binding.resident.size();
        id<MTLResidencySet> set = [state.commands.device newResidencySetWithDescriptor:descriptor error:nullptr];
        if (!set) return;
        for (auto texture : binding.resident) [set addAllocation:texture];
        [set commit];
        binding.residency = set;
        auto ready = std::make_shared<std::atomic<bool>>(false);
        binding.uploaded = ready;
        [state.commands addCompletedHandler:^(id<MTLCommandBuffer> cb) {
            if (cb.status == MTLCommandBufferStatusCompleted) ready->store(true, std::memory_order_release);
        }];
    }
#else
    (void)binding;
    (void)state;
#endif
}

bool make_resident(Binding& binding, Bindings::State& state) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    if (@available(macOS 15.0, *)) {
        if (!binding.residency || !binding.uploaded->load(std::memory_order_acquire)) return false;
        if (binding.resident_commands == state.commands) return true;
        if (state.residency_sets >= 16) return false; // leave half the command buffer's limit free for MetalFX
        [state.commands useResidencySet:binding.residency];
        binding.resident_commands = state.commands;
        ++state.residency_sets;
        return true;
    }
#else
    (void)binding;
    (void)state;
#endif
    return false;
}

void texture_array(id<MTLRenderCommandEncoder> encoder, Binding& binding, const ShaderBinding& layout,
                   Bindings::State& state) {
    if (!binding.arguments) {
        // Tier 2, MSL 3: each array element is one MTLResourceID. Replace
        // the entire buffer on change so earlier submissions keep their copy.
        auto data = [encoder.device newBufferWithLength:(layout.sampler + layout.count) * sizeof(MTLResourceID)
                                                options:MTLResourceStorageModeShared];
        if (!data) throw std::runtime_error("Metal texture array allocation failed");
        auto* ids = static_cast<MTLResourceID*>(data.contents);
        binding.resident.clear();
        binding.resident.reserve(binding.slots.size());
        // newBufferWithLength zeroes the IDs of all unwritten array elements.
        for (std::size_t i = 0; i < binding.slots.size() && i < layout.count; ++i) {
            const auto& slot = binding.slots[i];
            if (!slot.texture || !slot.sampler) continue;
            ids[layout.index + i] = slot.texture.gpuResourceID;
            ids[layout.sampler + i] = slot.sampler.gpuResourceID;
            binding.resident.push_back(slot.texture);
        }
        binding.arguments = data;
        binding.resident_encoder = 0;
        prepare_residency(binding, state);
    }
    [encoder setFragmentBuffer:binding.arguments offset:0 atIndex:0];
    // Resource residency lasts for this entire encoder, even if a different
    // pipeline or texture array is bound between two draws of this one.
    if (binding.resident_encoder != state.encoder_id && !binding.resident.empty()) {
        if (!make_resident(binding, state))
            [encoder useResources:binding.resident.data() count:binding.resident.size()
                            usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
        binding.resident_encoder = state.encoder_id;
    }
}

enum class Stage { Vertex, Fragment, Compute };

template<Stage stage, class Encoder>
void apply_stage(Encoder encoder, const ShaderInfo* shader, Bindings::State& state, Bindings::Push& push,
                 bool changed) {
    if (!shader) return;
    const auto bytes = [&](const void* data, NSUInteger length, NSUInteger index) {
        if constexpr (stage == Stage::Vertex) [encoder setVertexBytes:data length:length atIndex:index];
        else if constexpr (stage == Stage::Fragment) [encoder setFragmentBytes:data length:length atIndex:index];
        else [encoder setBytes:data length:length atIndex:index];
    };
    if ((changed || push.dirty) && shader->push != UINT32_MAX) {
        if (push.length) bytes(push.bytes.data(), push.length, shader->push);
        push.dirty = false;
    }
    if (!changed && !state.dirty) return;

    std::array<std::uint32_t, kVertexBase> sizes{};
    for (const auto& entry : shader->bindings) {
        auto* set = state.sets[entry.set];
        if (!set) continue;
        const bool dirty = changed || (state.dirty & (1u << entry.set));
        if (!dirty && shader->sizes == UINT32_MAX) continue;
        auto& binding = set->bindings.at(entry.binding);
        if (entry.argument) {
            if constexpr (stage == Stage::Fragment)
                if (dirty) texture_array(encoder, binding, entry, state);
            continue;
        }
        if (binding.slots.empty()) continue;
        for (std::uint32_t i = 0; i < entry.count; ++i) {
            // Precipitation has a fixed array of sixteen textures but only
            // writes the available ones. Its first slot is the white fallback.
            const auto& slot = i >= binding.slots.size() || (entry.count > 1 && !binding.slots[i].texture)
                             ? binding.slots.front() : binding.slots[i];
            const auto index = entry.index + i;
            if (is_buffer(binding.type)) {
                // A preview omits the scene's lamp buffer. Clear its old
                // binding as well as its length when switching to the preview.
                sizes.at(index) = slot.bytes;
                if (!dirty) continue;
                const auto offset = slot.offset + (binding.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                                        ? state.offsets[entry.set] : 0u);
                if constexpr (stage == Stage::Vertex) [encoder setVertexBuffer:slot.buffer offset:offset atIndex:index];
                else if constexpr (stage == Stage::Fragment) [encoder setFragmentBuffer:slot.buffer offset:offset atIndex:index];
                else [encoder setBuffer:slot.buffer offset:offset atIndex:index];
                continue;
            }
            if (!dirty) continue;
            if (binding.type != VK_DESCRIPTOR_TYPE_SAMPLER) {
                if constexpr (stage == Stage::Vertex) [encoder setVertexTexture:slot.texture atIndex:index];
                else if constexpr (stage == Stage::Fragment) [encoder setFragmentTexture:slot.texture atIndex:index];
                else [encoder setTexture:slot.texture atIndex:index];
            }
            if (binding.type == VK_DESCRIPTOR_TYPE_SAMPLER || entry.sampler != UINT32_MAX) {
                const auto s = binding.type == VK_DESCRIPTOR_TYPE_SAMPLER ? index : entry.sampler + i;
                if constexpr (stage == Stage::Vertex) [encoder setVertexSamplerState:slot.sampler atIndex:s];
                else if constexpr (stage == Stage::Fragment) [encoder setFragmentSamplerState:slot.sampler atIndex:s];
                else [encoder setSamplerState:slot.sampler atIndex:s];
            }
        }
    }
    if (shader->sizes != UINT32_MAX) bytes(sizes.data(), sizeof(sizes), shader->sizes);
}

} // namespace

void Bindings::invalidate() {
    static std::atomic<std::uint64_t> next{1};
    graphics.encoder_id = next.fetch_add(1, std::memory_order_relaxed);
    graphics.pipeline = compute.pipeline = nullptr;
}

void Bindings::bind(VkPipelineBindPoint point, VkPipelineLayout, std::uint32_t first, std::uint32_t count,
                    const VkDescriptorSet* sets, std::uint32_t offset_count, const std::uint32_t* offsets) {
    auto& state = point == VK_PIPELINE_BIND_POINT_GRAPHICS ? graphics : compute;
    for (std::uint32_t i = 0, at = 0; i < count; ++i) {
        const auto index = first + i;
        // Only actor views and nameplates have a dynamic UBO, one per set.
        const auto offset = sets[i]->dynamic && at < offset_count ? offsets[at++] : 0;
        if (state.sets.at(index) == sets[i] && state.revisions[index] == sets[i]->revision &&
            state.offsets[index] == offset) continue;
        state.sets[index] = sets[i];
        state.revisions[index] = sets[i]->revision;
        state.offsets[index] = offset;
        state.dirty |= 1u << index;
    }
}

void Bindings::push(VkPipelineLayout layout, VkShaderStageFlags stages, std::uint32_t offset, std::uint32_t size,
                    const void* data) {
    if (offset > layout->push_bytes || size > layout->push_bytes - offset)
        throw std::runtime_error("Metal push constant range too large");
    const auto put = [&](Push& dst) {
        std::memcpy(dst.bytes.data() + offset, data, size);
        dst.length = layout->push_bytes;
        dst.dirty = true;
    };
    if (stages & VK_SHADER_STAGE_VERTEX_BIT) put(vertex);
    if (stages & VK_SHADER_STAGE_FRAGMENT_BIT) put(fragment);
    if (stages & VK_SHADER_STAGE_COMPUTE_BIT) put(kernel);
}

void Bindings::apply(id<MTLRenderCommandEncoder> encoder, VkPipeline pipeline) {
    const bool changed = graphics.pipeline != pipeline;
    apply_stage<Stage::Vertex>(encoder, pipeline->vertex, graphics, vertex, changed);
    apply_stage<Stage::Fragment>(encoder, pipeline->fragment, graphics, fragment, changed);
    graphics.pipeline = pipeline;
    graphics.dirty = 0;
}

void Bindings::apply(id<MTLComputeCommandEncoder> encoder, VkPipeline pipeline) {
    apply_stage<Stage::Compute>(encoder, pipeline->kernel, compute, kernel, compute.pipeline != pipeline);
    compute.pipeline = pipeline;
    compute.dirty = 0;
}

id<MTLBuffer> visibility_commands(VkDescriptorSet set, std::uint32_t chunks) {
    if (!set) return nil;
    const auto item = set->bindings.find(3); // commands in zone_visibility.comp, the main and late lists
    if (item == set->bindings.end() || item->second.type != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
        item->second.slots.size() != 1) return nil;
    const auto& slot = item->second.slots.front();
    if (slot.offset || slot.bytes != 2 * chunks * sizeof(VkDrawIndexedIndirectCommand)) return nil;
    return slot.buffer;
}

void install_descriptors() {
    vkCreateDescriptorSetLayout = layout;
    vkDestroyDescriptorSetLayout = [](VkDevice, VkDescriptorSetLayout object, const VkAllocationCallbacks*) {
        delete object;
    };
    vkCreateDescriptorPool = [](VkDevice, const VkDescriptorPoolCreateInfo* info, const VkAllocationCallbacks*,
                                VkDescriptorPool* out) {
        *out = new (std::nothrow) VkDescriptorPool_T{info->maxSets, {}};
        return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    vkDestroyDescriptorPool = [](VkDevice, VkDescriptorPool object, const VkAllocationCallbacks*) { delete object; };
    vkAllocateDescriptorSets = allocate;
    vkFreeDescriptorSets = [](VkDevice, VkDescriptorPool pool, std::uint32_t count, const VkDescriptorSet* sets) {
        for (std::uint32_t i = 0; i < count; ++i) pool->sets.erase(sets[i]);
        return VK_SUCCESS;
    };
    vkUpdateDescriptorSets = update;
}

} // namespace hailstone::render::metal
