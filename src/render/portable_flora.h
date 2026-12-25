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
    void set_density(float density) { selection_.set_density(density); }
    void set_distant(bool show) { selection_.set_distant(show); }
    void set_cover(FloraSelection::CoverSource source) { selection_.set_cover(std::move(source)); }
    void regrow(glm::vec2 lo, glm::vec2 hi) { selection_.regrow(lo, hi); }
    void set_pushers(std::span<const glm::vec4> pushers) { selection_.set_pushers(pushers); }

    // This frame's flora for the module, or null when none is in reach. `lighting`: the frame's, copied (the shaders'
    // lighting block). `materials`: the modern lighting's materials (the far plants' coverage and the cutout's
    // coverage over the scene's samples). Drawn before draw `draw_at` (rhi::Flora::draw_at, set again by
    // set_draw_at). Valid until the next call.
    const rhi::Flora* build(const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                            const SceneLighting& lighting, bool modern, bool materials);
    void set_draw_at(std::uint32_t index) { flora_.draw_at = index; }
    // How many plants and lawn patches the last build handed over.
    std::uint32_t instances() const { return flora_.draw_count ? flora_.plant_count : 0; }
    void wait_idle(); // Tests only: the growth thread's tiles.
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
    // Last: its growth thread stops and joins first as this goes.
    FloraSelection selection_;
};

} // namespace hailstone::render
