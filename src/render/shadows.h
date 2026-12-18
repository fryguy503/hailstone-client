#pragma once

// Cascaded shadow maps for the modern lighting's sun or moon (docs/graphics.md): the camera's view, out to the shadow
// distance, is cut into kShadowCascades slices; each slice gets an orthographic view from the light that covers the
// slice's bounding sphere, snapped to whole texels so the shadows do not shimmer as the camera moves.

#include <array>
#include <cstdint>
#include <limits>
#include <span>

#include <glm/glm.hpp>

namespace hailstone::render {

inline constexpr std::uint32_t kShadowCascades = 4;
// The shadow map's layers: the cascades, then the cover map and the water map (render/cover_map.h), the zone's solid
// geometry and its water surfaces seen from straight above.
inline constexpr std::uint32_t kCoverLayer = kShadowCascades;
inline constexpr std::uint32_t kWaterLayer = kShadowCascades + 1;
inline constexpr std::uint32_t kShadowLayers = kShadowCascades + 2;

struct ShadowCamera {
    glm::vec3 position{0.0f};
    glm::vec3 forward{1.0f, 0.0f, 0.0f};
    glm::vec3 right{0.0f, -1.0f, 0.0f};
    glm::vec3 up{0.0f, 0.0f, 1.0f};
    float tan_half_x = 1.0f; // the projection's half angles
    float tan_half_y = 1.0f;
    float near_plane = 1.0f;
    // The projection's offset this frame in NDC (the temporal upscaler's jitter, render::jittered): the view's edges
    // move by it, so the texels the view reads (ShadowCascades::scissor) reach that much further.
    glm::vec2 jitter_ndc{0.0f};
};

// What the scene's shaders read round a point's place in a cascade, in texels (shaders/lighting.glsl
// shadow_visibility; flora.frag and lawn.frag blade_shadow and zone.frag scattered_sun read less): the point moves
// 1.5 texels along its normal; the 3 x 3 filter's four bilinear lookups (shaders/shadow_filter.glsl) lie within one
// filter step of it, a step up to the soft edge's widest (its blocker search, two texels out, reaches less); and a
// bilinear lookup reads the texels whose centres lie within one texel, so up to a texel and a half on.
inline constexpr float kShadowNormalOffsetTexels = 1.5f;
inline constexpr float kShadowSoftEdgeMax = 2.3f;
inline constexpr float kShadowBilinearReach = 1.5f;
inline constexpr float kShadowReadMargin = kShadowNormalOffsetTexels + kShadowSoftEdgeMax + kShadowBilinearReach;

// A rectangle of a cascade's texels: the first column and row, and how many of each.
struct ShadowRect {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t width = std::numeric_limits<std::uint32_t>::max(); // by default the whole map
    std::uint32_t height = std::numeric_limits<std::uint32_t>::max();
    bool operator==(const ShadowRect&) const = default;
};

// The points that bound what the view can read in a cascade: its slice's eight corners, widened by the jitter, and the
// camera (the first cascade also holds what lies before its slice: the air marched from the camera, zone.frag
// scattered_sun, and the isometric camera's view short of the player; the others repeat a corner).
inline constexpr std::size_t kShadowReachPoints = 9;

struct ShadowCascades {
    std::array<glm::mat4, kShadowCascades> view_proj{}; // world to the cascade's clip space (depth 0..1)
    glm::vec4 splits{0.0f};       // the far view depth (along `forward`) of each cascade
    glm::vec4 texel_world{0.0f};  // the world size of one shadow-map texel in each cascade
    // The corners of each cascade's slice of the view (ShadowCascadeCache checks a kept map still covers them).
    std::array<std::array<glm::vec3, 8>, kShadowCascades> corners{};
    // What the view can read of each cascade (kShadowReachPoints), and its texels: their rectangle grown by
    // kShadowReadMargin (and for a kept cascade by its padding's room to move), the scissor its casters are drawn in.
    // The texels outside keep the clear value and are never read.
    std::array<std::array<glm::vec3, kShadowReachPoints>, kShadowCascades> reach{};
    std::array<ShadowRect, kShadowCascades> scissor{};
};

// The texels of a `map_size` map that `points` fall in under `view_proj` and those up to `margin` texels round them,
// as whole texels inside the map.
ShadowRect shadow_rect(const glm::mat4& view_proj, std::span<const glm::vec3> points, float margin,
                       std::uint32_t map_size);
// Whether each of `points` under `view_proj`, and `margin` texels round it, lies inside `rect`, its depth in 0..1.
bool shadow_rect_holds(const ShadowRect& rect, const glm::mat4& view_proj, std::span<const glm::vec3> points,
                       float margin, std::uint32_t map_size);

// `to_light`: unit vector towards the light. `distance`: how far from the camera shadows are drawn. `caster_reach`:
// how far towards the light a caster can stand outside a slice and still shadow it. `map_size`: texels per side.
// `padding`: each cascade's view made that fraction wider than its slice needs (ShadowCascadeCache's kept cascades:
// room for the camera to move before the map no longer covers the slice); its scissor grows by the same room.
ShadowCascades fit_shadow_cascades(const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                                   float caster_reach, std::uint32_t map_size,
                                   const std::array<float, kShadowCascades>& padding = {});

// The far cascades kept between frames (docs/graphics.md "Sun shadows: kept cascades"). The near cascades are drawn
// every frame; a far one every kShadowCascadeInterval[c] frames, the two far ones on different frames, keeping the view
// its map was drawn with in between (the shaders read the map with that view, so the map and its view agree). A kept
// cascade is drawn early when what the camera now reads of it is no longer inside the scissor its map was drawn in,
// the light has moved, or the contents changed (zone, shadow map). Moving casters in a far cascade so move in steps
// (at 144 frames a second, the farthest 36 times a second).
inline constexpr std::array<std::uint32_t, kShadowCascades> kShadowCascadeInterval{1, 1, 2, 4};
// The kept cascades' views are this much wider than their slices: room for the camera to move or turn a little.
inline constexpr std::array<float, kShadowCascades> kShadowCascadePadding{0.0f, 0.0f, 0.08f, 0.08f};

class ShadowCascadeCache {
public:
    // The padding for this frame's fit_shadow_cascades: kShadowCascadePadding when keeping, else none.
    const std::array<float, kShadowCascades>& padding() const;
    void set_enabled(bool on);
    bool enabled() const { return enabled_; }

    // Given this frame's fitted cascades (fitted with padding()), the cascades to draw, a bit each; the ones not drawn
    // get the views and scissors their maps were drawn with. `contents`: what the maps show (cover_contents' zone and
    // shadow map); a change draws them all.
    std::uint32_t plan(ShadowCascades& fitted, const glm::vec3& to_light, std::uint32_t map_size,
                       std::uint64_t contents);
    // No shadows drawn this frame: every cascade is drawn afresh next time.
    void invalidate() { valid_ = false; }

private:
    bool enabled_ = true;
    bool valid_ = false;
    std::uint64_t frame_ = 0;
    std::uint64_t contents_ = 0;
    std::uint32_t map_size_ = 0;
    std::array<glm::mat4, kShadowCascades> view_proj_{};
    std::array<glm::vec3, kShadowCascades> to_light_{};
    std::array<float, kShadowCascades> texel_{};
    std::array<ShadowRect, kShadowCascades> scissor_{};
    std::array<std::uint64_t, kShadowCascades> drawn_{};
};

// How far from the camera the modern lighting draws shadows, and how far a caster may stand outside a slice.
inline constexpr float kShadowDistance = 1200.0f;
inline constexpr float kShadowCasterReach = 2000.0f;

} // namespace hailstone::render
