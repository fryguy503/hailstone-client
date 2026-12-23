#pragma once

#include <limits>
#include <volk.h>

namespace hailstone::render::metal {

// MTLCommandBuffer reports host seconds, or zero when the times are unavailable.
inline float frame_gpu_ms(double start, double end) {
    const double ms = (end - start) * 1000.0;
    return start > 0.0 && ms > 0.0 && ms <= std::numeric_limits<float>::max() ? static_cast<float>(ms) : 0.0f;
}

// The frame slot's fence has completed and its command buffer has just been reset.
float begin_frame_timing(VkFence fence, VkCommandBuffer cmd, bool enabled);

} // namespace hailstone::render::metal
