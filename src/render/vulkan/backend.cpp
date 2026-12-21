#include "render/vulkan/backend.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "assets/texture.h"
#include "platform/window_vulkan.h"
#include "render/gpu.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"
#include "render/vulkan/passes.h"

namespace hailstone::render::rhi {
namespace {

struct Geometry {
    explicit Geometry(VkContext& context) : vk(context) {}
    ~Geometry() { buffer.destroy(vk.allocator()); }

    VkContext& vk;
    render::Buffer buffer;
    // Index buffers keep their source for checking subranges and signed base vertices before recording.
    std::vector<std::uint32_t> indices;
    std::uint32_t lowest = 0, highest = 0;

    bool fits(const Draw& draw, VkDeviceSize vertices) const {
        if (draw.first_index > indices.size() || draw.index_count > indices.size() - draw.first_index)
            return false;
        const auto in_bounds = [&](std::uint32_t index) {
            const auto vertex = std::int64_t{index} + draw.vertex_offset;
            return vertex >= 0 && static_cast<VkDeviceSize>(vertex) < vertices;
        };
        if (in_bounds(lowest) && in_bounds(highest)) return true;
        const auto range = std::span(indices).subspan(draw.first_index, draw.index_count);
        return std::all_of(range.begin(), range.end(), in_bounds);
    }
};

// A released texture keeps its descriptor alive until VkContext has finished its last draw and upload.
// The pool must also survive deferred destruction during device loss.
struct TexturePool {
    static constexpr std::uint32_t kCapacity = 256;
    explicit TexturePool(VkContext& context) : vk(context) {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kCapacity};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        info.maxSets = kCapacity;
        info.poolSizeCount = 1;
        info.pPoolSizes = &size;
        vk_check(vkCreateDescriptorPool(vk.device(), &info, nullptr, &pool), "create RHI descriptor pool");
    }
    ~TexturePool() { vkDestroyDescriptorPool(vk.device(), pool, nullptr); }

    VkContext& vk;
    VkDescriptorPool pool{};
    std::uint32_t used = 0;
};

struct Image {
    explicit Image(const std::shared_ptr<TexturePool>& owner) : pool(owner) {}
    ~Image() {
        auto& vk = pool->vk;
        if (set) {
            vkFreeDescriptorSets(vk.device(), pool->pool, 1, &set);
            --pool->used;
        }
        texture.destroy(vk.device(), vk.allocator());
    }

    std::shared_ptr<TexturePool> pool;
    VkDescriptorSet set{};
    render::Texture texture;
};

template<class T> using Resources = std::unordered_map<std::uint64_t, std::shared_ptr<T>>;

struct Bindings {
    VkBuffer vertices, indices;
    VkDescriptorSet texture;
};

struct Adapter {
    explicit Adapter(const DeviceOptions& options)
        : vk(platform::VulkanWindowView(static_cast<SDL_Window*>(options.sdl_window)), options.validation != 0,
             nullptr, {}, VkContextIO{}) {}
    ~Adapter() {
        vk.wait_idle();
        textures.clear();
        buffers.clear();
        const auto destroy = [&](VkPipeline pipeline) {
            if (pipeline) vkDestroyPipeline(vk.device(), pipeline, nullptr);
        };
        for (const auto pipeline : pipelines) destroy(pipeline);
        for (const auto pipeline : hdr) destroy(pipeline);
        for (const auto pipeline : shadows) destroy(pipeline);
        destroy(post);
        if (layout) vkDestroyPipelineLayout(vk.device(), layout, nullptr);
        if (set_layout) vkDestroyDescriptorSetLayout(vk.device(), set_layout, nullptr);
        if (sampler) vkDestroySampler(vk.device(), sampler, nullptr);
        if (mipped_sampler) vkDestroySampler(vk.device(), mipped_sampler, nullptr);
    }

