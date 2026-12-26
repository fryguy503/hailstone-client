#pragma once

#include <limits>
#include <vector>

#include <volk.h>

#include "render/gpu_timer.h"

namespace hailstone::render::metal {

// MTLCommandBuffer reports host seconds, or zero when the times are unavailable.
inline float frame_gpu_ms(double start, double end) {
    const double ms = (end - start) * 1000.0;
    return start > 0.0 && ms > 0.0 && ms <= std::numeric_limits<float>::max() ? static_cast<float>(ms) : 0.0f;
}

// The frame slot's fence has completed and its command buffer has just been reset: whether the slot's last frame was
// timed, and its passes (pass_times.h) into `out`, or one "Metal frame" row where the GPU does not time stages.
// `enabled`: whether the frame now beginning is timed. Returns the command buffer's duration, kept separate
// from the stage samples so it is never added to them.
float begin_frame_timing(VkFence fence, VkCommandBuffer cmd, bool enabled, std::vector<GpuSection>& out);

// Names the next encoder `cmd` opens (static storage) instead of the label open then (render/debug_labels.h).
void name_pass(VkCommandBuffer cmd, const char* name);

} // namespace hailstone::render::metal
