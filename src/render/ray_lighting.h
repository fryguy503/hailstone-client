#pragma once

#include "render/ray_scene.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

// Per-zone, opt-in. Each slot returns its result on the next reuse of
// that slot, after the usual frame fence. No extra frame wait.
class RayLighting {
public:
    RayLighting(VkContext& vk, const std::filesystem::path& shaders, std::span<const glm::vec4> vertices);
    void update(const FrameInfo& frame, SceneLighting& lighting);

private:
    struct Slot {
        Buffer* buffer{};
        void* mapped{};
        VkDescriptorSet set{};
        bool pending{};
    };
    RayScene rays_;
    std::array<Slot, VkContext::kFramesInFlight> slots_{};
    glm::vec4 origin_{};
    decltype(SceneLighting::ray_samples) history_{};
    unsigned phase_{};
};

} // namespace hailstone::render
