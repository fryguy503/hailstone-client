// Keep the largest blades inside render::lawn_patch_bounds. Variation
// never changes how many blades are submitted or the LOD fade.
float meadow_height(float size, float tuft) {
    return clamp(0.65f + 0.44f * size + 0.19f * tuft, 0.45f, 1.0f);
}
float meadow_width(float size) {
    return 0.66f + 0.34f * size;
}

// Only the fractional blade shrinks. At a draw boundary every survivor
// must be full height, including the last blade at minimum density.
float lawn_growth(float shown, float blade) {
    return smoothstep(0.0f, 1.0f, shown - blade);
}

// By the last draw the strip must lie on the same triangle as its root
// and tip. Broaden the base to carry the area lost with the shoulders
// and give sparse, distant patches a little extra cover.
float lawn_profile(float t, float far_shape) {
    float shoulder = 0.55f + 1.35f * t;
    return (1.0f - t) * mix(shoulder, 1.12f, far_shape);
}

float lawn_curve(float t, float far_shape) {
    return mix(t * t, t, far_shape);
}

// The five triangles of a nearby tuft give three to its curving
// centre and one to each side. The far draw keeps just the centre.
int lawn_shoot(int vertex) {
    return vertex < 9 ? 0 : (vertex < 12 ? -1 : 1);
}

float lawn_level(int vertex, bool near_tuft) {
    if (near_tuft && vertex < 6)
        return vertex == 2 || vertex >= 4 ? 0.5f : 0.0f;
    // The corners counted unsigned: Direct3D's compiler warns of a signed modulus (X3556).
    if (uint(vertex) % 3u == 2u) return 1.0f;
    return near_tuft && vertex < 9 ? 0.5f : 0.0f;
}

float lawn_side(int vertex, bool near_tuft) {
    if (near_tuft && vertex < 6)
        return vertex == 0 || vertex == 3 || vertex == 5 ? -1.0f : 1.0f;
    uint corner = uint(vertex) % 3u;
    return corner == 0u ? -1.0f : (corner == 1u ? 1.0f : 0.0f);
}

float lawn_shoot_scale(float size, float far_shape) {
    return (0.48f + 0.43f * size) * (1.0f - far_shape);
}