    Device api{};
    VkContext vk;
    Passes passes{vk};
    VkSampler sampler{};
    VkSampler mipped_sampler{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    std::array<VkPipeline, 5> pipelines{};
    std::array<VkPipeline, 4> hdr{};
    std::array<VkPipeline, 2> shadows{};
    VkPipeline post{};
    std::vector<std::shared_ptr<TexturePool>> pools;
    Resources<Geometry> buffers;
    Resources<Image> textures;
    std::uint64_t next = 1;
    std::vector<Bindings> bindings;
    std::vector<std::byte> capture;

    void initialize(const DeviceOptions& options);
    void create_pipelines(const std::filesystem::path& directory);
    Buffer buffer(BufferKind kind, const void* data, std::uint64_t bytes);
    Texture texture(std::uint32_t width, std::uint32_t height, const std::uint8_t* const* levels,
                    std::uint32_t count);
    Status submit(const Frame& frame);
    void record(const FrameInfo& target, const Frame& frame, Pass pass, VkExtent2D extent,
                std::uint32_t first, std::uint32_t end, std::span<const VkPipeline> modes) const;
    void render(const FrameInfo& target, const Frame& frame, std::uint32_t overlay);

    template<class T> std::uint64_t publish(Resources<T>& resources, const std::shared_ptr<T>& item,
                                            UploadBatch& upload) {
        // Finish all fallible ownership bookkeeping before the GPU can start reading the resource.
        const auto id = next++;
        resources.emplace(id, item);
        try {
            upload.submit();
            vk.check_device("RHI upload");
        } catch (...) {
            resources.erase(id);
            throw;
        }
        return id;
    }

    template<class T> void release(Resources<T>& resources, std::uint64_t id) noexcept {
        const auto it = resources.find(id);
        if (it == resources.end()) return;
        try {
            vk.retire([owner = it->second] { (void)owner; });
            resources.erase(it);
        } catch (...) {
            // Failed to queue retirement. The table still owns the object until device teardown.
        }
    }
};

void Adapter::initialize(const DeviceOptions& options) {
    const std::string_view path(options.shader_directory);
    const std::filesystem::path directory(std::u8string(path.begin(), path.end()));
    SceneOptions scene;
    scene.raw_output = true;
    scene.modern_lighting = false;
    scene.msaa = 1;
    scene.dither = false;
    vk.set_scene_options(scene, directory);
    vk.check_device("RHI scene");
    vk.set_vsync(options.vsync ? VkContext::Vsync::On : VkContext::Vsync::Off);
    passes.initialize();

    VkSamplerCreateInfo sampling{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampling.magFilter = sampling.minFilter = VK_FILTER_LINEAR;
    sampling.addressModeU = sampling.addressModeV = sampling.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    // UploadBatch may build additional levels for a single image. UI and other
    // single-level resources must still sample only the submitted base level.
    sampling.maxLod = 0.0f;
    check_created(vkCreateSampler(vk.device(), &sampling, nullptr, &sampler), sampler, "create RHI sampler");
    sampling.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampling.maxLod = VK_LOD_CLAMP_NONE;
    check_created(vkCreateSampler(vk.device(), &sampling, nullptr, &mipped_sampler), mipped_sampler,
                  "create RHI trilinear sampler");
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                               VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 1;
    set.pBindings = &binding;
    check_created(vkCreateDescriptorSetLayout(vk.device(), &set, nullptr, &set_layout), set_layout,
                  "create RHI descriptor layout");
    const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Draw::transform) + sizeof(Draw::light)};
    const VkDescriptorSetLayout layouts[] = {set_layout, passes.layout()};
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 2;
    info.pSetLayouts = layouts;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    check_created(vkCreatePipelineLayout(vk.device(), &info, nullptr, &layout), layout, "create RHI pipeline layout");
    create_pipelines(directory);
}

void Adapter::create_pipelines(const std::filesystem::path& directory) {
    const PipelineShader vertex(vk.device(), directory / "rhi.vert.spv");
    const PipelineShader fragment(vk.device(), directory / "rhi.frag.spv");
    const PipelineShader shadow_vertex(vk.device(), directory / "rhi_shadow.vert.spv");
    const PipelineShader shadow(vk.device(), directory / "rhi_shadow.frag.spv");
    const PipelineShader post_vertex(vk.device(), directory / "rhi_post.vert.spv");
    const PipelineShader post_fragment(vk.device(), directory / "rhi_post.frag.spv");
    // The classic and overlay pipelines can discard all HDR shader work at creation.
    VkBool32 flags[2]{}; // cutout, modern
    const VkSpecializationMapEntry entries[] = {{0, 0, sizeof(VkBool32)}, {1, sizeof(VkBool32), sizeof(VkBool32)}};
    const VkSpecializationInfo vertex_spec{1, entries + 1, sizeof(flags), flags};
    const VkSpecializationInfo spec{2, entries, sizeof(flags), flags};
    VkPipelineShaderStageCreateInfo stages[] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", &vertex_spec},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", &spec},
    };
    const VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, x)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, r)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, nx)},
    };
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 4;
    input.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = vk.scene_samples();
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState color{};
    color.colorWriteMask = 0xf;
    color.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    color.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    color.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &color;
    const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    auto rendering = vk.scene_rendering();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    const auto create = [&](VkPipeline& pipeline) {
        check_created(make_pipeline(vk.device(), vk.pipeline_cache(), info, &pipeline, "rhi"), pipeline,
                      "create RHI pipeline");
    };
    const auto geometry = [&](std::span<VkPipeline> modes, VkBool32 modern) {
        flags[1] = modern;
        for (std::size_t i = 0; i < modes.size(); ++i) {
            const auto mode = static_cast<Blend>(i);
            flags[0] = mode == Blend::Cutout ? VK_TRUE : VK_FALSE;
            depth.depthTestEnable = mode != Blend::Overlay ? VK_TRUE : VK_FALSE;
            depth.depthWriteEnable = mode == Blend::Opaque || mode == Blend::Cutout ? VK_TRUE : VK_FALSE;
            color.blendEnable = depth.depthWriteEnable ? VK_FALSE : VK_TRUE;
            color.dstColorBlendFactor = mode == Blend::Additive ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            create(modes[i]);
        }
    };
    geometry(pipelines, VK_FALSE);
    rendering.depthAttachmentFormat = Passes::kDepth;
    rendering.pColorAttachmentFormats = &Passes::kColor;
    geometry(hdr, VK_TRUE);
    rendering.colorAttachmentCount = blend.attachmentCount = 0;
    input.vertexAttributeDescriptionCount = 3;
    stages[0].module = shadow_vertex;
    stages[0].pSpecializationInfo = nullptr;
    stages[1].module = shadow;
    geometry(shadows, VK_FALSE);

    rendering = vk.scene_rendering();
    blend.attachmentCount = 1;
    color.blendEnable = VK_FALSE;
    depth.depthTestEnable = depth.depthWriteEnable = VK_FALSE;
    input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 0;
    stages[0].module = post_vertex;
    stages[1].module = post_fragment;
    stages[0].pSpecializationInfo = stages[1].pSpecializationInfo = nullptr;
    create(post);
}

