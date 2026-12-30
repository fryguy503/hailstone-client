#include "render/portable_particle_frame.h"

#include <algorithm>
#include <cstring>

#include "render/portable_particles.h"
#include "render/scene_lighting.h"

namespace hailstone::render {

void PortableParticleFrame::clear() {
    requests_.clear();
    hidden_.clear();
}

void PortableParticleFrame::defer(PortableParticles& layer, const game::ParticleSystem& particles,
                                  const glm::mat4& view_proj, const glm::mat4& view, std::size_t at,
                                  std::span<const std::uint8_t> hidden, bool air, const SpellFill& spell_fill,
                                  std::span<const NightGlow> glows) {
    Request r;
    r.layer = &layer;
    r.particles = &particles;
    r.view_proj = view_proj;
    r.view = view;
    r.at = at;
    r.hidden_first = hidden_.size();
    r.hidden_count = hidden.size();
    r.air = air;
    r.spell_fill = spell_fill;
    r.glows = glows;
    hidden_.insert(hidden_.end(), hidden.begin(), hidden.end());
    requests_.push_back(r);
}

void PortableParticleFrame::prepare() {
    for (auto& r : requests_) r.table = r.layer->texture_table();
}

const rhi::Particles* PortableParticleFrame::build(const SceneLighting* modern, float glow,
                                                   const ParticleLampGrid* lamps,
                                                   const std::function<std::uint32_t(std::size_t)>& place) {
    using P = rhi::Particles;
    particles_ = {};
    runs_.clear();
    textures_.clear();
    std::size_t used = 0;
    // ParticleRenderer::draw's: the air's motes only in a clear modern scene (not under water, not in the weather).
    const bool clear_air = modern && modern->detail.y > 0.5f && modern->haze.z < 1.5f && modern->weather.z < 0.1f;
    for (const auto& r : requests_) {
        if (particles_.stream_count == P::kMaxStreams) break;
        const auto table = r.table;
        const auto base = textures_.size();
        // Room for the layer's whole table; the vertices are asked for once its build knows the most it may write.
        if (table.empty() || base + table.size() > P::kMaxTextures) continue;
        // The frame's vertices grow as Vulkan's ParticleRenderer grows its buffers (rhi::grown_vertices), here for
        // every stream at once; a layer they cannot hold is left out.
        const auto room = [this, used](std::uint32_t vertices) -> ParticleVertex* {
            const std::size_t need = used + vertices;
            if (need > P::kMaxVertices) return nullptr;
            if (vertices_.size() < need)
                vertices_.resize(rhi::grown_vertices(static_cast<std::uint32_t>(vertices_.size()),
                                                     static_cast<std::uint32_t>(need), P::kMaxVertices));
            return vertices_.data() + used;
        };
        ParticleStreamScene scene;
        scene.view_proj = r.view_proj;
        scene.view = r.view;
        scene.glow = glow;
        scene.hidden = std::span<const std::uint8_t>(hidden_).subspan(r.hidden_first, r.hidden_count);
        scene.modern = modern;
        scene.motes = r.air && clear_air;
        scene.lamps = lamps;
        scene.texture_base = static_cast<std::uint32_t>(base);
        scene.spell_fill = r.spell_fill;
        scene.glows = r.glows;
        const auto count = r.layer->build_stream(scene, *r.particles, room, batches_);
        if (!count || batches_.empty()) continue;
        textures_.insert(textures_.end(), table.begin(), table.end());
        auto& stream = particles_.streams[particles_.stream_count++];
        stream.first_run = static_cast<std::uint32_t>(runs_.size());
        for (const auto& b : batches_)
            runs_.push_back({static_cast<std::uint32_t>(used) + b.first, b.count,
                             b.pipeline < 0 ? 0u : static_cast<std::uint32_t>(b.pipeline) + 1u});
        stream.run_count = static_cast<std::uint32_t>(runs_.size()) - stream.first_run;
        stream.draw_at = place(r.at);
        const ParticlePush push{r.view_proj, modern ? modern->screen : glm::vec4(0.0f),
                                glm::vec4(modern ? 1.0f : 0.0f, 0.0f, modern ? modern->detail.y : 0.0f, 0.0f)};
        static_assert(sizeof(push) == sizeof(stream.push));
        std::memcpy(stream.push, &push, sizeof(push));
        used += count;
    }
    if (!particles_.stream_count) return nullptr;
    particles_.vertices = vertices_.data();
    particles_.vertex_count = static_cast<std::uint32_t>(used);
    particles_.runs = runs_.data();
    particles_.run_count = static_cast<std::uint32_t>(runs_.size());
    particles_.textures = textures_.data();
    particles_.texture_count = static_cast<std::uint32_t>(textures_.size());
    return &particles_;
}

} // namespace hailstone::render
