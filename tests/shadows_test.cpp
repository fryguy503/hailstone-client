// render/shadows.h: the cascades' splits, coverage and texel snapping.
#include <algorithm>
#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>

#include "render/cover_map.h"
#include "render/culling.h"
#include "render/scene_lighting.h"
#include "render/shadows.h"
#include "game/sky_clock.h"

using namespace hailstone::render;

namespace {

ShadowCamera camera_at(glm::vec3 p) {
    ShadowCamera c;
    c.position = p;
    c.forward = {1, 0, 0};
    c.right = {0, -1, 0};
    c.up = {0, 0, 1};
    c.tan_half_x = 1.0f;
    c.tan_half_y = 0.6f;
    c.near_plane = 1.0f;
    return c;
}

glm::vec3 clip(const glm::mat4& m, glm::vec3 p) {
    glm::vec4 c = m * glm::vec4(p, 1.0f);
    return glm::vec3(c) / c.w;
}

} // namespace

TEST_CASE("shadow cascades: increasing splits ending at the distance, each slice inside its cascade") {
    glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    auto cam = camera_at({100, 200, 30});
    auto s = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, 2048);
    CHECK(s.splits.x > 1.0f);
    CHECK(s.splits.x < s.splits.y);
    CHECK(s.splits.y < s.splits.z);
    CHECK(s.splits.z < s.splits.w);
    CHECK(s.splits.w == doctest::Approx(1200.0f));
    CHECK(s.texel_world.x < s.texel_world.w);
    float prev = cam.near_plane;
    for (int c = 0; c < 4; ++c) {
        // Points on the slice's edges land inside the cascade, depth in 0..1.
        for (float d : {prev, s.splits[c]})
            for (float sx : {-1.0f, 1.0f})
                for (float sy : {-1.0f, 1.0f}) {
                    glm::vec3 p = cam.position + cam.forward * d + cam.right * (sx * d) + cam.up * (sy * d * 0.6f);
                    glm::vec3 q = clip(s.view_proj[static_cast<std::size_t>(c)], p);
                    CHECK(std::abs(q.x) <= 1.0f);
                    CHECK(std::abs(q.y) <= 1.0f);
                    CHECK(q.z >= 0.0f);
                    CHECK(q.z <= 1.0f);
                }
        prev = s.splits[c];
    }
    // A caster 1000 units towards the light from the first slice is still in front of the near plane.
    glm::vec3 caster = cam.position + cam.forward * 3.0f + to_light * 1000.0f;
    CHECK(clip(s.view_proj[0], caster).z >= 0.0f);
}

TEST_CASE("shadow cascades: a moved camera keeps the world on the same texel grid") {
    glm::vec3 to_light(0.0f, 0.0f, 1.0f); // straight down: the other up vector
    auto a = fit_shadow_cascades(camera_at({0, 0, 0}), to_light, 800.0f, 1000.0f, 1024);
    auto b = fit_shadow_cascades(camera_at({3.3f, 1.7f, 0}), to_light, 800.0f, 1000.0f, 1024);
    for (std::size_t c = 0; c < 4; ++c) {
        // The same world point is a whole number of texels apart in the two frames.
        glm::vec3 p(57.0f, -21.0f, 4.0f);
        glm::vec2 ta = glm::vec2(clip(a.view_proj[c], p)) * 512.0f;
        glm::vec2 tb = glm::vec2(clip(b.view_proj[c], p)) * 512.0f;
        glm::vec2 d = ta - tb;
        CHECK(std::abs(d.x - std::round(d.x)) < 0.01f);
        CHECK(std::abs(d.y - std::round(d.y)) < 0.01f);
    }
}

