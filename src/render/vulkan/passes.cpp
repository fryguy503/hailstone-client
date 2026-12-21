#include "render/vulkan/passes.h"

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <utility>

#include "assets/texture.h"
#include "render/pipeline_objects.h"

namespace hailstone::render::rhi {
namespace {

constexpr VkPipelineStageFlags2 kDepthStages =
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkPipelineStageFlags2 kColorStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

// Each pass clears its attachments. Discard the old pixels, but still order the
// new writes after the previous frame's tests, blends and texture fetches.
void begin_attachment(VkCommandBuffer cmd, VkImage image, bool depth) {
    const auto stage = depth ? kDepthStages : kColorStage;
    const auto write = depth ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    const auto read = depth ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    image_barrier(cmd, image, depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                                   : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  stage | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, write | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  stage, write | read);
}

} // namespace

struct Passes::Targets {
    explicit Targets(VkContext& context) : vk(context) {}
    ~Targets() {
        for (auto* target : {&shadow, &mirror, &mirror_depth, &scene, &depth})
            target->destroy(vk.device(), vk.allocator());
    }

    VkContext& vk;
    render::Texture shadow, mirror, mirror_depth, scene, depth;

    void create(render::Texture& target, VkExtent2D size, VkFormat format, bool sampled) {
        const bool color = format == kColor;
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = {size.width, size.height, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (sampled) info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        check_created(vmaCreateImage(vk.allocator(), &info, &allocation, &target.image, &target.allocation, nullptr),
                      target.image, "create Vulkan pass target");
        target.view = create_image_view(vk.device(), target.image, format,
                                        color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT, 1);
        target.width = size.width;
        target.height = size.height;
    }
};

Passes::Passes(VkContext& vk) : vk_(vk), uniforms_(vk, sizeof(Effects::data), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) {}

Passes::~Passes() {
    if (pool_) vkDestroyDescriptorPool(vk_.device(), pool_, nullptr);
    if (layout_) vkDestroyDescriptorSetLayout(vk_.device(), layout_, nullptr);
    if (nearest_) vkDestroySampler(vk_.device(), nearest_, nullptr);
    if (linear_) vkDestroySampler(vk_.device(), linear_, nullptr);
    white_.destroy(vk_.device(), vk_.allocator());
    black_.destroy(vk_.device(), vk_.allocator());
}

void Passes::initialize() {
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
    check_created(vkCreateSampler(vk_.device(), &sampler, nullptr, &nearest_), nearest_, "create shadow sampler");
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    check_created(vkCreateSampler(vk_.device(), &sampler, nullptr, &linear_), linear_, "create HDR sampler");

    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount = 3;
    layout.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(vk_.device(), &layout, nullptr, &layout_), layout_,
                  "create Vulkan pass layout");

    constexpr std::uint32_t count = VkContext::kFramesInFlight * kSetsPerSlot;
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, count},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * 2},
    };
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = count;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(vk_.device(), &pool, nullptr, &pool_), pool_, "create Vulkan pass pool");
    std::array<VkDescriptorSetLayout, count> layouts;
    layouts.fill(layout_);
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = count;
    alloc.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(vk_.device(), &alloc, sets_.data()), "allocate Vulkan pass descriptors");

    // No null descriptors or sampling the image being rendered during the mirror pass.
    UploadBatch upload(vk_);
    assets::Image pixel;
    pixel.width = pixel.height = 1;
    pixel.mips.emplace_back(4, std::byte{0xff});
    white_ = upload.texture(pixel, TextureUse::Data);
    pixel.mips.front().assign(4, std::byte{});
    black_ = upload.texture(pixel, TextureUse::Data);
    upload.submit();
    vk_.check_device("upload Vulkan pass fallback textures");
}

