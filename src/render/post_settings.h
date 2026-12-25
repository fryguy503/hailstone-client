#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include <glm/glm.hpp>

namespace hailstone::render {

// Shared with shaders/post.frag and its scene preparation passes.
inline constexpr std::uint32_t kPostEncodeOutput = 2; // the swapchain is UNORM: encode sRGB in the shader
inline constexpr std::uint32_t kPostDither = 4;
inline constexpr std::uint32_t kPostAo = 8;    // apply the AO image
inline constexpr std::uint32_t kPostLightingPlus = 32;
inline constexpr std::uint32_t kPostBlur = 16; // the distance blur
inline constexpr std::uint32_t kPostAoTerm = 128; // the filtered AO term alone (AoTestOptions::term)
inline constexpr std::uint32_t kPostAoHalf = 64; // the AO image is half size: filter it with blurred_ao_half
inline constexpr std::uint32_t kPostFog = 256; // post_fused.frag alone: it lays the zone's fog over the scene
static_assert((kPostAoTerm & (kPostAoHalf | kPostLightingPlus | kPostAo | kPostBlur | kPostDither | kPostEncodeOutput)) == 0);

// The sun's light shafts (god rays) for one frame: where the sun is on the screen (UV, may lie off it), how strong
// (0 none), and its light (linear).
struct SunShafts {
    glm::vec2 uv{0.5f};
    float strength = 0.0f;
    glm::vec3 color{1.0f};
};

// The shafts for the sun at `to_sun` (a direction) seen through `view_proj`, lit by `light` (linear): strongest with
// the sun on the screen and above the horizon, fading as it leaves the screen (by half a screen past the edge) or
// sets; none behind the camera.
inline SunShafts sun_shafts_for(const glm::mat4& view_proj, const glm::vec3& to_sun, const glm::vec3& light) {
    SunShafts out;
    glm::vec4 clip = view_proj * glm::vec4(to_sun, 0.0f); // a direction: the point at infinity
    if (clip.w <= 1e-4f) return out;
    glm::vec2 ndc = glm::vec2(clip) / clip.w;
    out.uv = glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f); // the viewport is flipped
    float edge = std::max(std::abs(ndc.x), std::abs(ndc.y));
    auto smooth = [](float a, float b, float x) {
        float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    out.strength = (1.0f - smooth(1.0f, 2.0f, edge)) * smooth(-0.02f, 0.08f, to_sun.z);
    out.color = light;
    return out;
}

// Whether shafts of this strength are drawn: Vulkan's two passes run, and post.frag adds them.
inline bool sun_shafts_run(float strength) { return strength > 0.0f; }

inline glm::uvec4 pack_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint_rgb) {
    auto byte = [&](std::size_t i) { return static_cast<std::uint32_t>(std::lround(levels[i] * 255)); };
    return {byte(1) | (byte(2) << 8) | (byte(3) << 16) | (byte(4) << 24),
            byte(5), tint_rgb, byte(0)};
}

} // namespace hailstone::render