TEST_CASE("cover map: round the camera, looking down, snapped to its texels") {
    glm::vec3 cam(1000.3f, -40.7f, 25.0f);
    CoverMap m = fit_cover_map(cam, 2048);
    float texel = 2.0f * kCoverHalfSize / 2048.0f;
    CHECK(std::fmod(m.cover.x, texel) == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(m.cover.x <= cam.x - kCoverHalfSize);
    CHECK(m.cover.x > cam.x - kCoverHalfSize - texel);
    // The top snapped up to kCoverStep; the range still reaches kCoverAbove over the camera and kCoverBelow under it.
    CHECK(std::fmod(m.cover.w, kCoverStep) == doctest::Approx(0.0f));
    CHECK(m.cover.w >= cam.z + kCoverAbove);
    CHECK(m.cover.w < cam.z + kCoverAbove + kCoverStep);
    // The camera near the middle; higher things nearer (smaller depth), the range 0..1 above to below.
    glm::vec4 c = cover_clip(m, cam);
    CHECK(std::abs(c.x) < 0.01f);
    CHECK(std::abs(c.y) < 0.01f);
    CHECK(cover_clip(m, cam + glm::vec3(0, 0, 10)).z < c.z);
    CHECK(cover_clip(m, cam + glm::vec3(0, 0, kCoverAbove)).z >= 0.0f);
    CHECK(cover_clip(m, cam - glm::vec3(0, 0, kCoverBelow)).z <= 1.0f);
    CHECK(cover_clip(m, glm::vec3(cam.x, cam.y, m.cover.w)).z == doctest::Approx(0.0f));
    CHECK(cover_clip(m, glm::vec3(cam.x, cam.y, m.cover.w - kCoverAbove - kCoverBelow - kCoverStep)).z ==
          doctest::Approx(1.0f));
    // A small step up or down keeps the same map.
    CoverMap up = fit_cover_map(cam + glm::vec3(0, 0, 1.5f), 2048);
    CHECK((up.cover == m.cover && up.params == m.params));
    CHECK(fit_cover_map(cam + glm::vec3(0, 0, kCoverStep), 2048).cover.w == m.cover.w + kCoverStep);
    CHECK(cover_clip(m, cam + glm::vec3(kCoverHalfSize, 0, 0)).x == doctest::Approx(1.0f).epsilon(0.01));

    SceneLighting l;
    set_cover(l, m, true, false);
    CHECK(l.cover == m.cover);
    CHECK(l.cover_params == glm::vec4(m.params.x, 1.0f, 0.0f, 0.0f));
    set_cover(l, m, false, true);
    CHECK(l.cover_params == glm::vec4(m.params.x, 0.0f, 1.0f, 0.0f));

    // The objects' matrix places points where cover_clip does.
    glm::mat4 vp = cover_view_proj(l.cover, l.cover_params);
    for (glm::vec3 p : {cam, cam + glm::vec3(100, -50, 300), cam + glm::vec3(-200, 180, -900)}) {
        glm::vec4 a = vp * glm::vec4(p, 1.0f), b = cover_clip(m, p);
        CHECK(a.x == doctest::Approx(b.x));
        CHECK(a.y == doctest::Approx(b.y));
        CHECK(a.z == doctest::Approx(b.z));
        CHECK(a.w == doctest::Approx(1.0f));
    }
}

TEST_CASE("sky clock: the moon's phase follows the calendar") {
    hailstone::game::SkyClock clock;
    clock.set(1, 0, 0.0, 1); // midnight of the 1st: new
    CHECK(clock.moon_phase(0.0) == doctest::Approx(0.0f).epsilon(1e-4));
    clock.set(1, 0, 0.0, 15); // the 15th: full
    CHECK(clock.moon_phase(0.0) == doctest::Approx(0.5f));
    // A game day is 72 real minutes: it moves on 1 / 28 a day.
    CHECK(clock.moon_phase(72.0 * 60.0) == doctest::Approx(0.5f + 1.0f / 28.0f));
    clock.set(13, 0, 0.0, 28); // noon of the 28th, then on into the next month
    CHECK(clock.moon_phase(0.0) == doctest::Approx((27.5f) / 28.0f));
    CHECK(clock.moon_phase(72.0 * 60.0) == doctest::Approx(0.5f / 28.0f));
}

TEST_CASE("cover map: drawn again only when its view or what it shows changes") {
    const CoverMap a = fit_cover_map(glm::vec3(100.0f, 200.0f, 10.0f), 1024);
    const CoverMap b = fit_cover_map(glm::vec3(140.0f, 200.0f, 10.0f), 1024);
    CoverMapState st;
    CHECK(cover_map_stale(st, true, a, 1, false));       // never drawn
    CHECK_FALSE(cover_map_stale(st, true, a, 1, false)); // the same
    CHECK(cover_map_stale(st, true, b, 1, false));       // moved
    CHECK_FALSE(cover_map_stale(st, true, b, 1, false));
    CHECK(cover_map_stale(st, true, b, 2, false)); // a door swung, another zone, a new shadow map
    CHECK(cover_map_stale(st, true, b, 2, true));  // swaying plants in view: every frame
    CHECK(cover_map_stale(st, true, b, 2, true));
    CHECK_FALSE(cover_map_stale(st, true, b, 2, false)); // drawn last frame as it stands
    // Off for a frame: drawn afresh when it comes back.
    CHECK_FALSE(cover_map_stale(st, false, b, 2, false));
    CHECK(cover_map_stale(st, true, b, 2, false));
    // The contents tell the zone, the shadow map and the casters apart.
    CHECK(cover_contents(1, 1, 0) != cover_contents(2, 1, 0));
    CHECK(cover_contents(1, 1, 0) != cover_contents(1, 2, 0));
    CHECK(cover_contents(1, 1, 0) != cover_contents(1, 1, 5));
    CHECK(cover_contents(1, 2, 0) != cover_contents(2, 1, 0));
}

TEST_CASE("shadow cascades: padding widens a cascade's view round the same slice") {
    glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    auto cam = camera_at({100, 200, 30});
    auto plain = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, 2048);
    auto padded = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, 2048, {0.0f, 0.0f, 0.1f, 0.1f});
    CHECK(padded.texel_world.x == plain.texel_world.x);
    CHECK(padded.texel_world.z > plain.texel_world.z * 1.09f);
    CHECK(padded.texel_world.w > plain.texel_world.w * 1.09f);
    for (std::size_t c = 2; c < 4; ++c) // the padded ones: their slices' corners well inside
        for (const glm::vec3& p : padded.corners[c]) {
            glm::vec3 q = clip(padded.view_proj[c], p);
            CHECK(std::abs(q.x) <= 1.0f / 1.09f);
            CHECK(std::abs(q.y) <= 1.0f / 1.09f);
        }
}

namespace {

using Casters = std::array<ShadowCasters, kShadowCascades>;

const glm::vec3 kLight = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));

// A cache with the camera and light its frames are planned for.
struct Kept {
    ShadowCascadeCache cache;
    ShadowCamera cam = camera_at({100, 200, 30});
    glm::vec3 light = kLight;
    std::uint64_t contents = 1;
    std::uint32_t size = 2048;
    Casters casters{};
    float wind = 0.0f;     // calm (under kShadowStrongWind)
    float frame_dt = 0.0f; // 0: the 144 frames a second base intervals
    ShadowCascades fitted;   // the last frame's, as planned
    ShadowCascades current;  // the last frame's, as fitted

    std::uint32_t frame() {
        fitted = fit_shadow_cascades(cam, light, 1200.0f, 1500.0f, size, cache.padding(), cache.room(casters));
        current = fitted;
        return cache.plan(fitted, light, size, contents, casters, wind, frame_dt);
    }
};

Casters all_busy() {
    Casters c;
    c.fill({ShadowMotion::Busy, 0});
    return c;
}

// `v` turned by `angle` radians round an axis square to it.
glm::vec3 turned_light(const glm::vec3& v, float angle) {
    const glm::vec3 side = glm::normalize(glm::cross(v, glm::vec3(0.0f, 0.0f, 1.0f)));
    return glm::normalize(v * std::cos(angle) + side * std::sin(angle));
}

} // namespace

TEST_CASE("shadow sun step: a quarter texel of a 100 unit caster's shadow, its height over a low light held") {
    const float height = std::sin(glm::radians(44.6f));
    const glm::vec3 to_light(std::sqrt(1.0f - height * height), 0.0f, height);
    // The sun turns 0.083 degrees a second; 144 frames of it.
    const float per_frame = glm::radians(0.083f) / 144.0f;
    const std::array<float, kShadowCascades> texels{0.029f, 0.059f, 0.149f, 0.493f};
    const std::array<float, kShadowCascades> frames{5.0f, 10.0f, 26.0f, 86.0f};
    for (std::size_t c = 0; c < kShadowCascades; ++c)
        CHECK(std::abs(shadow_sun_step(texels[c], to_light) / per_frame - frames[c]) <= 1.0f);
    const glm::vec3 low(1.0f, 0.0f, 0.02f), held(1.0f, 0.0f, kShadowLowSun);
    CHECK(shadow_sun_step(0.5f, low) == shadow_sun_step(0.5f, held));
}

