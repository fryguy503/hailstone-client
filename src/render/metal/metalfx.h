#pragma once

// Apple's MetalFX as an upscaler of the Metal renderer's own (display.upscaler = metalfx, docs/graphics.md "MetalFX"):
// its temporal scaler in FSR 3.1's place, and on macOS 26 its frame interpolator in place of the client's own frame
// generation. MetalFX is part of macOS, so unlike an upscaler add-on nothing is loaded from outside the client.

#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

#include "render/upscaler_provider.h"

namespace hailstone::render::metal {

// What this Mac's GPU runs beside the client's own upscalers: MetalFX, or nothing where it has none.
std::vector<BuiltInUpscaler> built_in_upscalers();
// The one display.upscaler names, or nullptr. Add-ons are for Vulkan: they are given Vulkan's handles.
std::unique_ptr<UpscalerProvider> load_upscaler(std::string_view name, const std::filesystem::path& upscalers_dir,
                                                const std::filesystem::path& copies_dir);

} // namespace hailstone::render::metal
