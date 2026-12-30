#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <volk.h>
#include <vk_mem_alloc.h>

#include "platform/window_vulkan.h"
#include "render/ao_view.h"
#include "render/bloom_compute.h"
#include "render/ground_shade.h"
#include "render/scene_options.h"
#include "render/device_status.h"
#include "render/render_quality.h"
#include "render/debug_labels.h"
#include "render/frame_gen.h"
#include "render/frame_gen_logic.h"
#include "render/frame_waits.h"
#include "core/profile.h"
#include "render/gpu_timer.h"
#include "render/graphics_tier.h"
#include "render/fsr3_upscaler.h"
#include "render/pass_counters.h"
#include "render/pipeline_cache.h"
#include "render/point_shadows.h"
#include "render/post_settings.h"
#include "render/readback.h"
#include "render/stream_readback.h"
#include "render/retire_queue.h"
#include "render/rhi.h"
#include "render/scene_helpers.h"
#include "render/shadows.h"
#include "render/smaa.h"
#include "render/swapchain_lifecycle.h"
#include "render/swapchain_size.h"
#include "render/temporal.h"
#include "render/upscaler_provider.h"
#include "render/vulkan/frame_dump.h"
#include "render/gpu.h"
#include "render/gpu_fallbacks.h"
#include "render/zone_fog.h"
#include "render/actor_lamps.h"
#include "render/zone_light_pass.h"

namespace hailstone::render {

class GpuSharedCache;
class FrameBuffers;
class GroundShadeRenderer;
struct SceneServices;

// Only the client owns the disk cache and file thread. A module passes an empty
// set of callbacks and can still use a Vulkan pipeline cache and request_frame.
struct VkContextIO {
    std::filesystem::path cache_path;
    decltype(&load_pipeline_cache) load_cache = nullptr;
    decltype(&save_pipeline_cache) save_cache = nullptr;
    decltype(&save_readback) post_screenshot = nullptr;
};
VkContextIO default_vk_context_io();

// Optional device capabilities the renderers adapt to.
struct DeviceCaps {
    bool ray_light = false; // opt-in ray queries for the zone irradiance grid
    bool compact_indirect = false;
    std::uint32_t indirect_count = 0; // multi-draw with nonzero firstInstance
    bool bc_textures = false;  // BC1-3 sampled images (absent on some arm64 GPUs)
    // R8G8B8A8_SRGB images can be blitted with linear filtering: UploadBatch::texture builds an opaque texture's mips
    // on the GPU in linear light only then (render::gpu_builds_mips), and on the CPU otherwise.
    bool srgb_mip_blit = false;
    // Colour attachments may blend differently (independentBlend): the scene's motion and reactive mask beside its
    // colour need it (VkContext::scene_motion).
    bool independent_blend = false;
    float max_anisotropy = 0.0f; // 0 when sampler anisotropy is unsupported
    std::uint32_t max_image_2d = 4096; // maxImageDimension2D: the widest or tallest 2D image (4096 the spec's least)
    // The textures one bindless array may hold (render/descriptor_limits.h), under the update-after-bind limits when
    // update_after_bind is set.
    std::uint32_t max_sampled_images = 0;
    // The texture arrays' sets are update-after-bind (descriptorBindingSampledImageUpdateAfterBind): their limits are
    // far higher on some drivers (Intel on Windows: 64 samplers per stage without, 1048576 with).
    bool update_after_bind = false;
    std::uint32_t max_pool_descriptors = 0; // global update-after-bind pool budget
    bool memory_budget = false; // driver-reported usage, otherwise VMA's estimate
    VkSampleCountFlags msaa_counts = VK_SAMPLE_COUNT_1_BIT; // colour and depth framebuffer sample counts
    VkSampleCountFlags sampled_depth_counts = VK_SAMPLE_COUNT_1_BIT; // depth images shaders can read
    bool farthest_depth_resolve = false; // a depth resolve can keep the least sample: reverse Z's farthest
    // AMD FSR 3.1's upscaler can run (render/fsr3_upscaler.h supported): FSR's storage formats and quad subgroup
    // operations in compute. Without it display.upscaler fsr3 falls back to taa.
    bool fsr3 = false;
    // A pipeline may set its own fragment shading rate (VK_KHR_fragment_shading_rate's pipelineFragmentShadingRate,
    // enabled with the device): the zone's light can be worked out in blocks of pixels.
    bool shading_rate = false;
    // An Apple GPU: it bins the scene into tiles, finds each tile's nearest solid surface before it shades and keeps
    // the samples on the chip. Shaders that discard or write a sample mask turn the first off, and splitting the
    // scene's rendering writes the samples out (docs/graphics.md "Tile memory").
    bool tile_memory = false;
};

// The scene targets' size for a 3D view of `view` pixels at `scale` (SceneOptions::render_scale, kept in
// kMinRenderScale..1):
// each side rounded, at least one pixel.
VkExtent2D scaled_extent(VkExtent2D view, float scale);
// `scene` large enough for an upscaler that enlarges each side at most `most` times (0: any) to fill `view`.
VkExtent2D at_most_upscaled(VkExtent2D scene, VkExtent2D view, float most);
// The sun shafts' images: a quarter of the scene's size on each side, at least one texel.
VkExtent2D shafts_extent(VkExtent2D scene);

// One frame being recorded. Rendering into the scene target (colour + depth) is already begun.
// What a scene pipeline's fragment shader writes besides the colour, under the temporal upscaler
// (VkContext::scene_blends; docs/graphics.md "Temporal upscaling"): its own motion (`o_motion`, location 1: geometry
// that moves by itself or sways) or how much the history should give way to it (`o_reactive`, location 2: blended and
// additive draws, which have no motion of their own), or both (`MotionReactive`: a blended part of something that
// moves, a character's see-through shield or hair, whose pixels must move with it, not with what shows through:
// frame generation would split it). `MotionReactiveWhereSeen` is the same for an additive part of something that
// moves (a shield's glowing rim): its motion and depth are blended in by the fragment's alpha, which the shader sets
// to 1 only where the glow adds something to see, so a faint glow spread past the body leaves what is behind it to
// move as it does. The other attachments are masked off.
enum class SceneOutput : std::uint8_t {
    Nothing, Motion, Reactive, MotionReactive, MotionReactiveWhereSeen, MotionMark
};
// MotionMark: an opaque draw's motion, and its reactive mark (the ground under its detail layers, zone.frag).

// A scene pipeline's colour blend states, one per colour attachment of the scene (VkContext::scene_blends). info()
// points into `states`: keep this object alive while the pipeline is made.
struct SceneBlends {
    std::array<VkPipelineColorBlendAttachmentState, 3> states{};
    std::uint32_t count = 1;
    VkPipelineColorBlendStateCreateInfo info() const {
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = count;
        cb.pAttachments = states.data();
        return cb;
    }
};

// A scene pipeline's blend states for colour blend `color` and `output` (VkContext::scene_blends): the colour alone
// without `motion`, else the colour, the object motion and the reactive mask.
SceneBlends make_scene_blends(const VkPipelineColorBlendAttachmentState& color, SceneOutput output, bool motion);

// The value the object-motion attachment is cleared to: no draw gave this pixel a motion of its own, and
// shaders/temporal_prep.frag takes the camera's.
inline constexpr float kMotionUnset = 30000.0f;

struct ParticleLampGrid;
struct FrameInfo {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    // The scene target's size, in pixels: the 3D view's (VkContext::set_scene_rect) times SceneOptions::render_scale.
    // Window coordinates (picking, the nameplates) take the view's rectangle instead.
    VkExtent2D extent{};
    VkOffset2D offset{};   // the 3D view's place on the window's image
    std::uint32_t image_index = 0;
    std::uint32_t frame_slot = 0; // 0..kFramesInFlight-1, for per-frame resources
    // World draws share the zone grid. A new frame has no zone until share_light_grid.
    VkDescriptorSet lamp_grid = VK_NULL_HANDLE;
    // Borrowed for command recording only. The zone outlives all workers recording this frame.
    const ParticleLampGrid* particle_lamps = nullptr;
    // The zone lights with a shadow cube this frame (render::LampShadowEntries), from share_light_grid.
    std::span<const std::uint32_t> shadowed_lamps;
    // Set before begin_scene only when begin_translucent will run and no
    // water reads the opaque colour. Keep the MSAA samples until then.
    bool depth_only_snapshot = false;
    // Set before begin_translucent when nothing drawn after it reads the copies: no water, flame, particle or spell in
    // view. A GPU with tile memory then goes on without the split (tile_part::kMergedPasses); at one sample the split
    // is skipped, or the depth read in place (depth_snapshot).
    bool snapshot_unread = false;
    SceneSplits* split_stats = nullptr; // timed Metal frames only, written on the recording thread
};

// Vulkan 1.3 device, swapchain, scene target and frame loop. Uses dynamic
// rendering and synchronization2, so there are no render pass or framebuffer
// objects. Depth uses reverse Z: clear to 0, test GREATER_OR_EQUAL.
//
// A frame: begin_frame_commands starts the command buffer; the shadow cascades
// may be drawn (begin_shadow_cascade .. end_shadow_cascade); begin_scene begins
// rendering into the scene target (scene_format(), scene_samples(),
// depth_format()); begin_overlay resolves it, tonemaps it into the swapchain
// image and leaves rendering open there (color_format(), one sample, no depth)
// for the UI; end_frame presents. begin_frame is begin_frame_commands and
// begin_scene together; end_frame calls begin_overlay itself when nothing did. Between begin_scene and
// begin_overlay, begin_translucent may split the scene: the colour and depth drawn so far are copied, or multisampled
// resolved in place (at one sample the depth read in place, or the split skipped where nothing reads it), for the
// modern water to read (shadow_set() bindings 1 and 2) and drawing goes on into the same target.
class VkContext {
public:
    static constexpr std::uint32_t kFramesInFlight = 2;

    // `upscaler`: an upscaler provider (render/upscaler_provider.h) to run when SceneOptions::upscaler is External.
    // Its instance and device requirements are added here; one the GPU or the loader cannot meet, or that says no,
    // is dropped (logged), and External then falls back.
    VkContext(platform::VulkanWindowView window, bool validation,
              std::unique_ptr<UpscalerProvider> upscaler = nullptr, DeviceOptions options = {},
              VkContextIO io = default_vk_context_io());
    // A context with no instance or device, lost from the start: what stands in while a lost device is made again
    // (ClientApp::recover_device) and a try fails. Nothing can be drawn with it; destroying it destroys nothing.
    struct Unusable {};
    VkContext(platform::VulkanWindowView window, Unusable) noexcept;
    virtual ~VkContext();
    // Resolve native resource factories through the module that owns this device.
    virtual const SceneServices& services() const;
    VkContext(const VkContext&) = delete;
    VkContext& operator=(const VkContext&) = delete;