TEST_CASE("shadow cascade cache: a still camera and light draw nothing until a map's age, then one a frame") {
    Kept k;
    REQUIRE(k.frame() == 0xFu);
    for (std::uint32_t i = 1; i < kShadowKeepFrames; ++i) CHECK(k.frame() == 0u);
    std::uint32_t seen = 0;
    for (std::uint32_t i = 0; i < kShadowCascades; ++i) {
        const std::uint32_t draw = k.frame();
        CHECK(std::popcount(draw) == 1);
        seen |= draw;
    }
    CHECK(seen == 0xFu);
    CHECK(k.frame() == 0u);
    CHECK(k.cache.redraws().frames == kShadowKeepFrames + 5u);
    CHECK(k.cache.redraws().drawn[2][static_cast<std::size_t>(ShadowRedraw::Age)] == 1u);
}

TEST_CASE("shadow cascade cache: a slow light draws each cascade at its own pace, never two in one frame") {
    Kept k;
    REQUIRE(k.frame() == 0xFu);
    constexpr float kPerFrame = 1.0e-5f;
    std::array<std::uint32_t, kShadowCascades> last{};
    std::array<int, kShadowCascades> drawn{};
    for (std::uint32_t frame = 1; frame <= 900; ++frame) {
        k.light = turned_light(kLight, kPerFrame * static_cast<float>(frame));
        const std::uint32_t draw = k.frame();
        CHECK(std::popcount(draw) <= 1);
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
            if (!(draw & (1u << c))) continue;
            const float gap = static_cast<float>(frame - last[c]);
            INFO("cascade " << c << " frame " << frame);
            if (c == kShadowCascades - 1) {
                // The farthest: its interval, however little the light turned. Its first turn comes by the frame count.
                if (last[c] != 0) CHECK(frame - last[c] == kShadowCascadeInterval[c]);
            } else {
                const float pace = shadow_sun_step(k.fitted.texel_world[static_cast<int>(c)], k.light) / kPerFrame;
                CHECK(gap >= std::min(pace, static_cast<float>(kShadowKeepFrames)) - 2.0f);
                CHECK(gap <= std::min(pace, static_cast<float>(kShadowKeepFrames)) + 6.0f);
            }
            last[c] = frame;
            ++drawn[c];
        }
    }
    CHECK(drawn[0] > drawn[1]);
    CHECK(drawn[1] > drawn[2]);
    CHECK(drawn[3] >= 224); // every fourth frame
    // A jump of a degree: all at once.
    k.light = turned_light(k.light, glm::radians(1.0f));
    CHECK(k.frame() == 0xFu);
}

TEST_CASE("shadow cascade cache: a busy cascade keeps the intervals, the far ones on different frames") {
    Kept k;
    k.casters = all_busy();
    REQUIRE(k.frame() == 0xFu); // nothing kept yet
    const ShadowCascades first = k.fitted;
    std::array<int, 4> drawn{};
    for (int frame = 1; frame <= 8; ++frame) {
        const std::uint32_t draw = k.frame();
        CHECK((draw & 3u) == 3u);      // the near cascades every frame
        CHECK((draw & 0xCu) != 0xCu);  // never both far ones in one frame
        for (std::uint32_t c = 0; c < 4; ++c) drawn[c] += static_cast<int>((draw >> c) & 1u);
        // A kept cascade has the view its map was drawn with.
        for (std::size_t c = 2; c < 4; ++c)
            if (!(draw & (1u << c))) CHECK(k.fitted.view_proj[c] == first.view_proj[c]);
    }
    CHECK(drawn[0] == 8);
    CHECK(drawn[1] == 8);
    CHECK(drawn[2] == 4);
    CHECK(drawn[3] == 2);
    // What moved in them has left or settled: each is drawn once more, then kept.
    k.casters = {};
    CHECK(k.frame() == 0xFu);
    CHECK(k.frame() == 0u);
    // And busy again, one of them.
    k.casters[1].motion = ShadowMotion::Busy;
    CHECK(k.frame() == 2u);
    CHECK(k.frame() == 2u);
}

TEST_CASE("shadow cascade cache: a swaying cascade draws at its list's intervals, the far ones never together") {
    // Calm air: 2, 4, 8 and 16 frames apart, cascades 2 and 3 at their offsets never in one frame.
    Kept calm;
    calm.wind = 0.3f;
    calm.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(calm.frame() == 0xFu);
    std::array<std::uint32_t, kShadowCascades> last{}, count{};
    int most = 0;
    for (std::uint32_t frame = 1; frame <= 48; ++frame) {
        const std::uint32_t draw = calm.frame();
        CHECK((draw & 0xCu) != 0xCu);
        most = std::max(most, static_cast<int>(std::popcount(draw)));
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (draw & (1u << c)) {
                if (last[c]) CHECK(frame - last[c] == kShadowSwayInterval[c]);
                else CHECK(frame == kShadowSwayInterval[c] - c);
                last[c] = frame;
                ++count[c];
            }
    }
    CHECK(most <= 2);
    CHECK(count == std::array<std::uint32_t, kShadowCascades>{24, 12, 6, 3});
    // A storm is 1, 2, 4 and 8 frames apart.
    Kept storm;
    storm.wind = 1.0f;
    storm.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(storm.frame() == 0xFu);
    last.fill(0);
    count.fill(0);
    for (std::uint32_t frame = 1; frame <= 48; ++frame) {
        const std::uint32_t draw = storm.frame();
        CHECK((draw & 0xCu) != 0xCu);
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (draw & (1u << c)) {
                if (last[c]) CHECK(frame - last[c] == kShadowStormInterval[c]);
                else CHECK(frame == kShadowStormInterval[c] - c);
                last[c] = frame;
                ++count[c];
            }
    }
    CHECK(count == std::array<std::uint32_t, kShadowCascades>{48, 24, 12, 6});
    // Busy keeps today's pace, through a storm too.
    Kept busy;
    busy.wind = 1.0f;
    busy.casters = all_busy();
    REQUIRE(busy.frame() == 0xFu);
    last.fill(0);
    count.fill(0);
    for (std::uint32_t frame = 1; frame <= 16; ++frame) {
        const std::uint32_t draw = busy.frame();
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (draw & (1u << c)) {
                if (last[c]) CHECK(frame - last[c] == kShadowCascadeInterval[c]);
                last[c] = frame;
                ++count[c];
            }
    }
    CHECK(count == std::array<std::uint32_t, kShadowCascades>{16, 16, 8, 4});
}

