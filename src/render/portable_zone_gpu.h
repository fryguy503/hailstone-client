#pragma once

// PortableZone's GPU path (render/portable_zone.h): the Vulkan renderer's build of the zone (render/zone_build.h),
// uploaded once, and each frame's rhi::Zone planned as ZoneRenderer plans its passes (render/zone_draw_plan.h).

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <glm/glm.hpp>

#include "game/scene_light.h"
#include "render/ground_levels.h"
#include "render/point_shadows.h"
#include "render/portable_zone.h"
#include "render/rhi.h"
#include "render/scene_lighting.h"
#include "render/zone_build.h"
#include "render/zone_draw_plan.h"

namespace hailstone::render {

// zone.vert / zone.frag's Scene block (ZoneRenderer's SceneUniforms).
struct ZoneSceneBlock {
    glm::mat4 view_proj{1.0f};
    glm::vec4 fog_color{0.0f};
    glm::vec4 fog{0.0f}; // start, end, k (seconds of a_fTime), density
    glm::vec4 camera_pos{0.0f};
    SceneLighting lighting{};
};
static_assert(sizeof(ZoneSceneBlock) % 16 == 0 && sizeof(ZoneSceneBlock) <= rhi::Zone::kMaxSceneBytes);

// zone_mirror.vert / .frag's push block (ZoneRenderer::prepare_reflection's MirrorPush).
struct ZoneMirrorPush {
    glm::mat4 vp{1.0f};
    glm::vec4 plane_slot{0.0f}; // the water's height, the draw's texture slot
    glm::vec4 daylight{0.0f};
};
static_assert(sizeof(ZoneMirrorPush) <= sizeof(rhi::ZoneRun::push));

struct PortableZone::Gpu {
    explicit Gpu(Renderer& owner) : renderer(owner) {}
    ~Gpu();
    Renderer& renderer;
    // The build, its images uploaded and dropped.
    ZoneBuild build;
    std::vector<const ZoneDraw*> water; // the water draws, in the build's order
    bool blends_background = false;     // a draw blends over the background (zone_blends_background)
    bool distant = false;               // the land round the zone is drawn (PortableZone::set_distant)
    std::vector<glm::vec3> origins;     // each instance's place (ZoneLod)
    // Each ground block's level (render/ground_levels.h), chosen each frame as ZoneRenderer chooses them.
    std::vector<std::uint8_t> ground_levels;
    float ground_limit = kGroundPixelError;
    // The sun casters that move or sway (PortableZone::shadow_casters_move), the animated cut-outs among the draws and
    // the clock their frames were last checked at (set_shadow_time).
    ZoneMovingCasters moving_casters;
    std::vector<ShadowCutout> cutouts;
    std::uint64_t shadow_ms = 0;
    rhi::Buffer vertices, instances, indices;
    rhi::Buffer grid[3]{};
    rhi::Buffer ground_layers; // ZoneBuild::ground_layers (rhi::Zone::ground_layers)
    std::vector<rhi::Texture> textures; // by slot, then the reflection's slot (white until the module puts it there)
    std::uint32_t mirror_slot = 0;
    std::vector<std::int32_t> lamp_shadows; // each light's shadow entry this frame (PortableZoneScene::lamp_shadows)
    // The frame's lamp caches: the reach of the one being planned, and each one's animated cutouts
    // (PortableZone::lamp_cutouts).
    ZonePointReach lamp_reach;
    std::vector<std::vector<ShadowCutout>> lamp_cutouts;
    std::vector<std::vector<PointShadowChunk>> lamp_moving; // each one's animated chunks (PortableZone::lamp_moving)
    // The classic light (set_scene_light), as ZoneRenderer keeps it in its scene block.
    game::SceneLight light{};
    bool lit = false;
    // The frame's: the blocks, the motion rows, the lamp constants, the runs, and the wind's clock a frame ago.
    ZoneSceneBlock scene, casters;
    std::vector<ZoneMotionRow> motion_rows, last_rows;
    std::vector<std::vector<glm::mat4>> poses;
    std::vector<glm::vec4> lamp_constants;
    std::vector<rhi::ZoneRun> runs;
    // The opaque runs over the pre-pass the light pass would light (zone_in_light_pass), by their place in `runs`, and
    // its choice from frame to frame (ZoneRenderer::light_pass_ready's).
    std::vector<std::uint32_t> lit_runs;
    ZoneLightSwitch light_switch;
    std::vector<const ZoneDraw*> order;
    std::vector<ZoneAlphaChunk> alpha;
    rhi::Zone zone{};
    std::optional<double> last_seconds;
    float last_time = 0.0f;
};

// The GPU path for `zone`, or null where its build failed (the draws' path then stands in).
std::unique_ptr<PortableZone::Gpu> make_gpu(Renderer& renderer, const assets::Zone& zone,
                                            const ZoneRenderOptions& options);
void gpu_scene_light(PortableZone::Gpu& gpu, const game::SceneLight& light);
// The light grid built and uploaded (again) from `zone`'s lights (PortableZone::refresh_lights).
void gpu_light_grid(PortableZone::Gpu& gpu, const assets::Zone& zone);
std::optional<float> gpu_water_height(const PortableZone::Gpu& gpu, const glm::mat4& view_proj, const glm::vec3& eye);
const rhi::Zone* gpu_finish(PortableZone::Gpu& gpu, const PortableZoneScene& scene);

} // namespace hailstone::render