    // Waits for the frame slot, acquires an image and begins rendering into the scene target, cleared to
    // `clear_color` (display sRGB, as the fog colour is given; converted to linear here).
    // Returns nullopt when nothing can be drawn this frame (minimised, resizing).
    virtual std::optional<FrameInfo> begin_frame(const glm::vec4& clear_color);
    virtual std::optional<FrameInfo> begin_frame_commands();
    virtual void begin_scene(const FrameInfo& frame, const glm::vec4& clear_color);
    virtual void begin_overlay(const FrameInfo& frame);
    // The screen-space HUD uses the same attachment format as the ordinary overlay. Refresh its transparent image
    // between these calls, then blend it into the ordinary overlay at the HUD's place in the draw order.
    bool hud_cache_supported() const {
        return hud_cache_pipeline_ != VK_NULL_HANDLE && hud_cache_format_ == swapchain_format_ && !hud_cache_failed_;
    }
    bool hud_cache_valid() const { return hud_cache_valid_; }
    // A swapchain rebuild can discard the HUD within begin_frame_commands, after the UI's paint decision.
    bool hud_cache_refresh_pending() const { return resize_pending_ || surface_watch_ > 0; }
    // The window's framebuffer size the swapchain was made for (its own extent may be the surface's currentExtent
    // instead, for good on some desktops: render/swapchain_size.h).
    VkExtent2D swapchain_made_for() const { return made_for_; }
    void invalidate_hud_cache() { hud_cache_valid_ = false; }
    // Whether the zone shown has water, which reads begin_translucent's colour copy; without it the copy is not kept.
    // Taken up by the next begin_frame_commands. On until told otherwise.
    void set_water_copy(bool wanted) { water_copy_wanted_ = wanted; }
    virtual bool begin_hud_cache(const FrameInfo& frame);
    virtual void end_hud_cache(const FrameInfo& frame);
    virtual void composite_hud_cache(const FrameInfo& frame);
    // Snapshots opaque depth for translucent effects (resolving it in place when multisampled, copied or read in place
    // at one sample, or skipped where nothing reads it), plus colour when visible water needs it, then resumes
    // rendering. At most once per frame, inside the scene.
    virtual void begin_translucent(const FrameInfo& frame, bool copy_color = true);
    // Whether what is drawn after the next begin_translucent writes depth (the grass; everything else there only
    // tests). Default true; used up by each begin_translucent, then true again.
    void expect_late_depth(bool may_write) { late_depth_ = may_write; }
    // Read single-sample scene depth in a compute pass between dynamic renderings. Multisampled, it is each pixel's
    // farthest sample where depth_proves_every_sample(), and sample 0 otherwise.
    using DepthPass = std::function<void(VkDescriptorImageInfo)>;
    virtual bool after_zone_depth(const FrameInfo& frame, const DepthPass& pass);
    // Whether what lies behind after_zone_depth's depth is hidden at every sample of the pixel.
    bool depth_proves_every_sample() const {
        return scene_samples_ == VK_SAMPLE_COUNT_1_BIT || depth_far_.image != VK_NULL_HANDLE;
    }
    // The sample count for whoever culls by that depth: one where it speaks for every sample.
    VkSampleCountFlagBits depth_proof_samples() const {
        return depth_proves_every_sample() ? VK_SAMPLE_COUNT_1_BIT : scene_samples_;
    }
    // The last scene's whole depth (sample zero of a multisampled one), readable by this frame's compute passes before
    // begin_scene; none before the first scene in the targets there are. Sky is 0.
    std::optional<VkDescriptorImageInfo> last_scene_depth(const FrameInfo& frame);
    // Snapshot opaque-world depth for projectors before actors are drawn. The
    // later translucent split can refresh both opaque color and depth.
    virtual bool begin_depth_projectors(const FrameInfo& frame);
    bool opaque_depth_snapshot_ready() const { return scene_open_ && opaque_depth_snapshot_ready_; }
    // The zone's light pass (render/zone_light_pass.h): splits the scene's rendering as begin_translucent does, renders
    // `draws` into the zone light target over the scene's depth (loaded and only read; the target not cleared: the
    // pass writes every pixel its reader reads), timed and labelled kZoneLightSection, and resumes the scene's
    // rendering. The draws are recorded into frame.cmd itself, never from secondary buffers; the target is then
    // readable (zone_light_image) for the rest of the frame. False, and nothing done, without the target (see
    // zone_light_image), outside the scene or after its last rendering.
    bool zone_light_pass(const FrameInfo& frame, const std::function<void(VkCommandBuffer)>& draws);
    static constexpr const char* kZoneLightSection = "zone light";
    // The zone light target as its reader samples it (texelFetch, nearest; SHADER_READ_ONLY_OPTIMAL after
    // zone_light_pass), or a null view where it is not made: SceneOptions::zone_light Off, or where the pass cannot run
    // (no DeviceCaps::shading_rate, more than one sample, no depth pre-pass, not the modern lighting, a temporal
    // upscaler). Made again with the scene targets.
    VkDescriptorImageInfo zone_light_image() const;
    // The zone light pipeline's attachments: the target's format alone (kZoneLightFormat), the scene's depth, one
    // sample.
    VkPipelineRenderingCreateInfo zone_light_rendering() const;
    // Counts the times the scene targets were made (from 1): a descriptor holding one of them must be written again
    // when it changes.
    std::uint64_t scene_targets_made() const { return scene_targets_made_; }
    // The light's colour (rgb; a unused) in linear HDR, as zone.frag's light.
    static constexpr VkFormat kZoneLightFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    // Depth-only rendering into one layer of the shadow map (shadow_format(), one sample, no colour attachment,
    // a slope-scaled depth bias set): a cascade, or kCoverLayer. Every cascade is drawn in a frame that uses shadows;
    // the cover map when it is used.
    // `secondary`: its draws come from secondary command buffers (render/scene_recorder.h), which set the layer's
    // dynamic state themselves (set_shadow_state); the rendering then holds nothing but vkCmdExecuteCommands.
    // `load`: drawn over what the layer holds instead of cleared.
    void begin_shadow_cascade(const FrameInfo& frame, std::uint32_t cascade, bool secondary = false, bool load = false);
    // Copies rectangles between layers of the shadow map, outside rendering (render::ShadowMovers). No layer is both
    // read and written in one call.
    void copy_shadow_rects(const FrameInfo& frame, std::span<const ShadowCopy> copies);
    // A secondary command buffer's inheritance for a shadow layer's rendering, and the dynamic state
    // begin_shadow_cascade sets for `cascade` (the viewport, the scissor, the depth bias), into `cmd`.
    VkCommandBufferInheritanceRenderingInfo shadow_inheritance() const;
    void set_shadow_state(VkCommandBuffer cmd, std::uint32_t cascade) const;
    void end_shadow_cascade(const FrameInfo& frame);
    // The sun cascades' scissors from now on (ShadowCascades::scissor: the texels the view can read); a cascade's
    // casters are drawn only there. Until set, and for the cover and water maps, the whole layer.
    void set_shadow_scissors(const std::array<ShadowRect, kShadowCascades>& rects) { shadow_scissor_ = rects; }
    const ShadowRect& shadow_scissor(std::uint32_t cascade) const { return shadow_scissor_[cascade]; }
    bool shadows_enabled() const { return scene_options_.shadow_size > 0 && shadow_size_ > 1; }
    // Turns on the AO and the distance blur for this frame (the modern lighting's 3D view); call before begin_overlay.
    void set_ao_view(const AoView& view) { ao_view_ = view; }
    // This frame's characters for the soft shade under them, with the view matrix (world to eye) the scene is drawn
    // with; call before begin_overlay.
    virtual void set_ground_shades(const glm::mat4& view, std::span<const GroundShade> shades);
    // The sun's shafts for this frame (shaders/sun_shafts.frag marches from each pixel toward the sun over the sky
    // cover: the sky lets the light through, everything else blocks it); call before begin_overlay.
    void set_sun_shafts(const SunShafts& shafts) { shafts_ = shafts; }
    // The fog bank past the zone's edge (render/zone_fog.h): its field, uploaded (an invalid one clears it; the zone's,
    // at zone-in), and this frame's view, drawn over the scene as it ends in frames that also gave set_ao_view (the
    // depth's terms are the AO view's); call before begin_overlay.
    virtual void set_zone_fog_field(const ZoneFogField& field);
    void set_zone_fog(const ZoneFogView& view) { zone_fog_view_ = view; }
    // This frame's colour grade (render/atmosphere.h ColorGrade: rgb a tint of the linear scene before the tonemap,
    // w the saturation after it); none, or with SceneOptions::color_grade off, leaves the picture as it is.
    void set_color_grade(const glm::vec4& mood) { mood_ = mood; }
    virtual void set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint_rgb);
    // The temporal upscaler (SceneOptions::upscaler Taa): the NDC offset to put on this frame's scene projection
    // (render/temporal.h jittered), zero without it. Valid from begin_frame_commands. Picking, the name plates and the
    // sun's place on the screen take the projection without it.
    glm::vec2 projection_jitter() const { return jitter_ndc_; }
    // The calm distance beside SMAA (shaders/far_steady.glsl): whether this context draws with it, so the zone takes its
    // builds of zone.vert and zone.frag (steady_*). Changes in set_scene_options only.
    bool far_steady() const { return far_steady_; }
    // This frame's jitter of the zone's far ground and buildings alone, in NDC; zero without far_steady and while the
    // camera rests. Valid from begin_frame_commands.
    glm::vec2 far_jitter() const { return far_jitter_ndc_; }
    // This frame's camera without the jitter: the motion vectors and the history follow it. A frame that does not give
    // it is drawn without the temporal upscaler (FSR 1 below a render scale of 1) and the history is dropped. Call
    // before begin_overlay.
    void set_temporal_view(const glm::mat4& view, const glm::mat4& proj) { temporal_view_ = TemporalView{view, proj}; }
    // The target rings the ground's own shaders paint in this frame (shaders/ground_rings.glsl), in place of
    // TargetRingRenderer and the split it needs. Call before begin_scene, each frame that has any. False, and none are
    // painted, where those shaders are not built for it or there are too many.
    static constexpr std::size_t kMaxGroundRings = 6;
    bool set_ground_rings(std::span<const rhi::Ring> rings) {
        ground_ring_count_ = 0;
        if (rings.size() > kMaxGroundRings || !draws_tile_part(tile_part::kMergedPasses)) return false;
        std::ranges::copy(rings, ground_rings_.begin());
        ground_ring_count_ = rings.size();
        return true;
    }
    // A fixed frame time for FSR 3.1 in place of the wall clock's (the viewer's --frame-dt).
    void set_temporal_frame_seconds(float seconds) { temporal_frame_seconds_ = seconds; }
    // Drops the history at the next frame: what it holds is no longer on the screen (a new zone).
    void reset_history() {
        history_valid_ = false;
        reset_far_history();
    }
    // The upscaler provider that made it through the device's creation (SceneOptions::upscaler External runs it), or
    // null.
    const UpscalerProvider* upscaler_provider() const { return provider_.get(); }
    const UpscalerProvider* active_upscaler_provider() const {
        return scene_options_.upscaler == Upscaler::External && !provider_failed_ ? provider_.get() : nullptr;
    }
    // The temporal upscaler runs (SceneOptions::upscaler Taa, Fsr3 or External, its targets made).
    bool temporal() const { return lit_.image != VK_NULL_HANDLE; }
    // Whether this frame draws the scene that way (tile_part's bits): on a GPU with tile memory, unless left out.
    bool draws_tile_part(std::uint32_t part) const {
        return caps_.tile_memory && (scene_options_.tile_parts_off & part) == 0;
    }
    // Frame generation runs (SceneOptions::frame_gen under a temporal upscaler, its images made).
    bool frame_gen_active() const { return frame_gen_ && overlay_.image != VK_NULL_HANDLE; }
    // Frame generation's counters, pacing and GPU time (the performance window).
    virtual FrameGenStats frame_gen_stats() const;
    // The passes' GPU time (render/gpu_timer.h), for the performance window: on only while it is asked for (the
    // window open) and the device can time. gpu_mark ends a section after the commands recorded so far; outside a
    // frame, while off, or past kMaxGpuMarks it does nothing. gpu_sections is the last frame read back, and
    // gpu_sections_serial counts the frames read, so a reader adds each one once.
    // A connected profiler (core/profile.h) asks for it too.
    void set_gpu_timing(bool on) {
        // CPU time spent waiting for the frame slot and image is available even without GPU timestamps.
        time_frame_waits_ = on;
        gpu_timing_ = (on || core::profile::connected()) && timestamp_capable();
    }
    bool gpu_timing() const { return gpu_timing_; }
    bool timestamp_capable() const { return timestamp_period_ns_ > 0.0f && !gpu_queries_failed_; }
    virtual void gpu_mark(const FrameInfo& frame, const char* name);
    // Opens the capture tools' label of the pass whose gpu_mark has the same `name` (render/debug_labels.h), on the
    // frame's command buffer; that mark, the next gpu_pass or the frame's end closes it. Done whether or not the
    // passes are timed. Not inside a rendering whose contents are secondary buffers: their jobs carry the label
    // (SceneRecorder::label).
    virtual void gpu_pass(const FrameInfo& frame, const char* name);
    // A mark inside worker-recorded secondary buffers (render/scene_recorder.h): reserve_gpu_mark takes the frame's
    // next timestamp for `name` on the frame's thread, in the order the commands will run, and returns its query (-1
    // when gpu_mark would write nothing); write_gpu_mark writes it into a secondary buffer, from any thread.
    virtual int reserve_gpu_mark(const FrameInfo& frame, const char* name);
    virtual void write_gpu_mark(VkCommandBuffer cmd, int query) const;
    // The triangles and pixels of each pass, a profiler's build only (render/pass_counters.h). For the parts of a
    // secondary buffer.
    PassCounters& pass_counters() { return pass_counters_; }
    // /debug_framedump: the next frame begun writes its log to `folder`/frame.txt, after `header`, once the GPU is done
    // with it (render/vulkan/frame_dump.h). frame_dump: for the renderers' own lines and counts.
    virtual void dump_next_frame(std::filesystem::path folder, std::vector<std::string> header);
    VulkanFrameDump& frame_dump() { return frame_dump_; }
    std::span<const GpuSection> gpu_sections() const { return gpu_sections_; }
    // How long the frames wait for the GPU and for the display as they begin, and how the swapchain presents.
    const FrameWaits& frame_waits() const { return frame_waits_; }
    void set_interactive_pacing(bool on) { interactive_pacing_ = on; }
    const char* present_mode() const { return present_mode_; }
    std::uint64_t gpu_sections_serial() const { return gpu_sections_serial_; }
    // The real frames presented so far and when the last one's vkQueuePresentKHR returned (frame generation's
    // in-between frames not counted): --bench times frames from one present to the next (app/frame_bench.h).
    using PresentStamp = render::PresentStamp;
    PresentStamp last_present() const { return last_present_; }
    // The window's surface is a headless one (render/gpu_requirements.h headless_surface): its swapchain gets
    // kHeadlessSwapchainImages (render/frame_gen_logic.h).
    bool headless_surface() const { return headless_surface_; }
    // Scene pipelines are made for the scene's colour attachments: the colour alone, or under a temporal upscaler
    // (scene_motion()) the colour, the object motion (kMotionFormat) and the reactive mask (kReactiveFormat), as
    // begin_scene renders into. A renderer drawing into targets of its own (the item previews) passes `scene` false
    // for the colour alone. Decided by set_scene_options, before the renderers are made, as the sample count.
    // Without independentBlend (DeviceCaps) the temporal upscaler runs on the camera's motion alone.
    bool scene_motion() const { return scene_options_.upscaler != Upscaler::Fsr1 && caps_.independent_blend; }
    VkPipelineRenderingCreateInfo scene_rendering(bool scene = true) const;
    // This frame's scene takes its draws from secondary command buffers (render/scene_recorder.h): set before
    // begin_scene, cleared when the scene ends (begin_overlay). The scene's renderings then hold nothing but
    // vkCmdExecuteCommands.
    void set_scene_secondary(bool on) { scene_secondary_ = on; }
    bool scene_secondary() const { return scene_secondary_; }
    // A secondary command buffer's inheritance for the scene's rendering: its attachments' formats and samples.
    VkCommandBufferInheritanceRenderingInfo scene_inheritance() const;
    // The scene's dynamic state as begin_scene sets it (the flipped viewport, the scissor), into `cmd`: each secondary
    // command buffer of the scene starts with it.
    void set_scene_state(VkCommandBuffer cmd) const;
    SceneBlends scene_blends(const VkPipelineColorBlendAttachmentState& color, SceneOutput output,
                             bool scene = true) const;
    std::uint32_t shadow_size() const { return shadow_size_; }
    // Whether the sun's shadow map is needed where it is drawn (render/sun_shadow_need.h). Not needed: the 1 texel
    // placeholder, cleared to 1.0, as with no shadows; needed again: the size of the options. Called outside a
    // recorded frame: it waits for the GPU and the map is made anew (shadow_generation). Nothing when the need does not
    // change, so a failed creation is tried again only then, not each frame. The client only lets it go while the
    // loading screen covers the zone (app/client_app.cpp).
    virtual void need_sun_shadow_map(bool needed);
    // Counts the shadow maps made: a new one holds nothing (the cover and water maps are drawn again).
    std::uint32_t shadow_generation() const { return shadow_generation_; }
    VkFormat shadow_format() const { return shadow_format_; }
    // One cache per stationary slot, followed by one live cube per light.
    std::uint32_t point_shadow_slots() const { return point_slots_; }
    std::uint32_t point_shadow_size() const { return point_size_; }
    // Counts the point shadow maps made: a new one holds no cubes.
    std::uint32_t point_shadow_generation() const { return point_generation_; }
    // Depth-only rendering into face `face` of cube `cube`, as begin_shadow_cascade, without a depth bias (the
    // shaders write the distance); cleared to 1 or, with `clear` false, drawn over what it holds.
    void begin_point_shadow(const FrameInfo& frame, std::uint32_t cube, std::uint32_t face, bool clear);
    void end_point_shadow(const FrameInfo& frame);
    // One rendering over `count` layers of the point shadow map from `first` (cube * kPointShadowFaces + face), where
    // each face otherwise has its own (tile_part::kLayeredCubes): the begin_point_shadow and end_point_shadow between
    // the two only choose the face, and the renderers draw it with their layered pipelines to point_shadow_layer.
    // False, and nothing begun, where the device does not draw them so.
    bool begin_point_shadow_layers(const FrameInfo& frame, std::uint32_t first, std::uint32_t count, bool clear);
    void end_point_shadow_layers(const FrameInfo& frame);
    // The layer of that rendering the face's draws go to; -1 where the face has a rendering of its own.
    std::int32_t point_shadow_layer() const {
        return point_layers_count_ ? static_cast<std::int32_t>(point_open_ - point_layers_first_) : -1;
    }
    // Whether the device draws the cubes in layers at all, and so whether their pipelines are made.
    bool layered_point_shadows() const { return caps_.tile_memory; }
    // Once after a frame's cubes are drawn, copied and read back: the vertex shaders read them too (the grass and the
    // plants). The barriers above leave them to the fragment shaders alone, so no cube's vertices wait for the last's.
    void share_point_shadows(const FrameInfo& frame);
    // Copies cube `from`'s six faces into cube `to` (a slot's cache into its live cube), outside rendering: only the
    // rectangles `only` names, unless it is whole; nothing when they are all empty.
    void copy_point_shadow(const FrameInfo& frame, std::uint32_t from, std::uint32_t to,
                           const PointShadowTouched& only = {});
    // Counts the frames whose recorded commands were dropped unsubmitted (consume_acquires): what they drew into the
    // point map never happened.
    std::uint64_t abandoned_frames() const { return abandoned_frames_; }
    // Copies cube `cube`'s six faces to the host, outside rendering (a cache's occluder, render/point_shadows.h);
    // `tag` comes back with them. One at a time: false while one is in flight, or when no buffer could be had (then
    // until the map is made again).
    bool read_point_shadow(const FrameInfo& frame, std::uint32_t cube, std::uint64_t tag);
    // The faces read_point_shadow copied, the six in order, rows of point_shadow_size() texels of shadow_format();
    // valid until the next read_point_shadow.
    struct PointShadowTexels {
        std::uint64_t tag = 0;
        std::span<const std::byte> texels;
    };
    // Once the frame that copied them is done on the GPU, the read's texels, and the next read may start; else none.
    std::optional<PointShadowTexels> take_point_shadow_read();
    // The shadow map as the scene shaders sample it: binding 0, a sampler2DArrayShadow (fragment stage); binding 1
    // the scene's colour and binding 2 its depth as begin_translucent copied them (sampler2D, read in this frame
    // only after begin_translucent; depth_ itself in place where that is taken); binding 3 the shadow map's depths
    // themselves (sampler2DArray, nearest: the water map's); binding 4 the point shadow map's faces
    // (sampler2DArrayShadow).
    VkDescriptorSetLayout shadow_set_layout() const { return shadow_set_layout_; }
    VkDescriptorSet shadow_set() const {
        return depth_in_place_ && shadow_in_place_set_ ? shadow_in_place_set_ : shadow_sets_[temporal_slot()];
    }
    VkDescriptorSetLayout zone_scene_layout() const { return zone_scene_layout_; }
    VkDescriptorSet lamp_grid(const FrameInfo& frame) const { return frame.lamp_grid ? frame.lamp_grid : empty_grid_; }
    virtual FrameOutcome end_frame(const FrameInfo& frame);

