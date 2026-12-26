#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "game/view_distance.h"
#include "render/lamp_shadow_plan.h"
#include "render/portable_effects.h"
#include "render/rhi.h"
#include "render/zone_light_pass.h"

namespace hailstone::game { struct SceneLight; }
namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

class Renderer;
enum class ScenePass { Classic, Lit, Shadow, Reflection };
struct FlyCamera;
struct SceneLighting;
struct ParticleLampGrid;
struct ZoneRenderOptions;
struct HorizonBuild;

// A frame of the zone as the module draws it (PortableZone::finish, rhi::Zone), as the Vulkan renderer's ZoneRenderer
// draws it: its lighting, view, places among the frame's draws, and the passes compose planned.
struct PortableZoneScene {
    // The frame's lighting (render/scene_lighting.h; the sun's cascades as the atlas holds them,
    // PortableEffects::atlas_shadows). Its classic fields are replaced by set_scene_light's, as ZoneRenderer's are.
    const SceneLighting* lighting = nullptr;
    glm::mat4 view_proj{1.0f}; // the module's (scene_projection)
    glm::vec3 eye{0.0f};
    double seconds = 0.0;
    game::ViewDistance view; // the fog
    bool modern = false;
    // The opaque runs before Frame::draws[opaque_at], the translucent ones (modern) before draws[translucent_at].
    std::uint32_t opaque_at = 0, translucent_at = 0;
    std::span<const PortableEffects::ShadowView> cascades; // PortableEffects::shadow_views
    std::optional<PortableEffects::MirrorView> mirror;     // PortableEffects::mirror_view
    // The scene options ZoneRenderer reads (SceneOptions::quality: materials, atmosphere, reflections), the clouds'
    // shade drawn, a texture pack's relief, the flames left to the fire renderer, the full-bright view, the tree detail.
    bool materials = false, atmosphere = false, reflections = false, cloud_shadows = false;
    bool relief = true, hide_flames = false, unlit = false;
    bool classic_smooth = false; // LightingMode::SmoothClassic (ZoneRenderer::set_classic_smooth)
    // SceneOptions::depth_prepass: in the modern lighting the zone's opaque draws go into the depth first, then are
    // coloured testing equal (rhi::Zone::depth), as ZoneRenderer::draw_depth and draw do.
    bool depth_prepass = false;
    float lod_scale = 1.0f;
    // The scene's height in rendered pixels (PortableEffects::scene_pixels), for the ground's levels
    // (render/ground_levels.h); 0 draws level 0 everywhere.
    std::uint32_t height = 0;
    // The zone's light pass (render/zone_light_pass.h, rhi::Zone::light), as ZoneRenderer::light_pass_ready decides
    // it: the option's rate (SceneOptions::zone_light), the device's coarse shading (Renderer::shades_coarse), the
    // scene's samples, and its width in rendered pixels, with `height` the pixels the pre-pass's triangles cover.
    ZoneLightRate zone_light = ZoneLightRate::Off;
    bool shades_coarse = false;
    std::uint32_t samples = 1;
    std::uint32_t width = 0;
    ZoneLightForce zone_light_force = ZoneLightForce::Auto; // /debug_zone_light (temporary)
    // The zone lights' shadows (render/lamp_shadow_plan.h), with a module that draws them: the cubes of the zone to
    // draw this frame (rhi::Zone::lamp_faces), the live cubes (their animated parts drawn over the copied cache), and
    // each zone light's shadow entry this frame (empty: none has one).
    std::span<const LampCube> lamp_cubes;
    std::span<const LampLive> lamp_live;
    std::span<const std::int32_t> lamp_shadows;
};

// Convert the client's reverse depth projection to the RHI clip volume.
glm::mat4 scene_projection(const FlyCamera& camera, int width, int height, float far_plane);

// Immutable zone geometry, grouped into material batches and culled on the host.
// All module backends receive the same vertices, textures and draw order.
class PortableZone {
public:
    // With `gpu` (the build's options) and a module that draws the zone (rhi::kDrawsZone): the Vulkan renderer's
    // build (render/zone_build.h) uploaded once, drawn by the module with its shaders from finish's rhi::Zone; append
    // then adds nothing. Else the zone as draws (append), as every module drew it before.
    PortableZone(Renderer& renderer, const assets::Zone& zone, const ZoneRenderOptions* gpu = nullptr);
    ~PortableZone();
    PortableZone(const PortableZone&) = delete;
    PortableZone& operator=(const PortableZone&) = delete;
    void set_scene_light(const game::SceneLight& light);
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_projection, const glm::vec3& eye,
                std::uint64_t time_ms, ScenePass pass = ScenePass::Classic);
    std::optional<float> water_height(const glm::mat4& view_projection, const glm::vec3& eye) const;
    // The module draws this zone (the GPU path): give it finish's rhi::Zone.
    bool draws_itself() const { return gpu_ != nullptr; }
    // Whether the zone has water surfaces, as ZoneRenderer::has_water: known on the GPU path alone (its build's water
    // draws), none without it.
    std::optional<bool> has_water() const;
    // The GPU path draws the land round the zone too (render/horizon.h), as ZoneRenderer does: whether it shows (off
    // until set), and what it was built from (null without the GPU path or without land).
    void set_distant(bool show);
    std::shared_ptr<const HorizonBuild> horizon_build() const;
    // The frame's zone (the GPU path; null otherwise), valid until the next call.
    const rhi::Zone* finish(const PortableZoneScene& scene);
    // The GPU path's lamps as the particles light by them (ZoneRenderer::share_light_grid's particle_lamps), at
    // `strength` (the lighting's vision.w); null without a build or a grid.
    const ParticleLampGrid* particle_lamps(float strength);
    // The zone's lights changed (the fires' lights, assets::refresh_fire_lights): the GPU path's light grid built and
    // uploaded again from `zone`'s, as ZoneRenderer::refresh_light_grid; the particles' lamps with it. Nothing without
    // the GPU path.
    void refresh_lights(const assets::Zone& zone);
    // For the sun cascades kept between frames (PortableEffects::keep_shadows), as ZoneRenderer answers them: what of
    // the casters in `view` (a kept cascade's) moves this frame with `wind` (SceneLighting::wind; render/zone_draw_plan.h
    // ZoneMovingCasters::motion: a swaying plant keeps the cascade's slower pace), and whether an animated cut-out among
    // the casters shows another frame at `seconds` than at the last call (then every cascade is drawn afresh). Without
    // the GPU path every view is busy and no frame changes.
    ShadowMotion shadow_casters_move(const Frustum& view, const glm::vec4& wind) const;
    bool set_shadow_time(double seconds);
    // After finish: the animated cutouts in the reach of each of its lamp cubes (PortableZoneScene::lamp_cubes), by
    // cube, for LampShadowPlan::built. Empty without the GPU path.
    std::span<const std::vector<ShadowCutout>> lamp_cutouts() const;
    // ... and the animated chunks in each one's reach, which its cache leaves out (drawn into its live cube).
    std::span<const std::vector<PointShadowChunk>> lamp_moving() const;

    struct Gpu;

private:
    struct Data;
    std::unique_ptr<Data> data_;
    std::unique_ptr<Gpu> gpu_;
};

} // namespace hailstone::render
