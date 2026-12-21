#include "app/nameplate_layer.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <cmath>
#include <cfloat>
#include <cstring>

#include <imgui_impl_vulkan.h>

#include "core/log.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"
#include "ui/scene_services.h"

namespace hailstone::app {

namespace {

class VulkanNameplates final : public NameplateLayer {
public:
    VulkanNameplates(render::VkContext& vk, const std::filesystem::path& shader_dir);
    ~VulkanNameplates() override;
    void begin(const render::FrameInfo& frame, ImDrawList* dl, const glm::vec4& view, float near_plane,
               float far_plane, double animation_time) override;

private:
    bool bind_depth(const NameplateText& plate) override;
    static constexpr std::uint32_t kMaxPlates = 1024; // a frame's, each with its own parameters in the buffer
    struct Params {
        glm::vec4 view;  // the view on the framebuffer, pixels
        glm::vec4 depth; // the depth terms, the plate's depth, the margin
        glm::vec4 extra; // the alpha of text behind the scene
    };
    struct Callback {
        VulkanNameplates* layer;
        std::uint32_t index;
    };
    static void bind(const ImDrawList*, const ImDrawCmd* cmd);
    void create(const std::filesystem::path& shader_dir);

    render::VkContext* vk_ = nullptr;
    VkDevice device_ = VK_NULL_HANDLE;
    VmaAllocator allocator_ = nullptr;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE; // set 2: the depth and the parameters
    VkDescriptorSetLayout font_layout_ = VK_NULL_HANDLE; // set 0, as ImGui's: its font texture (an image)
    VkDescriptorSetLayout sampler_layout_ = VK_NULL_HANDLE; // set 1, as ImGui's: the sampler it binds
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, render::VkContext::kFramesInFlight> sets_{};
    std::array<VkBuffer, render::VkContext::kFramesInFlight> buffers_{};
    std::array<VmaAllocation, render::VkContext::kFramesInFlight> allocations_{};
    std::array<void*, render::VkContext::kFramesInFlight> mapped_{};
    VkDeviceSize stride_ = 0;

    std::uint32_t slot_ = 0;
    glm::vec4 view_{0.0f};
    glm::vec2 depth_terms_{0.0f};
    std::uint32_t plates_ = 0;
    bool flushed_ = false;
};

VulkanNameplates::VulkanNameplates(render::VkContext& vk, const std::filesystem::path& shader_dir)
    : vk_(&vk), device_(vk.device()), allocator_(vk.allocator()) {
    try {
        create(shader_dir);
        usable_ = true;
    } catch (const render::DeviceLost& e) {
        vk_->note_device_lost(e.what());
    } catch (const std::exception& e) {
        log::warn("name plates: no depth test ({}); names are drawn over the scene", e.what());
    }
}

void VulkanNameplates::create(const std::filesystem::path& shader_dir) {
    using render::vk_check;
    const render::VkContext& vk = *vk_;
    // Sets 0 and 1 must be defined as ImGui's are (since 1.92.8 a sampled image, and a sampler of its own, each at
    // binding 0, fragment stage) and the push constants as its own (the vertex stage's scale and translate), or the
    // font texture and sampler its draw commands bind would not fit our pipeline. Set 2 is ours: the scene's depth,
    // and a dynamic uniform buffer with each plate's parameters.
    VkDescriptorSetLayoutBinding font{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &font;
    render::check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &font_layout_), font_layout_,
                          "vkCreateDescriptorSetLayout (plate font)");
    font.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    render::check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &sampler_layout_), sampler_layout_,
                          "vkCreateDescriptorSetLayout (plate sampler)");
    VkDescriptorSetLayoutBinding ours[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    li.bindingCount = 2;
    li.pBindings = ours;
    render::check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &set_layout_), set_layout_,
                          "vkCreateDescriptorSetLayout (plate depth)");

    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) * 4};
    VkDescriptorSetLayout sets[3] = {font_layout_, sampler_layout_, set_layout_};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 3;
    pl.pSetLayouts = sets;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push;
    render::check_created(vkCreatePipelineLayout(device_, &pl, nullptr, &layout_), layout_,
                          "vkCreatePipelineLayout (plate depth)");

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk.physical_device(), &props);
    const VkDeviceSize align = std::max<VkDeviceSize>(props.limits.minUniformBufferOffsetAlignment, 1);
    stride_ = (sizeof(Params) + align - 1) / align * align;

    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, render::VkContext::kFramesInFlight},
                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, render::VkContext::kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = render::VkContext::kFramesInFlight;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    render::check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &pool_), pool_,
                          "vkCreateDescriptorPool (plate depth)");
    std::array<VkDescriptorSetLayout, render::VkContext::kFramesInFlight> layouts;
    layouts.fill(set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = render::VkContext::kFramesInFlight;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(device_, &ai, sets_.data()), "vkAllocateDescriptorSets (plate depth)");
    for (std::uint32_t s = 0; s < render::VkContext::kFramesInFlight; ++s) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = stride_ * kMaxPlates;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VmaAllocationCreateInfo ac{};
        ac.usage = VMA_MEMORY_USAGE_AUTO;
        ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        render::check_created(vmaCreateBuffer(allocator_, &bi, &ac, &buffers_[s], &allocations_[s], &info), buffers_[s],
                              "vmaCreateBuffer (plate depth)");
        mapped_[s] = info.pMappedData;
        VkDescriptorBufferInfo buffer{buffers_[s], 0, sizeof(Params)};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = sets_[s];
        w.dstBinding = 1;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w.pBufferInfo = &buffer;
        vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
    }

    // The pipeline: ImGui's (its vertices, blending, dynamic viewport and scissor, the swapchain's format, no depth
    // attachment) with our fragment shader.
    render::PipelineShader vert(device_, shader_dir / "plate_depth.vert.spv");
    render::PipelineShader frag(device_, shader_dir / "plate_depth.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
    VkVertexInputBindingDescription binding{0, sizeof(ImDrawVert), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[3] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<std::uint32_t>(offsetof(ImDrawVert, pos))},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<std::uint32_t>(offsetof(ImDrawVert, uv))},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, static_cast<std::uint32_t>(offsetof(ImDrawVert, col))}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamic;
    const VkFormat format = vk.color_format();
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo pc{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pc.pNext = &rendering;
    pc.stageCount = 2;
    pc.pStages = stages;
    pc.pVertexInputState = &vi;
    pc.pInputAssemblyState = &ia;
    pc.pViewportState = &vp;
    pc.pRasterizationState = &rs;
    pc.pMultisampleState = &ms;
    pc.pColorBlendState = &cb;
    pc.pDynamicState = &dyn;
    pc.layout = layout_;
    const VkResult r = render::make_pipeline(device_, vk.pipeline_cache(), pc, &pipeline_, "nameplate_layer");
    vk_check(r, "vkCreateGraphicsPipelines (plate depth)");
}

