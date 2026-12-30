#pragma once

// The frame's particle streams for a renderer module that draws them itself (rhi::kDrawsParticles, rhi::Particles):
// each particle layer (render/portable_particles.h) defers its stream here when it is appended, and the client builds
// them all once the frame's lighting is known (the modern stream lights and hazes each particle), as the Vulkan
// renderer's ParticleRenderer builds each layer's (render/particle_build.h). Each layer one stream, at the place in the
// draws where its draws would have gone; its textures at their own base in the frame's table.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/particle_build.h"
#include "render/rhi.h"

namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

class PortableParticles;

class PortableParticleFrame {
public:
    // Starts the frame: no layer deferred.
    void clear();
    // PortableParticles::append's: `layer` draws `particles` at draw index `at` (the draws so far); `air` the zone's
    // layer, which adds the air's motes in the modern lighting. The system, the layer and `glows` outlive build.
    void defer(PortableParticles& layer, const game::ParticleSystem& particles, const glm::mat4& view_proj,
               const glm::mat4& view, std::size_t at, std::span<const std::uint8_t> hidden, bool air,
               const SpellFill& spell_fill = {}, std::span<const NightGlow> glows = {});
    bool empty() const { return requests_.empty(); }

    // What build needs from the renderer, on its thread: each deferred layer's texture table (its white stand-in made
    // the first time). Then build may run on a worker, beside the frame's other jobs, as Vulkan's lanes build each
    // layer's stream (ParticleRenderer::draw).
    void prepare();
    // Builds the deferred layers' streams, in the order they came. `modern`: the frame's modern lighting (its screen
    // and haze set), when the frame draws the modern way; null: the classic quads. `place` maps a layer's draw index to
    // its place in the draws as presented (after PortableEffects::compose's order). Null when nothing is drawn; valid
    // until the next clear or build. After prepare, it calls nothing that goes through the renderer.
    const rhi::Particles* build(const SceneLighting* modern, float glow, const ParticleLampGrid* lamps,
                                const std::function<std::uint32_t(std::size_t)>& place);

private:
    struct Request {
        PortableParticles* layer = nullptr;
        const game::ParticleSystem* particles = nullptr;
        glm::mat4 view_proj{1.0f}, view{1.0f};
        std::size_t at = 0;
        std::size_t hidden_first = 0, hidden_count = 0; // in hidden_
        bool air = false;
        std::span<const rhi::Texture> table; // prepare's
        SpellFill spell_fill;
        std::span<const NightGlow> glows;
    };
    std::vector<Request> requests_;
    std::vector<std::uint8_t> hidden_;
    // build's, kept for their memory: the vertices (grown, never shrunk), the runs, the textures, a layer's runs.
    std::vector<ParticleVertex> vertices_;
    std::vector<rhi::ParticleRun> runs_;
    std::vector<rhi::Texture> textures_;
    std::vector<ParticleBatch> batches_;
    rhi::Particles particles_{};
};

} // namespace hailstone::render
