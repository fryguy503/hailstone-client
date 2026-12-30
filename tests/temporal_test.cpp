// The temporal upscaler's maths (render/temporal.h): jitter, reprojection, history cuts.
#include <doctest/doctest.h>

#include <cmath>

#include "render/camera.h"
#include "render/frame_gen_logic.h"
#include "render/object_renderer.h"
#include "render/temporal.h"

using namespace hailstone::render;

TEST_CASE("Provider sharpening at native resolution and stable fallback after failure") {
    for (bool scaled : {false, true}) {
        CHECK(needs_sharpen_target(Upscaler::External, scaled, false));
        CHECK(needs_sharpen_target(Upscaler::External, scaled, true) == scaled);
        CHECK(needs_sharpen_target(Upscaler::Taa, scaled, false));
        CHECK(needs_sharpen_target(Upscaler::Fsr3, scaled, false));
        CHECK(needs_sharpen_target(Upscaler::Fsr1, scaled, false) == scaled);
    }
    CHECK(provider_fallback(false, true) == Upscaler::Fsr3);
    CHECK(provider_fallback(false, false) == Upscaler::Taa);
    CHECK(provider_fallback(true, true) == Upscaler::Taa);
}

TEST_CASE("Who sharpens a temporal upscaler's picture") {
    constexpr float kDefaultSharpness = 0.5f;
    constexpr float kNoSharpness = 0.0f;
    constexpr float kFullSharpness = 1.0f;
    for (Upscaler mode : {Upscaler::Taa, Upscaler::Fsr3, Upscaler::External})
        for (bool provider_sharpens : {false, true})
            CHECK(temporal_sharpening(mode, provider_sharpens, kNoSharpness) == Sharpening::None);
    // FSR 3.1's own RCAS stays off: the client's sharpens after the post pass, as under TAA.
    CHECK(temporal_sharpening(Upscaler::Fsr3, false, kDefaultSharpness) == Sharpening::ClientRcas);
    CHECK(temporal_sharpening(Upscaler::Taa, false, kDefaultSharpness) == Sharpening::ClientRcas);
    CHECK(temporal_sharpening(Upscaler::External, false, kDefaultSharpness) == Sharpening::ClientRcas);
    CHECK(temporal_sharpening(Upscaler::External, true, kDefaultSharpness) == Sharpening::Provider);
    CHECK(temporal_sharpening(Upscaler::External, true, kFullSharpness) == Sharpening::Provider);
    CHECK(temporal_sharpening(Upscaler::Fsr3, false, kFullSharpness) == Sharpening::ClientRcas);
}

namespace {

// `p` through `m`, in NDC.
glm::vec3 project(const glm::mat4& m, const glm::vec3& p) {
    const glm::vec4 c = m * glm::vec4(p, 1.0f);
    return glm::vec3(c) / c.w;
}

// The pixel (x right, y down, in pixels) a point at NDC `ndc` falls on, as the scene's flipped viewport maps it.
glm::vec2 pixel(glm::vec2 ndc, float w, float h) {
    return {(ndc.x * 0.5f + 0.5f) * w, (0.5f - ndc.y * 0.5f) * h};
}

FlyCamera camera_at(glm::vec3 pos, float yaw, float pitch) {
    FlyCamera c;
    c.position = pos;
    c.yaw = yaw;
    c.pitch = pitch;
    return c;
}

} // namespace

TEST_CASE("temporal: upscaler names") {
    CHECK(parse_upscaler("taa") == Upscaler::Taa);
    CHECK(parse_upscaler("fsr3") == Upscaler::Fsr3);
    CHECK(parse_upscaler(upscaler_name(Upscaler::Fsr3)) == Upscaler::Fsr3);
    CHECK(upscaler_name(Upscaler::Fsr3) == "fsr3");
    CHECK(static_cast<int>(Upscaler::Fsr1) == 0);
    CHECK(static_cast<int>(Upscaler::Taa) == 1);
    CHECK(static_cast<int>(Upscaler::Fsr3) == 2);
    CHECK(parse_upscaler("fsr1") == Upscaler::Fsr1);
    CHECK(parse_upscaler("") == Upscaler::Fsr1);
    CHECK(parse_upscaler("dlss") == Upscaler::Fsr1); // unknown: the spatial default
    CHECK(parse_upscaler(upscaler_name(Upscaler::Taa)) == Upscaler::Taa);
    CHECK(parse_upscaler(upscaler_name(Upscaler::Fsr1)) == Upscaler::Fsr1);
}