VulkanNameplates::~VulkanNameplates() {
    if (!vk_) return;
    vk_->wait_idle();
    if (pipeline_) vkDestroyPipeline(device_, pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
    if (sampler_layout_) vkDestroyDescriptorSetLayout(device_, sampler_layout_, nullptr);
    if (font_layout_) vkDestroyDescriptorSetLayout(device_, font_layout_, nullptr);
    for (std::uint32_t s = 0; s < render::VkContext::kFramesInFlight; ++s)
        if (buffers_[s]) vmaDestroyBuffer(allocator_, buffers_[s], allocations_[s]);
}

void VulkanNameplates::begin(const render::FrameInfo& frame, ImDrawList* dl, const glm::vec4& view, float near_plane,
                           float far_plane, double animation_time) {
    slot_ = frame.frame_slot;
    dl_ = dl;
    plates_ = 0;
    flushed_ = false;
    animation_time_ = animation_time;
    if (!usable_) return;
    const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
    view_ = glm::vec4(view.x * fb.x, view.y * fb.y, view.z * fb.x, view.w * fb.y);
    // view depth = y / (d + x), reverse Z (FlyCamera::projection)
    depth_terms_ = {near_plane / (far_plane - near_plane), far_plane * near_plane / (far_plane - near_plane)};
    // The scene's depth, as the post pass reads it: the frame's own, valid from begin_overlay (which the UI's render
    // calls before it runs ImGui's draw commands) to the end of the frame.
    VkDescriptorImageInfo image{vk_->post_sampler(), vk_->overlay_depth_view(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = sets_[slot_];
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &image;
    vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
}

bool VulkanNameplates::bind_depth(const NameplateText& plate) {
    if (plates_ >= kMaxPlates - (plate.target ? 0u : 1u)) return false;
    Params params{view_, glm::vec4(depth_terms_.x, depth_terms_.y, plate.depth, 3.0f), glm::vec4(occluded_alpha_, 0.0f, 0.0f, 0.0f)};
    std::memcpy(static_cast<char*>(mapped_[slot_]) + plates_ * stride_, &params, sizeof(params));
    Callback data{this, plates_++};
    dl_->AddCallback(&VulkanNameplates::bind, &data, sizeof(data)); // ImGui keeps a copy of the data
    return true;
}

void VulkanNameplates::bind(const ImDrawList*, const ImDrawCmd* cmd) {
    const auto* data = static_cast<const Callback*>(cmd->UserCallbackData);
    const auto* rs = static_cast<const ImGui_ImplVulkan_RenderState*>(ImGui::GetPlatformIO().Renderer_RenderState);
    VulkanNameplates& l = *data->layer;
    // ImGui replays these callbacks after the whole list is built. Flush its contiguous used range once,
    // before binding anything that reads it. On failure the regular ImGui pipeline remains bound.
    if (!l.flushed_) {
        l.flushed_ = true;
        const VkResult result = vmaFlushAllocation(l.allocator_, l.allocations_[l.slot_], 0, l.plates_ * l.stride_);
        if (result != VK_SUCCESS) {
            if (result == VK_ERROR_DEVICE_LOST) l.vk_->note_device_lost("flush nameplate uniforms");
            log::warn("name plates: disabling depth test after flush failure (VkResult {})", static_cast<int>(result));
            l.usable_ = false;
        }
    }
    if (!l.usable_) return;
    vkCmdBindPipeline(rs->CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, l.pipeline_);
    const std::uint32_t offset = static_cast<std::uint32_t>(data->index * l.stride_);
    vkCmdBindDescriptorSets(rs->CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, l.layout_, 2, 1, &l.sets_[l.slot_], 1, &offset);
}

} // namespace
} // namespace hailstone::app

namespace hailstone::ui {

std::unique_ptr<app::NameplateLayer> make_nameplates(render::VkContext& vk, const std::filesystem::path& shader_dir) {
    return std::make_unique<app::VulkanNameplates>(vk, shader_dir);
}

} // namespace hailstone::ui
