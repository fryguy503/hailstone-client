// render/shadows.h: the cascades' splits, coverage and texel snapping.
#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <string>

#include "render/cover_map.h"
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

TEST_CASE("shadow cascade cache: the far cascades drawn every few frames, on different frames") {
    glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    auto cam = camera_at({100, 200, 30});
    ShadowCascadeCache cache;
    auto fit = [&] { return fit_shadow_cascades(cam, to_light, 1200.0f, 1500.0f, 2048, cache.padding()); };
    auto first = fit();
    CHECK(cache.plan(first, to_light, 2048, 1) == 0xFu); // nothing kept yet
    std::array<int, 4> drawn{};
    for (int frame = 1; frame <= 8; ++frame) {
        auto s = fit();
        const std::uint32_t draw = cache.plan(s, to_light, 2048, 1);
        CHECK((draw & 3u) == 3u);                    // the near cascades every frame
        CHECK((draw & 0xCu) != 0xCu);                // never both far ones in one frame
        for (int c = 0; c < 4; ++c) drawn[static_cast<std::size_t>(c)] += (draw >> c) & 1u;
        // A kept cascade has the view its map was drawn with.
        for (std::size_t c = 2; c < 4; ++c)
            if (!(draw & (1u << c))) CHECK(s.view_proj[c] == first.view_proj[c]);
    }
    CHECK(drawn[0] == 8);
    CHECK(drawn[1] == 8);
    CHECK(drawn[2] == 4);
    CHECK(drawn[3] == 2);
}

TEST_CASE("shadow cascade cache: drawn early when the kept map no longer covers the view") {
    glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    ShadowCascadeCache cache;
    auto cam = camera_at({100, 200, 30});
    auto plan = [&](const ShadowCamera& c, glm::vec3 light, std::uint64_t contents, std::uint32_t size = 2048) {
        auto s = fit_shadow_cascades(c, light, 1200.0f, 1500.0f, size, cache.padding());
        return cache.plan(s, light, size, contents);
    };
    CHECK(plan(cam, to_light, 1) == 0xFu);
    // Find a frame where neither far cascade is due, then check each reason to draw them.
    auto settle = [&] {
        for (int i = 0; i < 8; ++i)
            if (plan(cam, to_light, 1) == 3u) return true;
        return false;
    };
    REQUIRE(settle());
    // A small step: still covered.
    {
        auto moved = cam;
        moved.position += glm::vec3(1.0f, 0.5f, 0.0f);
        CHECK((plan(moved, to_light, 1) & 0xCu) != 0xCu);
    }
    REQUIRE(settle());
    // Turned half round: the far slices are elsewhere.
    {
        auto turned = cam;
        turned.forward = -cam.forward;
        turned.right = -cam.right;
        CHECK(plan(turned, to_light, 1) == 0xFu);
    }
    REQUIRE(settle());
    // The light moved.
    CHECK(plan(cam, glm::normalize(to_light + glm::vec3(0.05f, 0.0f, 0.0f)), 1) == 0xFu);
    REQUIRE(settle());
    // Another zone or shadow map, another map size.
    CHECK(plan(cam, to_light, 2) == 0xFu);
    REQUIRE(settle());
    CHECK(plan(cam, to_light, 2, 1024) == 0xFu);
    REQUIRE(settle());
    // A frame without shadows, or the cache switched off: all again, and every frame while off.
    cache.invalidate();
    CHECK(plan(cam, to_light, 2) == 0xFu);
    cache.set_enabled(false);
    CHECK(cache.padding()[3] == 0.0f);
    CHECK(plan(cam, to_light, 2) == 0xFu);
    CHECK(plan(cam, to_light, 2) == 0xFu);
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

TEST_CASE("shadow cascade cache: a kept cascade keeps its scissor; a view past it draws it again") {
    const glm::vec3 to_light = glm::normalize(glm::vec3(0.3f, -0.4f, 0.8f));
    ShadowCascadeCache cache;
    const auto cam = camera_at({100, 200, 30});
    auto fit = [&](const ShadowCamera& c) {
        return fit_shadow_cascades(c, to_light, 1200.0f, 1500.0f, 2048, cache.padding());
    };
    auto first = fit(cam);
    REQUIRE(cache.plan(first, to_light, 2048, 1) == 0xFu);
    // A frame neither far cascade is due: both keep the scissors their maps were drawn in.
    bool kept = false;
    for (int i = 0; i < 8 && !kept; ++i) {
        auto s = fit(cam);
        if (cache.plan(s, to_light, 2048, 1) != 3u) continue;
        kept = true;
        CHECK(s.scissor[2] == first.scissor[2]);
        CHECK(s.scissor[3] == first.scissor[3]);
    }
    REQUIRE(kept);
    // Turned further than the scissors' room: what the view reads of the far cascades has left them.
    auto turned = cam;
    constexpr float kTurn = 0.2f; // radians
    turned.forward = glm::vec3(std::cos(kTurn), std::sin(kTurn), 0.0f);
    turned.right = glm::vec3(std::sin(kTurn), -std::cos(kTurn), 0.0f);
    auto s = fit(turned);
    CHECK(!shadow_rect_holds(first.scissor[3], first.view_proj[3], s.reach[3], kShadowReadMargin, 2048));
    CHECK((cache.plan(s, to_light, 2048, 1) & 0xCu) == 0xCu);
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
TEST_CASE("shadow cascades: both UI packs' Options windows offer keeping the far cascades") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"shadow_keep\"") != std::string::npos);
    }
}