TEST_CASE("temporal: the Options window's upscaler choices, Off first") {
    CHECK(upscaling_off("off"));
    CHECK_FALSE(upscaling_off("fsr1"));
    CHECK_FALSE(upscaling_off(""));
    CHECK(parse_upscaler("off") == Upscaler::Fsr1); // drawn as FSR 1 at full size
    CHECK(upscaler_choice("off") == 0);
    CHECK(upscaler_choice("fsr1") == 1);
    CHECK(upscaler_choice("taa") == 2);
    CHECK(upscaler_choice("fsr3") == 3);
    CHECK(upscaler_choice("") == 1); // unset: the FSR 1 default
    CHECK(upscaler_choice("fast") == kFastUpscaleChoice);
    CHECK(upscaler_choice("fast", {"dlss"}) == kFastUpscaleChoice);
    CHECK(kFastUpscaleChoice == -1);
    CHECK(upscaler_choice_name(0) == "off");
    CHECK(upscaler_choice_name(1) == "fsr1");
    CHECK(upscaler_choice_name(2) == "taa");
    CHECK(upscaler_choice_name(3) == "fsr3");
    CHECK(upscaler_choice_name(kFastUpscaleChoice) == "fast");
    CHECK(upscaler_choice_name(kFastUpscaleChoice, {"dlss"}) == "fast");
    CHECK(upscaler_choice_name(-2) == "fsr1");
    CHECK(upscaler_choice_name(9) == "fsr1");
    for (int c = 0; c < 4; ++c) CHECK(upscaler_choice(upscaler_choice_name(c)) == c);
}

TEST_CASE("temporal: Halton sequence") {
    CHECK(halton(0, 2) == 0.0f);
    CHECK(halton(1, 2) == doctest::Approx(0.5f));
    CHECK(halton(2, 2) == doctest::Approx(0.25f));
    CHECK(halton(3, 2) == doctest::Approx(0.75f));
    CHECK(halton(1, 3) == doctest::Approx(1.0f / 3.0f));
    CHECK(halton(2, 3) == doctest::Approx(2.0f / 3.0f));
    CHECK(halton(3, 3) == doctest::Approx(1.0f / 9.0f));
}

TEST_CASE("temporal: jitter phases grow with the upscale") {
    CHECK(jitter_phases(1.0f) == 8);
    CHECK(jitter_phases(0.5f) == 32);
    CHECK(jitter_phases(0.75f) == 15); // 8 x 1.78, rounded up
    CHECK(jitter_phases(0.33f) == 74); // Ultra Performance: 8 x 9.18
    CHECK(jitter_phases(0.1f) == 74);  // kept to the render scale's range
    CHECK(jitter_phases(2.0f) == 8);
}

TEST_CASE("temporal: jitter stays inside the pixel, repeats, and centres on it") {
    for (std::uint32_t phases : {8u, 15u, 32u}) {
        glm::vec2 sum(0.0f);
        for (std::uint64_t f = 0; f < phases; ++f) {
            const glm::vec2 j = jitter_offset(f, phases);
            CHECK(std::abs(j.x) < 0.5f);
            CHECK(std::abs(j.y) < 0.5f);
            CHECK(j == jitter_offset(f + phases, phases));
            sum += j;
        }
        // Low-discrepancy: a cycle's mean is near the centre.
        CHECK(std::abs(sum.x / static_cast<float>(phases)) < 0.07f);
        CHECK(std::abs(sum.y / static_cast<float>(phases)) < 0.07f);
    }
    // Successive frames differ.
    CHECK(jitter_offset(0, 8) != jitter_offset(1, 8));
    CHECK(jitter_offset(5, 0) == jitter_offset(0, 1)); // no phases: one position, no division by zero
}

