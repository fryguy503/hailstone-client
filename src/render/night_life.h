#pragma once

// The fireflies and will-o-wisps over the grass at night (docs/graphics.md "Fireflies and wisps"): Hailstone's own, for
// the modern lighting. Where they gather comes from the flora (assets/night_swarms.h). Everything here follows from a
// swarm's seed and the clock: nothing is simulated or kept, so a swarm is the same after a turn of the camera, at any
// frame rate and in every renderer. The glows go into the particle stream (render/particle_build.h).

#include <cstddef>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "assets/night_swarms.h"
#include "game/light_list.h"

namespace hailstone::render {

struct WeatherLook;

// One round, soft glow facing the camera.
struct NightGlow {
    glm::vec3 position{0.0f};
    float size = 0.0f;     // across, units
    glm::vec3 light{0.0f}; // linear, in the scene's units (1 is white at exposure 0)
    float alpha = 1.0f;
};

// How far from the player they show, units: gone at the second, whole up to the first.
inline constexpr float kFireflyNear = 90.0f, kFireflyFar = 150.0f;
inline constexpr float kWispNear = 170.0f, kWispFar = 260.0f;
// The tiles whose swarms are asked for (FloraSelection::night_swarms), with room for how far a swarm drifts.
inline constexpr float kNightLifeReach = kWispFar + 16.0f;
// Fireflies and Wisps (display.night_life), percent: how many groups there are, and how many in each.
inline constexpr int kMaxNightLife = static_cast<int>(assets::kMaxNightAmount * 100.0f);
// A glow is drawn at least this many pixels across, and dimmer by as much as it was widened: narrower, it would
// flicker between pixels as it or the camera moves.
inline constexpr float kNightGlowPixels = 4.0f;
// The most glows drawn, the nearest swarms' first.
inline constexpr std::size_t kMaxNightGlows = 2000;
// The nearest swarms cast light, this many of them, out to this many units from the player.
inline constexpr std::size_t kNightLights = 4;
inline constexpr float kNightLightFar = 90.0f;

// 0 .. 1: how many of them are about. Outdoors from a little after sunset to a little before sunrise (`sun_z`:
// Daylight::to_sun.z), not in rain or a storm, nor over lying snow.
float night_life_strength(float sun_z, bool outdoor, const WeatherLook& weather);

// 0 .. 1: a swarm comes and goes over some minutes, each at a time of its own.
float night_swarm_presence(const assets::NightSwarm& swarm, double seconds);

struct NightLifeView {
    glm::vec3 player{0.0f}; // as for the grass: zooming out changes nothing round the player
    double seconds = 0.0;
    float strength = 0.0f; // night_life_strength
    float amount = 1.0f;   // Fireflies and Wisps, as a share
};

// The glows of `swarms` as they stand now, into `out` (cleared first). Sorts `swarms`, nearest first.
void night_glows(std::vector<assets::NightSwarm>& swarms, const assets::NightLifeRules& rules,
                 const NightLifeView& view, std::vector<NightGlow>& out);

// A faint light over each of the nearest swarms, into `out` (cleared first). Each is as strong as it is ahead of the
// first swarm left out, so none jumps as the player moves and another takes its place.
void night_lights(std::span<const assets::NightSwarm> swarms, const assets::NightLifeRules& rules,
                  const NightLifeView& view, std::vector<game::LightSource>& out);

} // namespace hailstone::render
