#pragma once

// Whether the volumetric clouds' sky mask pays (render/clouds.h, shaders/cloud_mask.comp), kept free of GLM and of
// Vulkan so the renderer modules take the same rule: the Vulkan renderer's CloudRenderer and the Direct3D 12 module.
//
// Making the mask and splitting the scene for it costs about 0.05 ms at 4K, more than it saves where nearly all the
// sky above the horizon is open. A mask that marked more than kCloudMaskOffShare of its tiles turns it off, one that
// marked less than kCloudMaskOnShare turns it on; between them it stays. While off, every kCloudMaskProbeFrames-th
// frame is masked to count again. The picture is the same either way.

#include <cstdint>

namespace hailstone::render {

inline constexpr float kCloudMaskOffShare = 0.45f;
inline constexpr float kCloudMaskOnShare = 0.40f;
inline constexpr std::uint32_t kCloudMaskProbeFrames = 32;
struct CloudMaskChoice {
    bool pays = true;
    std::uint32_t idle = 0; // frames marched without the mask since the last with it
    // A mask's marked tiles over all its tiles.
    void counted(float marked_share) {
        if (marked_share > kCloudMaskOffShare) pays = false;
        else if (marked_share < kCloudMaskOnShare) pays = true;
    }
    // Whether this frame is masked.
    bool take() {
        if (!pays && ++idle < kCloudMaskProbeFrames) return false;
        idle = 0;
        return true;
    }
};

} // namespace hailstone::render
