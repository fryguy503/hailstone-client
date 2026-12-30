#pragma once

// The radial flora of EQG heightmap zones (assets/flora.h; /showgrass, the Options window's Radial Flora): the plants
// of the tiles near the camera, each a quad standing on its foot, or two crossed ones (*CROSSFLORA), turned as it was
// placed, its picture a quarter of its texture with *QUADTEXTURE, swaying (*SWAY: the top moves *SWAYDISPLACEMENT of
// its height to and fro over *SWAYPERIOD seconds). The look is this client's (docs/graphics.md "Radial flora"): cut
// out at half alpha, lit in the shaders as the zone around them (the sun through its shadow, per pixel; the sky, the
// place's light and the lamps per vertex) and hazed with distance, bent away from whoever walks through them; the
// plants shrink into the ground over the last fifth of the reach (or as GrassFade has it), as the original draws flora only round the camera.
//
// Hailstone's lawn (assets/zone_flora.h, kLawnDefinition) is drawn by a pipeline of its own (shaders/lawn.vert,
// lawn.frag): each patch's blades are built in the vertex shader, no texture, and nothing about it changes at a line
// as the camera moves: a patch's blades come in a fixed order, any first few of them spread evenly over it, and with
// distance the last of them shrink away one by one while the rest widen (lawn_blades, lawn_blade_width). It is drawn
// in steps by distance (lawn_step), each with the first blades that can stand in it (lawn_step_blades) and the
// segments of its level (lawn_lod, kLawnLods), so a draw switches only blades already gone.
// Past kFloraReach every second patch each way fades out over kLawnStrideBand while the ones kept widen to take their
// squares, past twice it every fourth, then every eighth (lawn_patch_fade, lawn_patch_side). A grown tile keeps its patches by the
// coarsest stride that keeps them, so a far tile walks only those it draws.

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "assets/flora.h"
#include "render/culling.h"
#include "render/flora_rules.h"
#include "render/flora_selection.h"
#include "render/gpu.h"
#include "render/rhi.h"
#include "render/scene_lighting.h"
#include "render/vk_context.h"
#include "render/vulkan/frame_buffers.h"

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

struct SceneLighting;
class LawnCullPass;

class FloraRenderer {
public:
    // The plants are chosen by render::FloraSelection (render/flora_selection.h), as the Direct3D 12 module's are.
    static constexpr std::uint32_t kMaxPlants = FloraSelection::kMaxPlants;
    static constexpr std::size_t kMaxPushers = kMaxFloraPushers;
    static constexpr std::uint32_t kMaxTextures = FloraSelection::kMaxTextures;

    // `zone` must outlive this (its archives give the textures and it holds the plants).
    FloraRenderer(VkContext& vk, const assets::Zone& zone, const std::filesystem::path& shader_dir);
    virtual ~FloraRenderer();
    FloraRenderer(const FloraRenderer&) = delete;
    FloraRenderer& operator=(const FloraRenderer&) = delete;

    // How far the plants are drawn: kFloraReach .. kMaxFloraReach (display.flora_distance).
    virtual void set_reach(float reach);
    float reach() const { return selection_.reach(); }
    // Grow plants on the extra ground only while the land round the zone is drawn.
    virtual void set_distant(bool show);
    // Helper threads while behind the loading screen and, during play, while a backlog catches up
    // (FloraSelection::set_loading).
    virtual void set_loading(bool loading);
    virtual std::size_t close_waiting() const; // FloraSelection::close_waiting
    // How thick the lawn is, near and far off: kMinGrassDensity .. kMaxGrassDensity (render::LawnDensity).
    virtual void set_density(LawnDensity density);
    LawnDensity density() const { return selection_.density(); }
    // How the lawn looks on slopes and from above.
    void set_lawn_look(const LawnLook& look) { selection_.set_lawn_look(look); }
    void set_moss_height(float share) { selection_.set_moss_height(share); }
    void set_length(float full, float far_off) { selection_.set_length(full, far_off); }
    void set_slope_fade(float units) { selection_.set_slope_fade(units); }
    void set_fade(const GrassFade& fade) { selection_.set_fade(fade); }
    // Leave out the lawn's squares the opaque scene hides
    // (render/lawn_cull_pass.h). Only where the caller runs prepare and cull before draw.
    void set_hide_covered(bool on) { hide_covered_ = on; }
    // Whether prepare and cull are wanted this frame, and once prepared, whether there is a lawn to cull.
    bool hides_covered() const { return hide_covered_ && cull_ != nullptr; }
    bool cull_due() const { return hides_covered() && prepared_ && draw_count_ > (picked_.plants ? 1u : 0u); }
    // Count what is drawn and left out (the performance window), and the last frame's.
    void set_counting(bool on) { selection_.set_counting(on); }
    const FloraStats& stats() const { return stats_; }
    void set_full_distance(float units) { selection_.set_full_distance(units); }
    void set_far_start(float units) { selection_.set_far_start(units); }
    void set_far_end(float units) { selection_.set_far_end(units); }
    void set_tuning(const LawnTuning& tuning) { selection_.set_tuning(tuning); }
    void set_player(std::optional<glm::vec3> feet) { selection_.set_player(feet); }
    void set_zoom(float units, float fill_share) { selection_.set_zoom(units, fill_share); }