TEST_CASE("shadow cascade cache: a swaying cascade keeps the seconds per step at 144, 60 and 30 fps") {
    struct Case {
        float frame_dt;
        float wind;
        std::array<std::uint32_t, kShadowCascades> interval;
    };
    const std::array<Case, 8> cases{{
        {1.0f / 144.0f, 0.3f, {2, 4, 8, 16}},
        {1.0f / 60.0f, 0.3f, {1, 2, 3, 7}},
        {1.0f / 30.0f, 0.3f, {1, 1, 2, 3}},
        {1.0f / 144.0f, 1.0f, {1, 2, 4, 8}},
        {1.0f / 60.0f, 1.0f, {1, 1, 2, 3}},
        {1.0f / 30.0f, 1.0f, {1, 1, 1, 2}},
        {0.0f, 0.3f, {2, 4, 8, 16}},
        {0.0069444f, 0.7f, {1, 2, 4, 8}},
    }};
    for (const Case& k : cases) {
        Kept kept;
        kept.wind = k.wind;
        kept.frame_dt = k.frame_dt;
        kept.casters.fill({ShadowMotion::Sway, 0});
        REQUIRE(kept.frame() == 0xFu);
        std::array<std::uint32_t, kShadowCascades> last{};
        int gaps = 0;
        for (std::uint32_t frame = 1; frame <= 80; ++frame) {
            const std::uint32_t draw = kept.frame();
            // Cascades 2 and 3 never share a turn frame while cascade 2's interval lets it wait one.
            if (k.interval[2] > 1) CHECK((draw & 0xCu) != 0xCu);
            for (std::uint32_t c = 0; c < kShadowCascades; ++c)
                if (draw & (1u << c)) {
                    if (last[c]) {
                        // Cascade 2 waits a frame on the rare frames where the scaled far turns meet: its gap may then
                        // be one over and the next one under its interval.
                        const int gap = static_cast<int>(frame - last[c]);
                        const int want = static_cast<int>(k.interval[c]);
                        if (c == 2 && k.interval[2] > 1 && gap != want) CHECK(std::abs(gap - want) == 1);
                        else CHECK(gap == want);
                        ++gaps;
                    }
                    last[c] = frame;
                }
        }
        CHECK(gaps >= 70);
    }
    // A one second hitch passes through the average and back: every step stays between one and the list's value.
    Kept kept;
    kept.wind = 0.3f;
    kept.frame_dt = 1.0f / 144.0f;
    kept.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(kept.frame() == 0xFu);
    std::array<std::uint32_t, kShadowCascades> last{};
    for (std::uint32_t frame = 1; frame <= 400; ++frame) {
        kept.frame_dt = frame == 50 ? 1.0f : 1.0f / 144.0f;
        const std::uint32_t draw = kept.frame();
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (draw & (1u << c)) {
                if (last[c]) {
                    CHECK(frame - last[c] >= 1u);
                    CHECK(frame - last[c] <= kShadowSwayInterval[c]);
                    if (frame > 380) CHECK(frame - last[c] == kShadowSwayInterval[c]);
                }
                last[c] = frame;
            }
    }
}

TEST_CASE("shadow cascade cache: swaying and the sun step due in one frame draw it once") {
    // The sun step alone draws cascade 0 when it was kept without motion.
    Kept kept;
    REQUIRE(kept.frame() == 0xFu);
    CHECK(kept.frame() == 0u);
    const float step = shadow_sun_step(kept.fitted.texel_world[0], kept.light);
    kept.light = turned_light(kept.light, 2.0f * step);
    CHECK((kept.frame() & 1u) == 1u);
    CHECK(kept.cache.redraws().drawn[0][static_cast<std::size_t>(ShadowRedraw::Sun)] == 1u);
    // Swaying and the sun step both due on cascade 0's turn: one drawing, one redraw counted.
    Kept sway;
    sway.wind = 0.3f;
    sway.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(sway.frame() == 0xFu);
    CHECK(sway.frame() == 0u); // frame 1: no cascade due
    sway.light = turned_light(sway.light, 2.0f * shadow_sun_step(sway.fitted.texel_world[0], sway.light));
    const std::uint32_t draw = sway.frame(); // frame 2: cascade 0's sway turn and its sun step
    CHECK((draw & 1u) == 1u);
    std::uint64_t total = 0;
    for (const std::uint64_t n : sway.cache.redraws().drawn[0]) total += n;
    CHECK(total == 2u); // the first drawing and this one
    // A swaying cascade also keeps the sun's step between its turns.
    Kept between;
    between.wind = 0.3f;
    between.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(between.frame() == 0xFu);
    between.light = turned_light(between.light, 2.0f * shadow_sun_step(between.fitted.texel_world[0], between.light));
    CHECK(between.frame() == 1u); // frame 1: no sway turn, cascade 0 drawn for its sun step
    CHECK(between.cache.redraws().drawn[0][static_cast<std::size_t>(ShadowRedraw::Sun)] == 1u);
}

TEST_CASE("shadow cascade cache: a cascade that stops swaying keeps its map until something is due") {
    Kept kept;
    kept.wind = 0.3f;
    kept.casters.fill({ShadowMotion::Sway, 0});
    REQUIRE(kept.frame() == 0xFu);
    kept.casters.fill({ShadowMotion::None, 0});
    CHECK(kept.frame() == 0u);
    CHECK(kept.frame() == 0u); // cascade 0's sway turn, passed over
    const float step = shadow_sun_step(kept.fitted.texel_world[0], kept.light);
    kept.light = turned_light(kept.light, 2.0f * step);
    CHECK((kept.frame() & 1u) == 1u);
}

TEST_CASE("shadow movers: swaying plants keep today's pace for characters over the slower world") {
    constexpr std::uint32_t kSize = 1024;
    std::array<std::vector<ShadowRect>, kShadowCascades> rects;
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) rects[c].push_back({16 * c, 0, 16, 16});
    ShadowMovers movers;
    ShadowMoverPlan plan;
    std::array<int, kShadowCascades> worlds{}, movers_passes{}, wholes{};
    for (std::uint32_t frame = 0; frame < 48; ++frame) {
        std::uint32_t draw = 0;
        if (frame == 0) draw = 0xFu;
        else
            for (std::uint32_t c = 0; c < kShadowCascades; ++c)
                if ((frame + c) % kShadowSwayInterval[c] == 0) draw |= 1u << c;
        movers.plan(draw, {}, rects, kSize, plan);
        for (const ShadowPass& pass : plan.passes) {
            if (pass.kind == ShadowPassKind::Whole) ++wholes[pass.layer];
            else if (pass.kind == ShadowPassKind::World) ++worlds[pass.layer];
            else ++movers_passes[pass.layer];
        }
    }
    CHECK(wholes == std::array<int, kShadowCascades>{});
    CHECK(worlds == std::array<int, kShadowCascades>{24, 13, 7, 4});
    CHECK(movers_passes == std::array<int, kShadowCascades>{48, 48, 24, 13});
}

