#pragma once

// The flora's CPU half, without a GPU (render/flora_renderer.h says what is drawn and why): the plant textures each
// definition takes, the tiles grown round the camera, and each frame's plants and lawn patches as the shaders take
// them (shaders/flora.vert, lawn.vert). Vulkan's render::FloraRenderer and the Direct3D 12 module's flora
// (render/portable_flora.h) draw the same instances with the same shaders.

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "assets/flora.h"
#include "render/flora_growth.h"
#include "render/flora_rules.h"
#include "render/lawn_tile.h"

namespace hailstone::assets { struct Image; struct Zone; class ZoneFloraGrower; }

namespace hailstone::render {

struct SceneLighting;
namespace rhi { struct FloraCounts; }

// One plant as the vertex shader takes it, per instance (40 bytes: the light and haze are the shaders'). A lawn
// patch: size x its square's side, y the blades' height, zw the ground's slope (dz/dx, dz/dy); color the ground's;
// flags bits 0..7 the share of its blades that stand (FloraInstance::cover, of 255), 8..10 its layer (0 the first;
// lawn_slope_layers), 11 a filling layer (lawn_fill_layers), numbered from 0 of their own (lawn_layer_bits).
struct FloraPlant {
    glm::vec4 position_turn; // xyz the foot, w its turn (radians)
    glm::vec4 size;          // x width, y height, z the sway's reach (fraction of the height), w its period (s; 0 none)
    std::uint32_t color = 0x80808080u; // the ground's colour (RGBA8) for *INHERITVERTEXCOLOR, 0x80 neutral
    std::uint32_t flags = 0;           // bits 0..7 the texture slot, 8..10 the quarter (4 the whole), 11 crossed
};
static_assert(sizeof(FloraPlant) == 40);

inline constexpr std::size_t kMaxFloraPushers = 8;

// flora.vert / flora.frag's and lawn.vert / lawn.frag's Frame buffer.
struct FloraFrame {
    glm::vec4 classic{0.0f}; // rgb the classic lighting's one light (linear), w 1 modern
    glm::vec4 params{0.0f};  // x the pushers, y the enhanced cutout sample count
    std::array<glm::vec4, kMaxFloraPushers> pushers{};
    glm::vec4 player{0.0f}; // xyz where the lawn's distances count from, in the last select()
};

// flora.vert / flora.frag's and lawn.vert / lawn.frag's push block.
struct FloraPush {
    glm::mat4 view_proj;
    glm::vec4 time;   // x seconds (wrapped), y the last frame's; the lawn's: z LawnTuning::far_widening, w slope_start
    glm::vec4 lod;    // the lawn's draw: x its blades (LawnLod), y segments, z kLawnCell, w kLawnBladeWidth
    glm::vec4 curve;  // lawn_blades: x kLawnFull, y kLawnNear, z kLawnMid, stretched (curve_); w LawnLook::lean
    glm::vec4 counts; // lawn_blades: xyz kLawnLods' blades at the grass densities (lawn_lod_blades); w LawnLook::face, and kNativeLawn
};
static_assert(sizeof(FloraPush) == 128);
// Added to FloraPush::counts.w in a native world, for the modern lawn's meadow shading (lawn.vert): past any face (0 to 1).
inline constexpr float kNativeLawn = 2.0f;

// Whether the isometric camera's cut acts this frame (lighting.glsl reveal_discard): only then does the lawn's shader
// need its discard.
bool lawn_needs_cut(const SceneLighting& lighting);

// the performance window: the lawn's squares (each extra layer one more) and the triangles their draws send.
struct FloraStats {
    struct Row {
        std::uint64_t squares = 0, triangles = 0;
    };
    Row drawn;
    Row hidden, off_screen; // left out: behind something (Skipping hidden grass), and outside the view
    std::uint32_t plants = 0; // the pictured plants
    bool tested = false;    // hidden squares are looked for; drawn and hidden are then a few frames old
};

class FloraSelection {
public:
    static constexpr std::uint32_t kMaxPlants = 262144; // a frame's, nearest first (10 MB of instances a frame)
    static constexpr std::uint32_t kNoTexture = 0xffffffffu; // a definition's slot for a plant left out
    static constexpr std::uint32_t kMaxTextures = 64; // at most; fewer where the device allows fewer