    // Call once before the scene renderers are made (their pipelines take the
    // sample count); later calls change the tonemap and exposure, and the
    // sample count only for renderers made after them. The post-process
    // shaders are read from shader_dir.
    virtual void set_scene_options(const SceneOptions& options, const std::filesystem::path& shader_dir);
    // The 3D view's rectangle on the window's image, in pixels (/viewport); an empty one is the whole image. The scene
    // target takes its size (made again when that changes, at the next frame); the post pass draws it into the
    // rectangle and clears the rest of the image to black, under the UI.
    void set_scene_rect(const VkRect2D& rect) { scene_rect_ = rect; }
    VkRect2D active_scene_rect() const { return scene_area_; }
    VkExtent2D scene_extent() const { return scene_extent_; }
    const SceneOptions& scene_options() const { return scene_options_; }

    // Vertical sync: Off (immediate, else mailbox), On (FIFO) or Adaptive (FIFO relaxed: tears only when a frame is
    // late); a mode the surface lacks falls back to FIFO. The swapchain is rebuilt on the next frame.
    using Vsync = render::Vsync;
    void set_vsync(Vsync v) {
        if (v == vsync_) return;
        vsync_ = v;
        resize_pending_ = true;
    }
    Vsync vsync() const { return vsync_; }

    // Records commands into a one-off command buffer and waits for them to finish: for work whose result the CPU
    // needs at once. Uploads go through submit_upload.
    void immediate_submit(const std::function<void(VkCommandBuffer)>& record);
    // Records commands into a one-off command buffer and submits them on the frame's queue without waiting: queue
    // order (and the barriers the commands end with) makes what they write visible to every frame submitted after,
    // the one being recorded included. The tracker owns the release before the driver accepts the commands.
    bool submit_upload(const std::function<void(VkCommandBuffer)>& record, VkDeviceSize staging_bytes,
                       std::function<void()> release);
    // The staging the uploads in flight hold (host memory the GPU has not read yet).
    std::uint64_t upload_staging_in_flight() const { return uploads_.bytes_in_flight(); }
    // Frees the staging of the uploads the GPU is done with, waiting for the oldest when more than `budget_bytes`
    // is in flight (0: never wait). The frame loop releases what is done each frame; a long build (the zone's)
    // calls this too, so the staging of what it has already sent does not pile up until the first frame.
    void release_finished_uploads(std::uint64_t budget_bytes = 0);
    // Runs `release` (destroying Vulkan objects) once the GPU is done with everything submitted so far and the frame
    // being recorded: for what a frame in flight, or an upload, may still use. `frames_ahead`: frames not begun yet
    // that may use it too (1 for the UI's textures: ImGui's draw lists are built before their frame begins). Main
    // thread only.
    virtual void retire(std::function<void()> release, std::uint32_t frames_ahead = 0);
    // False after a loss or renderer restart. Do not create more resources in that case.
    // `what`: the timeline zone's name for this call (null: "wait idle").
    virtual bool wait_idle(const char* what = nullptr);
    virtual void request_renderer_restart(std::string_view reason, bool disable_sharing = false);
    bool restart_requested() const { return restart_requested_; }
    bool sharing_disabled() const { return disable_sharing_; }

