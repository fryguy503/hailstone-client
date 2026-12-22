#pragma once

// The flora's CPU half, without a GPU (render/flora_renderer.h says what is drawn and why): the plant textures each
// definition takes, the tiles grown round the camera, and each frame's plants and lawn patches as the shaders take
// them (shaders/flora.vert, lawn.vert). Vulkan's render::FloraRenderer and the Direct3D 12 module's flora
// (render/portable_flora.h) draw the same instances with the same shaders.

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "assets/flora.h"
#include "render/flora_growth.h"
#include "render/flora_rules.h"

namespace hailstone::assets { struct Image; struct Zone; class ZoneFloraGrower; }

namespace hailstone::render {

struct SceneLighting;

// One plant as the vertex shader takes it, per instance (40 bytes: the light and haze are the shaders'). A lawn
// patch: size x its square's side, y the blades' height, zw the ground's slope (dz/dx, dz/dy); color the ground's;
// flags bits 0..7 the share of its blades that stand (FloraInstance::cover, of 255).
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
};

// flora.vert / flora.frag's and lawn.vert / lawn.frag's push block.
struct FloraPush {
    glm::mat4 view_proj;
    glm::vec4 time;   // x seconds (wrapped), y the last frame's
    glm::vec4 lod;    // the lawn's draw: x its blades (LawnLod), y segments, z kLawnCell, w kLawnBladeWidth
    glm::vec4 curve;  // lawn_blades: x kLawnFull, y kLawnNear, z kLawnMid
    glm::vec4 counts; // lawn_blades: xyz kLawnLods' blades at Grass Density (lawn_lod_blades)
};
static_assert(sizeof(FloraPush) == 128);

// Whether the isometric camera's cut acts this frame (lighting.glsl reveal_discard): only then does the lawn's shader
// need its discard.
bool lawn_needs_cut(const SceneLighting& lighting);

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
    // How far the plants are drawn: kFloraReach .. kMaxFloraReach (display.flora_distance).
    void set_reach(float reach);
    float reach() const { return reach_; }
    // Grow plants on the extra ground only while the land round the zone is drawn.
    void set_distant(bool show);
    // How thick the lawn is: kMinGrassDensity .. kMaxGrassDensity (display.grass_density).
    void set_density(float density);
    float density() const { return density_; }
    // render::FloraRenderer::set_cover / regrow / set_pushers.
    using CoverTest = std::function<bool(const glm::vec3& at)>;
    using CoverSource = std::function<CoverTest(glm::vec2 lo, glm::vec2 hi)>;
    void set_cover(CoverSource source) { cover_ = std::move(source); }
    void regrow(glm::vec2 lo, glm::vec2 hi);
    void set_pushers(std::span<const glm::vec4> pushers);

    // This frame's plants within reach() of `camera` into `out`: the pictured ones first, then the lawn's patches by
    // step (lawn_step). `coverage`: past kFloraReach a kept plant shrinks by its share (the modern lighting's
    // materials); `lawn`: the lawn is drawn at all.
    struct Selected {
        std::uint32_t plants = 0; // the pictured ones, from 0
        std::array<std::uint32_t, kLawnStepCount> lawn_first{}, lawn_count{};
        std::uint32_t total = 0;
    };
    // `sections`: time the parts in the main thread's frame sections (off where a recording worker calls it).
    Selected select(const glm::mat4& view_proj, const glm::vec3& camera, bool coverage, bool lawn,
                    std::span<FloraPlant> out, bool sections = true);
    // The frame buffer: the classic lighting's one light, the pushers and the cutout's sample count (0: a hard cut).
    FloraFrame frame(const SceneLighting& lighting, bool modern, std::uint32_t samples) const;
    // The push block at `seconds` (and the last frame's); a lawn step's draw sets its lod (unset for the plants).
    FloraPush push(const glm::mat4& view_proj, double seconds, double seconds_before) const;
    // The blades and segments of the lawn's draw of `step` (lawn_draw_blades, at Grass Density).
    LawnLod lawn_draw_of(std::size_t step, bool same_eye) const;
    void wait_idle() { growth_.wait_idle(); } // tests and still captures: the tiles growing now
    std::size_t growing() const { return growth_.growing_count(); }

private:
    struct Grown {
        std::vector<assets::FloraInstance> plants;
        std::array<std::uint32_t, 3> lawn_end{};
        bool stale = false; // drawn until grown again (regrow)
    };
    static Grown grow_tile(const assets::ZoneFloraGrower& grower, std::uint32_t t, const CoverTest& extra, bool distant);
    void grow_tiles(const glm::vec3& camera);
    static constexpr std::size_t kGrowInFlight = 3;

    const assets::Zone& zone_;
    float reach_ = kFloraReach;
    float density_ = 1.0f;
    bool distant_ = false;
    std::vector<std::uint32_t> definition_slot_;
    std::vector<glm::vec4> pushers_;
    CoverSource cover_;
    std::vector<std::pair<float, std::uint32_t>> near_tiles_;
    std::array<std::vector<FloraPlant>, kLawnStepCount> lawn_;
    // Last: stopped and joined first as this goes.
    FloraGrowth<Grown> growth_{kGrowInFlight};
};

} // namespace hailstone::render
