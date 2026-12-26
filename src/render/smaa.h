#pragma once

// SMAA 1x, the morphological anti-aliasing of the final picture (docs/graphics.md "SMAA"; third_party/smaa, Jimenez
// et al.): which preset runs, when it and its calm distance may run, and its two precomputed textures. No Vulkan here:
// render/vk_context.cpp runs the passes (shaders/smaa_edges.frag, smaa_weights.frag, smaa_blend.frag).

#include <cstdint>
#include <optional>
#include <string_view>

#include "assets/texture.h"
#include "render/temporal.h"

namespace hailstone::render {

// display.smaa: off, or one of the reference's four presets (SMAA_PRESET_LOW .. ULTRA: the edge threshold, how far
// the line searches go, and whether diagonals and corners are looked for).
enum class SmaaPreset : std::uint8_t { Off, Low, Medium, High, Ultra };

// What "on" (display.smaa, --smaa without a preset, the Options window's SMAA) gives.
inline constexpr SmaaPreset kDefaultSmaaPreset = SmaaPreset::High;

// display.smaa's and --smaa's values: "off", "low", "medium", "high", "ultra", and "on" for kDefaultSmaaPreset;
// any case. Anything else is nullopt.
std::optional<SmaaPreset> parse_smaa_preset(std::string_view name);
// The value parse_smaa_preset reads back ("off" .. "ultra").
std::string_view smaa_preset_name(SmaaPreset preset);

// The preset that runs: SMAA only on a picture drawn with one sample and no temporal upscaler (TAA, FSR 3.1, an
// upscaler provider), which anti-alias the picture themselves; Off otherwise. FSR 1 below a render scale of 100 is
// no temporal upscaler: SMAA then runs at the render size, before FSR 1's upscale.
SmaaPreset smaa_running(SmaaPreset preset, std::uint32_t samples, Upscaler upscaler);

// Whether SMAA comes with its calm distance (shaders/far_steady.glsl; SceneOptions::far_steady): only where SMAA runs
// (`running`, smaa_running's) and with the modern lighting.
constexpr bool far_steady_wanted(bool modern, bool far_steady, SmaaPreset running) {
    return modern && far_steady && running != SmaaPreset::Off;
}

// The precomputed textures' sizes, as third_party/smaa's headers give them.
inline constexpr std::uint32_t kSmaaAreaWidth = 160;
inline constexpr std::uint32_t kSmaaAreaHeight = 560;
inline constexpr std::uint32_t kSmaaSearchWidth = 64;
inline constexpr std::uint32_t kSmaaSearchHeight = 16;

// The two textures as RGBA8 images, one level, rows in the headers' order (the first row first, as Vulkan and
// Direct3D both address it: no flip). The area texture's two channels are red and green, the search texture's one
// red; the rest are 0. SMAA reads .rg and .r (SMAA_AREATEX_SELECT, SMAA_SEARCHTEX_SELECT).
assets::Image smaa_area_image();
assets::Image smaa_search_image();

} // namespace hailstone::render
