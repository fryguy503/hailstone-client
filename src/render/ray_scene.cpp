#include "render/ray_scene.h"

namespace hailstone::render {

void RayScene::create_pipeline(const std::filesystem::path& shader_path, unsigned count, unsigned push_size) {
    constexpr auto compute = VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto accel = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    constexpr auto storage_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const auto d = vk.device();
    VkDescriptorSetLayoutBinding bindings[]{{0, accel, 1, compute, nullptr}, {1, storage_type, 1, compute, nullptr},
                                             {2, storage_type, 1, compute, nullptr}};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.bindingCount = 3;
    si.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &si, nullptr, &set_layout), set_layout, "probe set");
    VkDescriptorPoolSize sizes[]{{accel, count}, {storage_type, 2 * count}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = count;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool), pool, "probe pool");
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkPushConstantRange range{compute, 0, push_size};
    li.pPushConstantRanges = &range;
    li.pushConstantRangeCount = 1;
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout), layout, "probe layout");
    PipelineShader shader(d, shader_path);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, compute, shader, "main", nullptr};
    ci.layout = layout;
    check_created(make_pipeline(d, vk.pipeline_cache(), ci, &pipeline, "visibility probe"), pipeline, "probe pipeline");
}

VkDescriptorSet RayScene::bind(const Buffer& data) {
    const auto d = vk.device();
    constexpr auto accel = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    constexpr auto storage_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout;
    VkDescriptorSet set{};
    vk_check(vkAllocateDescriptorSets(d, &ai, &set), "probe descriptors");
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1;
    as.pAccelerationStructures = &top;
    VkDescriptorBufferInfo result{data.buffer, 0, data.size};
    VkDescriptorBufferInfo mesh{storage[0].buffer, 0, storage[0].size};
    VkWriteDescriptorSet writes[]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as, set, 0, 0, 1, accel},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, storage_type, nullptr, &result},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 1, storage_type, nullptr, &mesh}};
    vkUpdateDescriptorSets(d, 3, writes, 0, nullptr);
    return set;
}

} // namespace hailstone::render
