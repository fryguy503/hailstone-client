#pragma once

// The zone's light in a pass of its own (docs/graphics.md "The zone's light pass"): over the depth pre-pass, before
// the zone's colour pass, the zone's lamps, the dynamic lights and the rest of its light but the sun's direct light are
// worked out into a float target (VkContext::zone_light_pass) at a coarser fragment shading rate (the pipeline's own,
// VK_KHR_fragment_shading_rate); the colour pass reads them at its pixel and adds the sun's direct light, its shadow
// and the textures at full rate. Kept apart from Vulkan so the setting's words and the rules for when the pass runs
// are tested.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include <glm/glm.hpp>

namespace hailstone::render {

// The rate the zone's light is worked out at. Off: in the colour pass, as without the pass. Full: in its own pass at
// every pixel (the split alone, for comparing pictures). Wide: once for each 2 x 1 pixels; Quad: for each 2 x 2.
enum class ZoneLightRate : std::uint8_t { Off, Full, Wide, Quad };

// A fragment's size in pixels at a rate (VkPipelineFragmentShadingRateStateCreateInfoKHR::fragmentSize).
struct FragmentSize {
    std::uint32_t width = 1;
    std::uint32_t height = 1;
};

inline constexpr FragmentSize zone_light_fragment_size(ZoneLightRate rate) {
    constexpr std::uint32_t kCoarse = 2; // a coarse fragment's side: 2 x 1 and 2 x 2 every device with the rate has
    switch (rate) {
    case ZoneLightRate::Wide: return {kCoarse, 1};
    case ZoneLightRate::Quad: return {kCoarse, kCoarse};
    case ZoneLightRate::Off:
    case ZoneLightRate::Full: break;
    }
    return {};
}

// The setting's words (the viewer's --zone-light; display.zone_light): off, 1x1, 2x1 and 2x2, in ZoneLightRate's
// order. The client's default is kZoneLightDefaultName (Options: Automatic (2 x 2)); the viewer's own default stays
// off. A saved word, off too, is kept.
inline constexpr std::array<std::string_view, 4> kZoneLightRateNames{"off", "1x1", "2x1", "2x2"};
inline constexpr std::string_view kZoneLightDefaultName = "2x2";

inline std::string_view zone_light_rate_name(ZoneLightRate rate) {
    return kZoneLightRateNames[static_cast<std::size_t>(rate)];
}

// The rate a word names; nullopt for any other word (case matters, as for the other display words).
inline std::optional<ZoneLightRate> parse_zone_light_rate(std::string_view text) {
    for (std::size_t i = 0; i < kZoneLightRateNames.size(); ++i)
        if (text == kZoneLightRateNames[i]) return static_cast<ZoneLightRate>(i);
    return std::nullopt;
}

// The Options window's choices (both UI packs' "zone_light"), in order: Off, Automatic, fine (2 x 1) and
// Automatic (2 x 2). The automatic rates run the pass only where the lamp light pays for it (zone_light_pays). Full
// is a developer's comparison (the viewer's --zone-light 1x1, or the setting's word): the window shows it as Off.
inline constexpr std::array<ZoneLightRate, 3> kZoneLightChoices{ZoneLightRate::Off, ZoneLightRate::Wide,
                                                                 ZoneLightRate::Quad};

inline int zone_light_choice(ZoneLightRate rate) {
    for (std::size_t i = 0; i < kZoneLightChoices.size(); ++i)
        if (kZoneLightChoices[i] == rate) return static_cast<int>(i);
    return 0;
}

// A choice's rate; one out of range is the nearest choice.
inline ZoneLightRate zone_light_from_choice(int choice) {
    const int last = static_cast<int>(kZoneLightChoices.size()) - 1;
    return kZoneLightChoices[static_cast<std::size_t>(choice < 0 ? 0 : choice > last ? last : choice)];
}

// What decides whether a frame runs the pass. Without any of it the zone's colour pass works the light out itself
// (the old single pass): the rate Off; no pipeline shading rate (DeviceCaps::shading_rate); more than one sample (the
// light would be shaded once for all of a pixel's samples, and the pass reads one); no depth pre-pass this frame (the
// pass tests equal against it); the classic or the smooth classic lighting (their light is per vertex or the region's,
// cheap); and too little lamp light in view (`light_pays`, zone_light_pays below: the light left is cheap, and the
// split would cost more than it saves). The upscaler does not count: under a temporal one (TAA,
// FSR 3.1, an add-on's) the pass runs at the render size with the frame's jitter, and the motion and reactive targets
// stay the colour pass's alone.
struct ZoneLightConditions {
    ZoneLightRate rate = ZoneLightRate::Off;
    bool shading_rate = false;
    std::uint32_t samples = 1;
    bool depth_prepass = false;
    bool modern_lighting = false;
    bool light_pays = false;
};

inline bool zone_light_pass_runs(const ZoneLightConditions& c) {
    return c.rate != ZoneLightRate::Off && c.shading_rate && c.samples == 1 && c.depth_prepass && c.modern_lighting &&
           c.light_pays;
}

// The share of the screen (0 to 1) a light's sphere can cover under `view_proj`: the rectangle its sphere's points
// can project to, clipped to the screen. Conservative: clip x, y and w are bounded on their own over the sphere, so
// the rectangle holds the sphere's true outline. A sphere that reaches the camera's plane can cover the whole screen
// (1); one wholly behind it covers nothing. Perspective and orthographic projections alike.
inline float sphere_screen_share(const glm::mat4& view_proj, const glm::vec3& center, float radius) {
    if (radius <= 0.0f) return 0.0f;
    const glm::vec4 clip = view_proj * glm::vec4(center, 1.0f);
    // How far clip x, y and w move per world unit (the matrix's rows without their translation).
    const auto row = [&](int i) { return glm::length(glm::vec3(view_proj[0][i], view_proj[1][i], view_proj[2][i])); };
    const float reach_w = radius * row(3);
    if (clip.w + reach_w <= 0.0f) return 0.0f;
    constexpr float kNearest = 1e-4f; // a sphere this close to the camera's plane is taken as reaching it
    const float w_near = clip.w - reach_w, w_far = clip.w + reach_w;
    if (w_near <= kNearest) return 1.0f;
    // The covered span of one screen axis in [-1, 1]: the lowest and highest x / w over the sphere.
    const auto span = [&](float centre, float reach) {
        const float low = centre - reach, high = centre + reach;
        const float lo = std::max(low / (low < 0.0f ? w_near : w_far), -1.0f);
        const float hi = std::min(high / (high > 0.0f ? w_near : w_far), 1.0f);
        return std::max(hi - lo, 0.0f);
    };
    constexpr float kScreenArea = 4.0f; // [-1, 1] x [-1, 1]
    return span(clip.x, radius * row(0)) * span(clip.y, radius * row(1)) / kScreenArea;
}

// The light the pass would move off the colour pass, in zone lamps an average pixel loops over: `lamp_share` the zone
// lamps' sphere_screen_share summed, `dynamic_share` the dynamic lights' (carried, spells). A dynamic light weighs
// kZoneLightDynamicWeight of a lamp: in the single pass a zone lamp costs the zone row about 0.05 to 0.08 ms for each
// screen it covers (the light grid's loop with its shadow look-ups), a dynamic light 0.005 to 0.01 ms (4K, RX 7900 GRE:
// 4 carried lights round the camera add 0.04 ms, 40 in the Bazaar's crowd 0.21 ms).
inline constexpr float kZoneLightDynamicWeight = 0.15f;

inline float zone_light_work(float lamp_share, float dynamic_share) {
    return lamp_share + kZoneLightDynamicWeight * dynamic_share;
}

// Whether the pass pays for itself this frame. It saves three quarters of the lamp loop at 2 x 2, about 0.045 ms for
// each lamp a pixel at 4K, and it draws the zone's lit triangles once more, about 0.25 ns each (RX 7900 GRE). So the
// zone_light_work it needs has a fixed part and one for each triangle a pixel: 44 by those two figures, 60 here, since
// a wrong "on" costs more than a wrong "off". Measured (docs/graphics.md "The zone's light pass"): the Bazaar without
// its crowd weighs 3.5 with next to no triangles and gains 0.2 ms; Jaggedpine weighs 8.6 with 0.42 triangles a pixel
// and loses 0.7 ms. Running, it stays down to kZoneLightStay of the threshold, so a view on the edge does not switch
// every frame. And a choice holds for at least kZoneLightHoldSeconds: the sum can jump by a whole lamp in one frame (a
// sphere that reaches the camera's plane counts as the whole screen), more than that gap, so a camera rocking across
// such an edge could otherwise switch the pass as often as it rocks.
inline constexpr float kZoneLightWorkOn = 2.5f;
inline constexpr float kZoneLightWorkPerTriangle = 60.0f;
inline constexpr float kZoneLightStay = 0.75f;
inline constexpr float kZoneLightHoldSeconds = 1.0f;

// The Direct3D 12 module weighs the lamp light at this many times its zone_light_work (render/portable_zone_gpu.cpp):
// its zone shader (FXC's build of zone.frag) spends about 1.4 to 1.7 times Vulkan's GPU cycles on the light a pixel
// works out, while the pass's extra triangles cost the same, so the pass pays with less lamp light in view. Measured
// (/debug_zone_light, Freeport's temple at 2560 x 1440, RX 7900 XT): at 2.0 lamps a pixel, below the shared
// threshold, the pass took the zone from 1.10 to 0.40 + 0.24 ms and the card from 185 to 103 W.
inline constexpr float kZoneLightModuleWeight = 2.0f;

// The zone_light_work the pass needs where it draws `triangles_per_pixel` (negative or NaN: none).
inline float zone_light_needed(float triangles_per_pixel, bool running) {
    const float needed = kZoneLightWorkOn + kZoneLightWorkPerTriangle * std::max(0.0f, triangles_per_pixel);
    return running ? needed * kZoneLightStay : needed;
}

// `since_switch`: the seconds since the choice last changed.
inline bool zone_light_pays(float light_work, bool running, float triangles_per_pixel,
                            float since_switch = kZoneLightHoldSeconds) {
    if (since_switch < kZoneLightHoldSeconds) return running;
    return light_work >= zone_light_needed(triangles_per_pixel, running);
}

// The choice zone_light_pays makes, kept from frame to frame (the Vulkan renderer's ZoneRenderer::light_pass_ready,
// the Direct3D 12 module's planner, render/portable_zone_gpu.cpp): whether the pass runs, the lamp light it last
// weighed and when the choice last changed. Where the pass cannot run at all, reset(): the next frame it can starts
// from off and must reach the upper threshold.
// /debug_zone_light (temporary): the choice left to zone_light_pays (Auto), or the pass made to run or not wherever
// it can run at all, to compare a view's cost with it and without it.
enum class ZoneLightForce : std::uint8_t { Auto, On, Off };

struct ZoneLightSwitch {
    using Clock = std::chrono::steady_clock;
    bool pays = false;
    ZoneLightForce force = ZoneLightForce::Auto;
    // Whether the pass runs this frame: as weighed, or as forced.
    bool runs() const { return force == ZoneLightForce::On || (force == ZoneLightForce::Auto && pays); }
    float work = 0.0f;
    Clock::time_point switched{};

    // Weighs a frame's light (zone_light_work) over `triangles_per_pixel`; true when the choice changed. `needed`:
    // what the last choice needed (zone_light_needed), for the log.
    bool weigh(float light_work, float triangles_per_pixel, Clock::time_point now, float* needed = nullptr) {
        work = light_work;
        if (needed) *needed = zone_light_needed(triangles_per_pixel, pays);
        const float since = std::chrono::duration<float>(now - switched).count();
        const bool next = zone_light_pays(light_work, pays, triangles_per_pixel, since);
        if (next == pays) return false;
        pays = next;
        switched = now;
        return true;
    }
    void reset() { pays = false; } // keeps `force`
};

} // namespace hailstone::render
