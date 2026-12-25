#pragma once

// The sun's shadow cascades in a frame (render/shadows.h ShadowCascadeCache), for the client and the viewer: what
// stands and moves in each kept map, which maps to draw and the frame's lighting. The caller records the drawing.
// Part of the Vulkan renderer's module: the client and the viewer make one through SceneServices and call it
// through its virtuals.

#include <array>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

#include "render/shadows.h"
#include "render/vk_context.h"

namespace hailstone::render {

class ActorRenderer;
class ObjectRenderer;
class ZoneRenderer;
struct SceneLighting;

class SunShadows {
public:
    virtual ~SunShadows(); // in the renderer module: inline, the client would name the vtable, which only the module has
    // Plans this frame's copies and passes (work); puts every cascade's view in `lighting` and its scissor in `vk`.
    // After the characters are posed and the objects prepared. `distance`: how far from the camera shadows are drawn;
    // `wind`: this frame's (SceneLighting::wind); `frame_dt`: this frame's seconds (the sway pace counts them).
    virtual void plan(VkContext& vk, const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                      const ZoneRenderer& zone, const ActorRenderer* actors, const ObjectRenderer* objects,
                      const glm::vec4& wind, float frame_dt, SceneLighting& lighting);
    // What the last plan asks for, drawn by record_shadow_maps (render/scene_device.h).
    const ShadowMoverPlan& work() const { return work_; }
    // No shadows drawn this frame, or what they show changed: every cascade is drawn afresh next time.
    virtual void invalidate() {
        cache_.invalidate();
        movers_.reset();
        work_ = {};
    }
    // How often each cascade was drawn so far, and why, to the log.
    virtual void log_redraws() const;

private:
    ShadowCascadeCache cache_;
    ShadowMovers movers_;
    ShadowMoverPlan work_;
    std::array<std::vector<ShadowRect>, kShadowCascades> rects_; // the characters in each view
    std::vector<glm::vec4> spheres_;                             // list_casters' answer
    std::array<ShadowSettle, kShadowCascades> objects_{}; // the placed objects in each kept view
};

} // namespace hailstone::render