TEST_CASE("shadow cascade cache: what stands in a cascade changes: that cascade alone") {
    Kept k;
    REQUIRE(k.frame() == 0xFu);
    CHECK(k.frame() == 0u);
    k.casters[2].still = 7;
    CHECK(k.frame() == 4u);
    CHECK(k.frame() == 0u);
    CHECK(k.cache.redraws().drawn[2][static_cast<std::size_t>(ShadowRedraw::Casters)] == 1u);
    // What the new view holds, noted after the drawing: something moving there has it drawn once more when gone.
    k.cache.note_drawn(3, {ShadowMotion::Busy, 0});
    CHECK(k.frame() == 8u);
    CHECK(k.frame() == 0u);
}

TEST_CASE("shadow settle: busy for a while from a change; a new view is no change") {
    ShadowSettle s;
    s.redrawn(5);
    CHECK_FALSE(s.step(5));
    CHECK(s.step(6));
    for (std::uint32_t i = 1; i < kShadowSettleFrames; ++i) CHECK(s.step(6));
    CHECK_FALSE(s.step(6));
    s.redrawn(9);
    CHECK_FALSE(s.step(9));
}

TEST_CASE("shadow cascade cache: drawn early when the kept map no longer covers the view") {
    Kept k;
    REQUIRE(k.frame() == 0xFu);
    const ShadowCascades first = k.fitted;
    // A small step: still covered, the near cascades' by their room.
    k.cam.position += glm::vec3(0.5f, 0.25f, 0.0f);
    CHECK(k.frame() == 0u);
    for (std::size_t c = 0; c < kShadowCascades; ++c) {
        CHECK(k.fitted.scissor[c] == first.scissor[c]);
        CHECK(k.fitted.view_proj[c] == first.view_proj[c]);
    }
    // Turned further than the scissors' room.
    k.cam.forward = -k.cam.forward;
    k.cam.right = -k.cam.right;
    CHECK(k.frame() == 0xFu);
    // Another zone or shadow map, another map size, a frame without shadows.
    k.contents = 2;
    CHECK(k.frame() == 0xFu);
    k.size = 1024;
    CHECK(k.frame() == 0xFu);
    k.cache.invalidate();
    CHECK(k.frame() == 0xFu);
    // Switched off: all four every frame, without room or padding.
    k.cache.set_enabled(false);
    CHECK(k.cache.padding()[3] == 0.0f);
    for (float r : k.cache.room({})) CHECK(r == 0.0f);
    CHECK(k.frame() == 0xFu);
    CHECK(k.frame() == 0xFu);
}

TEST_CASE("shadow cascade cache: room in the scissor of the cascades without padding while they are not busy") {
    ShadowCascadeCache cache;
    Casters casters{};
    casters[0].motion = ShadowMotion::Busy;
    const auto room = cache.room(casters);
    CHECK(room[0] == 0.0f);
    CHECK(room[1] == kShadowKeepRoom);
    CHECK(room[2] == 0.0f);
    CHECK(room[3] == 0.0f);
    const auto cam = camera_at({100, 200, 30});
    const auto plain = fit_shadow_cascades(cam, kLight, 1200.0f, 1500.0f, 2048);
    const auto roomy = fit_shadow_cascades(cam, kLight, 1200.0f, 1500.0f, 2048, {}, room);
    CHECK(roomy.view_proj[1] == plain.view_proj[1]); // the texels stay as they are
    CHECK(roomy.texel_world == plain.texel_world);
    CHECK(roomy.scissor[0] == plain.scissor[0]);
    CHECK(roomy.scissor[1].width > plain.scissor[1].width);
    CHECK(roomy.scissor[1].height > plain.scissor[1].height);
    casters[0].motion = ShadowMotion::Sway;
    CHECK(cache.room(casters)[0] == kShadowKeepRoom);
}

TEST_CASE("shadow cascade cache: turning and walking, the view in use holds what the camera reads") {
    Kept k;
    int kept = 0;
    for (int frame = 0; frame < 300; ++frame) {
        const float yaw = 0.011f * static_cast<float>(frame); // about 90 degrees a second
        k.cam.forward = glm::vec3(std::cos(yaw), std::sin(yaw), 0.0f);
        k.cam.right = glm::vec3(std::sin(yaw), -std::cos(yaw), 0.0f);
        k.cam.position += k.cam.forward * 0.3f;
        const std::uint32_t draw = k.frame();
        kept += static_cast<int>(kShadowCascades) - std::popcount(draw);
        for (std::size_t c = 0; c < kShadowCascades; ++c) {
            INFO("cascade " << c << " frame " << frame);
            // A kept map short of its scissor's edge by what the shaders read round a point.
            const float margin = (draw & (1u << c)) ? 0.0f : kShadowReadMargin;
            CHECK(shadow_rect_holds(k.fitted.scissor[c], k.fitted.view_proj[c], k.current.reach[c], margin, k.size));
        }
    }
    CHECK(kept > 300); // more than one cascade a frame kept, on the whole
}

namespace {

// A point inside cascade `c`'s slice of `cam`'s view: `fx`, `fy` across it (-1..1), `fd` along it (0..1).
glm::vec3 slice_point(const ShadowCamera& cam, const ShadowCascades& s, std::size_t c, float fx, float fy, float fd) {
    const float near = c == 0 ? cam.near_plane : s.splits[static_cast<int>(c) - 1];
    const float d = near + (s.splits[static_cast<int>(c)] - near) * fd;
    const glm::vec2 j = cam.jitter_ndc;
    return cam.position + cam.forward * d + cam.right * ((fx - j.x) * d * cam.tan_half_x) +
           cam.up * ((fy - j.y) * d * cam.tan_half_y);
}

// Whether texel (x, y) of a cascade lies inside its scissor.
bool in_rect(const ShadowRect& r, float x, float y) {
    return x >= static_cast<float>(r.x) && y >= static_cast<float>(r.y) &&
           x < static_cast<float>(r.x + r.width) && y < static_cast<float>(r.y + r.height);
}

} // namespace

