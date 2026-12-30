#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "render/actor_lamps.h"
#include "render/render_quality.h"
#include "render/scene_helpers.h"
#include "render/smaa.h"
#include "render/temporal.h"
#include "render/zone_light_pass.h"

namespace hailstone::render {

// How zone geometry is lit: the original's region vertex shader
// (game/scene_light.h) or full-bright (a debugging view).
enum class VertexLighting : std::uint32_t { Classic = 0, None = 1 };

// How the scene is drawn and shown. The scene renders in linear colour into a floating-point target (multisampled
// when msaa > 1), which a full-screen pass tonemaps into the swapchain before the UI is drawn on top.
// The most MSAA samples the scene is drawn with: a request for more (display.msaa 8, --msaa 8) is drawn at this.
inline constexpr std::uint32_t kMaxMsaa = 4;

// The zone viewer's AO test switches (the viewer --ao-mip-bias, --ao-mip-levels, --ao-reference, --ao-term);
// never set by the client.
struct AoTestOptions {
    // The depth mips' bias (shaders/ao_depth_mips.glsl ao_mip_level); below 0 its default (kAoMipBias), 16 or more
    // no mips.
    int mip_bias = -1;
    // The AO takes every turn of the 4 x 4 pattern at every pixel from the full-size depth: the converged kernel the
    // pattern and its filter approximate. Slow; for comparisons.
    bool reference = false;
    // The highest depth mip level a sample may read (ao_mip_level's max_level); below 0 all of them
    // (kAoDepthMipLevels), 0 none.
    int mip_levels = -1;
    // The picture is the filtered AO term alone (white where nothing occludes), stored as round(255 x term) in an
    // 8-bit screenshot. Without a temporal upscaler only.
    bool term = false;
    bool operator==(const AoTestOptions&) const = default;
};

// How the scene is drawn on a GPU with tile memory (DeviceCaps::tile_memory; docs/graphics.md "Tile memory"), a part
// at a time.
namespace tile_part {
inline constexpr std::uint32_t kEarlyResolve = 1; // the samples resolved before the see-through draws, never stored
inline constexpr std::uint32_t kSolidShaders = 2; // solid characters and objects without discard or a sample mask
inline constexpr std::uint32_t kCutoutPrepass = 4; // multisampled, only the cut-outs get a depth pre-pass
inline constexpr std::uint32_t kLayeredCubes = 8; // the lamps' shadow cubes in one layered pass
inline constexpr std::uint32_t kMergedPasses = 16; // the zone's fog in the final pass, bloom without renderings
inline constexpr std::uint32_t kPlainSurfaces = 32; // the zone's plain surfaces in a build without the rare ones
inline constexpr std::uint32_t kNearCutouts = 64; // the depth pre-pass draws the zone's cut-outs nearest first
inline constexpr std::uint32_t kClouds = 128; // the clouds behind the world marched less often, none finer than at 4K
inline constexpr std::uint32_t kAll = 255;
// /debug_tile_memory's words and /debug_perf_gather's steps.
inline constexpr std::array<std::pair<std::string_view, std::uint32_t>, 8> kNames{{{"early_resolve", kEarlyResolve},
                                                                                  {"solid_shaders", kSolidShaders},
                                                                                  {"cutout_prepass", kCutoutPrepass},
                                                                                  {"layered_cubes", kLayeredCubes},
                                                                                  {"merged_passes", kMergedPasses},
                                                                                  {"plain_surfaces", kPlainSurfaces},
                                                                                  {"near_cutouts", kNearCutouts},
                                                                                  {"clouds", kClouds}}};
// The parts left out after /debug_tile_memory's words: each named part turned over, "off" all of them and "on" none.
// The words that name nothing go to `unknown`.
inline std::uint32_t toggled(std::uint32_t off, std::string_view words, std::string* unknown = nullptr) {
    while (!words.empty()) {
        const std::size_t end = std::min(words.find(' '), words.size());
        const std::string_view word = words.substr(0, end);
        words.remove_prefix(std::min(end + 1, words.size()));
        if (word.empty()) continue;
        const auto it = std::ranges::find(kNames, word, [](const auto& named) { return named.first; });
        if (word == "off") off = kAll;
        else if (word == "on") off = 0;
        else if (it != kNames.end()) off ^= it->second;
        else if (unknown) *unknown += std::string(unknown->empty() ? "" : ", ") + std::string(word);
    }
    return off;
}
} // namespace tile_part

struct SceneOptions {
    std::uint32_t msaa = 4;         // samples per pixel; cut to kMaxMsaa and to what the device supports
    Tonemap tonemap = Tonemap::None;
    float exposure = 0.0f;          // EV: the scene is scaled by 2^exposure before the tonemap
    bool dither = true;             // break up banding in fog and sky gradients
    std::uint32_t shadow_size = 2048; // texels per side of each shadow cascade (render/shadows.h); 0: no shadows
    // The zone lights' shadows (render/point_shadows.h): how many lights (at most kMaxPointShadows; 0 none) and the
    // texels per side of each cube face.
    std::uint32_t light_shadows = 8;
    std::uint32_t light_shadow_size = 512;
    bool ambient_occlusion = true;    // screen-space AO (shaders/ao.frag) in frames that give set_ao_view
    // How far the simple darkening of a renderer without the AO passes darkens the scene (0..1). The AO passes
    // go by the scene's alpha instead (shaders/post.frag).
    float ao_strength = 0.85f;
    // Half-size AO (display.ao_half; the modern lighting, with ambient_occlusion on): the AO is worked out for every
    // row and every other pixel and brought up to the scene's size by depth. On by default; off draws the sharper
    // full-size AO.
    bool ao_half = true;
    bool distance_blur = true;        // soften the far distance a little, with the AO's frames
    // Draw the opaque geometry depth-only first, then colour it with the depth test equal and no depth write
    // (render/zone_renderer.cpp draw_depth): a pixel covered by several surfaces is shaded once.
    bool depth_prepass = false;
    // Keep the sun cascades between frames (render/shadows.h ShadowCascadeCache), drawing them when they change.
    bool shadow_keep = true;
    // Bright light spreading into its surroundings (0 off .. 1 strong), with the AO's frames: a chain of
    // half-size levels of the scene (shaders/bloom_down.frag, bloom_up.frag) mixed in before the tonemap.
    float bloom = 0.5f;
    // The picture's grade after the tonemap, in display values (the UI is not graded): brightness is added (0 none),
    // contrast scales around mid grey (1 none), gamma bends the curve (1 none, above 1 brighter shadows).
    float brightness = 0.0f;
    float contrast = 1.0f;
    float gamma = 1.0f;
    // The modern look's colour grade (set_color_grade; display.color_grade): by the time of day, the weather and the
    // zone's mood.
    bool color_grade = true;
    // The 3D view drawn at this share of its size on each side (display.render_scale, kMinRenderScale..1) and brought up to it by
    // FSR 1 (shaders/fsr_easu.frag, sharpened by fsr_rcas.frag at `sharpness`, 0 none .. 1 the most); 1 draws it
    // at its own size, without them.
    float render_scale = 1.0f;
    float sharpness = 0.5f;
    // How the view is brought up to its size (render/temporal.h, display.upscaler). Taa draws with one sample
    // whatever msaa says, jitters the scene's projection each frame (projection_jitter) and resolves it into a
    // history at the view's size; `sharpness` then sharpens that with RCAS (0 none). Fsr3 does the same with AMD
    // FSR 3.1's upscaler in place of the resolve, sharpened by the same RCAS; Taa where DeviceCaps::fsr3 is false.
    // External runs the upscaler provider the device was made with in FSR 3.1's place (Fsr3, then Taa, without one).
    Upscaler upscaler = Upscaler::Fsr1;
    // Fast upscale (display.upscaler "fast", Vulkan below 100% render scale): a bilinear upscale instead of EASU,
    // sharpened by RCAS; only under Fsr1.
    bool fast_upscale = false;
    // SMAA 1x on the finished picture (render/smaa.h, display.smaa): after the tonemap and the grade, before the UI,
    // and below a render scale of 100 before FSR 1's upscale. Only with one sample and no temporal upscaler
    // (smaa_running); a change applies at the next frame, no restart.
    SmaaPreset smaa = SmaaPreset::Off;
    // Part of SMAA (render/smaa.h far_steady_wanted): the zone's far ground and buildings are averaged over a few
    // frames. Only the zone viewer turns it off (--no-far-steady).
    bool far_steady = true;
    // Frame generation (render/frame_gen.h, display.frame_gen): a frame made between each two real ones from the
    // temporal upscaler's motion and depth, presented before the real one, the UI drawn sharp over both. Only with a
    // temporal upscaler; the swapchain then keeps vertical sync (FIFO paces the two frames) and one more image.
    bool frame_gen = false;
    // Classic and Smooth Classic still use depth, including rings and particles.
    bool modern_lighting = true;
    // The zone's light in a pass of its own at this rate (render/zone_light_pass.h, display.zone_light), where it can
    // run: the device's shading rate (DeviceCaps::shading_rate), one sample, the depth pre-pass and the modern
    // lighting, with any upscaler; else, and Off, the zone's colour pass works it out as before.
    ZoneLightRate zone_light = ZoneLightRate::Off;
    // Character Lamp Light (render/actor_lamps.h, display.actor_lamps): Fast works the far zone lamps without a shadow
    // out once per character (the modern lighting only); Exact every lamp at every pixel. The game's setting defaults
    // to Fast; a scene with no setting (the viewer without --actor-lamps) draws Exact.
    ActorLampLight actor_lamps = ActorLampLight::Exact;
    RenderQuality quality{};
    AoTestOptions ao_test;
    // Which of the tile memory drawing's parts are left out (tile_part, DeviceCaps::tile_memory), to measure what each
    // saves (/debug_tile_memory, /debug_perf_gather). 0 for players; taken up by the next frame.
    std::uint32_t tile_parts_off = 0;

