#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "assets/flora.h"
#include "render/culling.h"

namespace hailstone::render {

// How far round the camera the flora is drawn (the original's radius is not traced; docs/unknowns.md).
inline constexpr float kFloraReach = 400.0f;
// Hailstone's Flora Distance (display.flora_distance) reaches up to this far. Past kFloraReach the plants thin out
// with distance (flora_keep), so the far ring costs about what the near circle does.
inline constexpr float kMaxFloraReach = 1200.0f;

// The share of the plants kept at distance `d`: all within kFloraReach, (kFloraReach / d)^2 past it.
float flora_keep(float d);
float flora_coverage(float keep, float rank);

// The lawn's levels by distance: at most how many of a patch's blades each draws (the first ones) and the segments of
// a blade.
struct LawnLod {
    std::uint32_t blades = 0, segments = 0;
    std::uint32_t vertices() const { return blades * ((segments - 1) * 6 + 3); }
};
inline constexpr std::array<LawnLod, 3> kLawnLods = {{{49, 3}, {16, 3}, {9, 1}}};
// All of a patch's blades within kLawnFull; kLawnLods[1]'s count by kLawnNear, where the first draw ends, and [2]'s
// by kLawnMid, where the second ends.
inline constexpr float kLawnFull = 40.0f, kLawnNear = 90.0f, kLawnMid = 250.0f;
// A blade's width at its widest with all of a patch's blades, in units.
inline constexpr float kLawnBladeWidth = 0.24f;
// Hailstone's Grass Density (display.grass_density, a share): how many of kLawnLods' blades each draw has, the
// blades keeping their width, so less is sparser (and cheaper) and more is thicker.
inline constexpr float kMinGrassDensity = 0.25f, kMaxGrassDensity = 3.0f;
// The option in percent (the Options window's slider), clamped to 25 .. 300.
inline int grass_density_percent(int percent) { return percent < 25 ? 25 : percent > 300 ? 300 : percent; }
// kLawnLods[k]'s blades at `density` (clamped to the bounds above): at least one.
std::uint32_t lawn_lod_blades(std::size_t k, float density = 1.0f);
// How many of a patch's blades stand at distance `d`, smoothly fewer: kLawnLods[0]'s count to kLawnFull, [1]'s at
// kLawnNear, [2]'s from kLawnMid (each at `density`, lawn_lod_blades). Fractional: the last one is part grown.
float lawn_blades(float d, float density = 1.0f);
// A blade's width at distance `d`: wider as there are fewer than the nearest draw's (by the square root), so a patch
// keeps its cover; kLawnBladeWidth near at any density.
float lawn_blade_width(float d, float density = 1.0f);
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
std::uint32_t lawn_step_blades(std::size_t step, float density = 1.0f);
// What a step's draw takes: lawn_step_blades while the shader measures the patch's distance from the same eye as the
// CPU (`same_eye`), else all of the level's (Vulkan's classic lighting leaves SceneLighting::camera unset).
std::uint32_t lawn_draw_blades(std::size_t step, float density, bool same_eye);
// How far before kFloraReach (and twice it) the patches a coarser stride drops fade out.
inline constexpr float kLawnStrideBand = 120.0f;
// How many patches each way one kept patch stands for at distance `d`: 1 within kFloraReach, 2 within twice it, 4
// past that (at least 1 / sqrt(flora_keep(d)), so the far lawn costs less than the near does). Powers of two, so the
// patches a coarser stride keeps are among those a finer one keeps.
std::uint32_t lawn_stride(float d);
// The coarsest stride (1, 2 or 4) that keeps the patch standing at `p`: its square's column and row are multiples of it.
std::uint32_t lawn_patch_stride(glm::vec2 p);
// A patch's height share at distance `d` by its own stride (lawn_patch_stride): 1, then down to 0 over
// kLawnStrideBand before the distance where lawn_stride drops it.
float lawn_patch_fade(std::uint32_t patch_stride, float d);
// The side of the square a patch covers at distance `d` (kLawnCell to 4 of them), growing over the same bands as the
// patches round it fade, so the cover stays whole.
float lawn_patch_side(std::uint32_t patch_stride, float d);

// Bounds of all blades a patch can draw, including wind and footsteps (shaders/lawn.vert).
// `width` is the widest level's lawn_blade_width, before scaling by the patch's side.
Box lawn_patch_bounds(const assets::FloraInstance& patch, float side, float width);

} // namespace hailstone::render
