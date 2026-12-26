#pragma once

// The display's images on Metal can only be drawn into, so that they reach the display compressed. A screenshot copies
// one: the frame it is taken in asks for an image that can be read (VkContext::begin_frame_commands).

#include <cstdint>

#include <volk.h>

#include "render/frame_waits.h"

namespace hailstone::render::metal {

// Set up this acquisition and collect the callbacks from earlier displays on this swapchain.
PresentationTimes prepare_drawable(VkSwapchainKHR chain, bool readback, bool interactive, bool timed);
// Whether the acquired image `index` can be read back.
bool drawable_readable(VkSwapchainKHR chain, std::uint32_t index);
// Whether it is one of the display's: a hidden window's is not, nor that of a frame made faster than the display takes
// them (fetch_ahead.h).
bool drawable_shown(VkSwapchainKHR chain, std::uint32_t index);

} // namespace hailstone::render::metal
