#include "render/scene_device.h"

#include <new>
#include <utility>

namespace hailstone::render {
namespace {

VkContext start(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                std::unique_ptr<UpscalerProvider> provider, const VkContextIO& io) {
    return make_with_provider_fallback(std::move(provider), [&](std::unique_ptr<UpscalerProvider> addon) {
        return VkContext(window, validation, std::move(addon), options, io);
    });
}

} // namespace

SceneDevice::SceneDevice(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                         std::unique_ptr<UpscalerProvider> provider, VkContextIO io)
    : context(start(window, validation, options, std::move(provider), io)) {}

SceneDevice::~SceneDevice() = default;

void SceneDevice::discard(platform::VulkanWindowView window) {
    recording_.reset();
    context.~VkContext();
    new (&context) VkContext(window, VkContext::Unusable{});
}

void SceneDevice::recreate(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                           std::unique_ptr<UpscalerProvider> provider, VkContextIO io) {
    // A detached UI still has a reference to the original storage. Leave
    // a destructible lost device at that address even if construction fails.
    context.~VkContext();
    try {
        new (&context) VkContext(start(window, validation, options, std::move(provider), io));
    } catch (...) {
        new (&context) VkContext(window, VkContext::Unusable{});
        throw;
    }
}

FrameInfo* SceneDevice::acquire(bool timing) {
    context.set_gpu_timing(timing);
    recording_ = context.begin_frame_commands();
    return recording_ ? &*recording_ : nullptr;
}

} // namespace hailstone::render