Buffer Adapter::buffer(BufferKind kind, const void* data, std::uint64_t bytes) {
    const bool index = kind == BufferKind::Index;
    const auto stride = index ? sizeof(std::uint32_t) : sizeof(Vertex);
    if ((!index && kind != BufferKind::Vertex) || !data || !bytes || bytes % stride ||
        bytes > std::numeric_limits<std::size_t>::max() || bytes / stride > UINT32_MAX)
        throw std::invalid_argument("Invalid Vulkan buffer kind, data or size");
    auto item = std::make_shared<Geometry>(vk);
    const auto size = static_cast<std::size_t>(bytes);
    if (index) {
        item->indices.resize(size / stride);
        std::memcpy(item->indices.data(), data, size);
        const auto bounds = std::minmax_element(item->indices.begin(), item->indices.end());
        item->lowest = *bounds.first;
        item->highest = *bounds.second;
    }
    UploadBatch upload(vk);
    item->buffer = upload.buffer({static_cast<const std::byte*>(data), size},
                                 index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    return {publish(buffers, item, upload)};
}

Texture Adapter::texture(std::uint32_t width, std::uint32_t height, const std::uint8_t* const* levels,
                         std::uint32_t count) {
    if (!levels || !count || !width || !height || std::max(width, height) > vk.caps().max_image_2d ||
        count > static_cast<std::uint32_t>(std::bit_width(std::max(width, height))) ||
        std::uint64_t{width} * height > std::numeric_limits<std::size_t>::max() / 4)
        throw std::invalid_argument("Invalid Vulkan texture data or size");
    assets::Image source;
    source.width = width;
    source.height = height;
    source.mips.reserve(count);
    for (std::uint32_t level = 0; level < count; ++level) {
        if (!levels[level]) throw std::invalid_argument("Missing Vulkan texture mip level");
        const auto w = std::max(1u, width >> level);
        const auto h = std::max(1u, height >> level);
        auto& pixels = source.mips.emplace_back(std::size_t{w} * h * 4);
        std::memcpy(pixels.data(), levels[level], pixels.size());
    }
    auto pool = std::find_if(pools.begin(), pools.end(), [](const auto& p) { return p->used < TexturePool::kCapacity; });
    if (pool == pools.end()) {
        pools.push_back(std::make_shared<TexturePool>(vk));
        pool = pools.end() - 1;
    }
    auto item = std::make_shared<Image>(*pool);
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = item->pool->pool;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &set_layout;
    check_created(vkAllocateDescriptorSets(vk.device(), &info, &item->set), item->set, "allocate RHI texture set");
    ++item->pool->used;
    UploadBatch upload(vk);
    item->texture = upload.texture(source, TextureUse::Data);
    if (item->texture.width != width || item->texture.height != height)
        throw std::runtime_error("Vulkan texture exceeds the supported image size");
    const VkDescriptorImageInfo image{count > 1 ? mipped_sampler : sampler, item->texture.view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = item->set;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.descriptorCount = 1;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(vk.device(), 1, &write, 0, nullptr);
    return {publish(textures, item, upload)};
}

void Adapter::record(const FrameInfo& target, const Frame& frame, Pass pass, VkExtent2D extent,
                     std::uint32_t first, std::uint32_t end, std::span<const VkPipeline> modes) const {
    if (first == end) return;
    passes.bind(target, layout, pass);
    VkPipeline bound{};
    VkRect2D previous_scissor{};
    Bindings previous{};
    for (std::uint32_t i = first; i < end; ++i) {
        const auto& draw = frame.draws[i];
        VkRect2D scissor{{0, 0}, extent};
        if (draw.width && draw.height) {
            // Clip coordinates are pixels of this pass's target, including shadows and reflections.
            if (draw.x >= extent.width || draw.y >= extent.height) continue;
            scissor.offset = {static_cast<std::int32_t>(draw.x), static_cast<std::int32_t>(draw.y)};
            scissor.extent = {std::min(draw.width, extent.width - draw.x),
                              std::min(draw.height, extent.height - draw.y)};
        }
        const auto pipeline = modes[static_cast<std::size_t>(draw.blend)];
        if (pipeline != bound) {
            vkCmdBindPipeline(target.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        const auto& current = bindings[i];
        if (previous.vertices != current.vertices) {
            constexpr VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(target.cmd, 0, 1, &current.vertices, &offset);
        }
        if (previous.indices != current.indices)
            vkCmdBindIndexBuffer(target.cmd, current.indices, 0, VK_INDEX_TYPE_UINT32);
        if (previous.texture != current.texture)
            vkCmdBindDescriptorSets(target.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &current.texture, 0, nullptr);
        previous = current;
        if (previous_scissor.offset.x != scissor.offset.x || previous_scissor.offset.y != scissor.offset.y ||
            previous_scissor.extent.width != scissor.extent.width || previous_scissor.extent.height != scissor.extent.height) {
            vkCmdSetScissor(target.cmd, 0, 1, &scissor);
            previous_scissor = scissor;
        }
        static_assert(offsetof(Draw, light) == offsetof(Draw, transform) + sizeof(Draw::transform));
        const auto* data = std::as_bytes(std::span(&draw, 1)).data() + offsetof(Draw, transform);
        vkCmdPushConstants(target.cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(draw.transform) + sizeof(draw.light), data);
        vkCmdDrawIndexed(target.cmd, draw.index_count, 1, draw.first_index, draw.vertex_offset, 0);
    }
}

void Adapter::render(const FrameInfo& target, const Frame& frame, std::uint32_t overlay) {
    const glm::vec4 clear{frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]};
    if (!frame.effects) {
        vk.begin_scene(target, clear);
        // VkContext normally clears for reverse Z. The module's clip coordinates use forward Z.
        VkClearAttachment depth{};
        depth.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        depth.clearValue.depthStencil = {1.0f, 0};
        const VkClearRect area{{{0, 0}, target.extent}, 0, 1};
        vkCmdClearAttachments(target.cmd, 1, &depth, 1, &area);
        record(target, frame, Pass::Scene, target.extent, 0, frame.count, pipelines);
        return;
    }

    const auto& fx = *frame.effects;
    const auto offscreen = [&](Pass pass, std::uint32_t first, std::uint32_t end, std::span<const VkPipeline> modes) {
        const auto extent = passes.begin(target.cmd, pass, frame);
        record(target, frame, pass, extent, first, end, modes);
        passes.end(target.cmd, pass);
    };
    const auto scene = fx.shadow_count + fx.reflection_count;
    if (fx.shadow_count) offscreen(Pass::Shadow, 0, fx.shadow_count, shadows);
    if (fx.reflection_count) offscreen(Pass::Mirror, fx.shadow_count, scene, hdr);
    offscreen(Pass::Scene, scene, overlay, hdr);

    // Presentation and capture use the same display-space target. Composite the UI after tone mapping.
    vk.begin_scene(target, clear);
    vkCmdBindPipeline(target.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, post);
    passes.bind(target, layout, Pass::Post);
    vkCmdDraw(target.cmd, 3, 1, 0, 0);
    record(target, frame, Pass::Scene, target.extent, overlay, frame.count, pipelines);
}

Status Adapter::submit(const Frame& frame) {
    if (!frame.width || !frame.height) return Status::Skip;
    if (frame.count && !frame.draws) throw std::invalid_argument("Missing Vulkan draw list");
    // Reject the entire list before acquiring an image. No invalid draw can strand a frame's fence.
    const auto shadow_count = frame.effects ? frame.effects->shadow_count : 0;
    const auto reflection_count = frame.effects ? frame.effects->reflection_count : 0;
    if (shadow_count > frame.count || reflection_count > frame.count - shadow_count)
        throw std::invalid_argument("Invalid Vulkan pass ranges");
    auto overlay = frame.count;
    bindings.clear();
    bindings.reserve(frame.count);
    for (std::uint32_t i = 0; i < frame.count; ++i) {
        const auto& draw = frame.draws[i];
        const auto vertices = buffers.find(draw.vertices.id);
        const auto indices = buffers.find(draw.indices.id);
        const auto image = textures.find(draw.texture.id);
        if (vertices == buffers.end() || !vertices->second->indices.empty() ||
            indices == buffers.end() || indices->second->indices.empty() || image == textures.end())
            throw std::invalid_argument("Invalid or released Vulkan draw resource");
        const auto mode = static_cast<std::size_t>(draw.blend);
        if (mode >= pipelines.size() || !indices->second->fits(draw, vertices->second->buffer.size / sizeof(Vertex)))
            throw std::invalid_argument("Invalid Vulkan blend mode or index range");
        if (frame.effects) {
            if (i < shadow_count && mode >= shadows.size())
                throw std::invalid_argument("Invalid Vulkan shadow blend mode");
            if (draw.blend == Blend::Overlay) {
                if (i < shadow_count + reflection_count) throw std::invalid_argument("Vulkan offscreen overlay");
                overlay = std::min(i, overlay);
            } else if (overlay != frame.count) {
                throw std::invalid_argument("Vulkan scene draw after an overlay");
            }
        }
        bindings.push_back({vertices->second->buffer.buffer, indices->second->buffer.buffer, image->second->set});
    }

    passes.prepare(frame);
    const auto target = vk.begin_frame_commands();
    vk.check_device("begin RHI frame");
    if (!target) return Status::Skip;
    // A resize can race the host's framebuffer query. Finish the acquired frame, but never copy a
    // differently sized swapchain image into the host's buffer.
    const auto size = vk.swapchain_extent();
    const bool matches = size.width == frame.width && size.height == frame.height &&
                         target->extent.width == frame.width && target->extent.height == frame.height;
    const auto clear_frame = [&] {
        vk.begin_scene(*target, {frame.clear[0], frame.clear[1], frame.clear[2], frame.clear[3]});
    };
    if (!matches) {
        clear_frame();
    } else {
        try {
            passes.update(*target, frame);
        } catch (const DeviceLost&) {
            throw;
        } catch (...) {
            // A failed mapped-buffer flush must still return the acquired image.
            clear_frame();
            vk.end_frame(*target);
            throw;
        }
        render(*target, frame, overlay);
        if (frame.capture) {
            capture.clear();
            vk.request_frame([this, size](std::vector<std::byte> rgba, std::uint32_t width, std::uint32_t height) {
                if (width == size.width && height == size.height) capture = std::move(rgba);
            });
        }
    }
    const auto outcome = vk.end_frame(*target);
    vk.check_device("end RHI frame");
    if (!matches || !outcome.presented) return Status::Skip;
    if (frame.capture) {
        if (capture.size() != std::size_t{frame.width} * frame.height * 4)
            throw std::runtime_error("Vulkan swapchain readback failed or is unsupported");
        std::memcpy(frame.capture, capture.data(), capture.size());
    }
    return Status::Ok;
}

// Exceptions, including device loss during a resource upload, stop at the module boundary.
template<class Result, class Fn>
Result invoke(Adapter* adapter, Error& error, Result failed, Fn run) noexcept {
    error = {};
    try {
        if (adapter) adapter->vk.check_device("Vulkan renderer");
        return run();
    } catch (const DeviceLost& e) {
        std::snprintf(error.text, sizeof(error.text), "%s", e.what());
        error.status = Status::DeviceLost;
        if (adapter) {
            // The optional diagnostics may themselves fail to allocate during a reset.
            try { adapter->vk.note_device_lost(e.what()); } catch (...) {}
        }
    } catch (const std::exception& e) {
        std::snprintf(error.text, sizeof(error.text), "%s", e.what());
    } catch (...) {
        std::snprintf(error.text, sizeof(error.text), "Unexpected Vulkan renderer failure");
    }
    if (adapter && adapter->vk.device_lost()) error.status = Status::DeviceLost;
    if constexpr (std::is_same_v<Result, Status>) return error.status;
    return failed;
}

Device* create(const DeviceOptions& options, Error& error) noexcept {
    return invoke<Device*>(nullptr, error, nullptr, [&]() -> Device* {
        if (!options.sdl_window || !options.shader_directory || !*options.shader_directory)
            throw std::invalid_argument("Vulkan requires an SDL window and shader directory");
        auto adapter = std::make_unique<Adapter>(options);
        adapter->initialize(options);
        adapter->api = {
            adapter.get(),
            [](void* self, BufferKind kind, const void* data, std::uint64_t size, Error& out) {
                auto* device = static_cast<Adapter*>(self);
                return invoke(device, out, Buffer{}, [&] { return device->buffer(kind, data, size); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, Error& out) {
                auto* device = static_cast<Adapter*>(self);
                return invoke(device, out, Texture{}, [&] { return device->texture(w, h, &rgba, 1); });
            },
            [](void* self, Buffer buffer) {
                auto& device = *static_cast<Adapter*>(self);
                device.release(device.buffers, buffer.id);
            },
            [](void* self, Texture texture) {
                auto& device = *static_cast<Adapter*>(self);
                device.release(device.textures, texture.id);
            },
            [](void* self, const Frame& frame, Error& out) {
                auto* device = static_cast<Adapter*>(self);
                return invoke(device, out, Status::Failed, [&] { return device->submit(frame); });
            },
            [](void* self, std::uint32_t w, std::uint32_t h, const std::uint8_t* const* levels,
               std::uint32_t count, Error& out) {
                auto* device = static_cast<Adapter*>(self);
                return invoke(device, out, Texture{}, [&] { return device->texture(w, h, levels, count); });
            },
        };
        return &adapter.release()->api;
    });
}

void destroy(Device* device) noexcept {
    if (device) delete static_cast<Adapter*>(device->self);
}

} // namespace

const Backend& vulkan_backend() noexcept {
    static constexpr Backend backend{kAbi, sizeof(Backend), "vulkan", create, destroy, Surface::Vulkan};
    return backend;
}

} // namespace hailstone::render::rhi
