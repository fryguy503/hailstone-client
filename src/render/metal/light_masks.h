#pragma once

// Dynamic lights change every frame. A 16-unit slab per axis gives each pixel three
// conservative 128-bit masks to intersect. Wrap every 64 slabs, so even distant
// geometry, near-plane lights and reflected views are covered without clipping.
// Aliasing adds candidates, never removes them. See shaders/light_grid.glsl.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "render/scene_lighting.h"

namespace hailstone::render::metal {

struct LightMasks {
    static constexpr unsigned kSlabs = 64;
    static constexpr unsigned kWords = 4;
    static constexpr unsigned kTiles = 512; // 8192 pixels at 16 pixels per tile
    static constexpr float kStep = 16.0f;
    static constexpr float kLimit = 1048576.0f;
    static_assert(kMaxSceneLights == 32 * kWords);
    std::uint32_t count = 0; // 0 sequential, 1..128 world slabs, 129..256 screen tiles
    std::array<std::uint32_t, 2 * kTiles * kWords> words;

    // Store columns and rows separately. AND gives exactly the 16x16 tile's list,
    // without a CPU loop over every covered pixel tile. Same conservative clip bounds
    // as sphere_screen_share, with the scene's flipped viewport and edge margin.
    bool screen(const SceneLighting& scene, const glm::mat4& vp, glm::uvec2 extent) {
        count = 0;
        if (!(scene.params.z >= 8 && scene.params.z <= static_cast<float>(kMaxSceneLights))) return false;
        const auto n = static_cast<unsigned>(scene.params.z);
        if (!extent.x || !extent.y || extent.x > kTiles * 16 || extent.y > kTiles * 16) return false;
        const auto row = [&](int i) { return glm::length(glm::vec3(vp[0][i], vp[1][i], vp[2][i])); };
        const glm::vec3 scale(row(0), row(1), row(3));
        words.fill(0);
        unsigned covered = 0;
        const glm::uvec2 tiles = (extent + 15u) / 16u;
        for (unsigned i = 0; i < n; ++i) {
            const auto& l = scene.lights[i].position_radius;
            const auto clip = vp * glm::vec4(glm::vec3(l), 1.0f);
            const auto reach = (l.w + 0.25f) * scale;
            const float near_w = clip.w - reach.z, far_w = clip.w + reach.z;
            if (!(l.w >= 0 && std::isfinite(near_w) && std::isfinite(far_w))) return false;
            if (far_w <= 0) continue;
            glm::uvec2 spans(0u);
            for (int axis = 0; axis < 2; ++axis) {
                const float c = axis == 0 ? clip.x : -clip.y;
                const float a = c - reach[axis], b = c + reach[axis];
                const float lo = near_w <= 0.0001f ? -1.0f : a / (a < 0 ? near_w : far_w);
                const float hi = near_w <= 0.0001f ? 1.0f : b / (b > 0 ? near_w : far_w);
                if (!std::isfinite(lo) || !std::isfinite(hi)) return false;
                const auto tile = [&](float x, float margin) {
                    const float px = (x + 1.0f) * (0.5f * static_cast<float>(extent[axis])) + margin;
                    return static_cast<unsigned>(std::clamp(px / 16.0f, 0.0f, static_cast<float>(tiles[axis] - 1)));
                };
                const unsigned first = tile(lo, -2), last = tile(hi, 2);
                spans[axis] = last - first + 1;
                for (unsigned j = first; j <= last; ++j)
                    words[(static_cast<unsigned>(axis) * kTiles + j) * kWords + i / 32] |= 1u << (i % 32);
            }
            covered += spans.x * spans.y;
        }
        if (covered >= tiles.x * tiles.y * n * 3 / 4) return false;
        count = n + 128;
        return true;
    }

    std::size_t bytes() const {
        if (!count) return sizeof(count);
        return count > 128 ? sizeof(*this) : sizeof(count) + 3 * kSlabs * kWords * sizeof(std::uint32_t);
    }

    void build(const SceneLighting& scene) {
        count = 0;
        if (!(scene.params.z >= 8 && scene.params.z <= static_cast<float>(kMaxSceneLights))) return;
        const auto n = static_cast<unsigned>(scene.params.z);
        std::fill_n(words.begin(), 3 * kSlabs * kWords, 0u);
        unsigned covered = 0;
        for (unsigned i = 0; i < n; ++i) {
            const auto& l = scene.lights[i].position_radius;
            // A small margin for the rounded squared-distance test, including slab boundaries.
            if (!(l.w >= 0 && l.w <= kLimit)) return;
            const float radius = l.w + 0.25f;
            for (int axis = 0; axis < 3; ++axis) {
                if (!(std::abs(l[axis]) <= kLimit)) return;
                const int lo = static_cast<int>(std::floor((l[axis] - radius) / kStep));
                const int hi = static_cast<int>(std::floor((l[axis] + radius) / kStep));
                const unsigned length = std::min(kSlabs, static_cast<unsigned>(hi - lo + 1));
                covered += length;
                for (unsigned j = 0; j < length; ++j) {
                    const auto slab = (static_cast<unsigned>(lo) + j) % kSlabs;
                    words[(static_cast<unsigned>(axis) * kSlabs + slab) * kWords + i / 32] |= 1u << (i % 32);
                }
            }
        }
        if (covered < 3 * kSlabs * n * 3 / 4) count = n;
    }
};
static_assert(sizeof(LightMasks) == 4097 * sizeof(std::uint32_t));

} // namespace hailstone::render::metal
