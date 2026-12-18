#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "render/actor_lamps.h"
#include "render/light_grid.h"
#include "render/scene_lighting.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

constexpr float kCharacter = 2.0f;    // a character's radius: its pixels lie within it of the root
constexpr float kLampRadius = 120.0f; // the test lamps' radius
// How far the harmonics may be from local_lamps' facing, as a share of one lamp's light at the root (about 8 % at
// worst for a lone lamp).
constexpr float kHarmonicsTolerance = 0.09f;
const glm::vec3 kRoot(10.0f, 20.0f, 5.0f);

// The zone's lamps with their grid and colours, seen from a camera at the root that reaches every lamp.
struct Zone {
    std::vector<assets::PointLight> lights;
    LightGrid grid;
    std::vector<glm::vec3> linear;
    std::vector<std::uint32_t> shadowed;
    SceneLighting lighting;

    explicit Zone(std::vector<assets::PointLight> l) : lights(std::move(l)) {
        grid = build_light_grid(lights);
        for (const auto& lamp : lights) linear.push_back(actor_lamp_linear(lamp.color, 1.0f));
        lighting.camera = glm::vec4(kRoot, 1.0f);
        lighting.carried.z = 1000.0f;
    }
    ActorLampScene scene() const { return actor_lamp_scene(grid, lights, linear, shadowed, lighting); }
};

assets::PointLight lamp_at(const glm::vec3& offset) {
    return {kRoot + offset, glm::vec3(0.8f, 0.6f, 0.4f), kLampRadius};
}

// Lamp `index`'s light at the root before facing (its colour and falloff).
glm::vec3 lamp_light(const Zone& zone, std::uint32_t index) {
    const auto& lamp = zone.lights[index];
    const glm::vec3 d = lamp.position - kRoot;
    const float dist2 = glm::dot(d, d);
    if (!(dist2 < lamp.radius * lamp.radius)) return glm::vec3(0.0f);
    return zone.linear[index] * actor_lamp_pool(dist2, lamp.radius);
}

// local_lamps' light (unshadowed) at the root for a surface of normal `n`.
glm::vec3 per_pixel(const Zone& zone, std::uint32_t index, const glm::vec3& n) {
    const glm::vec3 d = glm::normalize(zone.lights[index].position - kRoot);
    const float lambert =
        std::clamp((glm::dot(n, d) + kActorLampWrap) / (1.0f + kActorLampWrap), 0.0f, 1.0f);
    return lamp_light(zone, index) * lambert;
}

// The record's light at the root for normal `n`: the sum, and each listed lamp at its share.
glm::vec3 recorded(const Zone& zone, const ActorLampRecord& r, const glm::vec3& n) {
    glm::vec3 light = actor_lamp_far_at(r, n);
    for (std::uint32_t i = 0; i < r.header.y; ++i)
        light += per_pixel(zone, r.lamps[i / 4][static_cast<int>(i % 4)], n) * r.shares[i / 4][static_cast<int>(i % 4)];
    return light;
}

bool far_empty(const ActorLampRecord& r) {
    return std::all_of(r.harmonics.begin(), r.harmonics.end(), [](const glm::vec4& f) { return f == glm::vec4(0.0f); });
}

// Each channel of `a` within `tolerance` x `scale`'s of `b`.
void check_within(const glm::vec3& a, const glm::vec3& b, const glm::vec3& scale, float tolerance) {
    for (int c = 0; c < 3; ++c) CHECK(std::abs(a[c] - b[c]) <= tolerance * scale[c] + 1e-6f);
}

const glm::vec3 kNormals[] = {glm::vec3(1, 0, 0),  glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0),
                              glm::vec3(0, -1, 0), glm::vec3(0, 0, 1),  glm::vec3(0, 0, -1),
                              glm::normalize(glm::vec3(1, 1, 1)),      glm::normalize(glm::vec3(-1, 0.5f, -0.25f)),
                              glm::normalize(glm::vec3(0.2f, -1, 0.7f))};

ActorLampRecord built(const Zone& zone, ActorLampCounts& counts) {
    ActorLampSum sum;
    ActorLampRecord r;
    REQUIRE(sum.build(zone.scene(), kRoot, kCharacter, 7, r, counts));
    return r;
}

} // namespace