TEST_CASE("temporal: a jittered projection moves the image by the jitter in pixels") {
    const FlyCamera cam = camera_at({100.0f, -40.0f, 12.0f}, 0.7f, -0.2f);
    const int w = 1280, h = 720;
    const glm::mat4 proj = cam.projection(w, h, 2000.0f);
    const glm::mat4 vp = proj * cam.view();
    const glm::vec2 jitter(0.25f, -0.375f);
    const glm::mat4 jvp = jittered(proj, jitter_ndc(jitter, w, h)) * cam.view();
    for (glm::vec3 p : {glm::vec3(200.0f, 10.0f, 0.0f), glm::vec3(150.0f, 40.0f, 30.0f), glm::vec3(600.0f, 500.0f, -50.0f)}) {
        const glm::vec3 a = project(vp, p), b = project(jvp, p);
        const glm::vec2 moved = pixel(glm::vec2(b), w, h) - pixel(glm::vec2(a), w, h);
        CHECK(moved.x == doctest::Approx(jitter.x).epsilon(1e-3));
        CHECK(moved.y == doctest::Approx(jitter.y).epsilon(1e-3));
        CHECK(b.z == doctest::Approx(a.z)); // depth is untouched
    }
    CHECK(jittered(proj, glm::vec2(0.0f)) == proj);
}

TEST_CASE("temporal: reprojection takes a still point to where it was a frame ago") {
    // Far from the origin, as EQ zones are: float matrices composed naively lose the sub-pixel motion here.
    const glm::vec3 base(9500.0f, -12000.0f, 300.0f);
    const int w = 1920, h = 1080;
    const FlyCamera prev = camera_at(base, 1.1f, -0.1f);
    const FlyCamera cur = camera_at(base + glm::vec3(0.8f, 0.3f, 0.05f), 1.115f, -0.095f);
    const glm::mat4 pp = prev.projection(w, h, 3000.0f), cp = cur.projection(w, h, 3000.0f);
    const glm::mat4 r = reprojection(prev.view(), pp, cur.view(), cp);
    for (glm::vec3 off : {glm::vec3(40.0f, 120.0f, -5.0f), glm::vec3(-20.0f, 60.0f, 10.0f), glm::vec3(5.0f, 900.0f, 80.0f)}) {
        const glm::vec3 p = base + off;
        const glm::dvec4 cd = glm::dmat4(cp) * glm::dmat4(cur.view()) * glm::dvec4(glm::dvec3(p), 1.0);
        const glm::dvec4 pd = glm::dmat4(pp) * glm::dmat4(prev.view()) * glm::dvec4(glm::dvec3(p), 1.0);
        const glm::vec3 now = glm::vec3(glm::dvec3(cd) / cd.w);
        const glm::vec3 then = glm::vec3(glm::dvec3(pd) / pd.w);
        const glm::vec3 got = project(r, now);
        // Within a hundredth of a pixel.
        const glm::vec2 err = pixel(glm::vec2(got), w, h) - pixel(glm::vec2(then), w, h);
        CHECK(std::abs(err.x) < 0.01f);
        CHECK(std::abs(err.y) < 0.01f);
    }
    // A camera that did not move reprojects every point onto itself.
    const glm::mat4 same = reprojection(cur.view(), cp, cur.view(), cp);
    const glm::vec3 q = project(same, glm::vec3(0.3f, -0.6f, 0.01f));
    CHECK(q.x == doctest::Approx(0.3f).epsilon(1e-4));
    CHECK(q.y == doctest::Approx(-0.6f).epsilon(1e-4));
}

TEST_CASE("temporal: camera cuts drop the history") {
    const FlyCamera a = camera_at({1000.0f, 2000.0f, 50.0f}, 0.3f, 0.0f);
    CHECK_FALSE(camera_cut(a.view(), a.view()));
    // A frame's running or turning keeps it.
    CHECK_FALSE(camera_cut(a.view(), camera_at({1003.0f, 2001.0f, 50.0f}, 0.35f, 0.02f).view()));
    // A teleport, a snap round.
    // The chase camera pushed in by a tree (tens of units in a frame) is followed; a teleport is not.
    CHECK_FALSE(camera_cut(a.view(), camera_at({1060.0f, 2000.0f, 50.0f}, 0.3f, 0.0f).view()));
    CHECK(camera_cut(a.view(), camera_at({1300.0f, 2000.0f, 50.0f}, 0.3f, 0.0f).view()));
    CHECK(camera_cut(a.view(), camera_at({1000.0f, 2000.0f, 50.0f}, 1.3f, 0.0f).view()));
    CHECK(camera_cut(a.view(), camera_at({1000.0f, 2000.0f, 50.0f}, 0.3f, 0.9f).view()));
    // A broken matrix is a cut, not a kept history.
    glm::mat4 bad = a.view();
    bad[3][0] = std::nanf("");
    CHECK(camera_cut(a.view(), bad));
}

