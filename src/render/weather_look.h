#pragma once

#include <cstdint>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "game/weather.h"

namespace hailstone::render {

struct Daylight;
struct SceneLighting;

// The weather's mark on the world, built up and worn off over time. The original's weather changes over a second
// (the precipitation's 0.25 a second); the look eases it over tens of seconds: the clouds gather before the rain
// grows heavy and break up after it stops.
// How the wind moves flags and banners (display.flag_sway, flag_sway_speed, banner_sway, banner_sway_speed), times the
// normal: how far, at most kMaxClothSway, and how fast.
struct ClothSway {
    float flag = 1.0f, flag_speed = 1.0f;
    float banner = 1.0f, banner_speed = 1.0f;
};
inline constexpr float kMaxClothSway = 2.0f, kMaxClothSpeed = 2.0f;

struct WeatherLook {
    // 0..1: how far the storm holds the sky (the server's intensity 10 is 1): the cloud cover, the sun's dimming, the
    // fog band. Eased towards the falling precipitation, gathering over about kOvercastIn and clearing over
    // kOvercastOut.
    float storm = 0.0f;
    // The precipitation drawn (the manager's p, 0..0.1 for intensities 1..10): eased towards the server's over about
    // kFallEase either way, so the drops thicken and thin instead of starting and stopping at once.
    float precipitation = 0.0f;
    float snowing = 0.0f; // 0..1: the share of it that is snow (eased over a few seconds)
    float wet = 0.0f;   // 0..1: the ground's wetness (30 s of rain to soak, 2 minutes to dry)
    float snow = 0.0f;  // 0..1: snow lying on level surfaces (2 minutes to cover, 5 to melt)
    // 0..1: the lightning's light: a strike's flicker (three flashes over a fifth of a second) and its afterglow.
    float flash = 0.0f;
    float rain = 0.0f;  // 0..1: the rain falling now: the rings on standing water
    float puddles = 0.0f; // 0..1: the water standing in the ground's low spots (90 s of rain to fill, 4 minutes to dry)
    float strike_age = 10.0f; // seconds since the last lightning strike
    ClothSway cloth; // the player's settings; a new zone keeps them
    // The seconds the waves in the flags (x) and banners (y) have run, wrapped every 1024 as the scene's clock is
    // (lighting.glsl flag_wave), and what a storm adds to the banners' (z): kStormPace a second for each unit of the
    // wind's strength above a fair day's. The flags' has the storm in it; a banner takes as much as it is open to.
    glm::vec3 cloth_run{0.0f};

    // Puddles can outlast wet ground by two minutes under a clearing sky.
    bool needs_cover(float falling) const {
        return falling > 0.0f || wet > 0.0f || snow > 0.0f || puddles > 0.0f;
    }

    static constexpr float kOvercastIn = 36.0f;  // seconds to about 95 %
    static constexpr float kOvercastOut = 75.0f;
    static constexpr float kFallEase = 18.0f;

    // The look belongs to a zone: `zone` (the zone id; 0 not known) other than the last one's starts it over, dry and
    // clear, so the snow lying in one zone or its storm's sky does not follow the player into the next.
    void update(const game::Weather& weather, float dt, std::uint32_t zone = 0);
    // The flags' and banners' part of it alone (cloth_run), where there is no weather to follow.
    void run_cloth(float dt);

private:
    std::uint32_t zone_ = 0;
};

// The lightning's light `age` seconds after a strike (0..1): a flash, a dimmer one 70 ms on and a third at 190 ms,
// each gone in a few frames, over a faint afterglow.
float lightning_flash(float age);

// The look into the lighting (SceneLighting::weather, cloth and cloth_run; the flash in time.z), for
// shaders/weather.glsl and zone.vert.
void set_weather(SceneLighting& lighting, const WeatherLook& look);

// The storm darkens the sun, greys the sky's light and dims the baked colour (Daylight::baked) a little.
void apply_storm(Daylight& daylight, float storm);

// The wind (SceneLighting::wind): xy the way it blows, z its strength, w its gusts'. A breeze in fair weather, and
// harder with the storm (WeatherLook::storm). It moves the plants (shaders/zone.vert) and slants the rain.
glm::vec4 wind_at(double seconds, float storm);
inline constexpr float kFairWind = 0.3f;  // its strength without a storm; a full one's is 1
inline constexpr float kStormPace = 1.7f; // a full storm's flags ripple 2.2 times as fast as a fair day's

// The zone's clocks a frame ago, for its motion vectors: time.y the scene's seconds then (`seconds`), and cloth_before
// from cloth_run, the wind and the settings.
void set_clock_before(SceneLighting& lighting, float seconds);

} // namespace hailstone::render
