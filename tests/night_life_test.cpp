// Hailstone's fireflies and will-o-wisps (assets/night_swarms.h, render/night_life.h): the rules, where the swarms
// stand, when they are about, their glows in the particle stream and their lights.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/flora.h"
#include "assets/night_swarms.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "game/particles.h"
#include "render/flora_selection.h"
#include "render/night_life.h"
#include "render/particle_build.h"
#include "render/scene_lighting.h"
#include "render/weather_look.h"

using namespace hailstone;
using namespace hailstone::assets;

namespace {

// An even lawn over a tile at `corner`, on a slope along x.
std::vector<FloraInstance> lawn(glm::vec2 corner, float slope = 0.0f) {
    std::vector<FloraInstance> out;
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x) {
            FloraInstance p;
            const glm::vec2 at = corner + (glm::vec2(static_cast<float>(x), static_cast<float>(y)) + 0.5f) * kLawnCell;
            p.position = {at, at.x * slope};
            p.slope = {slope, 0.0f};
            p.width = kLawnCell;
            p.definition = kLawnDefinition;
            out.push_back(p);
        }
    return out;
}

std::vector<NightSwarm> placed(const std::vector<FloraInstance>& plants, glm::vec2 corner, const NightLifeRules& rules) {
    std::vector<NightSwarm> out;
    place_night_swarms(plants, corner, kZoneFloraTile, rules, out);
    return out;
}

// A swarm that is about at `seconds`.
NightSwarm present(NightKind kind, glm::vec3 at, double seconds, std::uint32_t from = 1) {
    NightSwarm s;
    s.kind = kind;
    s.position = at;
    for (s.seed = from; render::night_swarm_presence(s, seconds) < 1.0f; ++s.seed) {}
    return s;
}

} // namespace

TEST_CASE("night life: the rules file's fireflies and wisps") {
    std::vector<std::string> errors;
    const auto rules = parse_zone_flora_rules("fireflies 2\nfireflies 1.5 ff8000\nwisps 400\n", &errors);
    CHECK(errors.empty());
    CHECK(rules.night.fireflies == 1.5f); // the later line
    CHECK(rules.night.firefly_color.r == doctest::Approx(1.0f));
    CHECK(rules.night.firefly_color.g == doctest::Approx(128.0f / 255.0f));
    CHECK(rules.night.firefly_color.b == doctest::Approx(0.0f));
    CHECK(rules.night.wisps == kMaxNightSwarms);
    CHECK(rules.night.wisp_color == NightLifeRules{}.wisp_color);
    CHECK(parse_zone_flora_rules("max_slope 40\n").night.empty());

    const auto bad = parse_zone_flora_rules("fireflies -1\nwisps x\nwisps 1 ff80\nwisps 1 gg0000\nwisps 1 1 1\n", &errors);
    CHECK(errors.size() == 5);
    CHECK(bad.night.empty());
}

TEST_CASE("night life: the shipped rules") {
    const auto night = [](const char* zone, bool outdoor = true) {
        return load_night_life_rules(HAILSTONE_SOURCE_DIR "/flora", zone, outdoor);
    };
    CHECK(night("gfaydark").fireflies > 0.0f);
    // Where wisps gather there are no fireflies.
    for (const char* zone : {"innothule", "kithicor", "nektulos", "twilight", "growthplane"}) {
        CAPTURE(zone);
        CHECK(night(zone).wisps > 0.0f);
        CHECK(night(zone).fireflies == 0.0f);
    }
    CHECK(night("nosuchzone").fireflies > 0.0f); // default.txt
    CHECK(night("dreadlands").empty());          // after its include
    CHECK(night("dranik").empty());
    CHECK(night("gfaydark", false).empty());
}