    // Cover the zone's files do not hold (the server's doors and objects, a campfire; assets::FloraCover), asked
    // for each tile as it grows with the tile's square and assets::kFloraCoverMargin round it: a test the tile's
    // plants are grown with, or an empty one when nothing there covers. Kept until changed; the tiles already grown
    // keep their plants until regrow.
    using CoverTest = std::function<bool(const glm::vec3& at)>;
    using CoverSource = std::function<CoverTest(glm::vec2 lo, glm::vec2 hi)>;
    void set_cover(CoverSource source) { selection_.set_cover(std::move(source)); }
    // Grows again the grown tiles whose square, with assets::kFloraCoverMargin round it, touches [lo, hi] (cover
    // there came or went). Each keeps its plants until its new ones have grown, nearest first.
    virtual void regrow(glm::vec2 lo, glm::vec2 hi);

    // Who the plants bend away from (Hailstone's own): xyz a foot, w how far round it (the player, the spawns walking
    // through the grass); at most kMaxPushers, nearest first. Kept until changed.
    virtual void set_pushers(std::span<const glm::vec4> pushers);

    // FloraSelection's: on the client's thread, while no worker records the grass. Virtual, so it runs in the module
    // that owns the selection.
    virtual void night_swarms(const glm::vec3& at, float reach, std::vector<assets::NightSwarm>& out) {
        selection_.night_swarms(at, reach, out);
    }

    // Chooses and uploads this frame's plants, as draw does by itself otherwise, for cull. Records nothing.
    virtual void prepare(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                         const SceneLighting& lighting, bool modern, bool sections = true);
    // In VkContext::after_zone_depth once everything opaque but the grass is drawn, with the depth it gives (each
    // pixel's farthest sample: VkContext::depth_proves_every_sample): the squares prepare chose that can show.
    virtual void cull(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj);

    // The plants within reach() of `camera`, nearest tiles first, opaque, just after VkContext::begin_translucent
    // (its depth copy holds the ground without them) and before the water; on Metal in the modern lighting just before
    // it, while the scene still has its samples (docs/graphics.md "Tile memory"). `lighting`: the frame's (modern: lit
    // in the shaders with the sun's shadow, the sky, the lamps and the haze; classic: the scene's ambient and sun). Returns how many were drawn.
    // `sections`: time the parts in the main thread's frame sections (off where a recording worker calls it).
    virtual std::uint32_t draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                               double seconds, const SceneLighting& lighting, bool modern, bool sections = true);

private:
    // /debug_framedump: what this frame's draws are given.
    void dump_draws(const FrameInfo& frame, const FloraPush& push, const SceneLighting& lighting, bool modern);
    void create_pipelines(const std::filesystem::path& shader_dir);
    // `cut`: lawn.frag's constant, for the lawn's pipelines (none: a pipeline of another shader).
    VkPipeline create_pipeline(const std::filesystem::path& vert, const std::filesystem::path& frag,
                               const VkBool32* cut = nullptr);

    // Delegate before allocating, so a failed build runs the renderer's normal cleanup.
    FloraRenderer(VkContext& vk, const assets::Zone& zone);
    VkContext& vk_;
    // The clock a frame ago (the plants' motion under the temporal upscaler): `seconds_` is this frame's, for the
    // frame `seconds_frame_` (VkContext::frames_begun).
    double seconds_ = 0.0, seconds_before_ = 0.0;
    std::uint64_t seconds_frame_ = 0;
    std::uint32_t max_textures_ = 0; // kMaxTextures, within DeviceCaps::max_sampled_images
    const assets::Zone& zone_;
    std::vector<Texture> textures_;             // slot 0: white
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight> sets_{};
    std::unique_ptr<FrameBuffers> lighting_buffers_; // SceneLighting, per frame in flight
    std::unique_ptr<FrameBuffers> frame_buffers_;    // FloraFrame
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    Buffer corners_; // lawn_tuft_corners
    std::unique_ptr<LawnCullPass> cull_; // null: no lawn, or not on this GPU
    bool hide_covered_ = false;
    // prepare's, until draw takes them; culled_: cull tested the lawn's draws.
    bool prepared_ = false, culled_ = false;
    std::uint64_t prepared_frame_ = 0;
    FloraSelection::Selected picked_;
    std::array<rhi::FloraDraw, rhi::Flora::kMaxDraws> draws_{}; // the pictured plants', then the lawn's
    std::uint32_t draw_count_ = 0;
    FloraStats stats_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline lawn_pipeline_ = VK_NULL_HANDLE;     // without the camera's cut
    VkPipeline lawn_cut_pipeline_ = VK_NULL_HANDLE; // with it (lawn_needs_cut)
    // The grown tiles and the frame's plants (its growth threads). Last: stopped and joined first as this goes.
    FloraSelection selection_;
};

} // namespace hailstone::render