    // Applied only to the session's copy, before the replacement pipelines choose a sample count.
    void limit_after_device_loss() {
        quality = {};
        frame_gen = false;
        upscaler = Upscaler::Fsr1;
        zone_light = ZoneLightRate::Off;
        msaa = 1;
        far_steady = false; // its pictures take memory
        shadow_size = std::min(shadow_size, 2048u);
        light_shadows = std::min(light_shadows, 4u);
        light_shadow_size = std::min(light_shadow_size, 512u);
    }
    bool operator==(const SceneOptions&) const = default;
};

// ao_half: the AO target is half the scene's size, so switching it changes the targets; set only with the AO in use.
struct SceneTargetUse {
    bool modern, ao, bloom, ao_half;
    bool zone_light; // SceneOptions::zone_light can run with these options (the device decides the rest)
    bool operator==(const SceneTargetUse&) const = default;
};

inline SceneTargetUse scene_target_use(const SceneOptions& options) {
    const bool modern = options.modern_lighting;
    const bool ao = modern && options.ambient_occlusion;
    const bool zone_light = modern && options.depth_prepass && options.zone_light != ZoneLightRate::Off;
    return {modern, ao, modern && options.bloom > 0.0f, ao && options.ao_half, zone_light};
}

// Keep the saved budgets in the caller. Only the effective device settings
// use placeholder shadows, so returning to Modern restores both choices.
inline SceneOptions lighting_budgets(SceneOptions options) {
    if (!options.modern_lighting) {
        options.shadow_size = 0;
        options.light_shadows = 0;
    }
    return options;
}

} // namespace hailstone::render
