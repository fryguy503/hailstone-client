#pragma once

// The name plates for a renderer module that tests them against the scene's depth (rhi::kDepthTestsPlates), drawn
// as the Vulkan renderer's are (app/nameplate_layer.h): hidden wherever the scene is nearer, pixel by pixel.

#include <memory>

#include "app/nameplate_layer.h"

namespace hailstone::app {

std::unique_ptr<NameplateLayer> make_module_nameplates();

} // namespace hailstone::app
