#pragma once

#include "render/scene_options.h"

#include "render/zone_liquid.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "assets/object_animation.h"
#include "assets/zone_flora.h"
#include "render/ground_levels.h"
#include "render/cull_choice.h"
#include "render/culling.h"
#include "render/depth_tiles.h"
#include "render/detail_reach.h"
#include "render/gpu.h"
#include "render/horizon.h"
#include "render/light_grid.h"
#include "render/lod_bands.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"
#include "render/shadows.h"
#include "render/vk_context.h"
#include "render/zone_build.h"
#include "render/zone_draw_plan.h"
#include "render/zone_light_pass.h"
#include "render/zone_plain_build.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets {
struct Zone;
struct Mesh;
}
namespace hailstone::game {
struct ViewDistance;
struct SceneLight;
}

namespace hailstone::render {

// Descriptor bindings 1..3, 5 and 6 must change together. The mapped spans follow their shadow buffers.
struct ZoneLightBuffers {
    std::array<Buffer, 3> grid{};
    std::array<Buffer, VkContext::kFramesInFlight> shadows{};
    std::array<Buffer, VkContext::kFramesInFlight> constants{};
    std::array<std::span<std::int32_t>, VkContext::kFramesInFlight> mapped{};

    void destroy(VmaAllocator allocator) {
        for (auto& b : grid) b.destroy(allocator);
        for (auto& b : shadows) b.destroy(allocator);
        for (auto& b : constants) b.destroy(allocator);
    }

    // Until every allocation and the upload succeed, the renderer still owns the complete old set.
    template<class Build, class Release, class Retire>
    void replace(Build build, Release release, Retire retire) {
        ZoneLightBuffers next;
        try {
            build(next);
        } catch (...) {
            release(next);
            throw;
        }
        retire(std::exchange(*this, next));
    }
};

struct ZoneRenderStats {
    std::size_t triangles = 0;
    std::size_t draws = 0;
    std::size_t textures = 0;
    std::size_t missing_textures = 0;
    std::size_t chunks = 0; // the boxes the passes cull by
    // What making the renderer from a prepared zone cost on the calling thread, in milliseconds, by step: the
    // uploads (textures staged, buffers), the descriptor sets, and the pipelines.
    float upload_ms = 0.0f, descriptors_ms = 0.0f, pipelines_ms = 0.0f;
};

// The zone texture array's size in its descriptor set layout, for a zone of `textures` on a device whose arrays hold
// `max_sampled_images` (VkCaps): one bound for every zone, kZoneTextureBound or the device's limit, so the pipeline
// layout, and with it the pipeline cache's key, is the same from one zone to the next. Sized by each zone's own count,
// every zone load compiled its pipelines afresh, ~370 ms of its upload on the frame's thread. The binding has
// a variable count: the set is allocated with the zone's own. A zone with more textures than the bound keeps its count.
inline constexpr std::uint32_t kZoneTextureBound = 0xffff; // as the actor renderer's
std::uint32_t zone_texture_layout_count(std::uint32_t textures, std::uint32_t max_sampled_images);

// What the zone's passes drew since the last ZoneRenderer::take_drawn: triangles and draw calls into the scene (draw)
// and into the shadow map's layers (draw_shadow, draw_point_shadow); the culling's measure.
struct ZoneDrawn {
    std::size_t triangles = 0;
    std::size_t calls = 0;
    std::size_t shadow_triangles = 0;
    std::size_t shadow_calls = 0;
};

// The CPU half of the zone's texture upload, off the main thread: each image gets the mip levels that
// UploadBatch::texture would build (prepare_texture_image), in groups of a few images so only those are held twice.
// `gpu_mips` leaves an opaque power-of-two colour image's chain to the GPU, as the upload does when it can blit an
// sRGB view and no shared cache needs the CPU chain. `threads` 0 uses what the machine can give, like the triangle
// order; the bytes do not depend on it.
void prepare_zone_texture_levels(std::span<ZoneTextureImage> images, bool gpu_mips, unsigned threads = 0);

// ZonePhase: render/zone_draw_plan.h.

// Draws a zone's static geometry: terrain plus every placed object, merged into
// one vertex and index buffer and grouped into one draw per material. Each draw
// is cut into chunks with a bounding box, and every pass draws only the chunks
// its view can reach (render/culling.h): the camera's frustum, the sun cascades'
// boxes, the cover and water maps' square, the lights' reach.
class ZoneRenderer {
public:
    // WLD details blend in the opaque group, including over bases that may leave depth clear.
    // Those zones still need their sky/background before the group.
    bool opaque_blends_background() const { return opaque_blends_background_; }
    // The CPU half of the build (geometry, chunks, decoded textures with their mip chains): ZoneRenderer::prepare,
    // on any thread; the constructor taking it uploads it.
    struct Prepared;
    // Carries the renderer's own function, so a caller outside the renderer's module can let the data go.
    struct PreparedDeleter {
        void (*destroy)(Prepared*) = nullptr;
        void operator()(Prepared* p) const { destroy(p); }
    };
    using PreparedPtr = std::unique_ptr<Prepared, PreparedDeleter>;
    // `max_images`: the device's sampled image limit (VkContext::caps().max_sampled_images).
    // `gpu_mips`: the GPU may build opaque power-of-two colour chains (the device can blit an sRGB view and no shared
    // cache needs the CPU chain). `drop_empty_leaves`: for a scene of one sample a pixel (render/leaf_sheets.h).
    // `far_reach`: for the calm distance beside SMAA (render/far_reach.h).
    static PreparedPtr prepare(const assets::Zone& zone, const ZoneRenderOptions& options, std::uint32_t max_images,
                               ZoneStreamLimits limits = {}, bool gpu_mips = true, bool drop_empty_leaves = false,
                               bool far_reach = false);
    // What prepare() takes from the device, as values: read on the thread that owns the device, the build itself runs
    // on any. Data built with other values than the device's now must not become a renderer.
    struct DeviceInputs {
        std::uint32_t max_images = 0;
        ZoneStreamLimits limits;
        bool gpu_mips = true;
        bool drop_empty_leaves = false;
        // One sample and no temporal upscaler: SMAA and its calm distance can come on without a new zone.
        bool far_reach = false;
        bool operator==(const DeviceInputs&) const = default;
    };
    static DeviceInputs device_inputs(VkContext& vk);
    // As the constructor from a zone prepares it.
    static PreparedPtr prepare(const assets::Zone& zone, const ZoneRenderOptions& options, const DeviceInputs& device);
    using Prepare = PreparedPtr (*)(const assets::Zone&, const ZoneRenderOptions&, const DeviceInputs&);
    // The prepared data's size in bytes (vertices, indices, textures as uploaded), for the logs.
    static std::size_t prepared_bytes(const Prepared& prepared);
    // What a prepare built: the vertices and indices in the buffers, the instances (the identity not counted), the
    // triangles as drawn (an instanced model's once for each placement) and the draws' chunks.
    struct PreparedCounts {
        std::size_t vertices = 0, indices = 0, instances = 0, triangles = 0, chunks = 0;
        std::size_t textures = 0, pack_map_lookups = 0;
        std::size_t absent = 0, undecodable = 0, out_of_slots = 0;
        std::size_t water_draws = 0, blended_ground_draws = 0;
        std::size_t data_textures = 0; // excluding slot zero (white)
        std::size_t tangents = 0; // vertices carrying a nonzero packed tangent
    };
    static PreparedCounts prepared_counts(const Prepared& prepared);
    static bool prepared_blends_background(const Prepared& prepared);
    // What a prepare built of the land (render/horizon.h): the build it keeps, and the land's ground triangles.
    struct PreparedLand {
        std::shared_ptr<const HorizonBuild> build;
        std::size_t triangles = 0;
        std::size_t water_triangles = 0;  // the land's sea
        bool water_two_sided = true;      // all of it drawn from both faces
        std::size_t trees = 0;            // the land's trees (Draw::land_trees' placements)
        std::size_t tree_kinds = 0;       // of how many of the zone's trees
    };
    static PreparedLand prepared_land(const Prepared& prepared);
    // The draws' chunks as built, for the ground levels: each one's block (or kNoGroundCell) and its index range at
    // levels 0, 1 and 2, with the indices and the vertices' places they point into.
    struct PreparedGround {
        std::size_t blocks = 0;
        std::vector<std::uint32_t> block;
        std::vector<std::array<IndexRange, 3>> ranges;
        std::vector<std::uint32_t> indices;
        std::vector<glm::vec3> positions;
    };
    static PreparedGround prepared_ground(const Prepared& prepared);
    // Opaque cover-map triangles before culling, counting every placement.
    static std::size_t prepared_cover_triangles(const Prepared& prepared);
    // The detail layers' triangles that draw() would not leave out as too far from `eye` (detail_shows), before the
    // frustum.
    static std::size_t prepared_detail_triangles(const Prepared& prepared, glm::vec2 eye, float fog_end);

