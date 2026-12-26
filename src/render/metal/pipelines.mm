#include "render/metal/native.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

#include "core/log.h"
#include "render/metal/zone_icb.h"
#include "metal_shaders.h"

using hailstone::render::metal::ShaderInfo;

struct VkShaderModule_T { const ShaderInfo* shader; };

namespace hailstone::render::metal {
namespace {

VkResult shader_module(VkDevice, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*, VkShaderModule* out) {
    // The same SPIR-V can arrive from a file or ImGui's in-memory modules.
    // Never substitute a shader when the installed bytecode differs.
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < info->codeSize / 4; ++i) {
        const auto word = info->pCode[i];
        for (unsigned shift = 0; shift < 32; shift += 8)
            hash = (hash ^ ((word >> shift) & 255u)) * 1099511628211ull;
    }
    const ShaderInfo* shader = find_shader(hash);
    if (!shader) {
        log::error("Metal shader missing for SPIR-V {:016x}. Check the installed shader directory.", hash);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *out = new (std::nothrow) VkShaderModule_T{shader};
    return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

constexpr std::uint32_t kAlphaToCoverageId = 0, kSceneSamplesId = 1; // shaders/coverage.glsl

// `single`: as the renderers specialise it for a scene of one sample. Only coverage.glsl's shaders have
// kSceneSamples; in the others the first constant means something else and stays.
id<MTLFunction> function(VkDevice device, const VkPipelineShaderStageCreateInfo& stage, bool flip = false,
                         bool single = false) {
    auto name = [NSString stringWithUTF8String:stage.module->shader->name];
    if (flip) name = [name stringByAppendingString:@"_flip"];
    // Only the shared fragment stages have specialization constants. Values
    // absent from the pipeline keep their GLSL defaults via SPIRV-Cross.
    if (stage.stage != VK_SHADER_STAGE_FRAGMENT_BIT) return [device->library newFunctionWithName:name];
    auto values = [MTLFunctionConstantValues new];
    if (const auto* spec = stage.pSpecializationInfo) {
        const std::span entries(spec->pMapEntries, spec->mapEntryCount);
        single = single && std::ranges::any_of(entries, [](const auto& e) { return e.constantID == kSceneSamplesId; });
        for (std::uint32_t i = 0; i < spec->mapEntryCount; ++i) {
            const auto& entry = spec->pMapEntries[i];
            std::int32_t word = 0;
            if (entry.size != sizeof(word) || entry.offset + entry.size > spec->dataSize) return nil;
            std::memcpy(&word, static_cast<const std::byte*>(spec->pData) + entry.offset, sizeof(word));
            if (single && entry.constantID == kSceneSamplesId) word = 1;
            if (single && entry.constantID == kAlphaToCoverageId) word = 0;
            // Metal refuses a value of another type than the shader's own, and an ID means something else in each.
            if (entry.constantID < 32 && (stage.module->shader->ints >> entry.constantID & 1u)) {
                [values setConstantValue:&word type:MTLDataTypeInt atIndex:entry.constantID];
            } else {
                const bool value = word != 0;
                [values setConstantValue:&value type:MTLDataTypeBool atIndex:entry.constantID];
            }
        }
    }
    NSError* error = nil;
    auto fn = [device->library newFunctionWithName:name constantValues:values error:&error];
    if (!fn) log::error("Metal {}: {}", name.UTF8String, error.localizedDescription.UTF8String);
    return fn;
}

MTLVertexFormat attribute(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R32_SFLOAT: return MTLVertexFormatFloat;
    case VK_FORMAT_R32G32_SFLOAT: return MTLVertexFormatFloat2;
    case VK_FORMAT_R32G32B32_SFLOAT: return MTLVertexFormatFloat3;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return MTLVertexFormatFloat4;
    case VK_FORMAT_R32_UINT: return MTLVertexFormatUInt;
    case VK_FORMAT_R32G32_UINT: return MTLVertexFormatUInt2;
    case VK_FORMAT_R16G16B16A16_UINT: return MTLVertexFormatUShort4;
    case VK_FORMAT_R16G16_SNORM: return MTLVertexFormatShort2Normalized;
    case VK_FORMAT_R8G8B8A8_UNORM: return MTLVertexFormatUChar4Normalized;
    case VK_FORMAT_R8G8B8A8_SNORM: return MTLVertexFormatChar4Normalized;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return MTLVertexFormatUInt1010102Normalized;
    default: return MTLVertexFormatInvalid;
    }
}

MTLVertexDescriptor* vertex_layout(const VkPipelineVertexInputStateCreateInfo& info) {
    auto desc = [MTLVertexDescriptor vertexDescriptor];
    for (std::uint32_t i = 0; i < info.vertexBindingDescriptionCount; ++i) {
        const auto& binding = info.pVertexBindingDescriptions[i];
        auto src = desc.layouts[kVertexBase + binding.binding];
        src.stride = binding.stride;
        src.stepFunction = binding.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? MTLVertexStepFunctionPerInstance
                                                                             : MTLVertexStepFunctionPerVertex;
        src.stepRate = 1;
    }
    for (std::uint32_t i = 0; i < info.vertexAttributeDescriptionCount; ++i) {
        const auto& a = info.pVertexAttributeDescriptions[i];
        auto dst = desc.attributes[a.location];
        dst.format = attribute(a.format);
        dst.offset = a.offset;
        dst.bufferIndex = kVertexBase + a.binding;
    }
    return desc;
}

MTLBlendFactor factor(VkBlendFactor f) {
    switch (f) {
    case VK_BLEND_FACTOR_ONE: return MTLBlendFactorOne;
    case VK_BLEND_FACTOR_DST_COLOR: return MTLBlendFactorDestinationColor;
    case VK_BLEND_FACTOR_SRC_ALPHA: return MTLBlendFactorSourceAlpha;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return MTLBlendFactorOneMinusSourceAlpha;
    default: return MTLBlendFactorZero;
    }
}

void blend(MTLRenderPipelineColorAttachmentDescriptor* dst, const VkPipelineColorBlendAttachmentState& src) {
    MTLColorWriteMask mask = MTLColorWriteMaskNone;
    if (src.colorWriteMask & VK_COLOR_COMPONENT_R_BIT) mask |= MTLColorWriteMaskRed;
    if (src.colorWriteMask & VK_COLOR_COMPONENT_G_BIT) mask |= MTLColorWriteMaskGreen;
    if (src.colorWriteMask & VK_COLOR_COMPONENT_B_BIT) mask |= MTLColorWriteMaskBlue;
    if (src.colorWriteMask & VK_COLOR_COMPONENT_A_BIT) mask |= MTLColorWriteMaskAlpha;
    dst.writeMask = mask;
    dst.blendingEnabled = src.blendEnable != 0;
    dst.sourceRGBBlendFactor = factor(src.srcColorBlendFactor);
    dst.destinationRGBBlendFactor = factor(src.dstColorBlendFactor);
    dst.sourceAlphaBlendFactor = factor(src.srcAlphaBlendFactor);
    dst.destinationAlphaBlendFactor = factor(src.dstAlphaBlendFactor);
    dst.rgbBlendOperation = src.colorBlendOp == VK_BLEND_OP_MAX ? MTLBlendOperationMax : MTLBlendOperationAdd;
    dst.alphaBlendOperation = src.alphaBlendOp == VK_BLEND_OP_MAX ? MTLBlendOperationMax : MTLBlendOperationAdd;
}

// Asks for one of the pipeline's states without waiting for it (pipeline_state does).
void start_state(VkDevice device, VkPipeline_T& pipeline, MTLRenderPipelineDescriptor* desc, bool single, bool flip) {
    auto& late = pipeline.late[state_index(single, flip)];
    late = std::make_shared<LateState>();
    desc.vertexFunction = pipeline.functions[flip];
    device->pipelines->render_later(desc, pipeline.vertex->name, late);
}

VkResult graphics(VkDevice device, const VkGraphicsPipelineCreateInfo& info, VkPipeline* out) {
    @autoreleasepool {
        auto pipeline = std::make_unique<VkPipeline_T>();
        auto desc = [MTLRenderPipelineDescriptor new];
        const VkPipelineShaderStageCreateInfo* vertex = nullptr;
        const VkPipelineShaderStageCreateInfo* fragment = nullptr;
        for (std::uint32_t i = 0; i < info.stageCount; ++i) {
            const auto& stage = info.pStages[i];
            if (stage.stage == VK_SHADER_STAGE_VERTEX_BIT) {
                vertex = &stage;
                pipeline->vertex = stage.module->shader;
            } else if (stage.stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
                fragment = &stage;
                pipeline->fragment = stage.module->shader;
                desc.fragmentFunction = function(device, stage);
                if (!desc.fragmentFunction) return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        auto* ext = static_cast<const VkBaseInStructure*>(info.pNext);
        while (ext && ext->sType != VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) ext = ext->pNext;
        if (!ext || !vertex) return VK_ERROR_INITIALIZATION_FAILED;
        const auto& target = *reinterpret_cast<const VkPipelineRenderingCreateInfo*>(ext);
        if (info.pVertexInputState && info.pVertexInputState->vertexAttributeDescriptionCount)
            desc.vertexDescriptor = vertex_layout(*info.pVertexInputState);
        bool blends = false, writes_depth = false;
        for (std::uint32_t i = 0; i < target.colorAttachmentCount; ++i) {
            auto dst = desc.colorAttachments[i];
            dst.pixelFormat = pixel_format(target.pColorAttachmentFormats[i]);
            if (info.pColorBlendState && i < info.pColorBlendState->attachmentCount)
                blend(dst, info.pColorBlendState->pAttachments[i]);
            blends |= dst.blendingEnabled;
        }
        if (info.pMultisampleState) {
            desc.rasterSampleCount = info.pMultisampleState->rasterizationSamples;
            desc.alphaToCoverageEnabled = info.pMultisampleState->alphaToCoverageEnable != 0;
        }
        const auto& raster = *info.pRasterizationState;
        pipeline->cull = raster.cullMode == VK_CULL_MODE_BACK_BIT ? MTLCullModeBack
                       : raster.cullMode == VK_CULL_MODE_FRONT_BIT ? MTLCullModeFront : MTLCullModeNone;
        pipeline->winding = raster.frontFace == VK_FRONT_FACE_CLOCKWISE ? MTLWindingClockwise
                                                                         : MTLWindingCounterClockwise;
        pipeline->bias = raster.depthBiasEnable != 0;
        if (info.pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST)
            pipeline->primitive = MTLPrimitiveTypeLine;
        // Metal asks for it where the vertex function picks the layer (the lamps' shadow cubes).
        desc.inputPrimitiveTopology = pipeline->primitive == MTLPrimitiveTypeLine ? MTLPrimitiveTopologyClassLine
                                                                                  : MTLPrimitiveTopologyClassTriangle;
        if (const auto* dynamic = info.pDynamicState) {
            for (std::uint32_t i = 0; i < dynamic->dynamicStateCount; ++i) {
                const auto state = dynamic->pDynamicStates[i];
                pipeline->dynamic_compare |= state == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
                pipeline->dynamic_winding |= state == VK_DYNAMIC_STATE_FRONT_FACE;
                pipeline->dynamic_cull |= state == VK_DYNAMIC_STATE_CULL_MODE;
            }
        }
        if (target.depthAttachmentFormat != VK_FORMAT_UNDEFINED) {
            desc.depthAttachmentPixelFormat = pixel_format(target.depthAttachmentFormat);
            const auto* depth = info.pDepthStencilState;
            const bool test = depth && depth->depthTestEnable;
            pipeline->compare = test ? depth->depthCompareOp : VK_COMPARE_OP_ALWAYS;
            auto state = [MTLDepthStencilDescriptor new];
            writes_depth = test && depth->depthWriteEnable;
            state.depthWriteEnabled = writes_depth;
            for (int op = 0; op < 8; ++op) {
                if (!pipeline->dynamic_compare && op != static_cast<int>(pipeline->compare)) continue;
                // Both APIs order the comparisons from Never through Always.
                state.depthCompareFunction = static_cast<MTLCompareFunction>(op);
                pipeline->depths[op] = [device->gpu newDepthStencilStateWithDescriptor:state];
                if (!pipeline->depths[op]) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
        }
        for (const bool flip : {false, true}) {
            pipeline->functions[flip] = function(device, *vertex, flip);
            if (!pipeline->functions[flip]) return VK_ERROR_INITIALIZATION_FAILED;
        }
        // One state now, so that a pipeline that cannot be made is told here. The others only differ from it in the
        // vertex function or the samples: they are compiled beside whatever the caller does next.
        desc.vertexFunction = pipeline->functions[0];
        // ZoneVisibility uses only the single-sample scene with its normal (negative height) viewport.
        const bool indirect = device->zone_icb && !blends && !writes_depth && desc.rasterSampleCount == 1 &&
                              zone_icb_vertex(pipeline->vertex->name);
        if (indirect) desc.supportIndirectCommandBuffers = YES;
        auto& first = pipeline->states[state_index(false, false)];
        first = device->pipelines->render(desc, pipeline->vertex->name);
        if (!first) return VK_ERROR_INITIALIZATION_FAILED;
        if (indirect) desc.supportIndirectCommandBuffers = NO;
        start_state(device, *pipeline, desc, false, true);
        pipeline->samples = desc.rasterSampleCount;
        if (pipeline->samples > 1) {
            pipeline->single_desc = [desc copy];
            pipeline->single_desc.rasterSampleCount = 1;
            if (fragment) {
                pipeline->single_desc.fragmentFunction = function(device, *fragment, false, true);
                if (!pipeline->single_desc.fragmentFunction) return VK_ERROR_INITIALIZATION_FAILED;
            }
            // What blends or writes no depth is what the scene draws after its opaque world: asked for now, so the
            // first such draw does not wait for the compiler. The rest are made when one is drawn so, if ever.
            if (blends || !writes_depth) start_state(device, *pipeline, pipeline->single_desc, true, false);
        }
        *out = pipeline.release();
        return VK_SUCCESS;
    }
}

VkResult compute(VkDevice device, const VkComputePipelineCreateInfo& info, VkPipeline* out) {
    @autoreleasepool {
        auto fn = function(device, info.stage);
        if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
        auto pipeline = std::make_unique<VkPipeline_T>();
        pipeline->compute = device->pipelines->compute(fn, info.stage.module->shader->name);
        if (!pipeline->compute) return VK_ERROR_INITIALIZATION_FAILED;
        const auto* shader = info.stage.module->shader;
        pipeline->kernel = shader;
        pipeline->zone_selection = device->zone_icb && std::string_view(shader->name) == "hs_zone_visibility_comp";
        pipeline->group = MTLSizeMake(shader->x, shader->y, shader->z);
        *out = pipeline.release();
        return VK_SUCCESS;
    }
}

template<class Info>
VkResult create_pipelines(VkDevice device, VkPipelineCache, std::uint32_t count, const Info* infos,
                          const VkAllocationCallbacks*, VkPipeline* out) {
    for (std::uint32_t i = 0; i < count; ++i) {
        VkResult result;
        if constexpr (std::is_same_v<Info, VkComputePipelineCreateInfo>) result = compute(device, infos[i], out + i);
        else result = graphics(device, infos[i], out + i);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

} // namespace

id<MTLRenderPipelineState> pipeline_state(VkDevice device, VkPipeline pipeline, bool single, bool flip) {
    const auto index = state_index(single, flip);
    auto& state = pipeline->states[index];
    if (state) return state;
    @autoreleasepool {
        const auto from = std::chrono::steady_clock::now();
        if (!pipeline->late[index]) {
            if (!single || !pipeline->single_desc) return nil;
            start_state(device, *pipeline, pipeline->single_desc, single, flip);
        }
        const auto late = std::exchange(pipeline->late[index], nullptr);
        std::unique_lock lock(late->mutex);
        late->done.wait(lock, [&] { return late->ready; });
        state = late->state;
        const std::chrono::duration<double, std::milli> waited = std::chrono::steady_clock::now() - from;
        if (waited.count() >= 1.0)
            log::info("Metal: a frame waited {:.1f} ms for the pipeline of {} and {}", waited.count(),
                      pipeline->vertex->name, pipeline->fragment ? pipeline->fragment->name : "no pixel shader");
    }
    return state;
}

void install_pipelines() {
    vkCreateShaderModule = shader_module;
    vkDestroyShaderModule = [](VkDevice, VkShaderModule module, const VkAllocationCallbacks*) { delete module; };
    vkCreatePipelineLayout = [](VkDevice, const VkPipelineLayoutCreateInfo* info, const VkAllocationCallbacks*,
                                VkPipelineLayout* out) {
        // The shared layouts describe the entire block, including ImGui's
        // separate scale and translation writes. Round up for MSL vectors.
        std::uint32_t bytes = 0;
        for (std::uint32_t i = 0; i < info->pushConstantRangeCount; ++i) {
            const auto& range = info->pPushConstantRanges[i];
            bytes = std::max(bytes, range.offset + range.size);
        }
        if (bytes > Bindings::Push{}.bytes.size()) return VK_ERROR_FEATURE_NOT_PRESENT;
        *out = new (std::nothrow) VkPipelineLayout_T{(bytes + 15u) & ~15u};
        return *out ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    };
    vkDestroyPipelineLayout = [](VkDevice, VkPipelineLayout layout, const VkAllocationCallbacks*) { delete layout; };
    vkCreateGraphicsPipelines = create_pipelines<VkGraphicsPipelineCreateInfo>;
    vkCreateComputePipelines = create_pipelines<VkComputePipelineCreateInfo>;
    vkDestroyPipeline = [](VkDevice, VkPipeline pipeline, const VkAllocationCallbacks*) { delete pipeline; };
}

} // namespace hailstone::render::metal
