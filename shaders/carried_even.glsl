// A carried light right at a character (its carrier's own, which game::player_carried_light and spawn_carried_light put
// just over the head) lights it part of the way to evenly, SceneLighting::carried.w of it (render::kCarriedLightEven):
// its facing lights the hair from above, and the share keeps the face out of shadow. Within kCarriedEvenNear of the
// light the share is whole; it is gone by kCarriedEvenFar. A Hailstone rendering choice (docs/graphics.md "Character
// lamp light"); characters only (shaders/actor.frag), and the C++ tests include this file (tests/lighting_test.cpp).
const float kCarriedEvenNear = 8.0f;
const float kCarriedEvenFar = 14.0f;

// How much of a carried light's facing is lifted to 1 at `dist` from it: 1 near, 0 far.
float carried_light_evenness(float dist) {
    return 1.0f - smoothstep(kCarriedEvenNear, kCarriedEvenFar, dist);
}
