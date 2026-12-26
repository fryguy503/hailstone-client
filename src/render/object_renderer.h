#pragma once

// Movable static meshes: doors, lifts and ground objects. Each model is
// uploaded once; every instance is drawn with its own model matrix, kept in
// a per-frame storage buffer (shaders/object.vert), so a door that swings
// open only changes its matrix. Textures use one bindless array, as in the
// actor renderer, and models can be added at any time.
//
// In the modern lighting they cast shadows as the characters do: into the sun's cascades (draw_shadow) and, since a
// door swings, as movers into the zone lights' live cubes (any_in_reach, draw_point_shadow; render/point_shadows.h).
// The frame is drawn in two halves for that: prepare (before the shadows), then draw_prepared in the scene.

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/texture_overrides.h"
#include "assets/zone_fires.h"
#include "render/caster_bounds.h"
#include "render/gpu.h"
#include "render/object_build.h"
#include "render/object_plan.h"
#include "render/object_surface.h"
#include "render/point_shadows.h"
#include "render/scene_lighting.h"
#include "render/vk_context.h"
#include "render/vulkan/frame_buffers.h"

namespace hailstone::assets { struct Mesh; }
namespace hailstone::game { struct ViewDistance; }

namespace hailstone::render {

struct Frustum;

class ObjectRenderer {
public:
    // Reads a texture file by name for one model (the zone's archives, or
    // the equipment archives for item models).
    using FileReader = std::function<std::optional<std::vector<std::byte>>(std::string_view)>;

    // The model build and the frame's plan are render/object_build.h's and render/object_plan.h's.
    using PlacementPreview = ObjectPlacementPreview;
    using Instance = ObjectInstance;
    static constexpr std::uint64_t make_motion_key(std::uint32_t kind, std::uint64_t id) {
        return object_motion_key(kind, id);
    }

    ObjectRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~ObjectRenderer();
    ObjectRenderer(const ObjectRenderer&) = delete;
    ObjectRenderer& operator=(const ObjectRenderer&) = delete;

    // Between frames on a zone change. The pipelines and the white fallback texture belong to the device.
    virtual void clear_models();

    // Returns a handle now. Reads finish here, CPU work can overlap the rest of the frame and prepare finishes
    // uploads before shadows or scenery use the model. BMP textures get the WLD meshes' bottom-origin rows (TextureOptions::
    // wld_bmp_rows) whichever archive the model is from: zone objects and the equipment archives' items alike.
    int add_model(assets::Mesh mesh, const FileReader& read);

    // In play the returned handle becomes drawable once its worker and upload finish. The reader owns
    // its inputs and can run concurrently. Radius from the model origin is only a scheduling hint.
    // If waiting geometry exceeds the budget, prepare can reacquire the mesh on the frame thread
    // when it actually has a dispatch slot. The callback never runs on a worker or during teardown.
    using ReloadMesh = std::function<assets::Mesh()>;
    virtual int stream_model(assets::Mesh mesh, FileReader read, float radius, ReloadMesh reload = {});
    std::size_t waiting_bytes() const { return waiting_bytes_; }
    std::size_t pending_count() const { return waiting_.size() + pending_models_.size(); }
    std::size_t visible_pending() const { return visible_pending_; }

    void draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
              const game::ViewDistance& view, std::span<const Instance> instances);
    // draw in two halves, so the shadows can be drawn between them: prepare writes this frame's model matrices and
    // each instance's bounds (before VkContext::begin_scene), draw_prepared records the scene pass.
    virtual void prepare(const FrameInfo& frame, std::span<const Instance> instances,
                         const glm::mat4* view_proj = nullptr);
    virtual void draw_prepared(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                               const game::ViewDistance& view, ObjectPhase phase = ObjectPhase::All);
    // The prepared instances' opaque and alpha-tested parts into shadow cascade `cascade` (the cascades from the
    // last set_lighting), between VkContext::begin_shadow_cascade and end_shadow_cascade. With kCoverLayer, their
    // opaque parts alone into the cover map (render/cover_map.h), so their roofs keep the rain and snow off what is
    // under them; nothing into the water map.
    virtual void draw_shadow(const FrameInfo& frame, std::uint32_t cascade);
    void draw_reflection(const FrameInfo& frame, const glm::mat4& vp, float height);
    void draw_layer(const FrameInfo& frame, std::uint32_t cascade, const glm::mat4* mirror, float height);
    // What draw_shadow draws into the cover map, as a number that changes when it does: the casters in the map's box
    // (from the last set_lighting), their models and where they stand.
    virtual std::uint64_t cover_signature() const;
    // The same for what draw_shadow draws into a cascade with view volume `view`: the casters in it, their models,
    // where they stand and the frames their animated cut-outs show.
    std::uint64_t shadow_signature(const Frustum& view) const;
    // Whether a prepared instance reaches within `radius` of `light`; and those that do into face `face` of the
    // light's shadow cube (render/point_shadows.h), between VkContext::begin_point_shadow and end_point_shadow.
    bool any_in_reach(const glm::vec3& light, float radius) const;
    // With `touched`, each instance drawn adds its bounds there.
    void draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius, std::uint32_t face,
                           PointShadowTouched* touched = nullptr);

    bool drawable(int handle) const {
        const auto index = static_cast<std::size_t>(handle);
        return index < models_.size() && models_[index].drawable();
    }
    void set_brightness(float b) { brightness_ = b; }
    // The clock the animated textures run on (the zone renderer's: seconds since the client started), so a
    // campfire's flame (FIRE1_SPRITE, four frames at 200 ms) flickers as the zone's own fires do. Set every frame,
    // before the shadows and the scene.
    void set_time(double seconds) { time_ms_ = seconds > 0.0 ? static_cast<std::uint64_t>(seconds * 1000.0) : 0u; }
    // The scene light and point lights (render/scene_lighting.h); the shaders use it in the modern mode.
    void set_lighting(const SceneLighting& l) { lighting_ = l; }
    std::size_t model_count() const { return models_.size(); }
    const ObjectRenderStats& stats() const { return plan_.stats; }
    // Original input index, before compaction into the matrix buffer. Valid until the next prepare.
    bool dropped(std::size_t input) const { return plan_.dropped(input); }
    // Leaves the flame meshes out of the scene (the modern lighting draws its own: render/fire_renderer.h); they
    // never cast shadows.
    void set_hide_flames(bool hide) { hide_flames_ = hide; }
    // The prepared instances' flames, where they stand (a door's campfire, a dropped campfire), appended to `out`.
    virtual void prepared_fires(std::vector<assets::ZoneFire>& out) const;

