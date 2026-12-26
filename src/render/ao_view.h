#pragma once

#include <algorithm>

#include <glm/glm.hpp>

namespace hailstone::render {

// The view the screen-space AO reconstructs positions with: FlyCamera's projection terms, and the AO's reach.
struct AoView {
    float tan_half_x = 1.0f;
    float tan_half_y = 1.0f;
    float near_plane = 1.0f;
    float far_plane = 1000.0f;
    float radius = 4.0f;    // world units: well under a character's height (6), or legs smear the ground
    // The view depth where the AO's fade in the distance ends; it starts at half (shaders/ao_kernel.glsl
    // ao_far_fade). As it stands, none.
    float fade_end = 2.0e9f;
    glm::vec3 to_sun{0.0f}; // towards the sun or moon for the contact shadows, view space; zero: none
};

// The furthest the fade ends, in view units: beyond it the AO's bias has mostly faded it out anyway.
inline constexpr float kAoFadeMaxEnd = 1200.0f;

// AoView::fade_end from the haze's length (0 none) and the far plane.
inline float ao_fade_end(float haze_length, float far_plane) {
    return std::min(haze_length > 0.0f ? haze_length : far_plane, kAoFadeMaxEnd);
}

} // namespace hailstone::render