TEST_CASE("night life: swarms stand over the grass, the same ones each time") {
    NightLifeRules rules;
    rules.fireflies = 4.0f;
    rules.wisps = 2.0f;
    std::size_t fireflies = 0, wisps = 0, most_fireflies = 0, most_wisps = 0;
    constexpr int kSide = 12;
    for (int ty = 0; ty < kSide; ++ty)
        for (int tx = 0; tx < kSide; ++tx) {
            const glm::vec2 corner = glm::vec2(static_cast<float>(tx - 6), static_cast<float>(ty - 6)) * kZoneFloraTile;
            const auto plants = lawn(corner, 0.25f);
            const auto swarms = placed(plants, corner, rules);
            const auto again = placed(plants, corner, rules);
            REQUIRE(swarms.size() == again.size());
            for (std::size_t i = 0; i < swarms.size(); ++i) {
                const auto& s = swarms[i];
                CHECK(s.position == again[i].position);
                CHECK(s.seed == again[i].seed);
                CHECK(s.slope.x == 0.25f);
                CHECK(s.from >= 0.0f);
                CHECK(s.from < kMaxNightAmount);
                ++(s.kind == NightKind::Wisp ? most_wisps : most_fireflies);
                if (s.from >= 1.0f) continue; // more than the rules' own number
                CHECK(std::any_of(plants.begin(), plants.end(), [&](const auto& p) { return p.position == s.position; }));
                ++(s.kind == NightKind::Wisp ? wisps : fireflies);
            }
        }
    // On average what the rules ask for.
    CHECK(static_cast<float>(fireflies) / (kSide * kSide) == doctest::Approx(4.0f).epsilon(0.1));
    CHECK(static_cast<float>(wisps) / (kSide * kSide) == doctest::Approx(2.0f).epsilon(0.1));

    // The slider's most: twice as many.
    CHECK(static_cast<float>(most_fireflies) / (kSide * kSide) == doctest::Approx(8.0f).epsilon(0.1));
    CHECK(static_cast<float>(most_wisps) / (kSide * kSide) == doctest::Approx(4.0f).epsilon(0.1));

    // None without grass near, over a frayed edge, or without rules.
    auto plants = lawn({0.0f, 0.0f});
    CHECK(placed({}, {0.0f, 0.0f}, rules).empty());
    CHECK(placed(plants, {0.0f, 0.0f}, NightLifeRules{}).empty());
    // A plant that goes moves only the swarm over it.
    rules.fireflies = kMaxNightSwarms;
    rules.wisps = 0.0f;
    const auto all = placed(plants, {0.0f, 0.0f}, rules);
    REQUIRE(all.size() > 20); // twice the rules' 16, by where the squares fall
    std::erase_if(plants, [&](const auto& p) { return p.position == all[5].position; });
    const auto fewer = placed(plants, {0.0f, 0.0f}, rules);
    REQUIRE(fewer.size() == all.size());
    for (std::size_t i = 0; i < all.size(); ++i) CHECK((fewer[i].position == all[i].position) == (i != 5));
    for (auto& p : plants) p.cover = 0.5f;
    CHECK(placed(plants, {0.0f, 0.0f}, rules).empty());
}

TEST_CASE("night life: swarms stand apart, over the tiles' edges too") {
    NightLifeRules rules;
    rules.fireflies = 1.6f;
    std::vector<NightSwarm> swarms;
    for (int ty = -4; ty < 4; ++ty)
        for (int tx = -4; tx < 4; ++tx) {
            const glm::vec2 corner = glm::vec2(static_cast<float>(tx), static_cast<float>(ty)) * kZoneFloraTile;
            const auto some = placed(lawn(corner), corner, rules);
            swarms.insert(swarms.end(), some.begin(), some.end());
        }
    const float cell = 128.0f / std::sqrt(rules.fireflies * kMaxNightAmount);
    const auto nearest = [&](float amount) {
        float least = 1.0e9f;
        for (std::size_t i = 0; i < swarms.size(); ++i)
            for (std::size_t j = 0; j < i; ++j)
                if (swarms[i].from < amount && swarms[j].from < amount)
                    least = std::min(least, glm::distance(glm::vec2(swarms[i].position), glm::vec2(swarms[j].position)));
        return least;
    };
    // Each moves from its spot to a plant, at most a lawn square's diagonal here.
    const float moved = 2.0f * kLawnCell * std::sqrt(2.0f);
    const float gap = (1.0f - kNightSwarmStray) * cell;
    CHECK(nearest(1.0f) > gap * std::sqrt(2.0f) - moved); // every other square: their corners
    CHECK(nearest(kMaxNightAmount) > gap - moved);
}

