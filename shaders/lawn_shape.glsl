// Keep the largest blades inside render::lawn_patch_bounds. Variation
// never changes how many blades are submitted or the LOD fade.
float meadow_height(float size, float tuft) {
    return clamp(0.65f + 0.44f * size + 0.19f * tuft, 0.45f, 1.0f);
}
float meadow_width(float size) {
    return 0.66f + 0.34f * size;
}