TEST_CASE("shadow cascades: each scissor holds every texel the view can read, and leaves the rest out") {
    const glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    auto cam = camera_at({100, 200, 30});
    cam.jitter_ndc = {0.004f, -0.003f};
    constexpr std::uint32_t kSize = 2048;
    const auto s = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, kSize);
    constexpr int kSteps = 6;
    for (std::size_t c = 0; c < kShadowCascades; ++c) {
        const ShadowRect& r = s.scissor[c];
        INFO("cascade " << c);
        CHECK(r.x + r.width <= kSize);
        CHECK(r.y + r.height <= kSize);
        // The view does not reach the whole map: the slice inside its bounding sphere's square.
        CHECK(std::uint64_t{r.width} * r.height < std::uint64_t{kSize} * kSize);
        CHECK(shadow_rect_holds(r, s.view_proj[c], s.reach[c], kShadowReadMargin, kSize));
        for (int k = 0; k < (kSteps + 1) * (kSteps + 1) * (kSteps + 1); ++k) {
            const float t = 1.0f / static_cast<float>(kSteps);
            const float fx = -1.0f + 2.0f * t * static_cast<float>(k % (kSteps + 1));
            const float fy = -1.0f + 2.0f * t * static_cast<float>((k / (kSteps + 1)) % (kSteps + 1));
            const float fd = t * static_cast<float>(k / ((kSteps + 1) * (kSteps + 1)) % (kSteps + 1));
            const glm::vec3 q = clip(s.view_proj[c], slice_point(cam, s, c, fx, fy, fd));
            const float x = (q.x * 0.5f + 0.5f) * static_cast<float>(kSize);
            const float y = (q.y * 0.5f + 0.5f) * static_cast<float>(kSize);
            // The point and the farthest texel the shaders read round it (kShadowReadMargin).
            CHECK(in_rect(r, x - kShadowReadMargin, y - kShadowReadMargin));
            CHECK(in_rect(r, x + kShadowReadMargin, y + kShadowReadMargin));
        }
    }
    // The first cascade holds the air from the camera on (zone.frag scattered_sun).
    const glm::vec3 eye = clip(s.view_proj[0], cam.position + cam.forward * 0.25f);
    CHECK(in_rect(s.scissor[0], (eye.x * 0.5f + 0.5f) * kSize, (eye.y * 0.5f + 0.5f) * kSize));
}

TEST_CASE("shadow cascades: a kept cascade's scissor has its padding's room to move") {
    const glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    const auto cam = camera_at({100, 200, 30});
    constexpr std::uint32_t kSize = 2048;
    const std::array<float, kShadowCascades> padding{0.0f, 0.0f, 0.1f, 0.1f};
    const auto plain = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, kSize);
    const auto padded = fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, kSize, padding);
    CHECK(padded.scissor[0] == plain.scissor[0]);
    // The room: the padding's share of the view, from the slice's rectangle on each side.
    const float room = static_cast<float>(kSize) * 0.1f / (2.0f * 1.1f);
    for (std::size_t c = 2; c < kShadowCascades; ++c) {
        const ShadowRect& r = padded.scissor[c];
        const ShadowRect inner = shadow_rect(padded.view_proj[c], padded.reach[c], kShadowReadMargin, kSize);
        CHECK(static_cast<float>(inner.x - r.x) >= room - 1.0f);
        CHECK(static_cast<float>(r.x + r.width - inner.x - inner.width) >= room - 1.0f);
        CHECK(static_cast<float>(r.width) < static_cast<float>(kSize));
    }
}

// The read margin's numbers are the shaders' (shaders/lighting.glsl shadow_visibility): the normal offset and the soft
// edge's widest filter step.
TEST_CASE("shadow cascades: the scissor's read margin follows the shaders") {
    std::ifstream in(HAILSTONE_SOURCE_DIR "/shaders/lighting.glsl", std::ios::binary);
    REQUIRE(in);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(kShadowNormalOffsetTexels == 1.5f);
    CHECK(text.find("n * (texel[c] * 1.5)") != std::string::npos);
    CHECK(kShadowSoftEdgeMax == 2.3f);
    CHECK(text.find("0.72, 2.3)") != std::string::npos);
    CHECK(kShadowReadMargin == doctest::Approx(kShadowNormalOffsetTexels + kShadowSoftEdgeMax + kShadowBilinearReach));
}

// display.shadow_keep is switched in the game (the Options window): ClientApp reads it from the scene options each
// frame (ShadowCascadeCache::set_enabled), so it applies at once.
TEST_CASE("shadow cascades: both UI packs' Options windows offer keeping the sun's shadows") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"shadow_keep\"") != std::string::npos);
    }
}

TEST_CASE("shadow rect view: the whole map leaves the view as it is, a rectangle's corners land on clip's") {
    constexpr std::uint32_t kSize = 2048;
    const auto s = fit_shadow_cascades(camera_at({100, 200, 30}), glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f)),
                                       1200.0f, 1500.0f, kSize);
    for (std::size_t c = 0; c < kShadowCascades; ++c) {
        CHECK(shadow_rect_view(s.view_proj[c], ShadowRect{}, kSize) == s.view_proj[c]);
        CHECK(shadow_rect_view(s.view_proj[c], ShadowRect{0, 0, kSize, kSize}, kSize) == s.view_proj[c]);
    }
    // The rectangle grown by a texel: texels 99 to 401 across and 199 to 601 down.
    const glm::mat4 crop = shadow_rect_view(glm::mat4(1.0f), ShadowRect{100, 200, 300, 400}, kSize);
    const auto ndc = [](float texel) { return 2.0f * texel / static_cast<float>(kSize) - 1.0f; };
    const glm::vec3 low = clip(crop, {ndc(99), ndc(199), 0.5f});
    const glm::vec3 high = clip(crop, {ndc(401), ndc(601), 0.5f});
    CHECK(low.x == doctest::Approx(-1.0f));
    CHECK(low.y == doctest::Approx(-1.0f));
    CHECK(high.x == doctest::Approx(1.0f));
    CHECK(high.y == doctest::Approx(1.0f));
    CHECK(low.z == 0.5f);
}

TEST_CASE("shadow rect view: a box with a corner in the scissor is never culled") {
    auto cam = camera_at({100, 200, 30});
    cam.jitter_ndc = {0.004f, -0.003f};
    constexpr std::uint32_t kSize = 2048;
    const auto s = fit_shadow_cascades(cam, glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f)), 1200.0f, 1500.0f, kSize);
    std::mt19937 rng(11);
    // Not a std distribution: those give other points with another standard library.
    const auto between = [&rng](float low, float high) {
        return low + (high - low) * (static_cast<float>(rng()) / static_cast<float>(std::mt19937::max()));
    };
    for (std::size_t c = 0; c < kShadowCascades; ++c) {
        INFO("cascade " << c);
        const ShadowRect& r = s.scissor[c];
        const Frustum frustum = frustum_from(shadow_rect_view(s.view_proj[c], r, kSize));
        const glm::mat4 back = glm::inverse(s.view_proj[c]);
        int inside = 0;
        for (int i = 0; i < 200; ++i) {
            const glm::vec3 at = clip(back, {between(-1.2f, 1.2f), between(-1.2f, 1.2f), between(0.05f, 0.95f)});
            const Box box{at - 1.0f, at + 1.0f};
            bool touches = false;
            for (int k = 0; k < 8; ++k) {
                const glm::vec3 corner((k & 1) ? box.max.x : box.min.x, (k & 2) ? box.max.y : box.min.y,
                                       (k & 4) ? box.max.z : box.min.z);
                const glm::vec3 q = clip(s.view_proj[c], corner);
                touches |= in_rect(r, (q.x * 0.5f + 0.5f) * kSize, (q.y * 0.5f + 0.5f) * kSize);
            }
            if (!touches) continue;
            ++inside;
            CHECK(box_in_frustum(frustum, box));
        }
        CHECK(inside > 0);
    }
}