    // The device was lost (docs/research/device-loss.md): a call of this context's returned VK_ERROR_DEVICE_LOST.
    // From then on nothing waits on the GPU: begin_frame_commands returns nullopt, end_frame submits nothing, uploads
    // record nothing and pending resources stay owned until teardown. The owner drops the device's objects and
    // makes the context again.
    bool device_lost() const { return device_lost_; }
    // A renderer can also find the loss while making resources. The first report wins.
    virtual void note_device_lost(std::string_view where, bool simulated = false);
    // Renderer construction only. Do not unwind game updates or frames being recorded.
    void check_device(std::string_view stage) const;
    // The call that found it, for the log.
    const std::string& device_lost_reason() const { return device_lost_reason_; }
    // /debug_gpulost: at the next begin_frame_commands, between frames, the device is waited for (really) and then
    // taken as lost, so recovery can be tried without a GPU reset.
    virtual void simulate_device_lost();
    static constexpr VkDeviceSize kMaxStagingInFlight = VkDeviceSize{256} << 20;
    // The frame slot the next begin_frame_commands uses (per-frame resources picked before it, by the UI).
    std::uint32_t next_frame_slot() const { return frame_index_; }
    // How many frames begin_frame_commands has begun (the one being recorded included). When it reads n, every frame
    // up to n - kFramesInFlight is done on the GPU (its slot's fence was waited for).
    std::uint64_t frames_begun() const { return frames_begun_; }

    // Ordinary screenshots read back after their slot's fence and save on the file thread.
    // Capture waits for readback; JPEG paths retain their metadata comment.
    using ScreenshotMode = render::ScreenshotMode;
    virtual bool request_screenshot(std::filesystem::path path, std::uint32_t max_width = 0,
                                    ScreenshotMode mode = ScreenshotMode::File, std::string comment = {});
    bool request_screenshot(std::filesystem::path path, std::uint32_t max_width, std::string comment) {
        return request_screenshot(std::move(path), max_width, ScreenshotMode::Capture, std::move(comment));
    }
    // Top-first RGBA pixels (alpha 255), delivered on the calling thread inside end_frame.
    using FrameSink = std::function<void(std::vector<std::byte> rgba, std::uint32_t width, std::uint32_t height)>;
    virtual bool request_frame(FrameSink sink, std::uint32_t max_width = 0);
    // With frame generation, the screenshot saves the frame's in-between frame instead of the real one (the viewer's
    // --screenshot-generated; the real one when the frame made none).
    void screenshot_generated(bool on) { screenshot_generated_ = on; }
    // The swapchain's images can be read back (screenshots).
    bool can_screenshot() const { return screenshots_supported_; }
    // Display::stream_frame. Kept separate from the screenshot path, which includes the HUD.
    virtual bool stream_supported(int max_height = 720) const;
    virtual bool stream_frame(const FrameInfo& frame, bool capture, std::uint64_t epoch, const StreamConsumer& consume,
                              int max_height = 720);
    // The GPU and its driver, for bug reports: "AMD Radeon RX 7900 XTX (radv, Mesa 25.2.1), Vulkan 1.4.321".
    const std::string& gpu_description() const { return gpu_description_; }
    // The GPU's name alone ("AMD Radeon RX 7900 XTX").
    const std::string& gpu_name() const { return gpu_name_; }
    // The GPU in use, for the first start's graphics settings (render/graphics_tier.h); cpu_threads left 0.
    const GpuProfile& gpu_profile() const { return gpu_profile_; }
    // FSR 3.1's passes' mean GPU times (HAILSTONE_FSR3_TIMING); empty without them.
    virtual std::string fsr3_timing() const;
    // Each memory heap's use and budget as the allocator sees them (VMA's heap budgets), for the performance window.
    using HeapUse = render::HeapUse;
    virtual std::vector<HeapUse> heap_use() const;
    // heap_use, and the parts /debug_perfdump compares with a renderer module's (rhi::Memory): the sun's and the lamps'
    // shadow maps, the opaque scene's copies, and what VMA's blocks on the card hold against what lies in them.
    // Virtual, as heap_use: the engine reaches the Vulkan module's VkContext only through its table.
    virtual MemoryReport memory_report() const;
    std::uint64_t texture_allowance(bool actors, std::uint64_t resident);

    // The pipeline cache every pipeline is made with: read from cache/pipelines.bin when the device is made and
    // written back when the context goes (render/pipeline_cache.h).
    VkPipelineCache pipeline_cache() const { return pipeline_cache_; }
    // The scene's depth the post pass reads (the resolved one under MSAA), in shader-read layout from begin_overlay to
    // the end of the frame, and the nearest-clamped sampler for it: the name plates test their text against it.
    VkImageView overlay_depth_view() const { return (depth_resolved_.image ? depth_resolved_ : depth_).view; }
    VkSampler post_sampler() const { return post_sampler_; }