    ZoneRenderer(VkContext& vk, const assets::Zone& zone, const std::filesystem::path& shader_dir,
                 const ZoneRenderOptions& options = {});
    ZoneRenderer(VkContext& vk, PreparedPtr prepared, const std::filesystem::path& shader_dir);
    virtual ~ZoneRenderer();
    ZoneRenderer(const ZoneRenderer&) = delete;
    ZoneRenderer& operator=(const ZoneRenderer&) = delete;

    // The chunks in `view_proj`'s frustum.
    virtual void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                      const game::ViewDistance& view, double time_seconds, ZonePhase phase = ZonePhase::All);
    // The translucent phase in two parts, drawn as draw's in two calls: its modern water (first in its order) alone
    // (`water`), then the rest. The GPU passes time the water apart ("zone water", as the Direct3D 12 module's).
    virtual void draw_translucent_part(const FrameInfo& frame, const glm::mat4& view_proj,
                                       const glm::vec3& camera_pos, const game::ViewDistance& view,
                                       double time_seconds, bool water);
    // The opaque and alpha-tested geometry into the scene's depth buffer, before draw's opaque phase
    // (SceneOptions::depth_prepass): the colour pass then tests equal and writes no depth.
    virtual bool gpu_visibility();
    virtual void cull_opaque(const FrameInfo& frame);
    // For the hidden characters (render/depth_tiles.h), once a frame, after the pre-pass has been queued and before the
    // characters are: whether this frame's depth, drawn with `view_proj` from `eye`, must be read back
    // (capture_depth_tiles, once the whole pre-pass is recorded). `actor_draws`: the characters' last frame
    // (ActorRenderer::scene_draws). After it still_depth gives the tiles that hold in this frame, or null.
    virtual bool wants_depth_tiles(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& eye,
                                   std::size_t actor_draws);
    virtual void capture_depth_tiles(const FrameInfo& frame, const glm::mat4& view_proj);
    virtual const DepthTiles* still_depth() const;
    // Right after cull_opaque, in the scene's rendering: the depth of the blocks the pre-pass left out as hidden last
    // time and that show in this frame's test. Only where depth_late_pending.
    virtual bool depth_late_pending() const { return late_pending_; }
    virtual void draw_depth_late(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                                 const game::ViewDistance& view, double time_seconds);
    virtual void draw_depth(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                            const game::ViewDistance& view, double time_seconds);
    // The zone's light in a pass of its own (render/zone_light_pass.h, SceneOptions::zone_light): after draw_depth and
    // before draw's opaque phase, on the frame's thread with no scene draws queued (it splits the scene's rendering:
    // VkContext::zone_light_pass), the lit draws over the pre-pass write their light without the sun's direct term,
    // at the option's rate; draw's opaque phase then reads it. light_pass_ready: whether this frame may run it (true
    // does not promise that draw_light will: it also needs this frame's pre-pass). It runs only where the lamp light in
    // view pays for it (zone_light_pays), weighed once a frame.
    virtual bool light_pass_ready(const glm::mat4& view_proj);
    // The lamp light the last weighing found (light_pass_ready; zone_light_work), 0 before the first.
    float light_work_weighed() const { return light_switch_.work; }
    // /debug_zone_light (temporary): the light pass as weighed, or forced on or off where it can run.
    void set_light_force(ZoneLightForce force) { light_switch_.force = force; }
    virtual bool draw_light(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                            const game::ViewDistance& view, double time_seconds);
    // The opaque and alpha-tested geometry into shadow cascade `cascade`, between VkContext::begin_shadow_cascade and
    // end_shadow_cascade; the cascades come from the last set_lighting. With kCoverLayer, the cover map
    // (render/cover_map.h): the opaque geometry only; with kWaterLayer, the water map: the water surfaces only. Only
    // the chunks in the layer's view, from the same set_lighting (the cascade's matrix, the maps' square).
    void draw_shadow(const FrameInfo& frame, std::uint32_t cascade);
    // What moves of what draw_shadow draws into a cascade with view volume `view`: the animated objects' parts are
    // busy, and with `wind` the swaying plants sway (the strongest counts).
    ShadowMotion shadow_casters_move(const Frustum& view, const glm::vec4& wind) const;
    // Before the shadow passes, with the same time as draw(). True when a cutout changes the sun's casters.
    virtual bool set_shadow_time(double time_seconds);
    std::uint64_t shadow_texture_ms() const { return shadow_texture_ms_; }
    // The solid geometry within `radius` of `light`, found once for the light's six faces (point_reach: the chunks in
    // its sphere, in drawing order); then into face `face` of its shadow cube (render/point_shadows.h) those on the
    // face's side of it, between VkContext::begin_point_shadow and end_point_shadow; the plants at rest.
    using PointReach = ZonePointReach; // render/zone_draw_plan.h zone_point_reach
    void point_reach(const glm::vec3& light, float radius, PointReach& out, bool cached = false) const;
    static PointReach prepared_point_reach(const Prepared& p, const glm::vec3& light, float radius, bool cached);
    // With `touched`, each chunk drawn adds its box there.
    void draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                           std::span<const PointShadowChunk> chunks, std::uint32_t face,
                           PointShadowTouched* touched = nullptr);
    // What else the reflection shows, drawn last in its pass (its target and depth bound, its viewport set): the
    // mirrored view and the water's height. The fires' (FireRenderer::draw_reflection).
    using MirrorDraw = std::function<void(const FrameInfo& frame, const glm::mat4& view_proj, float height)>;
    // After sky and actor preparation, before recording the zone's drawing commands.
    virtual void prepare_reflection(const FrameInfo& frame, const glm::mat4& vp, glm::vec3 eye,
                                    VkDescriptorImageInfo clouds, class ActorRenderer* actors = nullptr,
                                    class ObjectRenderer* objects = nullptr, const MirrorDraw& also = {});
    // Whether the zone has water surfaces (the water map is worth drawing).
    bool has_water() const { return !water_draws_.empty(); }
    // Conservative test for the water pass's opaque-scene colour dependency. Use the same camera as draw().
    virtual bool water_in_view(const glm::mat4& view_proj) const;
    // One water draw's part of water_in_view: a distant one only while the distant land shows, its box in the
    // frustum, and one of its chunks' boxes in it too (chunks: anything with box_min and box_max).
    template <class Chunks>
    static bool water_draw_seen(const Frustum& frustum, bool show_distant, bool distant, const Box& box,
                                const Chunks& chunks) {
        if (distant && !show_distant) return false;
        if (!box_in_frustum(frustum, box)) return false;
        for (const auto& chunk : chunks)
            if (box_in_frustum(frustum, {chunk.box_min, chunk.box_max})) return true;
        return false;
    }
    // The zone's animation clock (assets/object_animation.h), ms since the zone was loaded: the objects that play their
    // own animation are drawn where it has them at this time, from the next pass of the frame on.
    void set_animation_time(std::uint64_t ms) { animation_ms_ = ms; }
    // Whether what draw_shadow draws into the cover or water map (kCoverLayer, kWaterLayer) moves from frame to frame
    // in the map's view, from the last set_lighting: the plants' swaying parts, with wind.
    virtual bool map_moves(std::uint32_t layer) const;
    // A number no other zone renderer made in this run has (what the cover and water maps show).
    std::uint64_t id() const { return id_; }
    // The modern lighting's backdrop where no sky is drawn, from the last set_lighting (shaders/underwater.frag): the
    // haze as it is infinitely far away, its glow towards the sun too; with the camera under water
    // (render::set_underwater), the open water, its colour and light shafts. Draw it first in the scene.
    virtual void draw_backdrop(const FrameInfo& frame, const glm::mat4& view_proj);
    // The land round the zone (render/horizon.h), built from its terrain while preparing it: what was measured, and whether draw and draw_depth draw it (off until set; the modern lighting outdoors).
    const HorizonLand& horizon() const { return horizon_; }
    // What the land was built from (its field: how far each square lies past the zone's edge); null without land.
    const std::shared_ptr<const HorizonBuild>& horizon_build() const { return horizon_build_; }
    void set_distant(bool show) { show_distant_ = show; }

    const ZoneRenderStats& stats() const { return stats_; }
    // The counts since the last call; they start again from zero.
    ZoneDrawn take_drawn() { return std::exchange(drawn_, ZoneDrawn{}); }
    void set_vertex_lighting(VertexLighting mode) { lighting_ = mode; }
    // The frame's lighting constants (game::compute_scene_light).
    virtual void set_scene_light(const game::SceneLight& light);
    // The modern mode's switch, daylight and dynamic lights (render/scene_lighting.h); classic: params.x 0.
    virtual void set_lighting(const SceneLighting& lighting);
    // Record before rendering, after the frame slot's fence has passed.
    virtual void update_ray_light(const FrameInfo& frame, SceneLighting& lighting);
    // Call before recording any world passes, including secondary buffers.
    virtual void share_light_grid(FrameInfo& frame, const glm::mat4* scene_view = nullptr);
    // On the frame thread after its slot is free, before any shadow or scene recording (including workers).
    virtual void stream_textures(const FrameInfo& frame, glm::vec3 eye);
    // Between frames, after a change to the game's named environmental fires.
    virtual void refresh_light_grid(const assets::Zone& zone);
    // The smooth classic lighting (LightingMode::SmoothClassic, Hailstone's own): the classic region light per pixel
    // instead of per vertex (shaders/zone.frag; SceneLighting::ambient.w). No effect on the modern lighting.
    void set_classic_smooth(bool on) { scene_.lighting.ambient.w = on ? 1.0f : 0.0f; }
    // Turns the depth pre-pass on or off from the next frame (SceneOptions::depth_prepass: display.depth_prepass, the
    // Options window's Depth Pre-pass). On the main thread, before the frame is recorded.
    void set_depth_prepass(bool on) { depth_prepass_on_ = on; }
    // Whether a frame draws the pre-pass (draw_depth): switched on, its pipelines built, in the modern lighting.
    static bool prepass_draws(bool on, bool built, bool modern) { return on && built && modern; }
    // Whether draw_depth records only the cut-outs' depth, and draw's opaque phase their colour after the solid ground's:
    // zone_cutout_prepass.
    bool cutout_prepass() const {
        return zone_cutout_prepass(prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting()),
                                   vk_.draws_tile_part(tile_part::kCutoutPrepass),
                                   static_cast<std::uint32_t>(vk_.scene_samples()));
    }
    // Whether draw_depth records the whole zone's depth.
    bool full_prepass() const {
        return prepass_draws(depth_prepass_on_, depth_prepass_built_, modern_lighting()) && !cutout_prepass();
    }
    // Whether zone_shadow.frag would keep every texel of a caster: it has no alpha test. A NaN counts as solid, as in
    // the shader's own comparison.
    static bool shadow_is_solid(float alpha_ref) { return !(alpha_ref > 0.0f); }
    // Whether zone_depth.frag would keep every pixel of a draw: no alpha test (a NaN reference tests nothing), no
    // fading level of detail, and no isometric cut this frame. The pre-pass draws such a draw with no pixel shader.
    static bool depth_is_solid(float alpha_ref, bool banded, bool cut) {
        return zone_depth_is_solid(alpha_ref, banded, cut);
    }
    // Whether draw's opaque phase may come after the opaque objects and characters: over the pre-pass it tests equal
    // and writes no depth, so what covers the zone fails the test and is not shaded. Not where the details blend over
    // the background (opaque_blends_background): they write no depth, and an object behind one would gain its blend.
    static bool colour_after_opaque(bool prepass, bool blends_background) {
        return zone_colour_after_opaque(prepass, blends_background);
    }
    bool colour_after_opaque() const {
        return !draws_.empty() && colour_after_opaque(full_prepass(), opaque_blends_background_);
    }
    // Whether the background (sky, haze, water backdrop) goes right after the pre-pass, before the zone's colour.
    // Where WLD details blend over the background it must lie under them, so it cannot wait for the opaque zone;
    // the pre-pass's depth already holds the opaque zone (the details write none), so the background's equal test at
    // the clear depth shades only the samples the zone leaves open. Without the pre-pass it is drawn first.
    static bool background_after_prepass(bool prepass, bool blends_background) { return prepass && blends_background; }
    bool background_after_prepass() const {
        return !draws_.empty() && background_after_prepass(full_prepass() || cutout_prepass(), opaque_blends_background_);
    }
    // How far the replacement models' levels of detail reach (render/lod_bands.h), times their own distances: the
    // tree detail setting (display.tree_detail). 0.25 to 4.
    void set_lod_scale(float scale) { lod_scale_ = std::clamp(scale, 0.25f, 4.0f); }
    // Forgets what the Adaptive culling and the light pass chose and weighed, as in a new renderer (the viewer's
    // --tour, between stops).
    virtual void restart_choices();
    // Leaves the placed objects' flame meshes out of draw (the modern lighting draws its own: render/fire_renderer.h).
    void set_hide_flames(bool hide) { hide_flames_ = hide; }
    // A texture pack's height maps drawn in relief (zone.frag; display.relief), from the next draw.
    void set_relief(bool on) { relief_ = on; }

