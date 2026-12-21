#pragma once

#include <cstdint>

#include <glm/vec4.hpp>

#include "game/weather.h"

namespace hailstone::render {

struct Daylight;
struct SceneLighting;

// The weather's mark on the world, built up and worn off over time. The original's weather changes over a second
// (the precipitation's 0.25 a second); the look eases it over tens of seconds: the clouds gather before the rain
// grows heavy and break up after it stops.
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

private:
    std::uint32_t zone_ = 0;
};

// The lightning's light `age` seconds after a strike (0..1): a flash, a dimmer one 70 ms on and a third at 190 ms,
// each gone in a few frames, over a faint afterglow.
float lightning_flash(float age);

// The look into the lighting (SceneLighting::weather; the flash in time.z), for shaders/weather.glsl.
void set_weather(SceneLighting& lighting, const WeatherLook& look);

// The storm darkens the sun, greys the sky's light and dims the baked colour (Daylight::baked) a little.
void apply_storm(Daylight& daylight, float storm);

// The wind (SceneLighting::wind): xy the way it blows, z its strength, w its gusts'. A breeze in fair weather, and
// harder with the storm (WeatherLook::storm). It moves the plants (shaders/zone.vert) and slants the rain.
glm::vec4 wind_at(double seconds, float storm);

} // namespace hailstone::render