private:
    explicit ObjectRenderer(VkContext& vk);
    // A model as built (render/object_build.h) with its buffers.
    struct GpuModel : ObjectModel {
        Buffer vertices;
        Buffer indices;
    };
    static const GpuModel& gpu(const ObjectPrepared& p) { return static_cast<const GpuModel&>(*p.model); }

    struct PendingModel;
    void start_model(std::unique_ptr<PendingModel> job, const FileReader& read);
    void advance_models(std::span<const Instance> instances, const glm::mat4* view_proj);
    void run_build(PendingModel& job);
    bool upload_next_model(std::size_t position = 0);
    void upload_model(PendingModel& job);
    void submit_models();
    // Writes the textures added since into `slot`'s set (not the other's: its frame may be in flight).
    void rebuild_descriptors(std::uint32_t slot);
    VkDescriptorSet frame_set(const FrameInfo& frame); // the frame's set, brought up to date first
    void create_pipelines(const std::filesystem::path& shader_dir);
    void create_shadow_pipelines(const std::filesystem::path& shader_dir);
    // Binds what the shadow pipelines read and draws the opaque parts of `p` with `pc` (the instance and alpha
    // reference filled in per part); with `solid`, not the alpha-tested ones.
    // The pipelines a layer's casters take: the parts with an alpha test, those without, and the one bound last.
    struct CasterPipelines {
        VkPipeline cutout = VK_NULL_HANDLE, solid = VK_NULL_HANDLE, bound = VK_NULL_HANDLE;
    };
    void draw_casters(VkCommandBuffer cmd, const ObjectPrepared& p, ObjectPush& pc, CasterPipelines& pipelines,
                      bool solid = false);

    VkContext& vk_;
    UploadBatch model_uploads_;
    std::deque<std::unique_ptr<PendingModel>> waiting_;
    std::size_t waiting_bytes_ = 0;
    std::vector<std::uint8_t> priority_;
    std::size_t visible_pending_ = 0;
    std::deque<std::unique_ptr<PendingModel>> pending_models_;
    std::size_t pending_bytes_ = 0;
    SceneLighting lighting_{};
    std::unique_ptr<FrameBuffers> lighting_buffers_; // the SceneLighting per frame in flight (binding 2)
    float brightness_ = 1.0f;
    bool hide_flames_ = false;
    std::uint64_t time_ms_ = 0; // set_time
    std::vector<GpuModel> models_;
    std::vector<Texture> textures_;
    ObjectTextureSlots texture_slots_;
    std::uint32_t max_textures_ = 0;
    std::array<std::uint32_t, VkContext::kFramesInFlight> descriptor_textures_{}; // textures written into each set

    // Each frame's transforms, then from kMaxInstances on each one a frame ago (object.vert's motion).
    static constexpr std::uint32_t kMaxInstances = 8192;
    ObjectMotion motion_;
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> instances_mapped_{};

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelines_[3]{};
    // The opaque pass's solid parts without a discard or a sample mask (object_solid.frag); made on a GPU with tile
    // memory (DeviceCaps::tile_memory), without the scene's motion.
    VkPipeline solid_pipeline_ = VK_NULL_HANDLE;
    VkPipeline mirror_pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadow_pipeline_ = VK_NULL_HANDLE;       // draw_shadow (object_shadow.*)
    VkPipeline shadow_solid_pipeline_ = VK_NULL_HANDLE; // the same with no pixel shader, for parts without an alpha test
    VkPipeline point_shadow_pipeline_ = VK_NULL_HANDLE; // draw_point_shadow (object_point_shadow.*)
    VkPipeline point_shadow_layer_pipeline_ = VK_NULL_HANDLE; // the same where one rendering holds several faces
    ObjectFramePlan plan_; // the instances prepared (pointing into models_), their ranks and the stats
    std::vector<ObjectVisible> visible_, blended_;
    std::vector<const ObjectPrepared*> casters_;
    PointCasterLists point_casters_;
};

} // namespace hailstone::render