TEST_CASE("temporal: a camera at rest") {
    constexpr int kWidth = 1920, kHeight = 1080;
    constexpr float kFarPlane = 4000.0f;
    const FlyCamera a = camera_at({1.0f, 2.0f, 3.0f}, 0.3f, 0.1f);
    const glm::mat4 proj = a.projection(kWidth, kHeight, kFarPlane);
    const auto rests = [&](const FlyCamera& b) { return camera_rests(a.view(), proj, b.view(), proj); };
    CHECK(rests(a));
    const FlyCamera away = camera_at({12345.0f, -6789.0f, 300.0f}, 0.3f, 0.1f);
    CHECK(camera_rests(away.view(), proj, away.view(), proj));
    // The eye: at most 0.002 units.
    CHECK(rests(camera_at({1.001f, 2.0f, 3.0f}, 0.3f, 0.1f)));
    CHECK_FALSE(rests(camera_at({1.003f, 2.0f, 3.0f}, 0.3f, 0.1f)));
    // A turn.
    CHECK(rests(camera_at({1.0f, 2.0f, 3.0f}, 0.3f + 5e-6f, 0.1f)));
    CHECK_FALSE(rests(camera_at({1.0f, 2.0f, 3.0f}, 0.3f + 5e-5f, 0.1f)));
    // Another field of view.
    FlyCamera wide = a;
    wide.fov_offset_units = 10.0f;
    CHECK_FALSE(camera_rests(a.view(), proj, a.view(), wide.projection(kWidth, kHeight, kFarPlane)));
    glm::mat4 bad = a.view();
    bad[3][0] = std::nanf("");
    CHECK_FALSE(camera_rests(a.view(), proj, bad, proj));
}

TEST_CASE("temporal: frame generation drops only past a 12 degree camera turn a frame") {
    constexpr float kFastTurnDegrees = 5.0f;     // a fast normal pan still generates
    constexpr float kBelowGuardDegrees = 11.0f;
    constexpr float kPastGuardDegrees = 13.0f;
    const FlyCamera a = camera_at({1000.0f, 2000.0f, 50.0f}, 0.3f, 0.0f);
    const auto turned = [&](float degrees) {
        return camera_at({1000.0f, 2000.0f, 50.0f}, 0.3f + glm::radians(degrees), 0.0f).view();
    };
    CHECK(glm::degrees(kFrameGenMaxTurn) == doctest::Approx(12.0f));
    CHECK_FALSE(camera_cut(a.view(), turned(kFastTurnDegrees), kFrameGenMaxStep, kFrameGenMaxTurn));
    CHECK_FALSE(camera_cut(a.view(), turned(kBelowGuardDegrees), kFrameGenMaxStep, kFrameGenMaxTurn));
    CHECK(camera_cut(a.view(), turned(kPastGuardDegrees), kFrameGenMaxStep, kFrameGenMaxTurn));
    // The temporal history stays across that turn; only the generated frame is dropped.
    CHECK_FALSE(camera_cut(a.view(), turned(kPastGuardDegrees)));
    // The translation guard still applies at the frame-generation limit.
    const FlyCamera stepped = camera_at({1009.0f, 2000.0f, 50.0f}, 0.3f, 0.0f);
    CHECK(camera_cut(a.view(), stepped.view(), kFrameGenMaxStep, kFrameGenMaxTurn));
}

