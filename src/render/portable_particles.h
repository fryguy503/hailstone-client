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

#include "render/rhi.h"

namespace hailstone { class GameDir; }
namespace hailstone::game { class ParticleSystem; }

namespace hailstone::render {

class Renderer;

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
    void append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                const game::ParticleSystem& particles, bool modern, std::span<const std::uint8_t> hidden = {});
    void wait_idle(); // Offline tools and tests only.

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace hailstone::render
