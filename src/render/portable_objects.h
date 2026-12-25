#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "game/view_distance.h"
#include "render/lamp_shadow_plan.h"
#include "render/portable_effects.h"
#include "render/rhi.h"

namespace hailstone::core { class FileWriter; }
namespace hailstone::assets { struct Mesh; struct ZoneFire; struct PointLight; }

namespace hailstone::render {
class Renderer;
struct SceneLighting;

// What the objects' GPU path (PortableObjects::finish) draws a frame with, as ObjectRenderer is given it.
struct PortableObjectsScene {
    // The frame's lighting (render/scene_lighting.h; the sun's cascades as the atlas holds them,
    // PortableEffects::atlas_shadows); params.x picks the modern lighting, as ObjectRenderer reads it.
    const SceneLighting* lighting = nullptr;
    glm::mat4 view_proj{1.0f}; // the module's (scene_projection)
    glm::vec3 eye{0.0f};
    double seconds = 0.0;      // the animated textures' clock
    game::ViewDistance view;   // the fog
    float brightness = 1.0f;   // the classic brightness (ObjectRenderer::set_brightness)
    bool hide_flames = false;  // the fire renderer draws them
    bool reflections = false;  // the reflection quality (Vulkan draws the objects into it with it on)
    // The opaque parts before Frame::draws[opaque_at], the blended and additive ones before draws[translucent_at].
    std::uint32_t opaque_at = 0, translucent_at = 0;
    std::span<const PortableEffects::ShadowView> cascades; // PortableEffects::shadow_views
    std::optional<PortableEffects::MirrorView> mirror;     // PortableEffects::mirror_view
    // Each zone light's shadow entry this frame (render/lamp_shadow_plan.h); empty: none has one.
    std::span<const std::int32_t> lamp_shadows;
    // The lamps' live cubes this frame: the casters in each light's reach drawn into them (rhi::Objects::lamp_faces).
    std::span<const LampLive> lamp_live;
};

// Movable zone objects share a mesh and textures. Only their world matrices change each frame.
class PortableObjects {
public:
    // With a module that draws the objects (rhi::kDrawsObjects): the Vulkan renderer's build of each model
    // (render/object_build.h), drawn by the module with its shaders from finish's rhi::Objects; append then adds no
    // draws. Else the objects as draws (append), as every module drew them before.
    explicit PortableObjects(Renderer& renderer);
    PortableObjects(Renderer& renderer, core::FileWriter& files);
    ~PortableObjects();

    using FileReader = std::function<std::optional<std::vector<std::byte>>(std::string_view)>;
    enum class Preview : std::uint8_t { None, Allowed, Blocked };

    // The reader owns its archives. An in-flight read can finish after the zone has gone.
    int stream_model(assets::Mesh mesh, FileReader read, float radius);
    void clear_models();
    bool drawable(int handle) const;
    std::size_t visible_pending() const;

    // Place this frame's instances, then append once to advance uploads and consume the placements.
    void place(int handle, const glm::mat4& transform, Preview preview = Preview::None, bool transient = false);
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye, double seconds, bool modern = false);
    void prepared_fires(std::vector<assets::ZoneFire>& out) const;
    // The module draws the objects (the GPU path): give it finish's rhi::Objects.
    bool draws_itself() const { return gpu_ != nullptr; }
    // The zone's lights for the modern lighting's lamps (the GPU path), each frame.
    void set_zone_lights(std::span<const assets::PointLight> lights);
    // The frame's objects, placed by the last append (the GPU path; null otherwise or with none), valid until the
    // next call.
    const rhi::Objects* finish(const PortableObjectsScene& scene);
    // After append, before finish (the GPU path; 0 otherwise): what the placed casters in `view` (a kept sun cascade's)
    // add up to at `seconds` (render/object_plan.h object_shadow_hash), as ObjectRenderer::shadow_signature.
    std::uint64_t shadow_signature(const Frustum& view, double seconds) const;
    // After append (the GPU path; false otherwise): whether a placed caster's bounds reach the light at `light`
    // (`radius`), as ObjectRenderer::any_in_reach (render/lamp_shadow_plan.h's movers).
    bool in_lamp_reach(const glm::vec3& light, float radius) const;

    struct Gpu;

private:
    struct Data;
    std::unique_ptr<Data> data_;
    std::unique_ptr<Gpu> gpu_;
};

} // namespace hailstone::render
