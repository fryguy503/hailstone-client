#include "render/weather_look.h"

#include <algorithm>
#include <cmath>

#include <glm/common.hpp>

#include "render/scene_lighting.h"

namespace hailstone::render {

namespace {

float approach(float value, float target, float up_per_second, float down_per_second, float dt) {
    return value < target ? std::min(target, value + up_per_second * dt) : std::max(target, value - down_per_second * dt);
}

} // namespace

glm::vec4 wind_at(double seconds, float storm) {
    // The way it blows veers slowly back and forth about the south-west wind; a storm blows harder and gustier.
    auto t = static_cast<float>(std::fmod(seconds, 36000.0));
    float a = 0.8f + 0.5f * std::sin(t * 0.011f) + 0.2f * std::sin(t * 0.037f + 1.0f);
    float s = std::clamp(storm, 0.0f, 1.0f);
    return glm::vec4(std::cos(a), std::sin(a), kFairWind + (1.0f - kFairWind) * s, 0.6f + 0.8f * s);
}

// How fast WeatherLook::cloth_run runs, `storm` the storm's share.
static glm::vec3 cloth_rate(float flag, float banner, float storm) {
    return {flag * (1.0f + storm), banner, banner * storm};
}

void set_clock_before(SceneLighting& lighting, float seconds) {
    lighting.time.y = seconds;
    const float storm = kStormPace * std::max(lighting.wind.z - kFairWind, 0.0f), dt = lighting.time.x - seconds;
    lighting.cloth_before = lighting.cloth_run - glm::vec4(cloth_rate(lighting.cloth.y, lighting.cloth.w, storm) * dt, 0.0f);
}

float lightning_flash(float age) {
    if (age < 0.0f || age > 2.0f) return 0.0f;
    auto pulse = [age](float at, float strength) {
        float t = age - at;
        return t < 0.0f ? 0.0f : strength * std::exp(-t * 28.0f);
    };
    return std::min(1.0f, pulse(0.0f, 1.0f) + pulse(0.07f, 0.55f) + pulse(0.19f, 0.8f) + 0.12f * std::exp(-age * 5.0f));
}

void WeatherLook::run_cloth(float dt) {
    const glm::vec3 rate = cloth_rate(cloth.flag_speed, cloth.banner_speed, kStormPace * (1.0f - kFairWind) * storm);
    cloth_run = glm::mod(cloth_run + std::max(dt, 0.0f) * rate, 1024.0f);
}

void WeatherLook::update(const game::Weather& weather, float dt, std::uint32_t zone) {
    if (zone != 0 && zone != zone_) {
        const ClothSway kept = cloth;
        *this = WeatherLook{};
        cloth = kept;
        zone_ = zone;
    }
    // Towards a target, about 95 % of the way in `seconds`.
    auto ease = [dt](float value, float target, float seconds) {
        return value + (target - value) * (1.0f - std::exp(-std::max(dt, 0.0f) * 3.0f / seconds));
    };
    const float falling = weather.precipitation();
    precipitation = ease(precipitation, falling, kFallEase);
    if (falling <= 0.0f && precipitation < 1e-4f) precipitation = 0.0f;
    const float target = std::clamp(falling * 10.0f, 0.0f, 1.0f);
    storm = ease(storm, target, target > storm ? kOvercastIn : kOvercastOut);
    if (target <= 0.0f && storm < 0.01f) storm = 0.0f;
    run_cloth(dt);
    const bool is_snow = weather.kind() == game::WeatherKind::Snow;
    snowing = ease(snowing, is_snow ? 1.0f : 0.0f, 4.0f);
    const float drawn = std::clamp(precipitation * 10.0f, 0.0f, 1.0f);
    bool raining = weather.kind() == game::WeatherKind::Rain && drawn > 0.01f;
    bool snowing_now = is_snow && drawn > 0.01f;
    wet = approach(wet, raining ? std::max(drawn, 0.6f) : 0.0f, 1.0f / 30.0f, 1.0f / 120.0f, dt);
    snow = approach(snow, snowing_now ? std::max(drawn, 0.5f) : 0.0f, 1.0f / 120.0f, 1.0f / 300.0f, dt);
    strike_age = weather.lightning() ? 0.0f : strike_age + dt;
    flash = lightning_flash(strike_age);
    rain = raining ? drawn : 0.0f;
    puddles = approach(puddles, raining ? drawn : 0.0f, 1.0f / 90.0f, 1.0f / 240.0f, dt);
}

void set_weather(SceneLighting& lighting, const WeatherLook& look) {
    lighting.weather = glm::vec4(look.wet, look.snow, look.rain, look.puddles);
    lighting.time.z = look.flash;
    lighting.cloth = {look.cloth.flag, look.cloth.flag_speed, look.cloth.banner, look.cloth.banner_speed};
    lighting.cloth_run = glm::vec4(look.cloth_run, 0.0f);
}

void apply_storm(Daylight& d, float storm) {
    if (storm <= 0.0f) return;
    d.light *= 1.0f - 0.7f * storm;
    auto grey = [](const glm::vec3& c) { return glm::vec3(glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f))); };
    d.sky = glm::mix(d.sky, grey(d.sky) * 0.8f, 0.6f * storm);
    d.ground = glm::mix(d.ground, grey(d.ground) * 0.8f, 0.6f * storm);
    d.baked *= 1.0f - 0.25f * storm;
}

} // namespace hailstone::render