TEST_CASE("actor lamps: a lamp straight above lights +Z, not -Z, and the four sides alike") {
    Zone zone({lamp_at({0.0f, 0.0f, 30.0f})});
    ActorLampCounts counts;
    const ActorLampRecord r = built(zone, counts);
    CHECK(r.header.x == 7);
    CHECK(r.header.y == 0); // far: nothing per pixel
    CHECK(counts.summed == 1);
    const glm::vec3 whole = lamp_light(zone, 0);
    check_within(actor_lamp_far_at(r, {0, 0, 1}), whole, whole, kHarmonicsTolerance);
    check_within(actor_lamp_far_at(r, {0, 0, -1}), glm::vec3(0.0f), whole, kHarmonicsTolerance);
    const glm::vec3 side = actor_lamp_far_at(r, {1, 0, 0});
    for (const glm::vec3 n : {glm::vec3(-1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, -1, 0)})
        check_within(actor_lamp_far_at(r, n), side, whole, 1e-5f);
    // The sides take the wrapped light of a lamp at right angles.
    check_within(side, per_pixel(zone, 0, {1, 0, 0}), whole, kHarmonicsTolerance);
    CHECK(side.r < actor_lamp_far_at(r, {0, 0, 1}).r);
}

TEST_CASE("actor lamps: the sum stays within a few percent of local_lamps' facing for any lamp and normal") {
    const glm::vec3 directions[] = {{20, -12, 9}, {-5, 3, -30}, {0, 40, 0}, {14, 14, -14}};
    for (const glm::vec3& at : directions) {
        Zone zone({lamp_at(at)});
        ActorLampCounts counts;
        const ActorLampRecord r = built(zone, counts);
        const glm::vec3 whole = lamp_light(zone, 0);
        for (const glm::vec3& n : kNormals) check_within(actor_lamp_far_at(r, n), per_pixel(zone, 0, n), whole,
                                                         kHarmonicsTolerance);
    }
    // The zonal factors: order 0 is the facing's mean over the sphere times 4 pi (pi (1 + w)).
    CHECK(actor_lamp_zonal(0.0f)[0] == doctest::Approx(3.141593f));
    CHECK(actor_lamp_zonal(0.0f)[1] == doctest::Approx(2.094395f)); // 2 pi / 3, the clamped cosine's
    CHECK(actor_lamp_zonal(0.0f)[2] == doctest::Approx(0.785398f)); // pi / 4
}

TEST_CASE("actor lamps: the share fades linearly from the list to the sum, and the light has no step") {
    CHECK(actor_lamp_listed_share(0.0f, kCharacter) == 1.0f);
    CHECK(actor_lamp_listed_share(kActorLampNearRadii * kCharacter, kCharacter) == 1.0f);
    CHECK(actor_lamp_listed_share((kActorLampNearRadii + 0.5f * kActorLampFadeRadii) * kCharacter, kCharacter) ==
          doctest::Approx(0.5f));
    CHECK(actor_lamp_listed_share((kActorLampNearRadii + kActorLampFadeRadii) * kCharacter, kCharacter) == 0.0f);
    CHECK(actor_lamp_listed_share(100.0f, kCharacter) == 0.0f);
    CHECK(actor_lamp_listed_share(1.0f, 0.0f) == 0.0f); // no size: all in the sum
    constexpr float kTiny = 1e-4f;
    for (const float radii : {kActorLampNearRadii, kActorLampNearRadii + kActorLampFadeRadii})
        CHECK(std::abs(actor_lamp_listed_share((radii - kTiny) * kCharacter, kCharacter) -
                       actor_lamp_listed_share((radii + kTiny) * kCharacter, kCharacter)) < 1e-3f);
    // A lamp moving across either edge: the light at the root changes by no more than its own small move does.
    const glm::vec3 way = glm::normalize(glm::vec3(1.0f, 0.5f, 0.25f));
    for (const float radii : {kActorLampNearRadii, kActorLampNearRadii + kActorLampFadeRadii}) {
        const float edge = radii * kCharacter;
        Zone inside({lamp_at(way * (edge - kTiny))}), outside({lamp_at(way * (edge + kTiny))});
        ActorLampCounts counts;
        const ActorLampRecord a = built(inside, counts), b = built(outside, counts);
        for (const glm::vec3& n : kNormals)
            check_within(recorded(inside, a, n), recorded(outside, b, n), lamp_light(inside, 0), 1e-3f);
    }
    // Within the near edge the pixel works it out whole: exactly local_lamps'.
    Zone nearby_zone({lamp_at(way * (kActorLampNearRadii * kCharacter * 0.5f))});
    ActorLampCounts counts;
    const ActorLampRecord r = built(nearby_zone, counts);
    CHECK(far_empty(r));
    for (const glm::vec3& n : kNormals)
        check_within(recorded(nearby_zone, r, n), per_pixel(nearby_zone, 0, n), glm::vec3(1), 1e-6f);
}

