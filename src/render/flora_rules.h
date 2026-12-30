#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "assets/flora.h"
#include "render/culling.h"

namespace hailstone::render {

// How far round the camera the flora is drawn (the original's radius is not traced; docs/unknowns.md).
inline constexpr float kFloraReach = 400.0f;
// Hailstone's Flora Distance (display.flora_distance) reaches up to this far. Past kFloraReach the plants thin out
// with distance (flora_keep), so the far ring costs about what the near circle does.
inline constexpr float kMaxFloraReach = 2400.0f;
// Over the first 200 units beyond the old reach, fade to one patch per eight cells each way.
inline constexpr float kLawnFarStart = 1200.0f, kLawnFarEnd = 1400.0f;

// The share of the plants kept at distance `d`: all within kFloraReach, (kFloraReach / d)^2 past it.
float flora_keep(float d);
float flora_coverage(float keep, float rank);

// The lawn's levels by distance: at most how many of a patch's blades each draws (the first ones) and the segments of
// a blade.
struct LawnLod {
    std::uint32_t blades = 0, segments = 0;
    std::uint32_t vertices() const { return blades * ((segments - 1) * 6 + 3); }
    bool shares_corners() const { return segments == 3; } // tufts, not single triangles (lawn_tuft_corners)
};
inline constexpr std::array<LawnLod, 3> kLawnLods = {{{49, 3}, {16, 3}, {9, 1}}};
// The corners of a square's tufts in the order lawn.vert numbers them, each that another triangle of its tuft already has
// (lawn_shape.glsl) under that one's number: 11 different ones of 15. A draw of them works
// each out once, and shows the same as one without. A tuft takes kTuftCorners of them.
inline constexpr std::uint32_t kTuftCorners = 15;
std::span<const std::uint16_t> lawn_tuft_corners();
// All of a patch's blades within kLawnFull; kLawnLods[1]'s count by kLawnNear, where the first draw ends, and [2]'s
// by kLawnMid, where the second ends.
inline constexpr float kLawnFull = 40.0f, kLawnNear = 90.0f, kLawnMid = 250.0f;
// Hailstone's Close Grass Distance (display.grass_full_distance, units) is kLawnFull's and Far Start Distance
// (display.grass_far_start, units) kLawnNear's; kLawnMid and kLawnSteps stretch with them (FloraSelection::past).
inline constexpr float kMaxLawnFull = 200.0f;
inline int grass_full_distance(int units) {
    return units < static_cast<int>(kLawnFull) ? static_cast<int>(kLawnFull)
           : units > static_cast<int>(kMaxLawnFull) ? static_cast<int>(kMaxLawnFull) : units;
}
// Far Start Distance's bounds. The lawn takes at least kFarStartGap units to thin.
inline constexpr int kMinFarStart = 50, kMaxFarStart = 600;
inline constexpr float kFarStartGap = 10.0f;
inline int grass_far_start(int units) { return units < kMinFarStart ? kMinFarStart : units > kMaxFarStart ? kMaxFarStart : units; }
// Far End Distance (display.grass_far_end, units): how far from the player the lawn is drawn, up to kMaxFloraReach. Flora
// Distance is the other plants'.
inline constexpr int kMinFarEnd = 50;
inline int grass_far_end(int units) {
    return units < kMinFarEnd ? kMinFarEnd
           : units > static_cast<int>(kMaxFloraReach) ? static_cast<int>(kMaxFloraReach) : units;
}
// A blade's width at its widest with all of a patch's blades, in units.
inline constexpr float kLawnBladeWidth = 0.24f;
// Hailstone's Close Grass Density and Far Grass Density (display.grass_density, display.grass_density_far; shares): how
// many of kLawnLods' blades stand, `full` within kLawnFull (kLawnLods[0]) and `far_off` where they have thinned out ([1]
// and [2]). The blades keep their width, so less is sparser (and cheaper) and more is thicker. One number is both.
// `far_off` may be 0: the lawn then ends where it would have thinned to [1].
inline constexpr float kMinGrassDensity = 0.25f, kMaxGrassDensity = 3.0f;
struct LawnDensity {
    float full = 1.0f, far_off = 1.0f;
    constexpr LawnDensity(float both = 1.0f) : full(both), far_off(both) {}
    constexpr LawnDensity(float near_by, float beyond) : full(near_by), far_off(beyond) {}
};
// The options in percent (the Options window's sliders), clamped to 25 .. 300, and the far one's to 0 .. 300.
inline int grass_density_percent(int percent) { return percent < 25 ? 25 : percent > 300 ? 300 : percent; }
inline int grass_far_density_percent(int percent) { return percent < 0 ? 0 : percent > 300 ? 300 : percent; }
// kLawnLods[k]'s blades at `density` (clamped to the bounds above): at least one but for a far density of 0, and never
// more than kLawnLods[0]'s, as the lawn only thins with distance.
std::uint32_t lawn_lod_blades(std::size_t k, LawnDensity density = {});
// How many of a patch's blades stand at distance `d`, smoothly fewer: kLawnLods[0]'s count to kLawnFull, [1]'s at
// kLawnNear, [2]'s from kLawnMid (each at `density`, lawn_lod_blades). Fractional: the last one is part grown.
float lawn_blades(float d, LawnDensity density = {});
// A blade's width at distance `d`: wider as there are fewer than the nearest draw's (by the square root), so a patch
// keeps its cover, but no wider than one density for both would have it (lawn_widening, shaders/lawn_shape.glsl);
// kLawnBladeWidth near at any density.
float lawn_blade_width(float d, LawnDensity density = {});
// The level a patch at distance `d` has (an index into kLawnLods): one with at least lawn_blades(d) blades.
std::size_t lawn_lod(float d);
// The distances where one step of the lawn's draws ends and the next begins; kLawnNear and kLawnMid are among them,
// so a step has one level. Past the last, one more step.
inline constexpr std::array<float, 8> kLawnSteps = {40.0f, 52.0f, 64.0f, 76.0f, kLawnNear, 130.0f, 180.0f, kLawnMid};
inline constexpr std::size_t kLawnStepCount = kLawnSteps.size() + 1;
// The step a patch at distance `d` is drawn in (below kLawnStepCount), and where a step begins.
std::size_t lawn_step(float d);
float lawn_step_start(std::size_t step);
// The blades a step draws at `density`: those that can stand at its near end, its level's at most.
std::uint32_t lawn_step_blades(std::size_t step, LawnDensity density = {});
// What a step's draw takes: lawn_step_blades while the shader measures the patch's distance from the same eye as the
// CPU (`same_eye`), else all of the level's (Vulkan's classic lighting leaves SceneLighting::camera unset).
std::uint32_t lawn_draw_blades(std::size_t step, LawnDensity density, bool same_eye);
// How far before `wide_at` (and twice it) the patches a coarser stride drops fade out.
inline constexpr float kLawnStrideBand = 120.0f;
// Past every distance the lawn is drawn at: where a thing that is switched off begins.
inline constexpr float kLawnNever = 1.0e6f;
// How many patches each way one kept patch stands for at distance `d`: 1 within `wide_at` (LawnTuning), 2 within twice
// it, 4 to kLawnFarEnd and 8 past that, so the far lawn costs less than the near does. Past kLawnFarStart it is 4 or
// more whatever `wide_at` is. Powers of two, so the patches a coarser stride keeps are among those a finer one keeps.
std::uint32_t lawn_stride(float d, float wide_at = kFloraReach);
// The coarsest stride (1, 2, 4 or 8) that keeps the patch standing at `p`: its square's column and row are multiples of it.
std::uint32_t lawn_patch_stride(glm::vec2 p);
// A patch's height share at distance `d` by its own stride (lawn_patch_stride): 1, then down to 0 over
// the transition band before the distance where lawn_stride drops it.
float lawn_patch_fade(std::uint32_t patch_stride, float d, float wide_at = kFloraReach);
// The side of the square a patch covers at distance `d` (kLawnCell to 8 of them), growing over the same bands as the
// patches round it fade, so the cover stays whole.
float lawn_patch_side(std::uint32_t patch_stride, float d, float wide_at = kFloraReach);

// Layer `n` in FloraPlant::flags: a slope's from 1, a filling one's from 0, each up to 7.
std::uint32_t lawn_layer_bits(std::uint32_t n, bool fill);
// Close Grass Length and Far Grass Length (display.grass_length, display.grass_length_far; percent of the ground's own
// height): how tall the lawn stands near the player and from Far Start Distance on.
inline constexpr int kMinGrassLength = 25, kMaxGrassLength = 200;
inline int grass_length_percent(int percent) {
    return percent < kMinGrassLength ? kMinGrassLength : percent > kMaxGrassLength ? kMaxGrassLength : percent;
}
// Their share at distance `d` on the scale of kLawnFull: `full` to there, `far_off` from kLawnNear, evenly between.
float lawn_length(float d, float full, float far_off);
// Moss Grass Height (display.grass_moss_height, percent): how tall the lawn stands on moss (FloraInstance::moss).
inline constexpr int kMinMossHeight = 25;
inline int moss_grass_height(int percent) { return percent < kMinMossHeight ? kMinMossHeight : percent > 100 ? 100 : percent; }

// How the lawn looks on slopes and from above (Hailstone's own): the Options window's Grass sliders (display.grass_lean,
// grass_slope_thickness, grass_face and grass_fill, in percent).
struct LawnLook {
    // How far the blades lean with the slope, by its steepness (lawn_slope_angle, shaders/lawn_shape.glsl): 0 upright
    // whatever the ground; over 0 uphill, closer to lying along the ground the steeper it is; under 0 downhill. None on
    // ground up to LawnTuning::slope_start. Upright blades on a steep slope show an eye over it only their tips
    // and the ground between.
    float lean = 1.0f;
    // How much more grass a slope gets: 0 none; 1 makes up for a square seen from above having more ground the steeper
    // it is; more is thicker (lawn_slope_layers).
    float thicken = 6.0f;
    // How far a blade turns about its own length to show the camera its flat side: 0 as it grew, 1 all the way
    // (lawn.vert). Its root and tip stay where they are.
    float face = 0.7f;
    // How many times over the lawn is filled in round the player as the camera zooms out and looks down, with new
    // blades that grow and shrink away again: 0 none (lawn_fill_layers, lawn_fill_view).
    float fill = 3.0f;
    bool operator==(const LawnLook&) const = default;
};
// The lean goes as far under 0.
inline constexpr float kMaxLawnLean = 3.0f, kMaxLawnThicken = 10.0f, kMaxLawnFill = 7.0f;
// The part of `look` a display option (without its "display.") sets, and the least and most it takes; null for another name.
struct LawnLookOption {
    float* share = nullptr;
    float least = 0.0f, most = 0.0f;
};
LawnLookOption lawn_look_option(std::string_view name, LawnLook& look);
inline constexpr std::array<std::string_view, 4> kLawnLookOptions = {"grass_lean", "grass_slope_thickness", "grass_face",
                                                                     "grass_fill"};
// How many times over a patch on ground of `slope` (dz/dx, dz/dy) is drawn besides the first, each time with blades of
// its own: none up to `start` radians (20 degrees), then steadily more with the ground's area over its square's, so no line shows where a
// hillside gets steeper. At most kMaxLawnLayers. The fraction is the last one's share of its blades.
inline constexpr float kLawnSlopeStart = 0.34906585f; // 20 degrees
inline constexpr std::uint32_t kMaxLawnLayers = 7; // three bits of FloraPlant::flags
float lawn_slope_layers(glm::vec2 slope, float thicken, float start = kLawnSlopeStart);
// How many filling layers a patch `off` units from the player has with the camera zoomed `zoom` units out, at most
// kMaxLawnFill: none in first person (0), then `fill` in a circle round the player that widens with the zoom to
// `per_zoom` times it, thinning over its outer half. By `full_zoom` units out it has all of `fill`.
inline constexpr float kFillPerZoom = 1.5f, kFillZoom = 16.0f;
float lawn_fill_layers(float off, float zoom, float fill, float per_zoom = kFillPerZoom, float full_zoom = kFillZoom);
// The share of `fill` for a camera that looks down by `radians` (0 level): none to `start` degrees (Fill Start
// Angle, display.grass_fill_angle), then all of it at 85, about as far down as the camera turns.
inline constexpr int kFillStartAngle = 45, kMaxFillStartAngle = 80;
inline int fill_start_angle(int degrees) {
    return degrees < 0 ? 0 : degrees > kMaxFillStartAngle ? kMaxFillStartAngle : degrees;
}
float lawn_fill_view(float radians, int start = kFillStartAngle);
// The share of a further layer's blades that stand where `cover` of the patch's do (FloraInstance::cover): an edge
// frays the first layer, and takes a quarter as much from the ones that make a slope look covered.
float lawn_layer_cover(float cover);
// The height share of those further layers at distance `d`: whole to `start`, then they shrink away over `band`.
// Slope Fade Distance (display.grass_slope_fade, units) is `start` for the tufts' on a slope; at kSlopeFadeDistance they are gone by
// kLawnMid, where the blades are wide enough to cover level ground.
inline constexpr float kLayerFadeBand = 120.0f;
inline constexpr int kSlopeFadeDistance = 130, kMaxSlopeFadeDistance = 1000;
inline int slope_fade_distance(int units) {
    return units < 0 ? 0 : units > kMaxSlopeFadeDistance ? kMaxSlopeFadeDistance : units;
}
float lawn_layer_fade(float d, float start = static_cast<float>(kSlopeFadeDistance), float band = kLayerFadeBand);

// The numbers behind the lawn that the Options window's finer grass sliders set (app/grass_tweaks.h lawn_tuning), at what
// they were before they could be set.
struct LawnTuning {
    // Where every second patch each way has gone and the kept ones are twice as wide; every fourth by twice as far.
    // They change over the kLawnStrideBand before. kLawnNever: the patches stay as they are to kLawnFarStart.
    float wide_at = kFloraReach;
    // Where the lawn has thinned to kLawnLods[2], single flat triangles; 0 for as far past Far Start Distance as kLawnMid is
    // past kLawnNear, kLawnNever for tufts all the way.
    float plain_at = 0.0f;
    float blade_width = 1.0f;  // over kLawnBladeWidth
    float far_widening = 1.0f; // how much of lawn_blade_width's widening with distance the blades take
    float slope_start = kLawnSlopeStart; // the slope where Slope Thickness and Slope Lean begin, radians
    float slope_fade_band = kLayerFadeBand; // how far past Slope Fade Distance a slope's layers are gone
    float fill_per_zoom = kFillPerZoom, fill_zoom = kFillZoom; // lawn_fill_layers
};

// How the plants shrink into the ground at the edge of the reach: Hailstone's Fade Out Amount
// (display.grass_fade_amount, percent: how much of their height is gone there, and of the tufts' layers on a slope past
// Slope Fade Distance; at 0 nothing fades) and Fade Out Length (display.grass_fade_length, percent of Flora Distance:
// how far before the edge it starts).
struct GrassFade {
    float amount = 1.0f, length = 0.2f;
};
inline constexpr int kGrassFadeAmount = 100, kGrassFadeLength = 20;
inline int grass_fade_percent(int percent) { return percent < 0 ? 0 : percent > 100 ? 100 : percent; }
// A plant's height share at distance `d` of `reach`.
float flora_edge_fade(float d, float reach, const GrassFade& fade = {});

// Bounds of all blades a patch can draw, including wind, footsteps and the lean on slopes (shaders/lawn.vert).
// `width` is the widest level's lawn_blade_width, before scaling by the patch's side.
Box lawn_patch_bounds(const assets::FloraInstance& patch, float side, float width, float length = 1.0f);

} // namespace hailstone::render
