#include "render/night_life.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

#include "render/weather_look.h"

namespace hailstone::render {
namespace {

using assets::NightKind;
using assets::NightSwarm;
using assets::night_hash;

constexpr float kTau = 6.2831853f;

float smooth(float from, float to, float v) {
    const float t = std::clamp((v - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

glm::vec3 to_linear(const glm::vec3& c) {
    const auto one = [](float v) {
        v = std::max(v, 0.0f);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    return {one(c.r), one(c.g), one(c.b)};
}

// Draws 0 .. 1 from a seed, one after another.
class Draws {
public:
    explicit Draws(std::uint32_t seed) : state_(seed) {}
    float next() {
        state_ = night_hash(state_ + 0x9e3779b9u);
        return static_cast<float>(state_ >> 8) / 16777216.0f;
    }
    float next(float from, float to) { return from + (to - from) * next(); }

private:
    std::uint32_t state_;
};

// How far through its turn of `period` seconds a clock is, 0 .. 1. In double: the client may run for days.
float turn(double seconds, float period, float start) {
    const double t = seconds / static_cast<double>(period) + static_cast<double>(start);
    return static_cast<float>(t - std::floor(t));
}

float sway(double seconds, Draws& draws, float least, float most) {
    const float period = draws.next(least, most), start = draws.next();
    return std::sin(turn(seconds, period, start) * kTau);
}

// A wandering way, each axis within -1 .. 1.
glm::vec3 wander(double seconds, Draws& draws, float least, float most) {
    glm::vec3 out;
    for (glm::length_t i = 0; i < 3; ++i) {
        const float slow = sway(seconds, draws, least, most);
        out[i] = 0.7f * slow + 0.3f * sway(seconds, draws, least * 0.4f, most * 0.4f);
    }
    return out;
}

// The ground at `off` from the swarm's plant, by the slope there. Held down: the ground may level out.
float ground_at(const NightSwarm& s, glm::vec2 off) {
    const float rise = glm::dot(glm::clamp(s.slope, glm::vec2(-1.5f), glm::vec2(1.5f)), off);
    return s.position.z + std::clamp(rise, -8.0f, 8.0f);
}

float far_fade(const NightSwarm& s, const glm::vec3& player) {
    const float d = glm::distance(s.position, player);
    return s.kind == NightKind::Firefly ? 1.0f - smooth(kFireflyNear, kFireflyFar, d)
                                        : 1.0f - smooth(kWispNear, kWispFar, d);
}

std::uint32_t members(const NightSwarm& s, float amount) {
    const bool wisps = s.kind == NightKind::Wisp;
    Draws draws(s.seed ^ 0x51ed270bu);
    const float n = wisps ? draws.next(3.0f, 6.0f) : draws.next(10.0f, 24.0f);
    return static_cast<std::uint32_t>(std::max(1L, std::lround(n * amount)));
}

void add_fireflies(const NightSwarm& s, const glm::vec3& light, float alpha, const NightLifeView& view,
                   std::vector<NightGlow>& out) {
    const std::uint32_t count = members(s, view.amount);
    for (std::uint32_t i = 0; i < count && out.size() < kMaxNightGlows; ++i) {
        Draws draws(night_hash(s.seed + 101u * (i + 1u)));
        // A flash: up in a tenth of its turn, down over the next two fifths, then dark.
        const float flash_period = draws.next(2.4f, 5.0f), flash_start = draws.next();
        const float at = turn(view.seconds, flash_period, flash_start);
        const float flash = smooth(0.0f, 0.1f, at) * (1.0f - smooth(0.12f, 0.5f, at));
        if (flash < 0.01f) continue;
        const float angle = draws.next() * kTau, radius = 7.0f * std::sqrt(draws.next());
        const float up = draws.next();
        const glm::vec3 way = wander(view.seconds, draws, 7.0f, 14.0f);
        const glm::vec2 off = glm::vec2(std::cos(angle), std::sin(angle)) * radius + glm::vec2(way) * 1.8f;
        // Most among the tips of the blades, some over a head.
        const float height = std::max(1.2f + 5.5f * up * up + way.z * 0.8f, 0.5f);
        out.push_back({{glm::vec2(s.position) + off, ground_at(s, off) + height}, 0.24f, light * 5.0f, alpha * flash});
    }
}

void add_wisps(const NightSwarm& s, const glm::vec3& light, float alpha, const NightLifeView& view,
               std::vector<NightGlow>& out) {
    Draws group(night_hash(s.seed ^ 0x2f6e2b1u));
    const glm::vec2 drift = glm::vec2(wander(view.seconds, group, 40.0f, 75.0f)) * 5.0f; // the group's, together
    const std::uint32_t count = members(s, view.amount);
    for (std::uint32_t i = 0; i < count && out.size() + 2 <= kMaxNightGlows; ++i) {
        Draws draws(night_hash(s.seed + 211u * (i + 1u)));
        const float pulse = 0.7f + 0.3f * sway(view.seconds, draws, 3.5f, 7.0f);
        const float angle = draws.next() * kTau, radius = 3.5f * std::sqrt(draws.next());
        const float up = draws.next(2.4f, 5.0f), size = draws.next(0.45f, 0.7f);
        const glm::vec3 way = wander(view.seconds, draws, 11.0f, 23.0f);
        const glm::vec2 off = drift + glm::vec2(std::cos(angle), std::sin(angle)) * radius + glm::vec2(way) * 2.0f;
        const glm::vec3 at(glm::vec2(s.position) + off, ground_at(s, off) + up + way.z * 0.9f);
        // A pale core in a wide, faint glow.
        out.push_back({at, size * 5.0f, light, alpha * pulse * 0.16f});
        out.push_back({at, size, glm::mix(light, glm::vec3(1.0f), 0.4f) * 3.5f, alpha * pulse});
    }
}

} // namespace

float night_life_strength(float sun_z, bool outdoor, const WeatherLook& weather) {
    if (!outdoor) return 0.0f;
    return smooth(0.02f, 0.14f, -sun_z) * (1.0f - smooth(0.1f, 0.5f, std::max(weather.storm, weather.rain))) *
           (1.0f - smooth(0.05f, 0.4f, weather.snow));
}

float night_swarm_presence(const NightSwarm& swarm, double seconds) {
    Draws draws(night_hash(swarm.seed ^ 0x7c3a21d5u));
    return smooth(-0.35f, 0.1f, sway(seconds, draws, 180.0f, 420.0f)); // about three fifths of the time
}

void night_glows(std::vector<NightSwarm>& swarms, const assets::NightLifeRules& rules, const NightLifeView& view,
                 std::vector<NightGlow>& out) {
    out.clear();
    if (view.strength <= 0.0f || view.amount <= 0.0f) return;
    const auto distance2 = [&](const NightSwarm& s) {
        const glm::vec3 d = s.position - view.player;
        return glm::dot(d, d);
    };
    // By seed where two are as near, so the order does not hang on how the tiles are kept.
    std::sort(swarms.begin(), swarms.end(), [&](const NightSwarm& a, const NightSwarm& b) {
        return std::pair(distance2(a), a.seed) < std::pair(distance2(b), b.seed);
    });
    const glm::vec3 fireflies = to_linear(rules.firefly_color), wisps = to_linear(rules.wisp_color);
    for (const auto& s : swarms) {
        if (s.from >= view.amount) continue;
        const float alpha = view.strength * far_fade(s, view.player) * night_swarm_presence(s, view.seconds);
        if (alpha < 0.004f) continue;
        if (s.kind == NightKind::Firefly) add_fireflies(s, fireflies, alpha, view, out);
        else add_wisps(s, wisps, alpha, view, out);
    }
}

void night_lights(std::span<const NightSwarm> swarms, const assets::NightLifeRules& rules, const NightLifeView& view,
                  std::vector<game::LightSource>& out) {
    out.clear();
    if (view.strength <= 0.0f || view.amount <= 0.0f) return;
    // The strongest, and the first left out. Held here: this runs every frame.
    std::array<std::pair<float, const NightSwarm*>, kNightLights + 1> near;
    std::size_t count = 0;
    const auto ahead_of = [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second->seed < b.second->seed;
    };
    for (const auto& s : swarms) {
        const float d = glm::distance(s.position, view.player);
        if (d >= kNightLightFar || s.from >= view.amount) continue;
        const std::pair<float, const NightSwarm*> one((1.0f - d / kNightLightFar) * night_swarm_presence(s, view.seconds), &s);
        std::size_t at = count;
        while (at > 0 && ahead_of(one, near[at - 1])) --at;
        if (at == near.size()) continue;
        if (count < near.size()) ++count;
        for (std::size_t i = count - 1; i > at; --i) near[i] = near[i - 1];
        near[at] = one;
    }
    const float next = count > kNightLights ? near[kNightLights].first : 0.0f;
    for (std::size_t i = 0; i < std::min(count, kNightLights); ++i) {
        const auto& s = *near[i].second;
        const float ahead = std::min((near[i].first - next) * 3.0f, 1.0f) * view.strength * std::min(view.amount, 1.0f);
        if (ahead <= 0.01f) continue;
        const bool wisps = s.kind == NightKind::Wisp;
        Draws draws(night_hash(s.seed ^ 0x13b5c7u));
        const float breath = 0.85f + 0.15f * sway(view.seconds, draws, 4.0f, 8.0f);
        game::LightSource light;
        light.position = s.position + glm::vec3(0.0f, 0.0f, 3.5f);
        light.color = (wisps ? rules.wisp_color : rules.firefly_color) * ((wisps ? 0.5f : 0.4f) * ahead * breath);
        light.radius = wisps ? 24.0f : 18.0f;
        out.push_back(light);
    }
}

} // namespace hailstone::render