TEST_CASE("temporal: scene pipelines' blend states for the motion and reactive attachments") {
    VkPipelineColorBlendAttachmentState color{};
    color.colorWriteMask = 0xf;
    color.blendEnable = VK_TRUE;
    // Without a temporal upscaler: the colour alone, as it was.
    const SceneBlends plain = make_scene_blends(color, SceneOutput::Motion, false);
    CHECK(plain.count == 1);
    CHECK(plain.info().attachmentCount == 1);
    CHECK(plain.states[0].blendEnable == VK_TRUE);
    // An opaque draw writes its motion (red and green) as it is, and nothing of the reactive mask.
    const SceneBlends motion = make_scene_blends(color, SceneOutput::Motion, true);
    CHECK(motion.count == 3);
    CHECK(motion.info().pAttachments == motion.states.data());
    CHECK(motion.states[0].colorWriteMask == 0xfu);
    CHECK(motion.states[1].colorWriteMask == (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT));
    CHECK(motion.states[1].blendEnable == VK_FALSE);
    CHECK(motion.states[2].colorWriteMask == 0u);
    // A blended draw keeps the motion under it and raises the reactive mask to the largest drawn.
    const SceneBlends reactive = make_scene_blends(color, SceneOutput::Reactive, true);
    CHECK(reactive.states[1].colorWriteMask == 0u);
    CHECK(reactive.states[2].colorWriteMask == VK_COLOR_COMPONENT_R_BIT);
    CHECK(reactive.states[2].blendEnable == VK_TRUE);
    CHECK(reactive.states[2].colorBlendOp == VK_BLEND_OP_MAX);
    // A character's blended part (a see-through shield): its motion over what shows through, with its depth in
    // blue (it writes none), and the reactive mask.
    const SceneBlends both = make_scene_blends(color, SceneOutput::MotionReactive, true);
    CHECK(both.states[1].colorWriteMask ==
          (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT));
    CHECK(both.states[1].blendEnable == VK_FALSE);
    CHECK(both.states[2].colorWriteMask == VK_COLOR_COMPONENT_R_BIT);
    CHECK(both.states[2].colorBlendOp == VK_BLEND_OP_MAX);
    // A character's additive part (an ice shield's rim): the same, its motion and depth blended in by the shader's
    // alpha (0 or 1: kept where the glow adds something to see).
    const SceneBlends glow = make_scene_blends(color, SceneOutput::MotionReactiveWhereSeen, true);
    CHECK(glow.states[1].colorWriteMask == both.states[1].colorWriteMask);
    CHECK(glow.states[1].blendEnable == VK_TRUE);
    CHECK(glow.states[1].srcColorBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA);
    CHECK(glow.states[1].dstColorBlendFactor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    CHECK(glow.states[2].colorWriteMask == VK_COLOR_COMPONENT_R_BIT);
    CHECK(glow.states[2].colorBlendOp == VK_BLEND_OP_MAX);
    // The sky, the spawns' boxes: neither.
    const SceneBlends mark = make_scene_blends(color, SceneOutput::MotionMark, true); // opaque: no depth in blue
    CHECK(mark.states[1].colorWriteMask == motion.states[1].colorWriteMask);
    CHECK(mark.states[1].blendEnable == VK_FALSE);
    CHECK(mark.states[2].colorWriteMask == reactive.states[2].colorWriteMask);
    CHECK(mark.states[2].colorBlendOp == VK_BLEND_OP_MAX);
    const SceneBlends nothing = make_scene_blends(color, SceneOutput::Nothing, true);
    CHECK(nothing.count == 3);
    CHECK(nothing.states[1].colorWriteMask == 0u);
    CHECK(nothing.states[2].colorWriteMask == 0u);
}

TEST_CASE("temporal: object motion keys tell things apart") {
    using hailstone::render::ObjectRenderer;
    // A door, an object and a placed item with the same id are different things; none is "no key".
    const std::uint64_t door = ObjectRenderer::make_motion_key(1, 7);
    const std::uint64_t object = ObjectRenderer::make_motion_key(2, 7);
    const std::uint64_t placed = ObjectRenderer::make_motion_key(3, 7);
    CHECK(door != object);
    CHECK(object != placed);
    CHECK(door != placed);
    CHECK(door != 0);
    CHECK(ObjectRenderer::make_motion_key(1, 0) != 0);
    CHECK(ObjectRenderer::make_motion_key(1, 8) != door);
}

TEST_CASE("temporal: upscale quality presets are render scales") {
    CHECK(upscale_quality_percent(UpscaleQuality::NativeAa) == 100);
    CHECK(upscale_quality_percent(UpscaleQuality::Quality) == 67);           // 1.5x
    CHECK(upscale_quality_percent(UpscaleQuality::Balanced) == 59);          // 1.7x
    CHECK(upscale_quality_percent(UpscaleQuality::Performance) == 50);       // 2x
    CHECK(upscale_quality_percent(UpscaleQuality::UltraPerformance) == 33);  // 3x
    CHECK(upscale_quality_percent(UpscaleQuality::Custom) == 0);             // the slider's own
    for (int i = 0; i < 5; ++i) {
        const auto q = static_cast<UpscaleQuality>(i);
        CHECK(upscale_quality_for(upscale_quality_percent(q)) == q);
        CHECK(upscale_quality_percent(q) >= kMinRenderScalePercent);
    }
    CHECK(upscale_quality_for(75) == UpscaleQuality::Custom);
    CHECK(upscale_quality_for(66) == UpscaleQuality::Custom);
    CHECK(static_cast<float>(kMinRenderScalePercent) / 100.0f == doctest::Approx(kMinRenderScale));
}