TEST_CASE("actor lamps: a lamp with a shadow cube never enters the sum") {
    Zone zone({lamp_at({0.0f, 0.0f, 40.0f}), lamp_at({0.0f, 1.0f, 2.0f})});
    zone.shadowed = {0, 1};
    ActorLampCounts counts;
    const ActorLampRecord r = built(zone, counts);
    CHECK(far_empty(r));
    REQUIRE(r.header.y == 2);
    CHECK(counts.shadowed == 2);
    for (int i = 0; i < 2; ++i) CHECK(r.shares[0][i] == 1.0f);
}

TEST_CASE("actor lamps: the scene's own lights (carried and dynamic) never enter the record") {
    Zone zone({lamp_at({0.0f, 0.0f, 40.0f})});
    // A carried torch at the root and a dynamic light beside it: lights the zone renderer does not list.
    zone.lighting.params.z = 2.0f;
    zone.lighting.carried.x = 1.0f;
    zone.lighting.lights[0] = {glm::vec4(kRoot + glm::vec3(0, 0, 1), 60.0f), glm::vec4(1.0f)};
    zone.lighting.lights[1] = {glm::vec4(kRoot + glm::vec3(30, 0, 0), 60.0f), glm::vec4(1.0f)};
    ActorLampCounts counts;
    const ActorLampRecord r = built(zone, counts);
    // Only the zone's lamp is in it, the same as without the scene's lights.
    CHECK(counts.summed == 1);
    CHECK(r.header.y == 0);
    Zone alone({lamp_at({0.0f, 0.0f, 40.0f})});
    ActorLampCounts alone_counts;
    const ActorLampRecord without = built(alone, alone_counts);
    for (std::size_t h = 0; h < kActorLampHarmonics; ++h) CHECK(r.harmonics[h] == without.harmonics[h]);
}

TEST_CASE("actor lamps: lamps out of reach of the camera or of the character are left out") {
    // The first lamp lies past the camera's reach (10 + its radius), the second just past the character's (its radius
    // plus the character's) though at the camera.
    const glm::vec3 beside(kLampRadius + kCharacter + 1.0f, 0.0f, 0.0f);
    Zone zone({lamp_at({0.0f, 0.0f, 60.0f}), lamp_at(beside)});
    zone.lighting.carried.z = 10.0f;
    zone.lighting.camera = glm::vec4(kRoot + beside, 1.0f);
    ActorLampCounts counts;
    const ActorLampRecord r = built(zone, counts);
    CHECK(far_empty(r));
    CHECK(r.header.y == 0);
}

