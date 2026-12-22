#pragma once

namespace hailstone::render {

// The view the screen-space AO reconstructs positions with: FlyCamera's projection terms, and the AO's reach.
struct AoView {
    float tan_half_x = 1.0f;
    float tan_half_y = 1.0f;
    float near_plane = 1.0f;
    float far_plane = 1000.0f;
    float radius = 4.0f;    // world units: well under a character's height (6), or legs smear the ground
    // ao_visibility's scale (shaders/ao_kernel.glsl): 12 puts a contact corner's shade near the old kernel's (4 with
    // its x5 and 1/|v| weight) at mid range, while a low-poly face's shallow creases stay unshaded.
    float intensity = 12.0f;
};

} // namespace hailstone::render
