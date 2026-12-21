#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "render/device_recovery.h"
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

} // namespace hailstone::render
