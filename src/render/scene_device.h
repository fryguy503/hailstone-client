#pragma once

#include "render/vk_context.h"

namespace hailstone::core::frame_sections { class Lap; }

namespace hailstone::render {

class SceneRecorder;
class ZoneRenderer;
class ActorRenderer;
class ObjectRenderer;
struct ShadowMoverPlan;

// The sun cascades' copies and passes of `sun` (render/shadows.h ShadowMovers; null: none), then the cover and water
// maps when they are drawn.
void record_shadow_maps(VkContext& vk, const FrameInfo& frame, SceneRecorder* recorder, bool parallel,
                        ZoneRenderer* zone, ActorRenderer* actors, ObjectRenderer* objects, const ShadowMoverPlan* sun,
                        bool draw_cover, bool draw_water, core::frame_sections::Lap* lap);

// Private, same-build interface between Display and the scene module.
class SceneDevice {
public:
    SceneDevice(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                std::unique_ptr<UpscalerProvider> provider, VkContextIO io);
    virtual ~SceneDevice();
    // Let the module supply the context reference. Calling through the value
    // member directly lets a host compiler bypass the module's virtual dispatch.
    virtual VkContext& vk() { return context; }
    virtual void discard(platform::VulkanWindowView window);
    virtual void recreate(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                          std::unique_ptr<UpscalerProvider> provider, VkContextIO io);
    virtual FrameInfo* acquire(bool timing);
    VkContext context;

private:
    std::optional<FrameInfo> recording_;
};

} // namespace hailstone::render