TEST_CASE("shadow rect view: casters beside the rectangle are dropped, those towards the light above it kept") {
    constexpr std::uint32_t kSize = 2048;
    const auto s = fit_shadow_cascades(camera_at({100, 200, 30}), glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f)),
                                       1200.0f, 1500.0f, kSize);
    const ShadowRect r{512, 512, 256, 256};
    const Frustum whole = frustum_from(s.view_proj[2]);
    const Frustum frustum = frustum_from(shadow_rect_view(s.view_proj[2], r, kSize));
    const glm::mat4 back = glm::inverse(s.view_proj[2]);
    const auto box_at = [&](float x, float y, float z) {
        const glm::vec3 at = clip(back, {2.0f * x / kSize - 1.0f, 2.0f * y / kSize - 1.0f, z});
        return Box{at - 0.1f, at + 0.1f};
    };
    CHECK(box_in_frustum(whole, box_at(1500, 640, 0.5f)));
    CHECK_FALSE(box_in_frustum(frustum, box_at(1500, 640, 0.5f)));
    CHECK(box_in_frustum(frustum, box_at(640, 640, 0.01f)));
}

TEST_CASE("shadow rect view: odd rectangles give finite views") {
    constexpr std::uint32_t kSize = 2048;
    constexpr auto kHuge = std::numeric_limits<std::uint32_t>::max();
    for (const ShadowRect& r : {ShadowRect{}, ShadowRect{2000, 2000, 500, 500}, ShadowRect{kHuge, kHuge, kHuge, kHuge},
                                ShadowRect{0, 0, 0, 0}, ShadowRect{kSize, kSize, 0, 0}}) {
        const glm::mat4 m = shadow_rect_view(glm::mat4(1.0f), r, kSize);
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k) CHECK(std::isfinite(m[c][k]));
        CHECK(m[0][0] >= 1.0f);
    }
    CHECK(shadow_rect_view(glm::mat4(1.0f), ShadowRect{}, 0) == glm::mat4(1.0f));
}