TEST_CASE("night life: the flora's tiles near the camera give their swarms") {
    Zone zone;
    zone.flora.tile_size = kZoneFloraTile;
    zone.flora.night.fireflies = kMaxNightSwarms;
    for (const float x : {0.0f, 1000.0f}) {
        const auto plants = lawn({x, 0.0f});
        zone.flora.tiles.push_back({{x, 0.0f}, static_cast<std::uint32_t>(zone.flora.instances.size()),
                                    static_cast<std::uint32_t>(plants.size())});
        zone.flora.instances.insert(zone.flora.instances.end(), plants.begin(), plants.end());
    }
    render::FloraSelection selection(zone);
    std::vector<NightSwarm> swarms;
    selection.night_swarms({64.0f, 64.0f, 0.0f}, 200.0f, swarms);
    const auto first = placed(lawn({0.0f, 0.0f}), {0.0f, 0.0f}, zone.flora.night).size();
    const auto second = placed(lawn({1000.0f, 0.0f}), {1000.0f, 0.0f}, zone.flora.night).size();
    REQUIRE(first > 20);
    REQUIRE(second > 20);
    REQUIRE(swarms.size() == first);
    for (const auto& s : swarms) CHECK(s.position.x < 128.0f);
    swarms.clear();
    selection.night_swarms({64.0f, 64.0f, 0.0f}, 2000.0f, swarms);
    CHECK(swarms.size() == first + second);
}

TEST_CASE("night life: about on clear nights outdoors") {
    const render::WeatherLook clear;
    const auto at = [&](float hour, bool outdoor = true) {
        return render::night_life_strength(render::daylight(hour, outdoor).to_sun.z, outdoor, clear);
    };
    CHECK(at(0.0f) == doctest::Approx(1.0f));
    CHECK(at(12.0f) == 0.0f);
    CHECK(at(18.0f) == 0.0f); // the sun just setting
    CHECK(at(21.0f) == doctest::Approx(1.0f));
    CHECK(at(0.0f, false) == 0.0f);
    render::WeatherLook wet;
    wet.rain = 1.0f;
    CHECK(render::night_life_strength(-0.5f, true, wet) == 0.0f);
    render::WeatherLook storm;
    storm.storm = 1.0f;
    CHECK(render::night_life_strength(-0.5f, true, storm) == 0.0f);
    render::WeatherLook white;
    white.snow = 1.0f;
    CHECK(render::night_life_strength(-0.5f, true, white) == 0.0f);
}

