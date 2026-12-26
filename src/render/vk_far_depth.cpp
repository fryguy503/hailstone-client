// VkContext's farthest depth of a multisampled scene: what the zone's depth pre-pass proves hidden at every sample.
#include "render/vk_context.h"

#include "render/frame_sync.h"
#include "render/vk_util.h"

namespace hailstone::render {

void VkContext::create_far_depth() {
    if (depth_far_.image) destroy_target(depth_far_);
    depth_far_frame_ = 0;
    if (!kDepthResolvedOnDemand || scene_samples_ == VK_SAMPLE_COUNT_1_BIT || !caps_.farthest_depth_resolve || !scene_options_.modern_lighting)
        return;
    // Made with every multisampled modern scene, also where the depth pre-pass is off now: turning that option on
    // does not always remake the scene targets (SceneTargetUse only sees it with the zone's light pass), and nothing
    // reads the farthest depth while the pre-pass does not draw.
    depth_far_ = create_target(depth_format_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
}

bool VkContext::resolve_far_depth(VkCommandBuffer cmd) {
    if (!depth_far_.image) return false;
    // What was drawn since the resolve can only be nearer (reverse Z: a larger depth), so the least stays the least.
    if (depth_far_frame_ == frames_begun_) return true;
    const AttachmentSync source = depth_attachment_sync(DepthAttachmentRole::MultisampleSource);
    const AttachmentSync target = depth_attachment_sync(DepthAttachmentRole::ResolveTarget);
    // The ended rendering's depth writes are read by the fixed-function resolve in COLOR_ATTACHMENT_OUTPUT.
    image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, source.stages, source.access, source.stages, source.access);
    // Two frames in flight share depth_far_: the last frame's compute read is done before this frame writes it. A
    // new image starts undefined.
    if (depth_far_frame_ == 0)
        image_barrier(cmd, depth_far_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, target.stages,
                      target.access);
    else
        image_barrier(cmd, depth_far_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, target.stages, target.access);
    // An empty rendering, no draws: the fixed-function resolve keeps each pixel's least depth (reverse Z: the
    // farthest sample) in depth_far_, as resolve_scene's depth resolve does for sample zero.
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.resolveMode = VK_RESOLVE_MODE_MIN_BIT;
    depth.resolveImageView = depth_far_.view;
    depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, scene_extent_};
    rendering.layerCount = 1;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdEndRendering(cmd);
    // Readable by this frame's compute passes; the next resolve's barrier waits for those reads.
    image_barrier(cmd, depth_far_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, target.stages, target.access,
                  VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    depth_far_frame_ = frames_begun_;
    return true;
}

} // namespace hailstone::render