    VkInstance instance() const { return instance_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    std::uint32_t queue_family() const { return queue_family_; }
    // Swapchain image counts; they may change when the swapchain is recreated.
    std::uint32_t image_count() const { return static_cast<std::uint32_t>(images_.size()); }
    std::uint32_t min_image_count() const { return min_image_count_; }
    VkPhysicalDevice physical_device() const { return physical_; }
    VmaAllocator allocator() const { return allocator_; }
    GpuSharedCache* gpu_shared_cache() const { return gpu_shared_cache_.get(); }
    // Coverage diagnostics for the explicit immutable upload path; not native GPU-memory measurements.
    void note_shared_gpu_texture(bool imported);
    VkFormat color_format() const { return swapchain_format_; } // the swapchain: UI pipelines
    VkFormat scene_format() const { return scene_color_formats_[0]; } // scene pipelines
    VkSampleCountFlagBits scene_samples() const { return scene_samples_; }
    VkFormat depth_format() const { return depth_format_; }
    const DeviceCaps& caps() const { return caps_; }
    std::uint32_t texture_limit(VkFormat format, VkImageUsageFlags usage, VkImageCreateFlags flags);
    // What a set holding a bindless texture array adds (DeviceCaps::update_after_bind): to the array's binding, its
    // layout and the pool it comes from. The array's binding also takes VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT.
    VkDescriptorBindingFlags texture_array_binding_flags() const {
        return caps_.update_after_bind ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0;
    }
    VkDescriptorSetLayoutCreateFlags texture_array_layout_flags() const {
        return caps_.update_after_bind ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;
    }
    VkDescriptorPoolCreateFlags texture_array_pool_flags() const {
        return caps_.update_after_bind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
    }
    VkExtent2D swapchain_extent() const { return extent_; } // the window's size in pixels

private:
    static constexpr VkFormat kSceneFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    // The AO term and the depth under it in one texel (shaders/ao_pack.glsl). Integer: read with post_sampler_
    // (nearest, clamped), and never a stand-in for a float texture (float_stand_in_ is).
    static constexpr VkFormat kAoFormat = VK_FORMAT_R32_UINT;
    // The AO's depth mips (shaders/ao_depth_mips.glsl): view depth, 0 where there is no surface. Half floats keep 11
    // bits of precision (10 stored and the leading one), so a depth rounded to nearest is off by at most half a step,
    // 2^-11 of itself: a quarter of the allowance ao.frag's angular bias gives a sample (0.002 x the depth). Only the
    // samples read the mips; the pixel and the four neighbours its normal is rebuilt from read the full-size depth, as
    // a normal from differences of half floats one pixel apart would be mostly rounding. The mip pass clamps to
    // kAoMipMaxDepth (shaders/ao_depth_mips.glsl), a half float's largest finite value, so it never stores infinity.
    // Measured at 3840 x 2053 (RX 7900 GRE), the AO pass took 0.76 to 0.80 ms at bias 7 with these against 0.87 to
    // 0.91 with 32-bit mips; at bias 6 their rounding showed (block means up to 1.6 times the old error, 1.3 with
    // 32-bit). The default bias 5 was judged on the finished picture with these 16-bit mips only.
    static constexpr VkFormat kAoDepthFormat = VK_FORMAT_R16_SFLOAT;
    // FSR 1's pictures: tonemapped and sRGB-encoded, in 10 bits so the steps do not band before the dither.
    static constexpr VkFormat kUpscaleFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    // The temporal upscaler's motion vectors: UV to last frame's place (shaders/temporal_prep.frag), and in blue the
    // depth of a see-through part drawn there with its own motion (SceneOutput::MotionReactive; 0 none), which writes
    // no depth: frame generation takes it as the nearer surface there.
    static constexpr VkFormat kMotionFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat kReactiveFormat = VK_FORMAT_R8_UNORM;
    // SMAA's picture (smaa_color_): 8 bits as the swapchain's, with an sRGB view beside the UNORM one
    // (kSmaaColorSrgbFormat); its edges (two channels) and blending weights (four).
    static constexpr VkFormat kSmaaColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
    static constexpr VkFormat kSmaaColorSrgbFormat = VK_FORMAT_R8G8B8A8_SRGB;
    static constexpr VkFormat kSmaaEdgesFormat = VK_FORMAT_R8G8_UNORM;
    static constexpr VkFormat kSmaaWeightsFormat = VK_FORMAT_R8G8B8A8_UNORM;
    std::array<VkFormat, 3> scene_color_formats_{kSceneFormat, kMotionFormat, kReactiveFormat};
    // The temporal block the scene shaders read (shadow_set() binding 5, shaders/motion.glsl), written at
    // begin_scene. Its end is the ground's rings (shaders/ground_rings.glsl).
    struct TemporalBlock {
        glm::mat4 view_proj{1.0f};      // this frame's, unjittered
        glm::mat4 prev_view_proj{1.0f}; // the last frame's, unjittered (this frame's when there is no history)
        glm::vec4 info{0.0f};           // x: 1 when the motion attachments are drawn
        glm::vec4 ring_info{0.0f};      // x: how many rings
        std::array<rhi::Ring, kMaxGroundRings> rings{};
    };
    std::array<rhi::Ring, kMaxGroundRings> ground_rings_{};
    std::size_t ground_ring_count_ = 0;  // set_ground_rings', this frame's
    // Tile GPUs use one mapped block per frame in flight. Elsewhere the queue writes the one block in order.
    std::unique_ptr<FrameBuffers> temporal_frames_;
    std::uint32_t temporal_slot() const { return temporal_frames_ ? frame_index_ : 0u; }
    std::array<bool, kFramesInFlight> ground_rings_written_{}; // clear each block when it no longer holds rings
    VkBuffer temporal_buffer_ = VK_NULL_HANDLE;
    VmaAllocation temporal_alloc_ = VK_NULL_HANDLE;
    void write_temporal_block(VkCommandBuffer cmd);

    struct Readback {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkExtent2D extent{};
        VkFormat format = VK_FORMAT_UNDEFINED;
        std::filesystem::path path;
        std::uint32_t max_width = 0;
        bool pair = false, submitted = false;
        ScreenshotMode mode = ScreenshotMode::File;
        std::time_t taken{};
        std::string comment;
        FrameSink sink;
    };
    bool request_readback(std::filesystem::path path, std::uint32_t max_width, ScreenshotMode mode,
                          std::string comment, FrameSink sink);
    void finish_readback(Readback& shot, bool save) noexcept;
    void drain_screenshots() noexcept;
    struct StreamReadback {
        StreamSlot slot;
        Extent size{};
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        const std::byte* mapped = nullptr;
        VkImage scaled = VK_NULL_HANDLE; // transfer only, made when the swapchain exceeds the output limit
        VmaAllocation scaled_allocation = VK_NULL_HANDLE;
    };
    Extent stream_output_size(int max_height) const;
    void release_stream(StreamReadback& stream);
    void copy_stream(const FrameInfo& frame, StreamReadback& stream);
    struct Frame {
        Readback readback;
        StreamReadback stream;
        SceneSplits splits;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBuffer shared_acquire = VK_NULL_HANDLE;
        VkCommandBuffer shared_release = VK_NULL_HANDLE;
        VkSemaphore image_available = VK_NULL_HANDLE;
        VkSemaphore generated_available = VK_NULL_HANDLE; // frame generation's second image
        VkFence in_flight = VK_NULL_HANDLE;
    };

    void create_instance(bool validation);
    void create_metal_device(bool validation);
    void pick_physical_device();
    void create_device(bool ray_light);
    void create_pipeline_cache();
    void save_pipeline_cache_file();
    // `caps`: the surface's capabilities when the caller has just asked for them (recreate_swapchain), else asked here.
    void create_swapchain(VkSwapchainKHR old = VK_NULL_HANDLE, const VkSurfaceCapabilitiesKHR* caps = nullptr,
                          VkExtent2D framebuffer = {});
    void destroy_swapchain();
    // False, with nothing let go and resize_pending_ left set, while the surface has no size to make one at
    // (render/swapchain_size.h surface_extent_empty): the frame is skipped.
    bool recreate_swapchain();
    // Waits for the frame fences of the frames in flight before a resize, without waiting for the whole device.
    bool wait_resize_frames();
    void create_frames();
    void release_old_swapchains();
    void consume_acquires(std::uint32_t slot, bool generated);
    void create_scene_targets();
    void create_water_copy();
    void create_bloom_targets(bool full);
    void destroy_scene_targets();
    void create_post_pipeline(const std::filesystem::path& shader_dir);
    void write_post_descriptors();
    void destroy_post_pipeline();
    // `fused`: the fog alone is made; the final pass and the bloom lay it over what they read. `keep_alpha`: the calm
    // distance's frame, whose marks the fog must not touch (shaders/far_steady.glsl). Returns the view depth up to
    // which nothing is fogged.
    float draw_zone_fog(const FrameInfo& frame, const AoView& view, float depth_x, float depth_y, bool fused,
                        bool keep_alpha);
    // The final pass's shader: on a GPU with tile memory the one that can lay the zone's fog over the scene.
    const char* post_shader() const;
    void draw_bloom(VkCommandBuffer cmd);
    // The sky cover, then the march over it (shaders/sky_cover.frag, sun_shafts.frag); the depth readable.
    void draw_sun_shafts(VkCommandBuffer cmd, const SunShafts& shafts);
    // SMAA (SceneOptions::smaa, smaa_preset_): its textures, sets and pipelines for `preset` (made when it first runs,
    // the edge and weight pipelines again when the preset changes), its targets with the scene's, and its passes.
    void create_smaa(SmaaPreset preset, const std::filesystem::path& shader_dir);
    void create_smaa_pipelines(SmaaPreset preset, const std::filesystem::path& shader_dir);
    void destroy_smaa();
    void create_smaa_targets();
    void destroy_smaa_targets();
    void write_smaa_descriptors();
    // The edges and the weights of smaa_color_ (written by the post pass), at the scene's size.
    void draw_smaa_weights(VkCommandBuffer cmd);
    // The calm distance beside SMAA (shaders/far_history.frag): its pipelines and sets, made when first wanted (false:
    // they could not be, SMAA goes on without it), its two pictures with the scene's targets, and its pass, which
    // returns the post pass's set reading this frame's picture.
    bool create_far_steady(const std::filesystem::path& shader_dir);
    void destroy_far_steady();
    void create_far_targets();
    void destroy_far_targets();
    void drop_far_steady(const char* why);
    void reset_far_history() {
        far_history_valid_ = false;
        far_rest_frames_ = 0;
    }
    VkDescriptorSet draw_far_history(const FrameInfo& frame, const glm::mat4& view, const glm::mat4& proj,
                                     const AoView& ao_view, glm::vec2 depth_terms, bool ao, float fog_clear,
                                     bool skip);
    void create_shadow_resources();
    bool shadow_request_applied_ = false;
    // The sun's shadow map is needed in the zone in play; true until a zone says otherwise, as it always was.
    bool sun_shadow_needed_ = true;
    // The size of the sun's cascades the options ask for (set_scene_options): the 1 texel placeholder where they ask
    // for none (the classic lighting).
    std::uint32_t sun_shadow_map_size() const;
    bool replace_shadow_map(std::uint32_t requested, bool point, std::uint32_t slots);
    void create_shadow_map(std::uint32_t size);
    void destroy_shadow_map();
    void create_point_shadow_map(std::uint32_t size, std::uint32_t slots);
    void destroy_point_shadow_map();
    void write_water_descriptors();
    // `last`: the scene's last rendering (begin_translucent's). Its multisampled colour and depth are resolved inside
    // the rendering or stored as frame_sync.h's scene_rendering_ends says; multisampled depth is never resolved by a
    // rendering, resolve_scene does it when it is read. A rendering a split may follow resolves its multisampled
    // colour only in the classic lighting; otherwise resolve_scene does it when the colour is read.
    void begin_scene_rendering(const FrameInfo& frame, bool load, const glm::vec4& clear_color, bool last = false);
    // Ends the scene's rendering; `last`: nothing loads its multisampled targets again.
    void end_scene_rendering(VkCommandBuffer cmd, bool last);
    // Whether multisampled depth is resolved into depth_resolved_ on demand (resolve_scene), which then is the snapshot
    // the translucent draws read. Not with Metal: its renderings resolve the depth themselves, and after an early
    // resolve the rest of the scene is drawn into depth_resolved_, so the snapshot is a copy (water_depth_).
#ifdef HAILSTONE_METAL_MODULE
    static constexpr bool kDepthResolvedOnDemand = false;
#else
    static constexpr bool kDepthResolvedOnDemand = true;
#endif
    // Outside any rendering: resolves the multisampled colour into scene_resolved_ and/or depth_ into depth_resolved_
    // with fixed-function resolves, skipping what is already resolved. depth_resolved_ rests in
    // SHADER_READ_ONLY_OPTIMAL between resolves.
    void resolve_scene(VkCommandBuffer cmd, bool color, bool depth);
    // The farthest depth of each pixel (render/vk_far_depth.cpp): its image, made with the scene's targets, and the
    // resolve into it, outside any rendering. False without the image: nothing is recorded. True: depth_far_ is
    // readable by compute (SHADER_READ_ONLY_OPTIMAL) and depth_ is an attachment again.
    void create_far_depth();
    bool resolve_far_depth(VkCommandBuffer cmd);
    bool copy_opaque_scene(const FrameInfo& frame, bool copy_color, const char* timing_section, bool last,
                           const DepthPass& pass = {}, bool depth_in_place = false);
    bool scene_last_ = false; // the open scene rendering is the last (begin_scene_rendering's `last`)
    bool scene_secondary_ = false; // set_scene_secondary
    bool scene_color_resolved_ = false; // the open or just ended scene rendering's colour is in scene_resolved_
    bool scene_depth_resolved_ = false; // and its depth in depth_resolved_
    bool late_depth_ = true;       // expect_late_depth's, for the next begin_translucent
    bool scene_split_ = false;     // this frame split the scene (begin_translucent)
    bool scene_late_depth_ = true; // whether that split expects depth writes after it
    bool depth_in_place_ = false;  // this frame split the scene with depth_ read in place (begin_translucent)

    platform::VulkanWindowView window_;
    VkContextIO io_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    std::uint32_t queue_family_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    DeviceCaps caps_;
    std::unique_ptr<GpuSharedCache> gpu_shared_cache_;
    bool gpu_shared_requested_ = false;
    std::uint64_t gpu_shared_bindings_ = 0;
    std::uint64_t gpu_shared_fallbacks_ = 0;
    std::uint64_t gpu_shared_frames_ = 0;
    bool shared_first_logged_ = false;
    bool gpu_benchmark_ = false;
    std::uint64_t benchmark_present_submissions_ = 0;
    std::chrono::steady_clock::time_point gpu_benchmark_start_{};
    double benchmark_lease_wait_ms_ = 0.0;
    double benchmark_shared_fence_wait_ms_ = 0.0;
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
    PipelineCacheDevice cache_device_;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchain_format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    VkRect2D scene_rect_{};  // set_scene_rect's
    VkRect2D scene_area_{};  // the rectangle drawn this frame (scene_rect_ within the image)
    VkExtent2D view_extent_{};  // scene_area_'s size when the scene targets were made
    SceneResizeDebounce scene_resize_; // when a new scene_rect_ size makes them again
    VkExtent2D scene_extent_{}; // the scene targets' size: view_extent_ at the render scale
    bool upscaling() const { return scene_extent_.width != view_extent_.width || scene_extent_.height != view_extent_.height; }
    // Fast upscale (SceneOptions::fast_upscale, display.upscaler "fast"): Fsr1 below 100% with the bilinear last pass.
    bool fast_upscale() const { return scene_options_.fast_upscale && scene_options_.upscaler == Upscaler::Fsr1; }
    VkRect2D scene_area() const;
    std::uint32_t min_image_count_ = 2;
    bool headless_surface_ = false; // create_instance: the window asked for VK_EXT_headless_surface
    PresentStamp last_present_;
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    // One per swapchain image: presentation may still use a semaphore after
    // the frame's fence signalled, so these cannot be per frame in flight.
    std::vector<VkSemaphore> render_finished_;
    struct PresentFence {
        VkFence handle{};
        bool pending = false;
        bool may_stall = false;
    };
    bool surface_maintenance_ext_ = false;
    bool surface_maintenance_khr_ = false;
    bool present_fences_enabled_ = false;
    std::vector<PresentFence> present_fences_;
    // Unsignalled presentation fences replaced by a fresh one on reuse; they travel with the swapchain on retirement
    // and keep whether the failed reuse was an OUT_OF_DATE (may_stall) fence.
    std::vector<PresentFence> older_present_fences_;
    struct RetiredSwapchain {
        VkSwapchainKHR chain = VK_NULL_HANDLE;
        std::vector<VkSemaphore> semaphores;
        std::vector<PresentFence> fences;
        std::vector<PresentFence> older_fences;
    };
    // Final teardown (after the device is idle or lost): waits without limit for ordinary pending presentation
    // fences, logging once after 2 s; skips the wait for may_stall fences and destroys every handle anyway.
    // During play this runs only through release_retired_swapchain, after polling showed every fence signalled.
    void destroy_present_fences(std::vector<PresentFence>& fences);
    // Older presentation fences (same PresentFence shape with may_stall preserved): poll non-blocking during play.
    bool poll_older_fences(std::vector<PresentFence>& fences);
    void release_retired_swapchain(RetiredSwapchain& old);
    void collect_old_swapchains();
    std::vector<RetiredSwapchain> old_swapchains_;
    std::vector<RetiredSwapchain> quarantined_swapchains_;
    PresentationProgress presentation_;
    ReplacementGate replacement_gate_;
    SuboptimalSurface suboptimal_;

    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation alloc = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    // `view_formats`: views of other formats may be made of it (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT), these.
    Image create_target(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples,
                        VkImageAspectFlags aspect, VkExtent2D extent = {},
                        const VkImageFormatListCreateInfo* view_formats = nullptr);
    void destroy_target(Image& image);
    // Metal only. Keep the same class layout in the host and both scene modules.
    std::vector<Image> scale_targets_;
    bool recycling_targets_ = false;
    void discard_scale_targets(std::size_t count);
    // The capture tools' names (render/debug_labels.h) for a target, and for every scene target made.
    void name_target(const Image& image, const char* name) const;
    void name_scene_targets() const;
    void begin_overlay_rendering(VkCommandBuffer cmd, VkImageView view, VkAttachmentLoadOp load, float clear_alpha);
    void create_hud_cache();
    void destroy_hud_cache();
    // One full-screen triangle of `pipeline` into all of `target` (`extent`), which is left readable by fragment
    // shaders; `push` is the pipeline's push constants.
    void draw_into(VkCommandBuffer cmd, const Image& target, VkExtent2D extent, VkPipeline pipeline,
                   VkPipelineLayout layout, VkDescriptorSet set, const void* push, std::uint32_t push_size);
    // The calm distance's history pass with its depth attachment (shaders/far_history.frag, render/far_skip.h): the
    // pixels nearer than `depth_value` fail its test and stay cleared (0, 0, 0, 0); `depth` is read and sampled.
    void draw_far_history_skip(VkCommandBuffer cmd, const Image& target, const Image& depth, VkDescriptorSet set,
                               const void* push, std::uint32_t push_size, float depth_value);
    // The same into several targets of one size at once (the pipeline's colour attachments, in order).
    static constexpr std::size_t kMaxDrawTargets = 4;
    void draw_into(VkCommandBuffer cmd, std::span<const Image* const> targets, VkExtent2D extent, VkPipeline pipeline,
                   VkPipelineLayout layout, VkDescriptorSet set, const void* push, std::uint32_t push_size);
    // SMAA's blend (shaders/smaa_blend.frag): into `target` (FSR 1's source, at the scene's size), or without one into
    // the rendering open on `cmd` (the swapchain's, the 3D view at `origin`). `flags`: kPostEncodeOutput where the
    // target is UNORM.
    void draw_smaa_blend(VkCommandBuffer cmd, const Image* target, glm::vec2 origin, std::uint32_t flags);

    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    GpuFallbacks fallbacks_;
    struct DetailPool { std::uint64_t frame = 0, bytes = 0; };
    std::array<DetailPool, 2> detail_pools_{};
    SceneOptions scene_options_;
    VkSampleCountFlagBits scene_samples_ = VK_SAMPLE_COUNT_1_BIT;
    Image scene_msaa_;     // the multisampled colour target (msaa > 1 only)
    Image scene_resolved_; // the single-sampled scene the post pass reads
    Image depth_;          // scene_samples_ samples
    Image depth_resolved_; // its sample 0, the resolved snapshot for water, projectors, AO and post (msaa > 1 only)
    Image depth_far_;      // its farthest sample, for what is culled by it (create_far_depth)
    std::uint64_t depth_far_frame_ = 0; // the frame depth_far_ was resolved in
    Image ao_;             // the ambient occlusion and its depth, packed (kAoFormat)
    // ao_'s size: the scene's, half its width (shaders/ao_half.glsl ao_half_size) with ao_half_, 1 x 1 where the AO
    // is off. ao_half_: the AO target was made at half size (SceneTargetUse::ao_half), so the AO pass and its filters
    // work at half size.
    VkExtent2D ao_extent_{1, 1};
    bool ao_half_ = false;
    // The AO's depth mips, every level side by side (shaders/ao_depth_mips.glsl ao_mip_image_size), kAoDepthFormat;
    // 1 x 1 where the AO is off.
    Image ao_depth_;
    VkExtent2D ao_depth_extent_{1, 1};
    // 1 x 1, kReactiveFormat: bound where a float texture the post set's layout or frame generation declares is not
    // made (the object motion, the reactive mask); the shaders do not read it. Made SHADER_READ_ONLY_OPTIMAL once
    // in begin_scene (opaque_copies_initialized_).
    Image float_stand_in_;
    Image fog_half_;       // the zone's fog at half the scene's size (shaders/zone_fog.frag), RGBA16F
    VkExtent2D fog_half_extent_{};
    std::optional<AoView> ao_view_;
    std::optional<SunShafts> shafts_;
    std::optional<ZoneFogView> zone_fog_view_;
    std::optional<glm::vec4> mood_;
    glm::uvec4 zone_post_effects_{0};
    // With a render scale below 1 (upscaling()): the post pass's picture at the scene's size, and FSR 1's upscale of it
    // at the view's, which fsr_rcas.frag sharpens into the swapchain. Fast's upscaled_ is at the scene's size (RCAS
    // there), then upscale_bilinear.frag brings it to the swapchain.
    Image upscale_source_;
    Image upscaled_;
    // The temporal upscaler (SceneOptions::upscaler Taa): temporal_prep.frag's colour (the scene with its AO) and
    // motion at the scene's size, and taa_resolve.frag's two histories at the view's (written in turn: the frame
    // writes history_[history_index_] and reads the other). upscaled_ is made too, for RCAS.
    Image lit_;
    Image motion_;
    // Under scene_motion(), the scene's second and third colour attachments: what the draws wrote of their own motion
    // (kMotionUnset elsewhere) and the reactive mask (0 .. 1: how much a pixel is made of draws without motion).
    Image object_motion_;
    Image reactive_;
    std::array<Image, 2> history_{};
    // Under FSR 3.1 (SceneOptions::upscaler Fsr3) or a provider (External): its output at the view's size (RGBA16F,
    // storage; with a provider also a transfer destination), which the post pass reads (post_fsr3_set_), and FSR 3.1
    // itself (made when the option first asks for it).
    Image fsr3_output_;
    std::unique_ptr<Fsr3Upscaler> fsr3_;
    // The upscaler provider (External), from the constructor; dropped when it fails (provider_failed_ then has the
    // next scene targets fall back to Taa).
    std::unique_ptr<UpscalerProvider> provider_;
    bool provider_failed_ = false;
    bool provider_fallback_logged_ = false;
    std::chrono::steady_clock::time_point provider_last_{}; // the last provider frame's time (its frame time)
    void drop_provider(std::string_view why);
    // Records the provider's frame (draw's resolve, in FSR 3.1's place) into fsr3_output_.
    void run_provider(VkCommandBuffer cmd, const FrameInfo& frame, const Image& depth, bool keep, std::uint32_t phases,
                      float near_plane, float far_plane, float fov_y, float exposure, float sharpness,
                      std::chrono::steady_clock::time_point now);
    // The in-between frame from the upscaler (UpscalerProvider::interpolate) into generated_; false: from frame_gen_.
    bool provider_in_between(VkCommandBuffer cmd, std::uint32_t slot);
    // The scene's size for the view's under `options` and the upscaler that runs.
    VkExtent2D scene_size(const SceneOptions& options) const;
    // Frame generation (frame_gen_active()): the two pictures without the UI (this frame's is pictures_[picture_index_],
    // the last one's the other), the in-between frame, and the UI's image (the window's size, the swapchain's format)
    // that the overlay pass draws into instead of the swapchain; end_frame composites them (finish_frame_gen).
    std::array<Image, 2> pictures_{};
    Image generated_;
    Image overlay_;
    Image hud_cache_; // transparent, at the window's pixel size, retained across real frames
    VkDescriptorSet hud_cache_set_ = VK_NULL_HANDLE;
    VkPipelineLayout hud_cache_layout_ = VK_NULL_HANDLE;
    VkPipeline hud_cache_pipeline_ = VK_NULL_HANDLE;
    VkFormat hud_cache_format_ = VK_FORMAT_UNDEFINED;
    bool hud_cache_valid_ = false;
    bool hud_cache_initialized_ = false; // invalidate_hud_cache discards pixels, not the Vulkan image layout
    bool hud_cache_failed_ = false;
    std::unique_ptr<FrameGen> frame_gen_;
    std::uint32_t picture_index_ = 0;
    bool picture_ready_ = false;   // the last frame left its picture, at this size
    bool overlay_open_ = false;    // begin_overlay rendered into overlay_ this frame
    bool fg_temporal_ = false;     // this frame ran the temporal upscaler
    bool fg_history_kept_ = false; // and its history went on from the last frame's
    bool fg_camera_steady_ = true; // and the camera moved less than kFrameGenMaxStep and turned less than
                                   // kFrameGenMaxTurn since the last frame
    glm::mat4 fg_reproject_{1.0f}; // this frame's reprojection to the last (render/temporal.h), for frame generation
    bool frame_gen_fallback_logged_ = false;
    bool frame_gen_requested_ = false; // SceneOptions::frame_gen as asked (scene_options_ drops it under FSR 1)
    FrameGenStats fg_stats_;           // counters and the last measurements (frame_gen_stats fills in the rest)
    const char* present_mode_ = "";    // the swapchain's present mode
    std::string presentation_logged_;  // the present mode and setting last told in the log
    // Two timestamps per frame in flight round finish_frame_gen's GPU work (none where the device cannot time).
    VkQueryPool fg_queries_ = VK_NULL_HANDLE;
    float timestamp_period_ns_ = 0.0f;  // VkPhysicalDeviceLimits::timestampPeriod, 0: no timestamps
    std::array<std::uint8_t, kFramesInFlight> fg_query_state_{}; // 0 unwritten, 1 a real frame, 2 with an in-between
    void read_frame_gen_time(std::uint32_t frame_slot);
    // The passes' timestamps (gpu_mark): kMaxGpuMarks + 1 a frame in flight, the first the frame's start.
    VkQueryPool gpu_queries_ = VK_NULL_HANDLE;
    bool time_frame_waits_ = false;
    bool interactive_pacing_ = false;
    FrameWaits frame_waits_;
    bool gpu_timing_ = false;
    bool gpu_queries_failed_ = false; // the pool could not be made: no pass timing
    std::uint32_t timestamp_bits_ = 0; // the queue family's timestampValidBits
    std::array<std::vector<const char*>, kFramesInFlight> gpu_marks_{}; // each slot's names, its timestamps 1..n
    std::array<bool, kFramesInFlight> gpu_started_{};                   // its start timestamp written
    std::vector<GpuSection> gpu_sections_;
    std::uint64_t gpu_sections_serial_ = 0;
    void read_gpu_marks(std::uint32_t frame_slot);
    // Hands a frame's passes to the profiler, their ticks turned into the CPU's time by asking the device for its
    // counter now (VK_EXT_calibrated_timestamps; without it the profiler gets no GPU passes).
    void profile_gpu_marks(std::span<const char* const> names, std::span<const std::uint64_t> ticks) const;
    void profile_memory(); // the profiler's memory plots and the bytes uploaded since the last frame
    std::uint64_t uploaded_bytes_ = 0;
    bool gpu_clock_ = false; // the extension is on: a profiler's build only
    [[no_unique_address]] PassCounters pass_counters_;
    VulkanFrameDump frame_dump_;
    PassLabel pass_label_; // gpu_pass's open label
    // Ends gpu_pass's label at the mark `name` (nullptr: the frame's end); a label that does not match its mark is
    // logged once, to keep the capture's groups the timer's rows.
    void end_gpu_pass(const FrameInfo& frame, const char* name);
    VkPipeline fg_synth_pipeline_ = VK_NULL_HANDLE;
    VkPipeline fg_composite_pipeline_ = VK_NULL_HANDLE;
    VkPipeline rcas_picture_pipeline_ = VK_NULL_HANDLE; // RCAS into a picture (kUpscaleFormat), not the swapchain
    void create_frame_gen(const std::filesystem::path& shader_dir);
    void destroy_frame_gen();
    void bind_frame_gen();
    // Ends a frame-generation frame: the real frame composited into its image and, when one can be made, the
    // in-between frame into a second image acquired here. Returns that image's index, or nullopt. `readback`: that
    // image may be copied for a screenshot next (end_frame), so its move to PRESENT_SRC is chained to the copy stage.
    std::optional<std::uint32_t> finish_frame_gen(const FrameInfo& frame, bool readback, bool& synthesized);
    void composite_into(VkCommandBuffer cmd, std::uint32_t image_index, VkDescriptorSet set);
    std::chrono::steady_clock::time_point fsr3_last_{}; // the last FSR 3.1 frame's time (its frame time)
    float temporal_frame_seconds_ = 0.0f; // > 0: set_temporal_frame_seconds'
    bool fsr3_fallback_logged_ = false;
    struct TemporalView {
        glm::mat4 view{1.0f};
        glm::mat4 proj{1.0f};
    };
    // The calm distance beside SMAA (far_steady_): its pass's sets (scene, AO, depth, the other picture twice, the
    // edge's fog), the pass's sets with the depth read-only (far_skip), and the post sets that read each of its
    // pictures, from a pool of their own; the post pass into smaa_color_ and the edge fog's upsample that leaves the
    // alpha.
    bool far_steady_failed_ = false; // could not be made: not tried again
    VkDescriptorSetLayout far_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool far_pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> far_history_sets_{};
    std::array<VkDescriptorSet, 2> far_skip_sets_{};
    std::array<VkDescriptorSet, 2> far_post_sets_{};
    VkPipelineLayout far_layout_ = VK_NULL_HANDLE;
    VkPipeline far_history_pipeline_ = VK_NULL_HANDLE;
    VkPipeline far_skip_pipeline_ = VK_NULL_HANDLE;
    VkPipeline post_steady_pipeline_ = VK_NULL_HANDLE;
    VkPipeline zone_fog_up_steady_pipeline_ = VK_NULL_HANDLE;
    std::array<Image, 2> far_history_{};  // written in turn, each pass reading the other
    TemporalView far_prev_view_{};        // the camera of the last frame's pass
    std::uint64_t far_history_frame_ = 0; // frames_begun_ of that frame
    std::uint32_t far_history_index_ = 0; // the picture the next pass writes
    std::uint32_t far_rest_frames_ = 0;   // the pass's frames in a row with a camera at rest (camera_rests)
    bool far_history_valid_ = false;      // the last pass's picture may be read
    float zone_fog_clear_ = 0.0f;         // the view depth the last drawn edge fog began at
    std::optional<TemporalView> temporal_view_; // set_temporal_view's, this frame's
    TemporalView prev_view_;                    // the last temporal frame's
    bool history_valid_ = false;
    std::uint32_t history_index_ = 0;
    glm::vec2 jitter_px_{0.0f};  // this frame's jitter, scene pixels
    glm::vec2 jitter_ndc_{0.0f}; // the same in NDC (projection_jitter)
    bool far_steady_ = false;
    glm::vec2 far_jitter_ndc_{0.0f};
    Image water_color_; // begin_translucent's copies: the scene's colour,
    Image water_depth_; // and its depth (sample 0; one sample only: multisampled resolves into depth_resolved_)
    bool water_copy_full_ = false; // water_color_ has the scene's size, not one texel
    bool water_copy_wanted_ = true; // set_water_copy's, taken up by the next begin_frame_commands
    Image zone_light_;  // zone_light_pass's target, where it can run (zone_light_image)
    std::uint64_t scene_targets_made_ = 0;
    bool zone_light_wanted() const;
    // Between two of the scene's renderings: the object motion and the reactive mask (under scene_motion()), stored
    // by the one that ended, loaded and written again by the next.
    void keep_scene_motion(VkCommandBuffer cmd) const;
    bool opaque_copies_initialized_ = false; // and float_stand_in_'s layout
    bool bloom_full_ = false;
    std::array<Image, kBloomLevels> bloom_{};
    std::array<VkExtent2D, kBloomLevels> bloom_extent_{};
    bool scene_open_ = false; // rendering into the scene target is begun
    bool opaque_depth_snapshot_ready_ = false;
    bool scene_depth_kept_ = false; // a scene was drawn into the depth target, left in SHADER_READ_ONLY_OPTIMAL

    VkDescriptorSetLayout post_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool post_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet post_set_ = VK_NULL_HANDLE;
    VkSampler post_sampler_ = VK_NULL_HANDLE;
    VkSampler post_linear_sampler_ = VK_NULL_HANDLE;
    VkPipelineLayout post_layout_ = VK_NULL_HANDLE;
    VkPipeline post_pipeline_ = VK_NULL_HANDLE;
    // The sun shafts, at a quarter of the scene's size (shafts_extent): the sky cover, then the march over it, which
    // post.frag adds. Their pipelines take the depth mips' layout (one sampler, a vec4).
    Image sky_cover_, shafts_image_;
    VkExtent2D shafts_extent_{1, 1};
    VkDescriptorSet shafts_set_ = VK_NULL_HANDLE; // sky_cover_
    VkPipeline sky_cover_pipeline_ = VK_NULL_HANDLE;
    VkPipeline sun_shafts_pipeline_ = VK_NULL_HANDLE;
    // One sampler (also the bloom's, FSR 1's and the HUD cache's layout); ao_set_ holds the depth, which the depth
    // mips read (ao_mips_layout_, ao_mips_pipeline_).
    VkDescriptorSetLayout ao_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorSet ao_set_ = VK_NULL_HANDLE;
    VkPipelineLayout ao_mips_layout_ = VK_NULL_HANDLE;
    VkPipeline ao_mips_pipeline_ = VK_NULL_HANDLE; // none without shaders/ao_depth_mips.frag: no mips
    // The AO pass's: 0 the depth, 1 the depth mips (ao_depth_), 2 the shade under characters (ao_ground_).
    VkDescriptorSetLayout ao_pass_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorSet ao_pass_set_ = VK_NULL_HANDLE;
    VkPipelineLayout ao_layout_ = VK_NULL_HANDLE;
    VkPipeline ao_pipeline_ = VK_NULL_HANDLE;
    Image ao_ground_;                                   // the shade under characters, ao_extent_
    std::unique_ptr<GroundShadeRenderer> ground_shade_; // draws into it
    bool ao_term_logged_ = false; // the warning that --ao-term needs the plain path
    // The zone's fog (set_zone_fog_field): its own pool, a set per field (0 the depth, 1 the field), retired with it.
    VkDescriptorSetLayout zone_fog_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool zone_fog_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet zone_fog_set_ = VK_NULL_HANDLE;
    VkPipelineLayout zone_fog_layout_ = VK_NULL_HANDLE;
    VkPipeline zone_fog_pipeline_ = VK_NULL_HANDLE;
    // Its half-size result over the scene (shaders/zone_fog_up.frag): a set of the same layout from the same pool
    // (0 the depth, 1 fog_half_), kept with the pipeline.
    VkDescriptorSet zone_fog_up_set_ = VK_NULL_HANDLE;
    VkPipelineLayout zone_fog_up_layout_ = VK_NULL_HANDLE;
    VkPipeline zone_fog_up_pipeline_ = VK_NULL_HANDLE;
    Texture zone_fog_texture_;
    ZoneFogShape zone_fog_shape_;
    // The bloom passes read through the AO's set layout (one sampler): set 0 the scene, set i + 1 level i.
    std::array<VkDescriptorSet, kBloomLevels + 1> bloom_sets_{};
    VkPipelineLayout bloom_layout_ = VK_NULL_HANDLE;
    VkPipeline bloom_down_pipeline_ = VK_NULL_HANDLE;
    VkPipeline bloom_up_pipeline_ = VK_NULL_HANDLE;
    std::unique_ptr<BloomCompute> bloom_compute_; // on a GPU with tile memory (tile_part::kMergedPasses)
    std::uint32_t post_frame_ = 0; // the dither's frame index
    // FSR 1 (upscaling()): post.frag into upscale_source_, fsr_easu.frag up into upscaled_, fsr_rcas.frag into the
    // swapchain; the two read through the AO's set layout. Fast (fast_upscale()): upscaled_ is the scene's size,
    // fsr_rcas.frag sharpens into it when sharpness is above 0, and upscale_bilinear.frag brings it (or
    // upscale_source_) to the swapchain.
    VkPipeline post_upscale_pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout upscale_layout_ = VK_NULL_HANDLE;
    VkPipeline easu_pipeline_ = VK_NULL_HANDLE;
    VkPipeline rcas_pipeline_ = VK_NULL_HANDLE;
    VkPipeline upscale_bilinear_pipeline_ = VK_NULL_HANDLE;
    VkPipeline fast_rcas_pipeline_ = VK_NULL_HANDLE;
    VkDescriptorSet easu_set_ = VK_NULL_HANDLE;
    VkDescriptorSet rcas_set_ = VK_NULL_HANDLE;
    // The temporal upscaler: temporal_prep.frag reads the post set (the scene, the AO, the depth) into lit_ and
    // motion_; taa_resolve.frag reads resolve_sets_[i] (lit_, motion_, the depth, the history not written, through the
    // post set's layout) into history_[i]; post.frag then reads post_taa_sets_[i] (history_[i] in the scene's place).
    VkPipeline prep_pipeline_ = VK_NULL_HANDLE;
    VkPipeline compact_prep_pipeline_ = VK_NULL_HANDLE;
    VkFormat prepared_motion_format_ = kMotionFormat;
    VkPipelineLayout prep_layout_ = VK_NULL_HANDLE;
    VkPipeline resolve_pipeline_ = VK_NULL_HANDLE;
    VkPipelineLayout resolve_layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> resolve_sets_{};
    std::array<VkDescriptorSet, 2> post_taa_sets_{};
    VkDescriptorSet post_fsr3_set_ = VK_NULL_HANDLE; // post.frag with fsr3_output_ in the scene's place
    // SMAA 1x (SceneOptions::smaa; docs/graphics.md "SMAA"): smaa_preset_ is the preset running (smaa_running), Off
    // when none; its targets are made with the scene's only then. post.frag draws the picture into smaa_color_ at the
    // scene's size (kSmaaColorFormat, display-encoded as for a UNORM swapchain; dithered unless FSR 1 follows);
    // smaa_edges.frag reads it through its UNORM view (gamma) into smaa_edges_ (cleared: it discards pixels without
    // an edge), smaa_weights.frag those with the area and search textures into smaa_weights_, and smaa_blend.frag
    // reads the picture through its sRGB view (linear) and the weights into the swapchain or FSR 1's source. One set
    // layout of three samplers: smaa_sets_ 0 the edges', 1 the weights', 2 the blend's.
    static constexpr std::uint32_t kSmaaBindings = 3;
    static constexpr std::size_t kSmaaSets = 3;
    SmaaPreset smaa_preset_ = SmaaPreset::Off;
    SmaaPreset smaa_pipelines_preset_ = SmaaPreset::Off; // the preset the edge and weight pipelines were made for
    Image smaa_color_;
    VkImageView smaa_color_srgb_ = VK_NULL_HANDLE;
    Image smaa_edges_;
    Image smaa_weights_;
    Texture smaa_area_;
    Texture smaa_search_;
    VkDescriptorSetLayout smaa_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool smaa_pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kSmaaSets> smaa_sets_{};
    VkPipelineLayout smaa_layout_ = VK_NULL_HANDLE;
    VkPipeline post_smaa_pipeline_ = VK_NULL_HANDLE; // post.frag into smaa_color_
    VkPipeline smaa_edges_pipeline_ = VK_NULL_HANDLE;
    VkPipeline smaa_weights_pipeline_ = VK_NULL_HANDLE;
    VkPipeline smaa_blend_pipeline_ = VK_NULL_HANDLE;        // into the swapchain
    VkPipeline smaa_blend_source_pipeline_ = VK_NULL_HANDLE; // into FSR 1's source (kUpscaleFormat)

    VkFormat shadow_format_ = VK_FORMAT_UNDEFINED;
    std::uint32_t shadow_size_ = 0;
    std::uint32_t shadow_generation_ = 0;
    VkImage shadow_image_ = VK_NULL_HANDLE;
    VmaAllocation shadow_alloc_ = VK_NULL_HANDLE;
    VkImageView shadow_array_view_ = VK_NULL_HANDLE; // every cascade, for sampling
    std::array<VkImageView, kShadowLayers> shadow_layer_views_{}; // one per layer, for rendering
    std::uint32_t shadow_open_ = 0; // the cascade begin_shadow_cascade began
    std::array<ShadowRect, kShadowCascades> shadow_scissor_{}; // set_shadow_scissors
    VkImage point_image_ = VK_NULL_HANDLE;
    VmaAllocation point_alloc_ = VK_NULL_HANDLE;
    VkImageView point_array_view_ = VK_NULL_HANDLE;    // every face, for sampling
    std::vector<VkImageView> point_layer_views_;       // one per face, for rendering
    std::uint32_t point_size_ = 0;
    std::uint32_t point_slots_ = 0;
    std::uint32_t point_open_ = 0; // the layer begin_point_shadow began
    // begin_point_shadow_layers' open rendering (no layers: none), and the views made for its ranges.
    std::uint32_t point_layers_first_ = 0, point_layers_count_ = 0;
    struct PointRangeView {
        std::uint32_t first, count;
        VkImageView view;
    };
    std::vector<PointRangeView> point_range_views_;
    VkImageView point_range_view(std::uint32_t first, std::uint32_t count);
    void begin_point_rendering(VkCommandBuffer cmd, VkImageView view, std::uint32_t layers, bool clear) const;
    std::uint64_t abandoned_frames_ = 0;
    std::uint32_t point_generation_ = 0;
    // read_point_shadow's host copy of one cube, made when first needed and freed with the map.
    VkBuffer point_read_buffer_ = VK_NULL_HANDLE;
    VmaAllocation point_read_alloc_ = VK_NULL_HANDLE;
    const std::byte* point_read_data_ = nullptr;
    VkDeviceSize point_read_bytes_ = 0;
    std::uint64_t point_read_frame_ = 0; // the frame (frames_begun_) that copied the read in flight; 0 none
    std::uint64_t point_read_tag_ = 0;
    bool point_read_failed_ = false;     // no buffer could be had: no reads until the next map
    VkSampler shadow_sampler_ = VK_NULL_HANDLE;
    VkSampler water_sampler_ = VK_NULL_HANDLE;       // linear, clamped: the colour copy
    VkSampler water_depth_sampler_ = VK_NULL_HANDLE; // nearest, clamped: the depth copy
    VkDescriptorSetLayout shadow_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool shadow_pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> shadow_sets_{};
    // Samples depth_ in place where depth_in_place_ holds; made only without tile memory, at one sample's layout.
    VkDescriptorSet shadow_in_place_set_ = VK_NULL_HANDLE;
    void write_shadow_images(std::span<VkWriteDescriptorSet> writes);
    VkDescriptorSetLayout zone_scene_layout_ = VK_NULL_HANDLE;
    VkDescriptorSet empty_grid_ = VK_NULL_HANDLE;
    VkBuffer empty_grid_buffer_ = VK_NULL_HANDLE;
    VmaAllocation empty_grid_alloc_ = VK_NULL_HANDLE;

    std::array<Frame, kFramesInFlight> frames_{};
    std::uint32_t frame_index_ = 0;
    bool resize_pending_ = false;
    VkExtent2D made_for_{}; // the window's framebuffer size when the swapchain was made
    std::uint32_t surface_watch_ = 0; // frames left to compare the surface's currentExtent with extent_
    std::uint64_t frames_begun_ = 0;
    Vsync vsync_ = Vsync::On;

    VkCommandPool upload_pool_ = VK_NULL_HANDLE;
    // submit_upload's submissions in flight, what waits for them or for the frames (retire), and the last frame known
    // done on the GPU (render/retire_queue.h).
    struct Upload {
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        std::function<void()> release;
    };
    UploadTracker<Upload> uploads_;
    std::vector<VkFence> free_fences_;
    RetireQueue retired_;
    std::uint64_t frames_done_ = 0;
    bool recording_ = false; // frame frames_begun_ is being recorded (begun, not yet submitted)
    void recycle_upload(const Upload& u);
    void collect_retired();
    // The destructor's work, also run when the constructor fails part way: what was made goes, the device first.
    void destroy();
    std::optional<FrameInfo> begin_frame_commands_impl();
    void end_frame_impl(const FrameInfo& frame, FrameOutcome& outcome);
    VkResult idle_result() const;
    bool restart_requested_ = false;
    bool disable_sharing_ = false;
    bool initialized_ = false;
    struct TextureLimit {
        VkFormat format;
        VkImageUsageFlags usage;
        VkImageCreateFlags flags;
        std::uint32_t size;
    };
    std::vector<TextureLimit> texture_limits_;
    std::optional<std::uint64_t> last_idle_frame_;
    // vkWaitForFences in slices of a second, logging once while the GPU does not answer: a hang that no GPU reset
    // ends (TDR switched off) shows in the log. Only success or an error ends it (vk_check), never the time.
    void wait_fence(VkFence fence, const char* what);
    bool device_lost_ = false;
    PFN_vkGetDeviceFaultInfoEXT fault_query_ = nullptr;
    bool simulate_lost_pending_ = false; // simulate_device_lost, taken at the next begin_frame_commands
    std::string device_lost_reason_;
    std::array<char, 64> last_marker_{};
    void remember_marker(std::string_view name);
    bool screenshots_supported_ = false; // the swapchain was made with TRANSFER_SRC
    int stream_height_ = -1;
    std::optional<VkFilter> stream_filter_; // no blits in this format: only native-sized readbacks
    std::filesystem::path screenshot_path_;
    ScreenshotMode screenshot_mode_ = ScreenshotMode::File;
    std::uint32_t screenshot_max_width_ = 0;
    std::string screenshot_comment_; // a JPEG's (request_screenshot)
    FrameSink screenshot_sink_;      // request_frame's: the frame goes to it, not to screenshot_path_
    bool screenshot_generated_ = false;
    std::string gpu_description_;
    std::string gpu_name_;
    GpuProfile gpu_profile_;
};

} // namespace hailstone::render
