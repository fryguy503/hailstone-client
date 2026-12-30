// Greener soil favours fresh growth. Ochre, near-neutral greens
// carry more straw. Keep a gradual transition across the field.
float meadow_straw(float red, float green, float swath) {
    float dry = smoothstep(0.78f, 0.94f, red / max(green, 0.01f));
    return smoothstep(0.05f, 0.96f, 0.60f * dry + 0.40f * swath);
}

// Keep the largest blades inside render::lawn_patch_bounds. Variation
// never changes how many blades are submitted or the LOD fade.
float meadow_height(float size, float tuft) {
    return clamp(0.65f + 0.44f * size + 0.19f * tuft, 0.45f, 1.0f);
}
float meadow_width(float size) {
    return 0.66f + 0.34f * size;
}

// How many of a patch's blades stand at distance `d`: `full` to `full_to`, `thinned` at `thinned_at` and `least` from
// `least_at` (render/flora_rules.cpp lawn_blades). Every count is a float of its own: lawn.vert took the three as one
// vec3 of the push block, and with Vulkan on Windows (AMD RX 7900 XT) that drew as if `full` were 0, a bare circle
// round the player, with or without a branch on the distance (2026-12-28).
float lawn_standing(float d, float full_to, float thinned_at, float least_at, float full, float thinned, float least) {
    return full - (full - thinned) * smoothstep(full_to, thinned_at, d) -
           (thinned - least) * smoothstep(thinned_at, least_at, d);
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

// How many times as wide as near the player a blade is where `shown` of its square's `full` stand, and `usual` of
// `usual_full` would at a density of 100 %. It widens for the distance, so the lawn keeps its cover, and not for a Far
// Grass Density under the near one: that is sparser, not coarser.
float lawn_widening(float full, float shown, float usual_full, float usual) {
    return sqrt(min(full / max(shown, 1.0f), usual_full / usual));
}

float lawn_curve(float t, float far_shape) {
    return mix(t * t, t, far_shape);
}

// How far a blade turns downhill from upright, in radians, on ground rising by `steep` a unit; uphill is negative.
// Upright up to `start` radians (20 degrees unless set), where render::lawn_slope_layers starts too, and from there by how much of the way to 90 the
// ground has gone. `lean` is render::LawnLook's. Over 0 it turns uphill, towards lying along the slope: at 1 by that
// share of the way (0.36 at 45 degrees), so the steeper the ground, the closer it lies. Under 0 it turns downhill by that
// share of 90 degrees, at most 50 degrees past square to the ground. `t` along the blade: the root stays upright and the
// rest follows round.
float lawn_slope_angle(float steep, float lean, float start, float t) {
    float ground = atan(steep);
    float share = max(ground - start, 0.0f) / (1.57079633f - start);
    float up = min(max(lean, 0.0f) * share, 1.0f) * (1.57079633f - ground);
    float down = min(max(-lean, 0.0f) * share * 1.57079633f, ground + 0.8726646f);
    return (down - up) * t * (2.0f - t);
}

// How far to lift a point of a blade off the slope, along the ground's normal: `over` is how far over the ground's plane
// it is, `t` how far up a blade `height` tall. One that leans uphill lies on the ground, not in it, where its own bend
// or the wind would take it.
float lawn_slope_rest(float over, float height, float t) {
    return max(0.08f * height * t - over, 0.0f);
}

// How far to turn a blade's flat side, in radians, from `off` (the angle between its width and the line across the
// eye's view) towards that line, by the share `face`. A blade has no front: a half turn is the same blade, so it turns
// the shorter way. Where the way changes, edge-on, both ways show the eye the same width.
float lawn_face_turn(float off, float face) {
    return (off - 3.14159265f * floor(off / 3.14159265f + 0.5f)) * face;
}

// How far a blade of a filling layer (render::lawn_fill_layers) has grown where a share `share` of them stands: `draw`
// is its own, 0 to 1. Each grows over a quarter of the way, so none springs up as the camera rises.
float lawn_fill_growth(float share, float draw) {
    return smoothstep(0.0f, 1.0f, (share * 1.25f - draw) * 4.0f);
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