    // Each flora definition's texture slot: slot 0 is the caller's white; each picture is decoded once by name and
    // handed to `add` while fewer than `max_textures` are held, which puts it in the next slot.
    static std::vector<std::uint32_t> texture_slots(const assets::Zone& zone, std::uint32_t max_textures,
                                                    const std::function<void(const assets::Image&)>& add);

    // `zone` must outlive this (it holds the plants).
    explicit FloraSelection(const assets::Zone& zone);
    FloraSelection(const FloraSelection&) = delete;
    FloraSelection& operator=(const FloraSelection&) = delete;

    void set_definition_slots(std::vector<std::uint32_t> slots) { definition_slot_ = std::move(slots); }
    // How far the plants but the lawn are drawn: kFloraReach .. kMaxFloraReach (display.flora_distance).
    void set_reach(float reach);
    float reach() const { return reach_; }
    // Grow plants on the extra ground only while the land round the zone is drawn.
    void set_distant(bool show);
    // Helper threads behind the loading screen, and during play while a large backlog catches up (render::FloraHelpers).
    void set_loading(bool loading);
    // How thick the lawn is, near and far off: kMinGrassDensity .. kMaxGrassDensity (render::LawnDensity).
    void set_density(LawnDensity density) { density_ = density; }
    LawnDensity density() const { return density_; }
    // How the lawn looks on slopes and from above.
    void set_lawn_look(const LawnLook& look) { look_ = look; }
    // How tall moss grass stands, as a share of other grass (FloraInstance::moss; moss_grass_height).
    void set_moss_height(float share) { moss_height_ = share; }
    // How long the blades are near the player and far off, as shares of the ground's own height (lawn_length).
    void set_length(float full, float far_off) { length_ = {full, far_off}; }
    // How far from the player the tufts' layers on slopes stand whole (slope_fade_distance).
    void set_slope_fade(float units) { slope_fade_ = units; }
    // How the plants end at the edge of the reach (flora_edge_fade).
    void set_fade(const GrassFade& fade) { fade_ = fade; }
    // How far the lawn stands whole, in units: kLawnFull .. kMaxLawnFull (display.grass_full_distance). It thins past
    // that over distances stretched by the same share, until set_far_start.
    void set_full_distance(float units);
    // Where the lawn has thinned to its far density (display.grass_far_start), at least kFarStartGap past the full
    // distance; what it thins to beyond stretches with it. After set_full_distance.
    void set_far_start(float units);
    // How far from the player the lawn is drawn (display.grass_far_end), whatever the reach.
    void set_far_end(float units) { far_end_ = units; }
    // The rest of its numbers (the finer grass sliders).
    void set_tuning(const LawnTuning& tuning);
    // Where the player stands: the tufts thin by the distance from there, so zooming out
    // changes nothing round the player and first person costs no more. None: from the camera.
    void set_player(std::optional<glm::vec3> feet) { player_ = feet; }
    // How far the camera is zoomed out, 0 in first person, and the share of the filling layers for how far it looks down
    // (lawn_fill_layers, lawn_fill_view).
    void set_zoom(float units, float fill_share = 1.0f) {
        zoom_ = units;
        fill_share_ = fill_share;
    }
    // render::FloraRenderer::set_cover / regrow / set_pushers.
    using CoverTest = std::function<bool(const glm::vec3& at)>;
    using CoverSource = std::function<CoverTest(glm::vec2 lo, glm::vec2 hi)>;
    void set_cover(CoverSource source) { cover_ = std::move(source); }
    void regrow(glm::vec2 lo, glm::vec2 hi);
    void set_pushers(std::span<const glm::vec4> pushers);