TEST_CASE("night life: glows stay round their swarm, move smoothly and fade with distance") {
    const NightLifeRules rules;
    std::vector<render::NightGlow> glows, later;
    for (const auto kind : {NightKind::Firefly, NightKind::Wisp}) {
        const double start = 500000.0; // days in
        std::vector<NightSwarm> one{present(kind, {100.0f, 50.0f, 20.0f}, start)};
        render::NightLifeView view;
        view.player = {100.0f, 20.0f, 25.0f};
        view.strength = 1.0f;
        bool any = false;
        for (int i = 0; i < 200; ++i) {
            view.seconds = start + i * 0.1;
            render::night_glows(one, rules, view, glows);
            any = any || !glows.empty();
            for (const auto& g : glows) {
                CHECK(glm::distance(glm::vec2(g.position), glm::vec2(one[0].position)) < 16.0f);
                CHECK(g.position.z >= 20.5f - 1e-3f);
                CHECK(g.position.z < 30.0f);
                CHECK(g.alpha > 0.0f);
                CHECK(g.alpha <= 1.0f);
            }
        }
        CHECK(any);
        // The same at the same time, and hardly moved a frame on. (A wisp is always lit, so they pair up.)
        render::night_glows(one, rules, view, glows);
        if (kind == NightKind::Wisp) {
            view.seconds += 1.0 / 60.0;
            render::night_glows(one, rules, view, later);
            REQUIRE(later.size() == glows.size());
            for (std::size_t i = 0; i < glows.size(); ++i)
                CHECK(glm::distance(later[i].position, glows[i].position) < 0.2f);
        }
        view.player.x += render::kWispFar + 1.0f;
        render::night_glows(one, rules, view, glows);
        CHECK(glows.empty());
    }
    // Off at 0 %, by day, and never more than the cap.
    std::vector<NightSwarm> many;
    for (std::uint32_t i = 0; i < 500; ++i) many.push_back(present(NightKind::Wisp, {0.0f, 0.0f, 0.0f}, 10.0, i * 50 + 1));
    render::NightLifeView view;
    view.seconds = 10.0;
    view.strength = 1.0f;
    view.amount = 2.0f;
    render::night_glows(many, rules, view, glows);
    CHECK(glows.size() <= render::kMaxNightGlows);
    CHECK(glows.size() > render::kMaxNightGlows - 2);
    view.amount = 0.0f;
    render::night_glows(many, rules, view, glows);
    CHECK(glows.empty());
    view.amount = 1.0f;
    view.strength = 0.0f;
    render::night_glows(many, rules, view, glows);
    CHECK(glows.empty());
}

TEST_CASE("night life: the nearest swarms cast light, and none jumps as another takes its place") {
    const NightLifeRules rules;
    std::vector<NightSwarm> swarms;
    for (std::uint32_t i = 0; i < 8; ++i)
        swarms.push_back(present(NightKind::Firefly, {static_cast<float>(i) * 20.0f, 0.0f, 0.0f}, 10.0, i * 50 + 1));
    render::NightLifeView view;
    view.seconds = 10.0;
    view.strength = 1.0f;
    std::vector<game::LightSource> lights;
    // How strong the light over each swarm is, 0 for none.
    const auto strengths = [&](float x) {
        view.player = {x, 0.0f, 0.0f};
        render::night_lights(swarms, rules, view, lights);
        CHECK(lights.size() <= render::kNightLights);
        std::vector<float> out(swarms.size(), 0.0f);
        for (const auto& l : lights) {
            CHECK(l.radius > 0.0f);
            out[static_cast<std::size_t>(std::lround(l.position.x / 20.0f))] = l.color.g;
        }
        return out;
    };
    auto before = strengths(0.0f);
    CHECK(before[0] > 0.0f);
    for (float x = 0.25f; x < 140.0f; x += 0.25f) {
        const auto now = strengths(x);
        for (std::size_t i = 0; i < now.size(); ++i) CHECK(std::abs(now[i] - before[i]) < 0.02f);
        before = now;
    }
    // Whatever order they come in.
    view.player = {70.0f, 0.0f, 0.0f};
    const auto lit = [&] {
        std::vector<std::pair<float, float>> out;
        render::night_lights(swarms, rules, view, lights);
        for (const auto& l : lights) out.emplace_back(l.position.x, l.color.g);
        return out;
    };
    const auto in_order = lit();
    REQUIRE(in_order.size() >= 2);
    std::reverse(swarms.begin(), swarms.end());
    CHECK(lit() == in_order);
    std::rotate(swarms.begin(), swarms.begin() + 3, swarms.end());
    CHECK(lit() == in_order);
    view.strength = 0.0f;
    render::night_lights(swarms, rules, view, lights);
    CHECK(lights.empty());
}

