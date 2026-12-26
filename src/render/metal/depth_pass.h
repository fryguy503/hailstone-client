#pragma once

#include <volk.h>

namespace hailstone::render::metal {

// A cached shadow layer already holds its depth. With no casters on
// this face (or on any of a layered pass's) the pass can disappear, but a clear or resolve must still run.
inline bool can_defer_depth(const VkRenderingInfo& pass) {
    const auto* depth = pass.pDepthAttachment;
    return !pass.flags && !pass.pNext && !pass.viewMask && pass.layerCount >= 1 &&
           !pass.colorAttachmentCount && !pass.pStencilAttachment && depth && depth->imageView &&
           !depth->pNext && depth->loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
           depth->storeOp == VK_ATTACHMENT_STORE_OP_STORE && depth->resolveMode == VK_RESOLVE_MODE_NONE &&
           !depth->resolveImageView;
}

} // namespace hailstone::render::metal
