#pragma once

// Skipping hidden grass (shaders/lawn_cull.comp): the lawn's squares behind walls and hills are
// left out before their blades are worked out. This is the setup Vulkan (render/lawn_cull_pass.h) and the Direct3D 12
// module (render/d3d12/flora_passes.inc) share.

#include <cstdint>

namespace hailstone::render {

// lawn_cull.comp's push block.
struct LawnCullPush {
    float view_proj[16]{};
    std::uint32_t grid[4]{}; // the picture in pixels, then the fine tiles each way
    std::uint32_t job[4]{};  // the job, then a draw's first square, how many, and its command
    float rule[4]{};         // a blade's widest over its square's side, the depth's samples, reverse depth's two terms
};
static_assert(sizeof(LawnCullPush) == 112);
enum : std::uint32_t { kLawnCullFine = 0, kLawnCullCoarse = 1, kLawnCullSquares = 2 }; // LawnCullPush::job[0]

// A draw's indirect command: both kinds in five words, `instances` counted by the shader. Its instances are bound from
// the draw's first, so the first instance is 0.
struct LawnCommand {
    std::uint32_t vertices = 0, instances = 0, unused[3]{};
};
static_assert(sizeof(LawnCommand) == 20);

inline constexpr std::uint32_t lawn_cull_tiles(std::uint32_t pixels) { return (pixels + 7) / 8; }
// The workgroups for `count` tiles one way, or for as many squares.
inline constexpr std::uint32_t lawn_cull_groups(std::uint32_t count) { return (count + 7) / 8; }
inline constexpr std::uint32_t lawn_cull_square_groups(std::uint32_t count) { return (count + 63) / 64; }
// The floats both levels of tiles take.
inline constexpr std::uint32_t lawn_cull_tile_count(std::uint32_t width, std::uint32_t height) {
    const std::uint32_t x = lawn_cull_tiles(width), y = lawn_cull_tiles(height);
    return x * y + lawn_cull_tiles(x) * lawn_cull_tiles(y);
}

// The view's part of the push block, from the matrix the scene's depth was drawn with (columns, as the shaders take
// it). `conventional`: its depth is 0 near and 1 far (the module's), else reverse. False where depth does not follow
// from distance (no perspective): nothing can be tested.
inline bool lawn_cull_view(const float* m, bool conventional, std::uint32_t width, std::uint32_t height,
                           std::uint32_t samples, LawnCullPush& out) {
    if (!width || !height) return false;
    for (int i = 0; i < 16; ++i) out.view_proj[i] = m[i];
    // Reverse depth's row over the distance's: depth = a + b / distance, the same for every point.
    float depth[4];
    for (int c = 0; c < 4; ++c) depth[c] = conventional ? m[c * 4 + 3] - m[c * 4 + 2] : m[c * 4 + 2];
    float along = 0.0f, length = 0.0f;
    for (int c = 0; c < 3; ++c) {
        along += depth[c] * m[c * 4 + 3];
        length += m[c * 4 + 3] * m[c * 4 + 3];
    }
    if (!(length > 1e-6f)) return false;
    const float a = along / length, b = depth[3] - a * m[15];
    if (!(b > 0.0f)) return false;
    out.grid[0] = width;
    out.grid[1] = height;
    out.grid[2] = lawn_cull_tiles(width);
    out.grid[3] = lawn_cull_tiles(height);
    out.rule[1] = static_cast<float>(samples);
    out.rule[2] = a;
    out.rule[3] = b;
    return true;
}

} // namespace hailstone::render
