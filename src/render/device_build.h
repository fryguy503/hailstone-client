#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "core/log.h"
#include "render/vk_util.h"

namespace hailstone::render {

// A failed status poll must follow the same loss path as a failed wait. Other non-successes
// provide no evidence of completion, so the upload and its staging stay in the queue.
inline bool upload_complete(VkResult status) {
    if (status == VK_ERROR_DEVICE_LOST) vk_check(status, "vkGetFenceStatus (upload)");
    return status == VK_SUCCESS;
}

// UploadBatch hands out plain handles to the renderer. Until ownership passes to the batch or
// renderer, an exception during staging, flushing or image-view creation must undo the allocation.
template<class Undo>
class UploadGuard {
public:
    explicit UploadGuard(Undo undo) : undo_(std::move(undo)) {}
    UploadGuard(const UploadGuard&) = delete;
    UploadGuard& operator=(const UploadGuard&) = delete;
    ~UploadGuard() { if (pending_) undo_(); }
    void hand_off() { pending_ = false; }

private:
    Undo undo_;
    bool pending_ = true;
};

// Stop at the first lost-device boundary. Uploads and waits latch a loss in VkContext, but a renderer's
// own descriptor or pipeline creation can throw DeviceLost directly. A later error must not mask the latch.
template<class Context, class Build>
bool build_for_device(Context& vk, std::string_view stage, Build build) {
    if (vk.device_lost()) return false;
    try {
        build();
    } catch (const DeviceLost& e) {
        if (vk.device_lost()) log::warn("{} interrupted: {}", stage, e.what());
        else vk.note_device_lost(std::string(stage) + ": " + e.what());
    } catch (const std::exception& e) {
        if (!vk.device_lost()) throw std::runtime_error(std::string(stage) + ": " + e.what());
        log::warn("{} failed after the device was lost: {}", stage, e.what());
    }
    if (!vk.device_lost()) return true;
    log::warn("GPU device lost during {} ({})", stage, vk.device_lost_reason());
    return false;
}

} // namespace hailstone::render
