#pragma once

// The flora and the lawn for the renderer modules (Direct3D 12, OpenGL): the same plants as Vulkan's render::FloraRenderer
// (render::FloraSelection chooses them), handed to the module as rhi::Flora, which draws them with the same shaders
// (flora.vert, flora.frag, lawn.vert, lawn.frag).

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/flora_selection.h"
#include "render/rhi.h"
#include "render/scene_lighting.h"

namespace hailstone::assets { struct Zone; }

namespace hailstone::render {

class Renderer;

class PortableFlora {
public:
    // `renderer` and `zone` must outlive this. The pictures are uploaded now.
    PortableFlora(Renderer& renderer, const assets::Zone& zone);
    ~PortableFlora();
    PortableFlora(const PortableFlora&) = delete;
    PortableFlora& operator=(const PortableFlora&) = delete;

    void set_reach(float reach) { selection_.set_reach(reach); }
    float reach() const { return selection_.reach(); }
    void set_density(LawnDensity density) { selection_.set_density(density); }
    // How the lawn looks on slopes and from above.
    void set_lawn_look(const LawnLook& look) { selection_.set_lawn_look(look); }
    void set_moss_height(float share) { selection_.set_moss_height(share); }
    void set_length(float full, float far_off) { selection_.set_length(full, far_off); }
    void set_slope_fade(float units) { selection_.set_slope_fade(units); }
    void set_fade(const GrassFade& fade) { selection_.set_fade(fade); }
    // Leave out the squares the scene hides (rhi::Flora::hide_covered), for a module that has it.
    void set_hide_covered(bool on) { hide_covered_ = on; }
    // Count what is drawn and left out (the performance window), and the last build's.
    void set_counting(bool on) { selection_.set_counting(on); }
    const FloraStats& stats() const { return stats_; }
    void set_full_distance(float units) { selection_.set_full_distance(units); }
    void set_far_start(float units) { selection_.set_far_start(units); }
    void set_far_end(float units) { selection_.set_far_end(units); }
    void set_tuning(const LawnTuning& tuning) { selection_.set_tuning(tuning); }
    void set_player(std::optional<glm::vec3> feet) { selection_.set_player(feet); }
    void set_zoom(float units, float fill_share) { selection_.set_zoom(units, fill_share); }
    void set_distant(bool show) { selection_.set_distant(show); }
    void set_loading(bool loading) { selection_.set_loading(loading); }
    std::size_t close_waiting() const { return selection_.close_waiting(); }
    void set_cover(FloraSelection::CoverSource source) { selection_.set_cover(std::move(source)); }
    void regrow(glm::vec2 lo, glm::vec2 hi) { selection_.regrow(lo, hi); }
    void set_pushers(std::span<const glm::vec4> pushers) { selection_.set_pushers(pushers); }
    // FloraSelection's, between builds.
    void night_swarms(const glm::vec3& at, float reach, std::vector<assets::NightSwarm>& out) {
        selection_.night_swarms(at, reach, out);
    }

    // This frame's flora for the module, or null when none is in reach. `lighting`: the frame's, copied (the shaders'
    // lighting block). `materials`: the modern lighting's materials (the far plants' coverage and the cutout's
    // coverage over the scene's samples). Drawn before draw `draw_at` (rhi::Flora::draw_at, set again by
    // set_draw_at). Valid until the next call.
    const rhi::Flora* build(const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                            const SceneLighting& lighting, bool modern, bool materials);
    void set_draw_at(std::uint32_t index) { flora_.draw_at = index; }
    // How many plants and lawn patches the last build handed over.
    std::uint32_t instances() const { return flora_.draw_count ? flora_.plant_count : 0; }
    void wait_idle(); // Tests only: the growth threads' tiles.
    // For still captures only: grows every tile in reach of `camera` before the first frame.
    void prewarm(const glm::mat4& view_proj, const glm::vec3& camera);

private:
    Renderer& renderer_;
    const assets::Zone& zone_;
    std::vector<rhi::Texture> textures_; // slot 0: white
    std::vector<FloraPlant> plants_;
    SceneLighting lighting_{};
    FloraFrame frame_{};
    rhi::Flora flora_{};
    bool hide_covered_ = false;
    rhi::FloraCounts tested_; // the module's, of an earlier frame
    FloraStats stats_;
    // Last: its growth threads stop and join first as this goes.
    FloraSelection selection_;
};

} // namespace hailstone::render
