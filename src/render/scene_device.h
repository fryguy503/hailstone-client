#pragma once

#include "render/vk_context.h"

namespace hailstone::core::frame_sections { class Lap; }

namespace hailstone::render {

class SceneRecorder;
class ZoneRenderer;
class ActorRenderer;
class ObjectRenderer;

void record_shadow_maps(VkContext& vk, const FrameInfo& frame, SceneRecorder* recorder, bool parallel,
                        ZoneRenderer* zone, ActorRenderer* actors, ObjectRenderer* objects, std::uint32_t mask,
                        bool draw_cover, bool draw_water, core::frame_sections::Lap* lap);

// Private, same-build interface between Display and the scene module.
class SceneDevice {
public:
    SceneDevice(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                std::unique_ptr<UpscalerProvider> provider, VkContextIO io);
    ~SceneDevice();
    void discard(platform::VulkanWindowView window);
    void recreate(platform::VulkanWindowView window, bool validation, DeviceOptions options,
                  std::unique_ptr<UpscalerProvider> provider, VkContextIO io);
    FrameInfo* acquire(bool timing);
    VkContext context;

private:
    std::optional<FrameInfo> recording_;
};

} // namespace hailstone::render