private:
    using Pass = ZonePass;
    using Liquid = ZoneLiquid;
    using Draw = ZoneDraw;
    using Chunk = ZoneChunk;
    using Motion = ZoneMotion;

    // render/zone_build.h's predicates.
    static bool casts_shadow(const Draw& d) { return zone_casts_shadow(d); }
    static bool casts_instanced_cover(const Draw& d) { return zone_casts_instanced_cover(d); }
    float lod_scale_ = 1.0f; // set_lod_scale
    // The camera's position the levels of detail are chosen by: the last begin_draw's (the shadow passes, drawn
    // before it in a frame, take the frame before's).
    glm::vec3 lod_eye_{0.0f};
    static bool in_depth_prepass(const Draw& d) { return zone_in_depth_prepass(d); }
    // The two ways reveal_discard (lighting.glsl) can cut the scene.
    bool isometric_cut() const {
        return scene_.lighting.reveal_origin.w > 0.0f || scene_.lighting.reveal_roof.w > 0.0f;
    }
    // The modern lighting (set_lighting), not the classic.
    virtual bool modern_lighting() const;
    static bool blends_background(const Draw& d) { return zone_blends_background(d); }
    static bool blended_ground(const Draw& d) { return zone_blended_ground(d); }

    void upload(Prepared& prepared);
    void list_moving_casters();
    void create_descriptors();
    void write_texture_set(VkDescriptorSet set);
    void create_pipelines(const std::filesystem::path& shader_dir);
    // Makes create_pipelines' again, but for the mirror's, where VkContext::far_steady has changed: SMAA is switched
    // without a new zone. Before the frame's first draw.
    void follow_far_steady();
    void create_shadow_pipeline(const std::filesystem::path& shader_dir);
    void create_shadow_pipeline(const std::filesystem::path& shader_dir, bool point);
    void create_underwater_pipeline(const std::filesystem::path& shader_dir);
    static void prepare_light_grid(Prepared& prep, const assets::Zone& zone, bool shadow_keys);
    // The lamp shadow entries' buffers for lights with shadow keys `keys`, all none; and this frame's into them, from
    // the scene's point shadow fields.
    void create_lamp_shadows(ZoneLightBuffers& buffers, std::size_t lights);
    void write_lamp_shadows(std::uint32_t frame_slot);
    // The lamp constants' buffers for `count` lights, and the pipeline that fills them; and this frame's into them
    // (shaders/zone_lamps.comp), before any pass that reads them.
    void create_lamp_constants(ZoneLightBuffers& buffers, std::size_t count);
    void create_lamp_pipeline(const std::filesystem::path& shader_dir);
    void compute_lamp_constants(const FrameInfo& frame);
    void upload_scene(std::uint32_t frame_slot);
    // This frame slot's scene block from scene_ (upload_scene's last step but the instances' poses).
    void write_scene_block(std::uint32_t frame_slot);
    void update_light_grid(std::uint32_t frame_slot);
    // What draw and draw_depth share: the geometry and the sets bound, the frame's scene uploaded. Returns the time
    // in milliseconds.
    std::uint64_t begin_draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                             const game::ViewDistance& view, double time_seconds);
    // Draw `d`'s own state: its culling and its push constants, with zone.frag's `flags`.
    void bind_draw(VkCommandBuffer cmd, const Draw& d, std::uint32_t flags, std::uint64_t time_ms);
    void bind_draw(VkCommandBuffer cmd, const Draw& d, const struct ZonePush& pc);

    // Delegate before allocating, so a failed build runs the renderer's normal cleanup.
    explicit ZoneRenderer(VkContext& vk);
    VkContext& vk_;
    std::uint64_t id_ = 0;
    ZoneRenderStats stats_;
    VertexLighting lighting_ = VertexLighting::Classic;
    bool hide_flames_ = false;
    bool relief_ = true;
    struct SceneUniforms { // std140, zone.vert's Scene block
        glm::mat4 view_proj{1.0f};
        glm::vec4 fog_color{0.0f};
        glm::vec4 fog{0.0f}; // start, end, k (seconds of a_fTime), density
        glm::vec4 camera_pos{0.0f};
        SceneLighting lighting{}; // render/scene_lighting.h; the classic fields from set_scene_light
        glm::vec4 far_jitter{0.0f}; // xy: VkContext::far_jitter; zone.vert's HAILSTONE_FAR_STEADY build reads it
    };
    SceneUniforms scene_{};
    // The wind's clock a frame ago (lighting.time.y, zone.vert's motion under the temporal upscaler): `wind_time_` is
    // this frame's, for the frame `wind_frame_` (VkContext::frames_begun).
    float wind_time_ = 0.0f, wind_time_before_ = 0.0f;
    std::uint64_t wind_frame_ = 0;
    std::array<Buffer, VkContext::kFramesInFlight> scene_buffers_{};
    std::array<void*, VkContext::kFramesInFlight> scene_mapped_{};
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> scene_sets_{};
    std::uint64_t shadow_texture_ms_ = 0;
    std::vector<ShadowCutout> shadow_cutouts_;
    ZoneMovingCasters moving_casters_; // the sun casters' chunks that move (shadow_casters_move)
    std::vector<Draw> draws_;
    std::vector<const Draw*> water_draws_; // draws_ is fixed once the zone's geometry has been uploaded
    std::vector<const Draw*> draw_order_; // draw()'s order of draws, reused from call to call
    std::optional<bool> water_part_;      // draw_translucent_part's, while its draw runs
    bool opaque_blends_background_ = false; // opaque_blends_background, worked out once draws_ is set
    // The levels of detail as the scene picks them: by lod_eye_ and the tree detail (render/zone_draw_plan.h ZoneLod).
    ZoneLod lod() const { return {instance_origins_, lod_eye_, lod_scale_}; }
    bool lod_shows(const Draw& d, const Chunk& c, LodPick pick = {}) const { return lod().shows(d, c, pick); }
    // Where each instance stands (GpuInstance's translation), for lod_shows.
    std::vector<glm::vec3> instance_origins_;
    // Binds the vertex, instance and index buffers.
    void bind_geometry(VkCommandBuffer cmd) const;
    // HAILSTONE_EARLY_CULL: "off" draws the whole pre-pass at once; "stale" keeps the first culling result for ever
    // (every frame then starts from a wrong list, as after a jump of the camera).
    static bool early_stale();
    // Whether this frame's pre-pass leaves out hidden blocks; reads the last culling result back.
    bool start_early(const FrameInfo& frame);
    bool early_drawn(std::size_t chunk) const { return (early_bits_[chunk / 32] >> (chunk % 32) & 1u) != 0; }
    bool in_prepass_round(const Draw& d, bool solid, bool cut) const;
    // Writes the animated objects' motions at animation_ms_, and as they were a frame ago, into frame slot
    // `frame_slot`'s motion buffer; once per frame (VkContext::frames_begun).
    void animate_instances(std::uint32_t frame_slot);
    std::vector<Chunk> chunks_;
    // The blocks with refined ground, the level each is drawn at this frame, and the limit in rendered pixels
    // (HAILSTONE_GROUND_PIXELS; 0 draws level 0 everywhere).
    std::vector<GroundCell> cells_;
    std::vector<std::uint8_t> cell_levels_;
    float ground_limit_ = kGroundPixelError;
    void choose_ground_levels(const glm::vec3& eye, std::uint32_t height);
    std::vector<ZoneAlphaChunk> alpha_chunks_; // camera order, reused across frames
    ZoneBandRuns cutout_runs_;                 // the depth pre-pass's, the same
    // The zone_casts_untextured draws merged for the shadow passes, one chunk a cell (render/shadow_chunks.h): its
    // chunks follow the draws' in chunks_, its indices the draws' in the index buffer. Only its chunk fields are set.
    Draw solid_;
    // Records draw `d`'s chunks that `keep` (a predicate on a Chunk) passes, a run of neighbouring chunks in one
    // vkCmdDrawIndexed; `first` runs once before the first, so a draw with nothing to show sets up nothing.
    // `counted`: where its triangles and calls go in drawn_. The depth pre-pass's triangles go in depth_sum_ only: the
    // colour pass draws the same ones.
    enum class Counted : std::uint8_t { Scene, Shadow, Depth, None };
    // `lod`: which level of a banded draw (lod_shows).
    template <class Keep, class First>
    // `ground_levels`: draw each ground block at its level this frame (cell_levels_); the maps that outlive the frame
    // take level 0.
    void draw_chunks(VkCommandBuffer cmd, const Draw& d, Counted counted, Keep&& keep, First&& first, LodPick lod = {},
                     bool ground_levels = true);
    ZoneDrawn drawn_;
    // The zone's lights for the modern lighting's per-pixel pass (render/light_grid.h): the lights with the grid's
    // header, the cells, the cells' light numbers (zone.frag's set 1, bindings 1 to 3).
    ZoneLightBuffers light_buffers_;
    ParticleLampGrid particle_lamps_;
    std::array<bool, VkContext::kFramesInFlight> light_grid_dirty_{};
    // Each zone light's shadowed entry this frame (LampShadowEntries; zone.frag's set 1 binding 5), one buffer per
    // frame in flight, with the lights each last gave an entry.
    static constexpr std::uint32_t kLampShadowBinding = 5;
    // Each scene light's linear colour (kMaxSceneLights of them first), then each zone light's linear colour and
    // flicker, and its linear colour and squared radius for characters and objects, this frame (shaders/zone_lamps.comp
    // LampConstantsGpu; set 1 binding 6), one device buffer per frame in flight, filled by lamp_pipeline_ in
    // share_light_grid.
    static constexpr std::uint32_t kLampConstantsBinding = 6;
    static constexpr std::size_t kLampConstantsPerLamp = 2; // vec4s of LampConstantsGpu
    static constexpr std::uint32_t kLampConstantsGroup = 64; // zone_lamps.comp's local_size_x
    // The scene set's bindings (VkContext::zone_scene_layout).
    static constexpr std::uint32_t kSceneBindings = kLampConstantsBinding + 1;
    std::uint32_t lamp_count_ = 0;
    VkPipelineLayout lamp_layout_ = VK_NULL_HANDLE;
    VkPipeline lamp_pipeline_ = VK_NULL_HANDLE;
    LampShadowEntries lamp_shadows_;
    std::array<std::vector<std::uint32_t>, VkContext::kFramesInFlight> lamp_shadow_written_{};
    Buffer vertex_buffer_;       // ZonePlaceVertex
    Buffer shade_vertex_buffer_; // ZoneShadeVertex, the same vertices
    Buffer ground_layer_buffer_; // ZoneBuild::ground_layers
    Buffer instance_buffer_; // GpuInstance: the identity, then the instanced models' placements
    // The animated objects' moving nodes (assets/object_animation.h). Motion k (>= 1) is node motions_[k - 1].node of
    // animations_[motions_[k - 1].animation]; an instance's normal_row[1].w names the motion its object space goes
    // through before its placement (0: none). Each frame in flight has its motions' rows, now and a frame ago, in a
    // storage buffer (zone.vert's and the shadow shaders' set 1 binding 4), written by animate_instances.
    std::vector<Motion> motions_;
    std::vector<assets::ObjectAnimation> animations_;
    std::vector<std::vector<glm::mat4>> animation_poses_; // per animation, the last animate_instances' motion
    std::vector<std::array<glm::vec4, 3>> motion_rows_;   // per motion, the rows last written (the next frame's past)
    std::array<Buffer, VkContext::kFramesInFlight> motion_slots_{};
    std::array<void*, VkContext::kFramesInFlight> motion_mapped_{};
    std::uint64_t animation_ms_ = 0;
    std::uint64_t animated_frame_ = 0; // VkContext::frames_begun of the last animate_instances (0: none yet)
    Buffer index_buffer_;
    std::vector<Texture> textures_;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    struct Streaming;
    std::unique_ptr<Streaming> streaming_;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> texture_sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    void create_mirror();
    Texture mirror_depth_;
    VkPipeline mirror_pipeline_{};
    VkDescriptorSet mirror_set_{};
    std::uint32_t mirror_slot_ = 0;
    float mirror_z_ = 0.0f;
    std::uint64_t mirror_frame_ = 0;
    bool cloud_shadows_ = false;
    // Set 3: binding 0 the clouds' shade (update_shade), binding 1 the zone's light as its own pass left it
    // (VkContext::zone_light_image, zone.frag kLightFetched). shade_sets_ hold a stand-in there (the first texture), so
    // no draw binds the light target while it is being drawn; light_shade_sets_ hold the target itself, for the colour
    // pass over the light pass alone, written again whenever the scene targets were made again (update_light_shade).
    static constexpr std::uint32_t kShadeSet = 3; // its place in layout_ (begin_draw)
    static constexpr std::uint32_t kShadeCloudBinding = 0;
    static constexpr std::uint32_t kShadeLightBinding = 1;
    // Binding 2: the ground's detail layers (render/ground_layers.h), ground_layer_buffer_, in both.
    static constexpr std::uint32_t kShadeLayersBinding = 2;
    static constexpr std::uint32_t kShadeImages = 2; // the bindings before it
    static constexpr std::uint32_t kShadeBindings = 3;
    VkDescriptorSetLayout shade_layout_{};
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> shade_sets_{};
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> light_shade_sets_{};
    // The VkContext::scene_targets_made count light_shade_sets_ were written at (0: not yet, the stand-in).
    std::array<std::uint64_t, VkContext::kFramesInFlight> light_shade_made_{};
    void update_shade(std::uint32_t slot, VkDescriptorImageInfo clouds);
    void write_shade_image(VkDescriptorSet set, std::uint32_t binding, VkDescriptorImageInfo image);
    // Points light_shade_sets_[slot] at this frame's zone light target; false where there is none. On the frame's
    // thread, before the slot's sets are bound.
    bool update_light_shade(std::uint32_t slot);
    std::filesystem::path shader_dir_; // create_pipelines', for follow_far_steady
    bool pipelines_steady_ = false;    // the pipelines are the steady_* builds (VkContext::far_steady)
    VkPipeline pipelines_[3]{};
    // The opaque pipeline without discard or sample mask output. With motion targets only the tile build has it.
    VkPipeline opaque_solid_pipeline_ = VK_NULL_HANDLE;
    VkPipeline opaque_solid_equal_pipeline_ = VK_NULL_HANDLE;
    // The same four opaque pipelines (blending aside) built for the plain surfaces (zone_plain_surface), where the
    // device has tile memory: the opaque, the equal, and the two without discard. Null elsewhere.
    struct PlainPipelines {
        VkPipeline opaque = VK_NULL_HANDLE, equal = VK_NULL_HANDLE, solid = VK_NULL_HANDLE, solid_equal = VK_NULL_HANDLE;
    } plain_;
    // The zone.frag builds with the plain surfaces fixed on, beside the pipelines above where there is no scene
    // motion or tile memory (zone_plain_build.h).
    zone_plain::Table plain_variants_;
    // pipelines_[1] and [2] for the overlays of the ground (zone_blended_ground): they leave the AO's share of it
    // (the alpha) as it is. Null where the zone draws none.
    VkPipeline ground_blend_pipelines_[2]{};
    // SceneOptions::depth_prepass: the depth-only pipeline, and the opaque colour pipeline that tests equal and writes
    // no depth (the pre-pass wrote it). Built with the zone whether the pre-pass is on or not, so
    // set_depth_prepass switches it from one frame to the next.
    bool depth_prepass_built_ = false;
    bool depth_prepass_on_ = false; // set_depth_prepass
    std::unique_ptr<class RayLighting> ray_light_;
    std::unique_ptr<class ZoneVisibility> visibility_;
    // The hidden characters' test: the pre-pass's chunks whose depth changes while the view stands still, and the
    // count of the changes elsewhere (a texture's finer mips, a ground block's level).
    std::unique_ptr<class DepthTilesPass> tiles_pass_;
    DepthTiles tiles_;
    StillDepth still_{VkContext::kFramesInFlight};
    std::vector<Box> unsteady_chunks_, unsteady_flames_; // the flames': only where they are drawn (set_hide_flames)
    std::uint64_t depth_changes_ = 0;
    static constexpr std::size_t kMostUnsteadyChunks = 4096; // more, as in a forest: no test in this zone
    void list_unsteady_chunks();
    // The Adaptive setting's choice and what it weighs: the last pre-pass's load, the last finished selection, and the
    // frame the light pass last drew the selection in.
    CullChoice choice_;
    // Two-round occlusion culling: each block's last frame as shown (by chunk number), a bit per block this frame's
    // pre-pass drew early, and whether it left any out.
    std::vector<std::uint64_t> last_seen_;
    std::vector<std::uint32_t> early_bits_;
    bool early_ = false, late_pending_ = false;
    std::uint64_t stale_result_ = 0;
    CullLoad depth_load_;
    std::uint64_t depth_sum_ = 0;
    std::optional<CullResult> cull_result_;
    std::uint64_t light_frame_ = 0;
    bool visibility_frame_reported_ = false;
    std::uint64_t visibility_frame_ = 0;
    std::uint64_t choices_from_ = 0; // restart_choices: selections made up to this frame are not taken
    bool depth_drawn_ = false; // draw_depth wrote this frame's depth: the next opaque draw may test equal
    bool cutouts_drawn_ = false; // it wrote the cut-outs' alone (cutout_prepass)
    bool light_drawn_ = false; // draw_light wrote this frame's light: the next opaque draw reads it
    // draw_light's pipeline (zone.frag kLightOnly: into VkContext::zone_light_rendering, depth equal, the shading rate
    // dynamic) and the colour pipeline over it (kLightFetched, as opaque_equal_pipeline_ otherwise); made where the
    // pass can run on this device (light_pass_built).
    VkPipeline light_pipeline_ = VK_NULL_HANDLE;
    VkPipeline opaque_light_pipeline_ = VK_NULL_HANDLE;
    // The opaque, equal and light reading pipelines for ground that shows its detail layers (ZoneDraw::ground_layers):
    // they also mark it for the upscaler. Null without the scene's motion, where the plain ones do.
    VkPipeline ground_pipeline_ = VK_NULL_HANDLE, ground_equal_pipeline_ = VK_NULL_HANDLE;
    VkPipeline ground_light_pipeline_ = VK_NULL_HANDLE;
    bool light_pass_built() const;
    void create_light_pipelines(const std::filesystem::path& shader_dir, VkGraphicsPipelineCreateInfo info,
                                VkBool32& light_only, VkBool32& light_fetched,
                                const std::function<void()>& light_read_made);
    // The lamp light the light pass would move this frame (render/zone_light_pass.h zone_light_work): the zone lamps
    // and dynamic lights that reach into `view_proj`'s frustum, each by the share of the screen it can cover.
    float light_work(const glm::mat4& view_proj) const;
    // light_pass_ready's choice by the light in view (zone_light_pays), made once a frame: the frame it was made in.
    ZoneLightSwitch light_switch_;
    std::uint64_t light_pays_frame_ = std::numeric_limits<std::uint64_t>::max();
    // The draws the light pass draws, and whose colour pass reads it: lit, in this frame's pre-pass.
    bool in_light_pass(const Draw& d) const;
    // The flags draw's push constants give `d` (`copies`: kWaterCopies where the water reads the copies).
    std::uint32_t draw_flags(const Draw& d, std::uint32_t copies) const;
    VkPipeline depth_pipeline_ = VK_NULL_HANDLE;
    VkPipeline depth_solid_pipeline_ = VK_NULL_HANDLE; // depth_is_solid: depth_pipeline_ with no pixel shader
    VkPipeline opaque_equal_pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadow_pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadow_solid_pipeline_ = VK_NULL_HANDLE; // shadow_is_solid: shadow_pipeline_ with no pixel shader
    VkPipeline point_shadow_pipeline_ = VK_NULL_HANDLE;
    VkPipeline point_shadow_layer_pipeline_ = VK_NULL_HANDLE; // the same where one rendering holds several faces
    VkPipeline underwater_pipeline_ = VK_NULL_HANDLE;
    HorizonLand horizon_;
    std::shared_ptr<const HorizonBuild> horizon_build_;
    static constexpr float kDistantChunk = kZoneDistantChunk;
    bool show_distant_ = false;
};

} // namespace hailstone::render