TEST_CASE("actor lamps: a full list sends near lamps to the sum; shadowed lamps that do not fit refuse a record") {
    std::vector<assets::PointLight> lights;
    constexpr std::uint32_t kNear = kActorLampListed + 4;
    for (std::uint32_t i = 0; i < kNear; ++i)
        lights.push_back(lamp_at({0.1f * static_cast<float>(i + 1), 0.0f, 1.0f}));
    Zone zone(lights);
    ActorLampCounts counts;
    const ActorLampRecord r = built(zone, counts);
    CHECK(r.header.y == kActorLampListed);
    CHECK_FALSE(far_empty(r));
    // The nearest are listed; the rest are in the sum, within its tolerance of their own light.
    for (std::uint32_t i = 0; i < kActorLampListed; ++i) CHECK(r.lamps[i / 4][static_cast<int>(i % 4)] == i);
    glm::vec3 all(0.0f), extra(0.0f);
    for (std::uint32_t i = 0; i < kNear; ++i) {
        all += per_pixel(zone, i, {0, 0, 1});
        if (i >= kActorLampListed) extra += lamp_light(zone, i);
    }
    check_within(recorded(zone, r, {0, 0, 1}), all, extra, kHarmonicsTolerance);

    for (std::uint32_t i = 0; i <= kActorLampListed; ++i) zone.shadowed.push_back(i);
    ActorLampSum sum;
    ActorLampRecord refused_record;
    ActorLampCounts refused;
    CHECK_FALSE(sum.build(zone.scene(), kRoot, kCharacter, 0, refused_record, refused));
    CHECK(refused.refused == 1);
    CHECK(refused.characters == 0);
}

TEST_CASE("actor lamps: a radius that makes no sense gives no record") {
    Zone zone({lamp_at({0.0f, 0.0f, 40.0f})});
    ActorLampSum sum;
    ActorLampRecord r;
    ActorLampCounts counts;
    CHECK_FALSE(sum.build(zone.scene(), kRoot, 0.0f, 0, r, counts));
    CHECK_FALSE(sum.build(zone.scene(), kRoot, std::numeric_limits<float>::infinity(), 0, r, counts));
    CHECK_FALSE(sum.build(zone.scene(), kRoot, std::numeric_limits<float>::quiet_NaN(), 0, r, counts));
    CHECK(counts.refused == 3);
}

TEST_CASE("actor lamps: the colours follow the lamp light's strength and keep the shader's conversion") {
    ActorLampSum sum;
    std::vector<assets::PointLight> lights = {lamp_at({0, 0, 40}), {kRoot, glm::vec3(0.0f), kLampRadius}};
    const auto at_one = sum.linear_colors(lights, 1.0f);
    REQUIRE(at_one.size() == 2);
    CHECK(at_one[1] == glm::vec3(0.0f));
    // The shader's grey of 0.5 in linear is 0.214, x 2.5 for the modern lighting.
    const glm::vec3 grey = actor_lamp_linear(glm::vec3(0.5f), 1.0f);
    CHECK(grey.r == doctest::Approx(0.214041f * 2.5f).epsilon(1e-4));
    const glm::vec3 first = at_one[0];
    const auto at_half = sum.linear_colors(lights, 0.5f);
    CHECK(at_half[0].r < first.r);
    check_within(at_half[0], actor_lamp_linear(lights[0].color * 0.5f, 1.0f), glm::vec3(1), 1e-6f);
    // Another zone's lights in the same place and number (the same address): their own colours.
    const glm::vec3 blue(0.1f, 0.2f, 0.9f);
    lights[0].color = blue;
    const auto replaced = sum.linear_colors(lights, 0.5f);
    check_within(replaced[0], actor_lamp_linear(blue, 0.5f), glm::vec3(1), 1e-6f);
}

TEST_CASE("actor lamps: the setting's words and the Options window's choices") {
    CHECK(parse_actor_lamp_light("exact") == ActorLampLight::Exact);
    CHECK(parse_actor_lamp_light("fast") == ActorLampLight::Fast);
    CHECK_FALSE(parse_actor_lamp_light("Fast"));
    CHECK_FALSE(parse_actor_lamp_light(""));
    for (const auto mode : {ActorLampLight::Exact, ActorLampLight::Fast}) {
        CHECK(parse_actor_lamp_light(actor_lamp_light_name(mode)) == mode);
        CHECK(actor_lamp_from_choice(actor_lamp_choice(mode)) == mode);
    }
    CHECK(actor_lamp_from_choice(-1) == ActorLampLight::Exact);
    CHECK(actor_lamp_from_choice(5) == ActorLampLight::Fast);
}

TEST_CASE("actor lamps: both UI packs' Options windows offer the choice") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"actor_lamps\"") != std::string::npos);
    }
}
