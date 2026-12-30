#pragma once

// The maths of the temporal upscaler (docs/graphics.md "Temporal upscaling"): the sub-pixel jitter put on the
// scene's projection, the reprojection from this frame's view to the last one's that the motion vectors come from,
// and when the history is thrown away. No Vulkan here: render/vk_context.cpp runs the passes.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::render {

// How the 3D view is brought up to its size (display.upscaler). Fsr1: spatial (FSR 1's EASU + RCAS, or with
// SceneOptions::fast_upscale a bilinear upscale and RCAS) below a render scale of 100, nothing at 100, MSAA as
// display.msaa says. Taa: temporal, the scene jittered each frame and
// accumulated into a history at the view's size (shaders/taa_resolve.frag), at every render scale; MSAA is off.
// Fsr3: the same jittered frames and motion, resolved by AMD FSR 3.1's upscaler (render/fsr3_upscaler.h); Taa where
// the device lacks what it needs. External: an upscaler provider's (render/upscaler_provider.h, an add-on in
// upscalers/<name>/ that display.upscaler names) on the same frames, in FSR 3.1's place; Fsr3, then Taa, without it.
enum class Upscaler : std::uint8_t { Fsr1, Taa, Fsr3, External };

// MetalFX consumes XY only. Keep the prepared depth in blue for the built-in frame
// generator, including when native interpolation falls back during a frame.
inline bool metal_compact_motion(Upscaler mode, std::string_view provider, bool frame_gen) {
    return mode == Upscaler::External && provider == "metalfx" && !frame_gen;
}

// Who sharpens a temporal upscaler's picture (Taa, Fsr3, External) at `sharpness` (display.sharpness, 0..1):
// nobody at 0; a provider that sharpens itself (HAILSTONE_UPSCALER_SHARPENS) does; else the client's RCAS
// (shaders/fsr_rcas.frag) after the post pass. FSR 3.1 too: its own RCAS on two RGBA16F images costs more than the
// client's on 10-bit ones for the same job (docs/graphics.md "AMD FSR 3.1").
enum class Sharpening : std::uint8_t { None, Provider, ClientRcas };
inline Sharpening temporal_sharpening(Upscaler mode, bool provider_sharpens, float sharpness) {
    if (sharpness <= 0.0f) return Sharpening::None;
    if (mode == Upscaler::External && provider_sharpens) return Sharpening::Provider;
    return Sharpening::ClientRcas;
}

// The target must be ready even when the live sharpness slider starts at zero.
inline bool needs_sharpen_target(Upscaler mode, bool scaled, bool provider_sharpens) {
    return scaled || mode == Upscaler::Taa || mode == Upscaler::Fsr3 ||
           (mode == Upscaler::External && !provider_sharpens);
}

// Missing at startup uses the best built-in provider. A running provider that
// failed has already switched its targets to TAA. Keep that choice on edits.
inline Upscaler provider_fallback(bool failed, bool supports_fsr3) {
    return !failed && supports_fsr3 ? Upscaler::Fsr3 : Upscaler::Taa;
}

// The render scale's range (display.render_scale, percent): down to a third of the view on each side (Ultra
// Performance, 3x).
inline constexpr int kMinRenderScalePercent = 33;
inline constexpr float kMinRenderScale = 0.33f;

// The upscale quality presets most games offer (display_option "upscale_quality"), each a render scale: Native AA
// draws at the view's size (the temporal upscalers then only anti-alias), the others at AMD's ratios for FSR's modes
// (1.5x, 1.7x, 2x, 3x on each side). Custom is any other render scale (the slider's).
enum class UpscaleQuality : std::uint8_t { NativeAa, Quality, Balanced, Performance, UltraPerformance, Custom };
inline constexpr int kUpscaleQualityPercent[] = {100, 67, 59, 50, 33};
// The preset a render scale (percent) is, Custom when it is none of theirs.
UpscaleQuality upscale_quality_for(int percent);
// A preset's render scale in percent; Custom has none (nullopt-like: 0).
int upscale_quality_percent(UpscaleQuality q);

// display.upscaler's values: "fsr1", "taa", "fsr3" (and "fast": Fsr1 drawn as Fast, SceneOptions::fast_upscale);
// anything else is Fsr1 ("off" too, below), but for the name of an installed upscaler provider, which the client
// loads at the start (External).
Upscaler parse_upscaler(std::string_view name);
std::string_view upscaler_name(Upscaler u);
// Recognize external provider names before the device is created. A missing provider falls back at startup.
Upscaler upscaler_from_setting(std::string_view name);

