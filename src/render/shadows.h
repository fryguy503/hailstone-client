#pragma once

// Cascaded shadow maps for the modern lighting's sun or moon (docs/graphics.md): the camera's view, out to the shadow
// distance, is cut into kShadowCascades slices; each slice gets an orthographic view from the light that covers the
// slice's bounding sphere, snapped to whole texels so the shadows do not shimmer as the camera moves.

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::render {

inline constexpr std::uint32_t kShadowCascades = 4;
// The shadow map's layers: the cascades, then the cover map and the water map (render/cover_map.h), the zone's solid
// geometry and its water surfaces seen from straight above.
inline constexpr std::uint32_t kCoverLayer = kShadowCascades;
inline constexpr std::uint32_t kWaterLayer = kShadowCascades + 1;
// Last, what lies under the characters drawn over the kept cascades (ShadowMovers): each cascade has a quarter of it.
inline constexpr std::uint32_t kUnderLayer = kShadowCascades + 2;
inline constexpr std::uint32_t kShadowLayers = kShadowCascades + 3;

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

// `view_proj` cut down to the texels of `rect` in a map of `map_size`, a texel more each way for the rasteriser's
// rounding: its clip volume holds what can land there, to cull the casters by. The depth range stays. The whole map
// gives `view_proj` back.
glm::mat4 shadow_rect_view(const glm::mat4& view_proj, const ShadowRect& rect, std::uint32_t map_size);

// `to_light`: unit vector towards the light. `distance`: how far from the camera shadows are drawn. `caster_reach`:
// how far towards the light a caster can stand outside a slice and still shadow it. `map_size`: texels per side.
// `padding`: each cascade's view made that fraction wider than its slice needs (ShadowCascadeCache's kept cascades:
// room for the camera to move before the map no longer covers the slice); its scissor grows by the same room.
// `room`: each cascade's scissor grown by that share of the map more, its view as it is.
ShadowCascades fit_shadow_cascades(const ShadowCamera& camera, const glm::vec3& to_light, float distance,
                                   float caster_reach, std::uint32_t map_size,
                                   const std::array<float, kShadowCascades>& padding = {},
                                   const std::array<float, kShadowCascades>& room = {});

// The cascades kept between frames (docs/graphics.md "Culling: kept sun cascades"). A map is drawn again when what it
// shows changes: the camera reads past the scissor it was drawn in, its casters changed, or the light turned far
// enough to move a shadow (the farthest cascade: turned at all, at its interval). While something in it moves (busy)
// it is drawn every kShadowCascadeInterval[c] frames, the two far ones on different frames. While only plants sway it
// is drawn every kShadowSwayInterval[c] frames in calm air, kShadowStormInterval[c] from kShadowStrongWind on, counted
// in seconds so lower frame rates keep the same steps (never more than those values). In between the shaders read the
// map with the view it was drawn with, so the map and its view agree.
inline constexpr std::array<std::uint32_t, kShadowCascades> kShadowCascadeInterval{1, 1, 2, 4};
// How often a cascade is drawn while only plants sway in it: in calm air, and from kShadowStrongWind on.
inline constexpr std::array<std::uint32_t, kShadowCascades> kShadowSwayInterval{2, 4, 8, 16};
inline constexpr std::array<std::uint32_t, kShadowCascades> kShadowStormInterval{1, 2, 4, 8};
inline constexpr float kShadowStrongWind = 0.5f; // SceneLighting::wind.z; calm is 0.3, a full storm 1
inline constexpr float kShadowSwayReferenceFps = 144.0f; // the sway intervals are in frames at this rate
// The frame time is averaged over this many frames before the sway intervals are scaled by it.
inline constexpr std::uint32_t kShadowFrameAverage = 30;
// The far cascades' views are this much wider than their slices: room for the camera to move or turn a little.
inline constexpr std::array<float, kShadowCascades> kShadowCascadePadding{0.0f, 0.0f, 0.08f, 0.08f};
// The cascades without padding (their texels stay as they are) have that room in their scissor alone while nothing
// moves in them: a share of the map at each edge.
inline constexpr float kShadowKeepRoom = 0.037f;
inline constexpr float kShadowSunStep = 0.25f;           // texels a shadow may move before its map is drawn again
inline constexpr float kShadowCasterHeight = 100.0f;     // the caster that step is worked out for
inline constexpr float kShadowLowSun = 0.1f;             // the least sine of the light's height in it
inline constexpr std::uint32_t kShadowKeepFrames = 240;  // a map is not older, but for those waiting their turn
// The angle the light may turn by, in radians, before a shadow of a map with texels of `texel_world` has moved
// kShadowSunStep texels.
float shadow_sun_step(float texel_world, const glm::vec3& to_light);

// What moves in a cascade's kept view: nothing, only plants swaying in the wind, or something busy (an animated part,
// a character where they are not drawn apart, a changed object, or a crowd that does not fit). The strongest counts.
enum class ShadowMotion : std::uint8_t { None, Sway, Busy };

// What stands in a cascade's kept view.
struct ShadowCasters {
    ShadowMotion motion = ShadowMotion::None; // what moves in it
    std::uint64_t still = 0;                  // a number that changes when what stands in it does
};

// Whether what stands in a cascade's kept view has settled: busy for kShadowSettleFrames frames from a change, so a
// swinging door is drawn as anything that moves is, and then rests.
inline constexpr std::uint32_t kShadowSettleFrames = 60;
class ShadowSettle {
public:
    // Each frame, with what stands in the kept view: whether it changed within the last kShadowSettleFrames frames.
    bool step(std::uint64_t still) {
        if (still != seen_) left_ = kShadowSettleFrames;
        else if (left_ > 0) --left_;
        seen_ = still;
        return unsettled();
    }
    // The map was drawn with a new view: what stands in it, which is no change.
    void redrawn(std::uint64_t still) { seen_ = still; }
    bool unsettled() const { return left_ > 0; }

private:
    std::uint64_t seen_ = 0;
    std::uint32_t left_ = 0;
};

// Why a cascade was drawn (the viewer's log): everything afresh, the camera, its casters, the light turned, the map's
// age, or its turn while busy.
enum class ShadowRedraw : std::uint8_t { Reset, View, Casters, Sun, Age, Busy };
inline constexpr std::size_t kShadowRedraws = 6;
struct ShadowRedrawCounts {
    std::uint64_t frames = 0;
    std::array<std::array<std::uint64_t, kShadowRedraws>, kShadowCascades> drawn{}; // by cascade and reason
};

class ShadowCascadeCache {
public:
    // The padding for this frame's fit_shadow_cascades: kShadowCascadePadding when keeping, else none.
    const std::array<float, kShadowCascades>& padding() const;
    // The room for this frame's fit_shadow_cascades: kShadowKeepRoom for a kept cascade without padding that is not
    // busy (a swaying one included).
    std::array<float, kShadowCascades> room(const std::array<ShadowCasters, kShadowCascades>& casters) const;
    void set_enabled(bool on);
    bool enabled() const { return enabled_; }
    // Whether the maps hold anything; kept_view, the view of cascade `c`'s map cut to its scissor, only then means
    // something.
    bool valid() const { return valid_; }
    const glm::mat4& view_proj(std::uint32_t c) const { return view_proj_[c]; }
    const ShadowRect& scissor(std::uint32_t c) const { return scissor_[c]; }
    glm::mat4 kept_view(std::uint32_t c) const { return shadow_rect_view(view_proj_[c], scissor_[c], map_size_); }

    // Given this frame's fitted cascades (fitted with padding() and room()), the cascades to draw, a bit each; the
    // ones not drawn get the views and scissors their maps were drawn with. `contents`: what the maps show
    // (cover_contents' zone, shadow map and abandoned frames); a change draws them all. `casters`: what stands and
    // moves in each kept_view. `wind`: this frame's strength (SceneLighting::wind.z), which sets a swaying cascade's
    // pace. `frame_dt`: this frame's seconds, averaged for that pace; zero or less leaves the average as it was.
    std::uint32_t plan(ShadowCascades& fitted, const glm::vec3& to_light, std::uint32_t map_size,
                       std::uint64_t contents, const std::array<ShadowCasters, kShadowCascades>& casters = {},
                       float wind = 0.0f, float frame_dt = 0.0f);
    // What stands in a cascade that plan() chose to draw, worked out with its new kept_view.
    void note_drawn(std::uint32_t c, const ShadowCasters& casters) { held_[c] = casters; }
    // No shadows drawn this frame: every cascade is drawn afresh next time.
    void invalidate() { valid_ = false; }
    const ShadowRedrawCounts& redraws() const { return redraws_; }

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
    std::array<ShadowCasters, kShadowCascades> held_{}; // what each map was drawn with
    float frame_seconds_ = 0.0f; // frame time averaged over kShadowFrameAverage frames, for the sway intervals
    ShadowRedrawCounts redraws_;
};

// Characters are drawn over the kept maps: the texels they cover are saved first and put back before they are drawn
// anew, so the world under them is not drawn again (docs/graphics.md "Culling: characters over the kept maps").
inline constexpr std::uint32_t kShadowTouchGrid = 16;  // rectangles start and end on this many texels
inline constexpr std::uint32_t kShadowTouchShare = 16; // at most this share of the map (1/16) saved a cascade
inline constexpr std::uint32_t kShadowMoverHold = 30;  // frames a cascade stays busy after its rectangles did not fit
inline constexpr std::uint32_t kShadowMoverMapMin = 512; // smaller maps draw their characters with the world

// The texels a sphere can be drawn on: its square in the map, a texel more, out to the grid, inside `scissor` and the
// map. Empty (no width or height) when the sphere misses them. `view_proj`: a cascade's (orthographic).
ShadowRect shadow_touch_rect(const glm::mat4& view_proj, const glm::vec3& center, float radius,
                             const ShadowRect& scissor, std::uint32_t map_size);

// A rectangle of a cascade and its place in the under layer.
struct ShadowSave {
    ShadowRect rect;
    std::uint32_t x = 0, y = 0;
    bool operator==(const ShadowSave&) const = default;
};
// Places for `rects` in cascade `c`'s quarter of the under layer, in rows by height. Empty rectangles and those inside
// another are left out. Nothing when they do not fit, or cover more than 1/kShadowTouchShare of the map.
std::optional<std::vector<ShadowSave>> place_shadow_saves(std::uint32_t c, std::span<const ShadowRect> rects,
                                                          std::uint32_t map_size);

// A copy between two layers of the shadow map: `from`'s texels in `rect` to (x, y) of layer `to`.
struct ShadowCopy {
    std::uint32_t from = 0, to = 0;
    ShadowRect rect;
    std::uint32_t x = 0, y = 0;
};

enum class ShadowPassKind : std::uint8_t {
    Whole,  // cleared, everything drawn
    World,  // cleared, everything but the characters drawn
    Movers, // the characters drawn over what the layer holds, each inside its own rectangle
};
struct ShadowPass {
    std::uint32_t layer = 0;
    ShadowPassKind kind = ShadowPassKind::Whole;
    bool operator==(const ShadowPass&) const = default;
};

// A frame's work on the sun cascades: `restore` is copied, the passes before `first_movers` are drawn, `save` is
// copied, then the rest.
struct ShadowMoverPlan {
    std::vector<ShadowCopy> restore, save;
    std::vector<ShadowPass> passes;
    std::size_t first_movers = 0;
};

struct ShadowMoverCounts {
    std::uint64_t frames = 0, saved_texels = 0, restored_texels = 0, overflows = 0;
    std::array<std::uint64_t, 3> passes{}; // by ShadowPassKind
};

// Which cascades hold characters over a clean world, and each frame's copies and passes.
class ShadowMovers {
public:
    // Before the cache plans, each frame a cascade: whether it is to count as busy because `rects`, the characters in
    // its kept view, do not fit (and for kShadowMoverHold frames on).
    bool hold(std::uint32_t c, std::span<const ShadowRect> rects, std::uint32_t map_size);
    // `draw`: the cascades the cache draws, a bit each; `busy`: those drawn whole as they are (something in the world
    // moves, or hold()); `rects`: the characters in each cascade's view as it is now.
    void plan(std::uint32_t draw, const std::array<bool, kShadowCascades>& busy,
              const std::array<std::vector<ShadowRect>, kShadowCascades>& rects, std::uint32_t map_size,
              ShadowMoverPlan& out);
    // Every cascade is drawn whole, with no copies (kept movers off), and nothing saved is remembered.
    void plan_whole(std::uint32_t draw, ShadowMoverPlan& out);
    // The maps and the under layer hold nothing that counts: forgets the saves.
    void reset();
    // For pictures to compare against: the world is drawn again on each of a cascade's turns instead of being put back.
    void set_redraw_worlds(bool on) { redraw_worlds_ = on; }
    const ShadowMoverCounts& counts() const { return counts_; }

private:
    struct Cascade {
        std::vector<ShadowSave> saves; // the characters now in the map, and where the world under them lies
        bool clean = false;            // the map is the world plus those characters
        std::uint32_t hold = 0;
    };
    std::array<Cascade, kShadowCascades> cascades_{};
    std::uint64_t frame_ = 0;
    bool redraw_worlds_ = false;
    ShadowMoverCounts counts_;
};

// How far from the camera the modern lighting draws shadows, and how far a caster may stand outside a slice.
inline constexpr float kShadowDistance = 1200.0f;
inline constexpr float kShadowCasterReach = 2000.0f;

} // namespace hailstone::render
