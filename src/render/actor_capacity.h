#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>

namespace hailstone::render {

// Bones, scene lighting and character lamp records. Previews reserve the same layout.
inline constexpr std::uint32_t kActorSetBuffers = 3;

// Leave at least three quarters of the global update-after-bind budget to the other renderers.
// One world and up to three previews may coexist.
inline std::uint32_t actor_texture_capacity(std::uint32_t limit, std::uint32_t global, std::uint32_t frames,
                                            bool scene) {
    if (global) {
        const auto share = global / (scene ? 8u : 24u) / frames;
        limit = std::min(limit, share > kActorSetBuffers ? share - kActorSetBuffers : 0u);
    }
    return std::clamp(limit, 1u, 65535u);
}

// Cap only the model-space pose rate. Position, facing, shadows and motion are updated every frame.
inline unsigned pose_interval_ms(float distance, float radius, bool focus) {
    if (focus || distance < std::max(90.0f, radius * 24.0f)) return 0;
    return distance < std::max(220.0f, radius * 55.0f) ? 33u : 66u;
}

// Nearest wearer wins. Hold detail for a further 30 units on the way out.
inline float actor_detail_priority(float distance, bool resident) {
    return resident ? distance * 0.8f : distance;
}

inline bool actor_detail_fits(float priority, std::uint64_t bytes, std::uint64_t remaining) {
    return priority <= 120.0f && bytes <= remaining;
}

// Only called for a count already bounded by the actor renderer's 16-bit slots.
inline std::uint32_t preview_capacity(std::uint32_t wanted, std::uint32_t limit, std::uint32_t initial) {
    return std::min(limit, std::bit_ceil(std::max(wanted, initial)));
}

} // namespace hailstone::render
