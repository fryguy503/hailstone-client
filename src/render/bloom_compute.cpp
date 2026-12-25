#include "render/bloom_compute.h"

#include "render/pipeline_objects.h"
#include "render/vk_util.h"

namespace hailstone::render {
namespace {

constexpr std::uint32_t kGroup = 8; // bloom.comp's local size

// Step `step`'s source (-1 the scene) and the level it writes.
struct Step {
    int source;
    std::uint32_t target;
};
constexpr Step bloom_step(std::uint32_t step) {
    if (step < kBloomLevels) return {static_cast<int>(step) - 1, step};
    const std::uint32_t up = kBloomLevels * 2 - 2 - step;
    return {static_cast<int>(up) + 1, up};
}
static_assert(bloom_step(0).source == -1 && bloom_step(0).target == 0);
static_assert(bloom_step(kBloomLevels).source == kBloomLevels - 1);
static_assert(bloom_step(kBloomLevels * 2 - 2).source == 1 && bloom_step(kBloomLevels * 2 - 2).target == 0);

glm::vec2 texel_of(VkExtent2D e) {
    return {1.0f / static_cast<float>(e.width), 1.0f / static_cast<float>(e.height)};
}

} // namespace

BloomCompute::BloomCompute(VkDevice device, VkPipelineCache cache, const std::filesystem::path& shader_dir)
    : BloomCompute(device) { // whole from here on: what throws below runs the destructor
    const VkDescriptorSetLayoutBinding b[3] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings = b;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &set_layout_), set_layout_,
                  "vkCreateDescriptorSetLayout (bloom)");
    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kSteps},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSteps}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kSteps;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &pool_), pool_, "vkCreateDescriptorPool (bloom)");
    std::array<VkDescriptorSetLayout, kSteps> layouts;
    layouts.fill(set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = kSteps;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(device_, &ai, sets_.data()), "vkAllocateDescriptorSets (bloom)");
    const VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(BloomPush)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &layout_), layout_, "vkCreatePipelineLayout (bloom)");
    for (const auto& [pipeline, file] : {std::pair{&down_, "bloom_down.comp.spv"}, std::pair{&up_, "bloom_up.comp.spv"}}) {
        const PipelineShader shader(device_, shader_dir / file);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader,
                    "main", nullptr};
        ci.layout = layout_;
        check_created(make_pipeline(device_, cache, ci, pipeline, "bloom"), *pipeline, "vkCreateComputePipelines (bloom)");
    }
}

BloomCompute::~BloomCompute() {
    for (VkPipeline pipeline : {down_, up_})
        if (pipeline) vkDestroyPipeline(device_, pipeline, nullptr);
    if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(device_, pool_, nullptr); // its sets with it
    if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
}

void BloomCompute::set_images(VkSampler linear, VkImageView scene, VkImageView fog, const Levels& levels) {
    levels_ = levels;
    std::array<VkDescriptorImageInfo, 3 * kSteps> images;
    std::array<VkWriteDescriptorSet, 3 * kSteps> writes{};
    for (std::uint32_t s = 0; s < kSteps; ++s) {
        const Step step = bloom_step(s);
        images[3 * s] = step.source < 0
                            ? VkDescriptorImageInfo{linear, scene, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
                            : VkDescriptorImageInfo{linear, levels[static_cast<std::size_t>(step.source)].view,
                                                    VK_IMAGE_LAYOUT_GENERAL};
        images[3 * s + 1] = {linear, fog, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        images[3 * s + 2] = {VK_NULL_HANDLE, levels[step.target].view, VK_IMAGE_LAYOUT_GENERAL};
        for (std::uint32_t binding = 0; binding < 3; ++binding) {
            VkWriteDescriptorSet& w = writes[3 * s + binding];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = sets_[s];
            w.dstBinding = binding;
            w.descriptorCount = 1;
            w.descriptorType =
                binding == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w.pImageInfo = &images[3 * s + binding];
        }
    }
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void BloomCompute::record(VkCommandBuffer cmd, VkExtent2D scene, bool fogged) const {
    // The last frame's final pass read level 0; nothing of any level is kept.
    for (const Level& level : levels_)
        image_barrier(cmd, level.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    for (std::uint32_t s = 0; s < kSteps; ++s) {
        if (s == 0 || s == kBloomLevels)
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s == 0 ? down_ : up_);
        const Step step = bloom_step(s);
        const Level& target = levels_[step.target];
        BloomPush push;
        push.texel = texel_of(step.source < 0 ? scene : levels_[static_cast<std::size_t>(step.source)].extent);
        push.target = texel_of(target.extent);
        push.first = step.source < 0 ? 1u : 0u;
        push.fogged = fogged && step.source < 0 ? 1u : 0u;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[s], 0, nullptr);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (target.extent.width + kGroup - 1) / kGroup, (target.extent.height + kGroup - 1) / kGroup, 1);
        const bool last = s + 1 == kSteps;
        image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      last ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      last ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      last ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT
                           : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                 VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
}

} // namespace hailstone::render