    // This frame's plants within reach() of `camera`, and the lawn within its own end of the player, into `out`: the pictured ones first, then the lawn's patches by
    // step (lawn_step). `coverage`: past kFloraReach a kept plant shrinks by its share (the modern lighting's
    // materials); `lawn`: the lawn is drawn at all.
    struct Selected {
        std::uint32_t plants = 0; // the pictured ones, from 0
        std::array<std::uint32_t, kLawnStepCount> lawn_first{}, lawn_count{};
        std::uint32_t total = 0;
        std::array<std::uint32_t, kLawnStepCount> off_screen{}; // the squares outside the view (set_counting)
    };
    // Work out what the squares outside the view would have been too, for stats().
    void set_counting(bool on) { counting_ = on; }
    bool counting() const { return counting_; }
    // `picked` as the performance window shows it; `tested`: what a hidden test left of an earlier frame's draws.
    FloraStats stats(const Selected& picked, bool same_eye, const rhi::FloraCounts& tested) const;
    // The widest a blade gets, over its square's side (lawn_patch_bounds' width).
    float lawn_widest() const;
    // `sections`: time the parts in the main thread's frame sections (off where a recording worker calls it).
    Selected select(const glm::mat4& view_proj, const glm::vec3& camera, bool coverage, bool lawn,
                    std::span<FloraPlant> out, bool sections = true);
    // The frame buffer: the classic lighting's one light, the pushers and the cutout's sample count (0: a hard cut).
    FloraFrame frame(const SceneLighting& lighting, bool modern, std::uint32_t samples) const;
    // The push block at `seconds` (and the last frame's); a lawn step's draw sets its lod (unset for the plants).
    FloraPush push(const glm::mat4& view_proj, double seconds, double seconds_before) const;
    // The blades and segments of the lawn's draw of `step` (lawn_draw_blades, at the grass densities), and FloraPush::lod for it.
    LawnLod lawn_draw_of(std::size_t step, bool same_eye) const;
    static glm::vec4 lawn_push_lod(const LawnLod& lod, float blade_width = 1.0f);
    float blade_width() const { return tuning_.blade_width; }
    // The fireflies' and wisps' swarms over the grown tiles within `reach` of `at` (in the plane), appended to
    // `out` in no set order (assets/night_swarms.h). On the thread that calls select, and not during it.
    void night_swarms(const glm::vec3& at, float reach, std::vector<assets::NightSwarm>& out);
    void wait_idle() { growth_.wait_idle(); } // tests and still captures: the tiles growing now
    std::size_t growing() const { return growth_.growing_count(); }
    // The tiles nearest the player (kFloraCloseReach) without a grown result yet, from the last select().
    std::size_t close_waiting() const { return close_waiting_; }

private:
    struct Grown {
        std::vector<assets::FloraInstance> plants;
        std::array<std::uint32_t, 4> lawn_end{}; // strides 8, 4, 2, 1
        std::uint32_t omitted = 0; // fine patches discarded before the pictured plants
        std::vector<assets::NightSwarm> swarms;
        bool stale = false; // drawn until grown again (regrow)
        LawnTileReach lawn; // plants[0, lawn_end[3]), after compact
    };
    static Grown grow_tile(const assets::ZoneFloraGrower& grower, std::uint32_t t, const CoverTest& extra, bool distant,
                           bool compact, const assets::NightLifeRules& night, glm::vec2 corner);
    void grow_tiles(const glm::vec3& camera, float reach);
    void place_plain(); // curve_.z
    static constexpr std::size_t kGrowInFlight = 3;

    const assets::Zone& zone_;
    float reach_ = kFloraReach;
    LawnDensity density_;
    LawnLook look_;
    float moss_height_ = 1.0f;
    glm::vec2 length_{1.0f};
    float slope_fade_ = static_cast<float>(kSlopeFadeDistance);
    GrassFade fade_;
    std::optional<glm::vec3> player_;
    float zoom_ = 0.0f, fill_share_ = 1.0f;
    glm::vec3 from_{0.0f}; // player_, or the last select()'s camera
    // The distance `off` from the player on the scale of kLawnFull, kLawnNear and kLawnMid, which lie at `curve_`.
    float past(float off) const;
    glm::vec3 curve_{kLawnFull, kLawnNear, kLawnMid};
    float far_end_ = kFloraReach;
    LawnTuning tuning_;
    bool distant_ = false;
    bool loading_ = false;
    std::chrono::steady_clock::time_point loading_since_{};
    std::size_t close_waiting_ = 0;
    bool select_timed_ = false;
    std::chrono::steady_clock::time_point select_since_{}; // the first select of this selection
    bool close_logged_ = false, all_logged_ = false;
    bool counting_ = false;
    std::vector<std::uint32_t> definition_slot_;
    std::vector<glm::vec4> pushers_;
    CoverSource cover_;
    // A zone's own flora: the swarms of the tiles that came near, placed the first time.
    std::unordered_map<std::uint32_t, std::vector<assets::NightSwarm>> own_swarms_;
    std::vector<std::pair<float, std::uint32_t>> near_tiles_;
    std::array<std::vector<FloraPlant>, kLawnStepCount> lawn_;
    // Last: stopped and joined first as this goes.
    FloraGrowth<Grown> growth_{kGrowInFlight};
};

} // namespace hailstone::render
