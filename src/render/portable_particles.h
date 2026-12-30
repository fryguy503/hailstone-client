#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "render/particle_build.h"
#include "render/rhi.h"

namespace hailstone { class GameDir; }
namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

class Renderer;
class PortableParticleFrame;

// One particle system per owner. The game folder, renderer and anything read by the loader
// outlive this object. Only the loader thread calls the optional archive reader.
class PortableParticles {
public:
    using TextureReader = std::function<std::optional<std::vector<std::byte>>(const std::string&)>;
    PortableParticles(Renderer& renderer, const GameDir& game, TextureReader reader = {});
    ~PortableParticles();
    PortableParticles(const PortableParticles&) = delete;
    PortableParticles& operator=(const PortableParticles&) = delete;

    void request_textures(const game::ParticleSystem& particles);
    void upload_textures();
    std::optional<glm::vec3> texture_color(const std::string& name) const;
    // Submit before the next append. Texture requests never wait on file reads.
    // With `frame` and a module that draws them itself (Renderer::draws_particles), they add no draws: the layer's
    // stream is deferred there and built with the frame's lighting, as the Vulkan renderer builds it (`air`: the
    // zone's layer, with the air's motes; `glows`: kept by the caller until then, and drawn by such a module alone).
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                const game::ParticleSystem& particles, bool modern, std::span<const std::uint8_t> hidden = {},
                PortableParticleFrame* frame = nullptr, bool air = false, const SpellFill& spell_fill = {},
                std::span<const NightGlow> glows = {});
    // The module's: the textures by slot (slot 0 white), and the layer's stream written where `room` gives
    // (ParticleStreamBuilder::build, asked once for the most it may write; the slots' looks this layer's).
    std::span<const rhi::Texture> texture_table();
    std::uint32_t build_stream(const ParticleStreamScene& scene, const game::ParticleSystem& particles,
                               const ParticleStreamBuilder::Room& room, std::vector<ParticleBatch>& batches);
    void wait_idle(); // Offline tools and tests only.

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