namespace {

bool holds(const ShadowRect& r, float x, float y) {
    return x >= static_cast<float>(r.x) && y >= static_cast<float>(r.y) && x < static_cast<float>(r.x + r.width) &&
           y < static_cast<float>(r.y + r.height);
}

bool overlap(const ShadowRect& a, const ShadowRect& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

} // namespace

TEST_CASE("shadow touch rect: holds a sphere's outline, on the grid, inside the scissor") {
    constexpr std::uint32_t kSize = 2048;
    const ShadowCascades cascades =
        fit_shadow_cascades(ShadowCamera{}, glm::normalize(glm::vec3(0.4f, 0.3f, 0.8f)), 1200.0f, 2000.0f, kSize);
    const glm::mat4& vp = cascades.view_proj[1];
    const glm::mat4 back = glm::inverse(vp);
    const ShadowRect whole;
    for (int i = 0; i < 100; ++i) {
        // A centre at a fixed scatter of places in the middle of the map, and a radius.
        const glm::vec4 at = back * glm::vec4(static_cast<float>((i * 37) % 100) / 80.0f - 0.6f,
                                              static_cast<float>((i * 61) % 100) / 80.0f - 0.6f, 0.5f, 1.0f);
        const glm::vec3 center = glm::vec3(at) / at.w;
        const float radius = 0.5f + static_cast<float>(i % 13);
        const ShadowRect r = shadow_touch_rect(vp, center, radius, whole, kSize);
        REQUIRE(r.width > 0);
        CHECK(r.x % kShadowTouchGrid == 0);
        CHECK(r.y % kShadowTouchGrid == 0);
        CHECK(r.width % kShadowTouchGrid == 0);
        CHECK(r.height % kShadowTouchGrid == 0);
        for (int a = -3; a <= 3; ++a)
            for (int b = -3; b <= 3; ++b)
                for (int c = -3; c <= 3; ++c) {
                    if (!a && !b && !c) continue;
                    const glm::vec3 p = center + glm::normalize(glm::vec3(static_cast<float>(a), static_cast<float>(b),
                                                                          static_cast<float>(c))) *
                                                     radius;
                    const glm::vec4 q = vp * glm::vec4(p, 1.0f);
                    CHECK(holds(r, (q.x * 0.5f + 0.5f) * kSize, (q.y * 0.5f + 0.5f) * kSize));
                }
        const ShadowRect scissor{r.x + 8, r.y + 8, 20, 20};
        const ShadowRect cut = shadow_touch_rect(vp, center, radius, scissor, kSize);
        CHECK(cut.x >= scissor.x);
        CHECK(cut.y >= scissor.y);
        CHECK(cut.x + cut.width <= scissor.x + scissor.width);
        CHECK(cut.y + cut.height <= scissor.y + scissor.height);
        const ShadowRect none = shadow_touch_rect(vp, center, radius, {r.x + r.width, r.y, 64, 64}, kSize);
        CHECK(none.width * none.height == 0);
    }
}

TEST_CASE("shadow saves: in their quarter, apart; none when too much or too large") {
    constexpr std::uint32_t kSize = 2048;
    std::vector<ShadowRect> rects;
    for (std::uint32_t i = 0; i < 60; ++i) rects.push_back({i * 16, i * 8, 32 + (i % 4) * 16, 48 + (i % 3) * 16});
    rects.push_back({0, 0, 0, 0});
    rects.push_back(rects[7]); // twice: saved once
    for (std::uint32_t c = 0; c < kShadowCascades; ++c) {
        const auto saves = place_shadow_saves(c, rects, kSize);
        REQUIRE(saves);
        CHECK(saves->size() <= 60);
        const ShadowRect quarter{(c & 1u) * kSize / 2, (c >> 1) * kSize / 2, kSize / 2, kSize / 2};
        for (std::size_t i = 0; i < saves->size(); ++i) {
            const ShadowSave& s = (*saves)[i];
            const ShadowRect place{s.x, s.y, s.rect.width, s.rect.height};
            CHECK(s.x >= quarter.x);
            CHECK(s.y >= quarter.y);
            CHECK(s.x + s.rect.width <= quarter.x + quarter.width);
            CHECK(s.y + s.rect.height <= quarter.y + quarter.height);
            for (std::size_t j = 0; j < i; ++j)
                CHECK_FALSE(overlap(place, {(*saves)[j].x, (*saves)[j].y, (*saves)[j].rect.width,
                                            (*saves)[j].rect.height}));
        }
    }
    CHECK(place_shadow_saves(0, {}, kSize)->empty());
    CHECK_FALSE(place_shadow_saves(0, std::vector<ShadowRect>{{0, 0, kSize / 2 + 16, 16}}, kSize));
    std::vector<ShadowRect> many;
    for (std::uint32_t i = 0; i < 70; ++i) many.push_back({(i % 16) * 128, (i / 16) * 128, 128, 128});
    CHECK_FALSE(place_shadow_saves(0, many, kSize)); // over a sixteenth of the map
}

// A cell per texel of one row of a small map: what each layer holds, run through a plan's copies and passes.
TEST_CASE("shadow movers: after every frame the map is the world and this frame's characters") {
    constexpr std::uint32_t kSize = 1024;
    constexpr std::uint32_t kCells = 40; // rectangles of 16 x 16 along the top row
    struct Cell {
        int world = 0;
        bool mover = false;
    };
    std::array<std::array<Cell, kCells>, kShadowCascades> map{};
    std::array<std::array<Cell, 64 * 64>, 1> under{};
    const auto rect = [](std::uint32_t i) { return ShadowRect{i * 16, 0, 16, 16}; };
    const auto place = [](std::uint32_t x, std::uint32_t y) { return (y / 16) * 64 + x / 16; };

    ShadowMovers movers;
    ShadowMoverPlan plan;
    int world = 0;
    // Per cascade, what it must show: the world of its last clearing pass, the characters of its last one with any.
    std::array<int, kShadowCascades> drawn_world{};
    std::array<std::vector<std::uint32_t>, kShadowCascades> drawn_who;
    for (std::uint32_t frame = 0; frame < 40; ++frame) {
        std::vector<std::uint32_t> who{3};                        // one that stands
        if (frame >= 5 && frame < 25) who.push_back(8 + frame / 2); // one that walks, then leaves
        const bool crowd = frame >= 28 && frame < 31;             // too many to place
        std::array<std::vector<ShadowRect>, kShadowCascades> rects;
        for (auto& list : rects) {
            for (std::uint32_t i : who) list.push_back(rect(i));
            if (crowd) list.push_back({0, 0, kSize, kSize});
        }
        std::array<bool, kShadowCascades> busy{};
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) busy[c] = movers.hold(c, rects[c], kSize);
        const std::uint32_t draw = frame == 0 ? 0xFu : frame % 7 == 0 ? 1u << (frame % 4) : 0u;
        if (draw) ++world;
        movers.plan(draw, busy, rects, kSize, plan);

        const auto copy = [&](const std::vector<ShadowCopy>& copies) {
            for (const ShadowCopy& s : copies) {
                if (s.to == kUnderLayer) under[0][place(s.x, s.y)] = map[s.from][s.rect.x / 16];
                else map[s.to][s.x / 16] = under[0][place(s.rect.x, s.rect.y)];
            }
        };
        // On a cascade's turn the characters in it are this frame's: none left over, though no pass may be drawn.
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            if (!busy[c] && !crowd && (frame + c) % kShadowCascadeInterval[c] == 0) drawn_who[c] = who;
        copy(plan.restore);
        for (std::size_t i = 0; i <= plan.passes.size(); ++i) {
            if (i == plan.first_movers) copy(plan.save);
            if (i == plan.passes.size()) break;
            const ShadowPass pass = plan.passes[i];
            if (pass.kind != ShadowPassKind::Movers)
                for (Cell& cell : map[pass.layer]) cell = {world, false};
            if (pass.kind != ShadowPassKind::World)
                for (std::uint32_t m : who) map[pass.layer][m].mover = true;
            if (pass.kind != ShadowPassKind::Movers) drawn_world[pass.layer] = world;
            drawn_who[pass.layer] = pass.kind == ShadowPassKind::World ? std::vector<std::uint32_t>{} : who;
        }
        for (std::uint32_t c = 0; c < kShadowCascades; ++c)
            for (std::uint32_t i = 0; i < kCells; ++i) {
                CHECK(map[c][i].world == drawn_world[c]);
                CHECK(map[c][i].mover ==
                      (std::find(drawn_who[c].begin(), drawn_who[c].end(), i) != drawn_who[c].end()));
            }
    }
    // The crowd left at frame 31; its hold ends kShadowMoverHold frames on.
    std::array<std::vector<ShadowRect>, kShadowCascades> none;
    std::array<bool, kShadowCascades> busy{};
    for (std::uint32_t i = 0; i < kShadowMoverHold + 4; ++i) {
        for (std::uint32_t c = 0; c < kShadowCascades; ++c) busy[c] = movers.hold(c, none[c], kSize);
        movers.plan(0, busy, none, kSize, plan);
        const auto copy = [&](const std::vector<ShadowCopy>& copies) {
            for (const ShadowCopy& s : copies)
                if (s.to != kUnderLayer) map[s.to][s.x / 16] = under[0][place(s.rect.x, s.rect.y)];
        };
        copy(plan.restore);
        for (const ShadowPass& pass : plan.passes)
            if (pass.kind != ShadowPassKind::Movers)
                for (Cell& cell : map[pass.layer]) cell = {world, false};
    }
    for (const auto& cascade : map)
        for (const Cell& cell : cascade) CHECK_FALSE(cell.mover);
    // Drawn again instead of put back: the same character passes, no copy back.
    ShadowMovers redraw;
    redraw.set_redraw_worlds(true);
    std::array<std::vector<ShadowRect>, kShadowCascades> one;
    one.fill({rect(3)});
    for (int i = 0; i < 6; ++i) {
        redraw.plan(i ? 0u : 0xFu, {}, one, kSize, plan);
        CHECK(plan.restore.empty());
        for (const ShadowPass& pass : plan.passes) CHECK(pass.kind != ShadowPassKind::Whole);
    }
    // Nothing to do once they have all gone.
    movers.plan(0, {}, none, kSize, plan);
    CHECK(plan.passes.empty());
    CHECK(plan.restore.empty());
    CHECK(plan.save.empty());
}
