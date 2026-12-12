#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

#include "core/log.h"
#include "render/vk_util.h"

namespace hailstone::render {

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