TEST_CASE("night life: the amount says how many groups there are, and how many in each") {
    const NightLifeRules rules;
    std::vector<NightSwarm> swarms;
    for (std::uint32_t i = 0; i < 4; ++i) {
        swarms.push_back(present(NightKind::Wisp, {static_cast<float>(i) * 40.0f, 0.0f, 0.0f}, 10.0, i * 50 + 1));
        swarms.back().from = static_cast<float>(i) * 0.5f; // 0, 0.5, 1 and 1.5
    }
    render::NightLifeView view;
    view.seconds = 10.0;
    view.strength = 1.0f;
    std::vector<render::NightGlow> glows;
    std::vector<game::LightSource> lights;
    std::size_t before = 0;
    for (const auto& [amount, groups] : {std::pair(0.25f, 1), std::pair(1.0f, 2), std::pair(2.0f, 4)}) {
        view.amount = amount;
        render::night_glows(swarms, rules, view, glows);
        std::vector<bool> seen(swarms.size());
        for (const auto& g : glows) seen[static_cast<std::size_t>(std::max(0L, std::lround(g.position.x / 40.0f)))] = true;
        CHECK(std::count(seen.begin(), seen.end(), true) == groups);
        CHECK(glows.size() > before);
        before = glows.size();
        render::night_lights(swarms, rules, view, lights);
        CHECK(lights.size() <= static_cast<std::size_t>(groups));
    }
}

TEST_CASE("night life: the glows in the particle stream") {
    render::SceneLighting lighting;
    lighting.screen = glm::vec4(0.0f, 1.0f, 1.0f / 1000.0f, 1.0f / 1000.0f);
    render::ParticleStreamScene scene;
    scene.view = glm::lookAtRH(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    scene.view_proj = glm::perspectiveRH_ZO(1.5f, 1.0f, 0.1f, 1000.0f) * scene.view;
    scene.modern = &lighting;
    scene.texture_base = 7;
    const std::vector<render::NightGlow> glows{
        {{10.0f, 0.0f, 0.0f}, 0.24f, glm::vec3(2.0f), 0.5f},
        {{200.0f, 0.0f, 0.0f}, 0.24f, glm::vec3(2.0f), 0.5f},
        {{-10.0f, 0.0f, 0.0f}, 0.24f, glm::vec3(2.0f), 0.5f}, // behind the camera
    };
    scene.glows = glows;
    const game::ParticleSystem none;
    render::ParticleStreamBuilder builder;
    std::vector<render::ParticleVertex> out(64);
    std::vector<render::ParticleBatch> batches;
    const render::ParticleStreamBuilder::Look look = [](std::size_t) -> const render::ParticleDefinitionLook& {
        static const render::ParticleDefinitionLook unused;
        return unused;
    };
    REQUIRE(builder.build(scene, none, look, out.data(), batches) == 12);
    REQUIRE(batches.size() == 1);
    CHECK(batches[0].count == 12);
    CHECK(out[0].texture == (7u | render::kParticleMoteBit | render::kParticleAdditiveBit));
    const auto width = [&](std::size_t quad) {
        return glm::distance(out[quad * 6].position, out[quad * 6 + 1].position);
    };
    CHECK(width(0) == doctest::Approx(0.24f)); // near: its own size
    CHECK(out[0].color.a == doctest::Approx(0.5f));
    // Far: kNightGlowPixels across, and as much dimmer.
    const float pixel = 2.0f * 200.0f * std::tan(0.75f) / 1000.0f;
    CHECK(width(1) == doctest::Approx(render::kNightGlowPixels * pixel).epsilon(0.01));
    CHECK(out[6].color.a == doctest::Approx(0.5f * 0.24f / width(1)).epsilon(0.01));

    scene.modern = nullptr; // the classic lighting draws none
    CHECK(builder.build(scene, none, look, out.data(), batches) == 0);
}

TEST_CASE("night life: Restore Default Graphics puts Fireflies and Wisps back") {
    std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/modern/options.lua"), std::ios::binary);
    const std::string lua{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto from = lua.find("ui.Button(\"Restore Default Graphics\"");
    REQUIRE(from != std::string::npos);
    const auto to = lua.find("\nend", from);
    REQUIRE(to != std::string::npos);
    CHECK(lua.substr(from, to - from).find("setOption(\"night_life\", 100)") != std::string::npos);
}