void Passes::prepare(const Frame& frame) {
    if (!frame.effects) {
        if (targets_) {
            vk_.retire([owner = targets_] { (void)owner; });
            targets_.reset();
        }
        return;
    }
    const auto& fx = *frame.effects;
    const auto maximum = vk_.caps().max_image_2d;
    if (frame.width > maximum || frame.height > maximum ||
        (fx.shadow_count && (!fx.shadow_size || fx.shadow_size > maximum)))
        throw std::invalid_argument("Invalid Vulkan pass dimensions");
    if (targets_ && targets_->scene.width == frame.width && targets_->scene.height == frame.height &&
        (!fx.shadow_count || targets_->shadow.width == fx.shadow_size) &&
        (!fx.reflection_count || targets_->mirror.image))
        return;

    // Finish every allocation before acquiring an image or retiring the old set.
    auto next = std::make_shared<Targets>(vk_);
    const VkExtent2D full{frame.width, frame.height};
    next->create(next->scene, full, kColor, true);
    next->create(next->depth, full, kDepth, true);
    if (fx.shadow_count)
        next->create(next->shadow, {fx.shadow_size, fx.shadow_size}, kDepth, true);
    if (fx.reflection_count) {
        const VkExtent2D half{std::max(1u, frame.width / 2), std::max(1u, frame.height / 2)};
        next->create(next->mirror, half, kColor, true);
        next->create(next->mirror_depth, half, kDepth, false);
    }
    if (targets_) vk_.retire([owner = targets_] { (void)owner; });
    targets_ = std::move(next);
}

VkDescriptorSet Passes::descriptor(std::uint32_t slot, Pass pass) const {
    return sets_[slot * kSetsPerSlot + static_cast<std::uint32_t>(pass)];
}

void Passes::write(std::uint32_t slot, Pass pass, VkImageView shadow, VkImageView color) {
    const VkDescriptorBufferInfo buffer{uniforms_.buffer(slot), 0, uniforms_.size()};
    const VkDescriptorImageInfo depth{nearest_, shadow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo image{linear_, color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[3]{};
    for (std::uint32_t i = 0; i < 3; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = descriptor(slot, pass);
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    }
    writes[0].pBufferInfo = &buffer;
    writes[1].pImageInfo = &depth;
    writes[2].pImageInfo = &image;
    vkUpdateDescriptorSets(vk_.device(), 3, writes, 0, nullptr);
}

void Passes::update(const FrameInfo& target, const Frame& frame) {
    const auto slot = target.frame_slot;
    if (!frame.effects) {
        write(slot, Pass::Scene, white_.view, black_.view);
        return;
    }
    const auto& fx = *frame.effects;
    uniforms_.write(slot, fx.data, sizeof(fx.data));
    const auto shadow = fx.shadow_count ? targets_->shadow.view : white_.view;
    const auto mirror = fx.reflection_count ? targets_->mirror.view : black_.view;
    if (fx.reflection_count) write(slot, Pass::Mirror, shadow, black_.view);
    write(slot, Pass::Scene, shadow, mirror);
    write(slot, Pass::Post, targets_->depth.view, targets_->scene.view);
}

void Passes::bind(const FrameInfo& target, VkPipelineLayout layout, Pass pass) const {
    if (pass == Pass::Shadow) return;
    const auto set = descriptor(target.frame_slot, pass);
    vkCmdBindDescriptorSets(target.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &set, 0, nullptr);
}

VkExtent2D Passes::begin(VkCommandBuffer cmd, Pass pass, const Frame& frame) const {
    const auto& images = *targets_;
    const bool shadow = pass == Pass::Shadow;
    const auto& z = shadow ? images.shadow : pass == Pass::Mirror ? images.mirror_depth : images.depth;
    const VkExtent2D extent{z.width, z.height};
    begin_attachment(cmd, z.image, true);
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = z.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = pass != Pass::Mirror ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.clearValue.depthStencil = {1.0f, 0};

    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, extent};
    rendering.layerCount = 1;
    rendering.pDepthAttachment = &depth;
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (!shadow) {
        const auto& image = pass == Pass::Mirror ? images.mirror : images.scene;
        begin_attachment(cmd, image.image, false);
        color.imageView = image.view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        const auto* c = frame.clear;
        color.clearValue.color = {{c[0] * c[0], c[1] * c[1], c[2] * c[2], c[3]}};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
    }
    vkCmdBeginRendering(cmd, &rendering);
    const auto width = static_cast<float>(extent.width);
    const auto height = static_cast<float>(extent.height);
    const VkViewport viewport{0, height, width, -height, 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    return extent;
}

void Passes::end(VkCommandBuffer cmd, Pass pass) const {
    vkCmdEndRendering(cmd);
    if (pass == Pass::Scene)
        image_barrier(cmd, targets_->depth.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                      VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    const bool shadow = pass == Pass::Shadow;
    const auto& image = shadow ? targets_->shadow : pass == Pass::Mirror ? targets_->mirror : targets_->scene;
    image_barrier(cmd, image.image, shadow ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                  shadow ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, shadow ? kDepthStages : kColorStage,
                  shadow ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

} // namespace hailstone::render::rhi