// display.upscaler = "off": no upscaling and no frame generation at all. The view is drawn at its full size whatever
// display.render_scale says (Fsr1 at 100 draws as it is, MSAA as display.msaa says), and display.frame_gen is
// ignored; both settings are kept for when an upscaler is chosen again.
inline constexpr std::string_view kUpscalerOff = "off";
// display.upscaler = "fast": Fsr1 with a bilinear upscale instead of EASU (Vulkan below 100% render scale only).
inline constexpr std::string_view kUpscalerFast = "fast";
bool upscaling_off(std::string_view name);

// The Options window's Upscaler choices (display_option "upscaler"): 0 Off, kFastUpscaleChoice Fast (-1), then 1 FSR 1,
// 2 Temporal, 3 FSR 3.1 (each built-in Upscaler's value + 1), then 4 on the installed upscaler providers in
// `providers`' order (their names; render/upscaler_provider.h installed_upscaler_providers). upscaler_choice gives
// the choice display.upscaler's value is (a provider's name that is not installed is FSR 1, as any unknown value);
// upscaler_choice_name the value a choice saves (out of range is FSR 1).
int upscaler_choice(std::string_view name, const std::vector<std::string>& providers = {});
std::string upscaler_choice_name(int choice, const std::vector<std::string>& providers = {});
inline constexpr int kFastUpscaleChoice = -1;
inline constexpr int kFirstProviderChoice = 4;

// The radical inverse of `index` in `base` (the Halton sequence): 1 -> 1/2, 2 -> 1/4, 3 -> 3/4 in base 2.
float halton(std::uint32_t index, std::uint32_t base);

// How many jitter positions a cycle holds at render scale `scale` (kMinRenderScale..1 of the view on each side): 8 at 1, more as
// each scene pixel covers more of the view's, so every view pixel still sees a sample near it (FSR 2's
// ffxFsr2GetJitterPhaseCount, 8 x the area ratio, rounded up).
std::uint32_t jitter_phases(float scale);

// Frame `frame`'s jitter in scene pixels, each axis in -0.5..0.5 (x right, y down): Halton (2, 3) from its second
// point on, repeating every `phases` frames. All geometry is drawn shifted by it.
glm::vec2 jitter_offset(std::uint64_t frame, std::uint32_t phases);

// That jitter as an offset in normalised device coordinates for a target of `width` x `height` pixels. The scene's
// viewport is flipped (vk_context.cpp begin_scene_rendering): NDC y is up, pixel y down.
glm::vec2 jitter_ndc(glm::vec2 jitter_px, std::uint32_t width, std::uint32_t height);

// `proj` with its output moved by `ndc` (an NDC offset): a perspective or orthographic projection alike.
glm::mat4 jittered(const glm::mat4& proj, glm::vec2 ndc);

// The matrix from this frame's clip space (unjittered, `view` and `proj`) to the last frame's: a point's NDC and
// depth in, its place a frame ago out (divide by w). Worked in double precision and through the cameras' relative
// motion, so world coordinates in the tens of thousands keep the sub-pixel precision the history needs.
glm::mat4 reprojection(const glm::mat4& prev_view, const glm::mat4& prev_proj, const glm::mat4& view,
                       const glm::mat4& proj);

// A jump of the camera between two frames that the history cannot follow (a teleport, a camera switch, a cut):
// it moved more than `max_step` world units, or turned more than `max_turn` radians. The step is past the chase
// camera's whole reach (display.max_camera_distance, at most 150): pushed in by a tree and out again, or zoomed with
// the wheel, it moves tens of units in a frame, and the motion follows that exactly. Cut there, the upscaler dropped
// its history and frame generation the frame, over and over in a forest (a flash of the raw picture and a hitch).
inline constexpr float kHistoryMaxStep = 200.0f;
inline constexpr float kHistoryMaxTurn = 0.5f;
bool camera_cut(const glm::mat4& prev_view, const glm::mat4& view, float max_step = kHistoryMaxStep,
                float max_turn = kHistoryMaxTurn);

// Whether the camera stands still between two frames (the calm distance beside SMAA then stops its jitter): the eye
// moved at most kRestStep world units, no element of the view's rotation differs by more than kRestRotation and none
// of the projection by more than kRestProjection. A NaN is not rest.
inline constexpr double kRestStep = 0.002;
inline constexpr double kRestRotation = 1e-5;
inline constexpr double kRestProjection = 1e-6;
bool camera_rests(const glm::mat4& prev_view, const glm::mat4& prev_proj, const glm::mat4& view, const glm::mat4& proj);

} // namespace hailstone::render
