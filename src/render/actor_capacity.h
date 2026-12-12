#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>

namespace hailstone::render {

// Leave at least three quarters of the global update-after-bind budget to the other renderers.
// One world and up to three previews may coexist. Each descriptor set uses two storage bindings as well.
inline std::uint32_t actor_texture_capacity(std::uint32_t limit, std::uint32_t global, std::uint32_t frames,
                                            bool scene) {
    if (global) {
        const auto share = global / (scene ? 8u : 24u) / frames;
        limit = std::min(limit, share > 2 ? share - 2 : 0u);
    }
    return std::clamp(limit, 1u, 65535u);
}

// Only called for a count already bounded by the actor renderer's 16-bit slots.
inline std::uint32_t preview_capacity(std::uint32_t wanted, std::uint32_t limit, std::uint32_t initial) {
    return std::min(limit, std::bit_ceil(std::max(wanted, initial)));
}

} // namespace hailstone::render
