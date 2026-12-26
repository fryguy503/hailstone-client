#pragma once

// Server-placed legacy particle clouds (type-53 switches). Their effect number
// selects stage 2 of spells.eff, with sprites supplied by gequip.s3d.

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "game/doors.h"
#include "game/particles.h"
#include "render/portable_particles.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class VkContext; class ParticleRenderer; struct FrameInfo; struct SceneLighting; }
namespace hailstone::assets { class PfsArchive; }

namespace hailstone::app {

class SwitchParticles {
public:
    using Effect = std::array<std::optional<assets::EmitterDefinition>, 3>;
    // Headless constructor: the same lifecycle and simulation without a renderer.
    explicit SwitchParticles(std::vector<Effect> effects);
    explicit SwitchParticles(const GameDir& game);
    SwitchParticles(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir);
    SwitchParticles(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir);
    ~SwitchParticles();
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view, bool modern,
                render::PortableParticleFrame* frame = nullptr);

    bool start(const game::Door& door, std::int32_t effect, std::uint8_t level = 255);
    bool active(const game::Door& door) const;
    void stop(const game::Door& door);
    // A replacement OP_SpawnDoor list can remove emitters without a state change.
    void reconcile(std::span<const game::Door> doors);
    void clear();
    void update(float dt, const glm::vec3& viewer);
    void set_density(float density);
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
              float glow = 1.0f, const render::SceneLighting* modern = nullptr);
    // Whether any particle shows in the modern stream (render::particles_in_view).
    bool in_view(const glm::mat4& view_proj) const;
    const game::ParticleSystem& simulation() const { return particles_; }

private:
    void set_effects(std::vector<Effect> effects);
    struct Live {
        std::int32_t effect = 0;
        glm::vec3 position{0.0f};
    };
    std::vector<std::array<std::size_t, 3>> effects_;
    std::array<std::optional<Live>, 256> live_{};
    game::ParticleSystem particles_{std::vector<assets::EmitterDefinition>{assets::EmitterDefinition{}}};
    float density_ = 1.0f;
    std::shared_ptr<const assets::PfsArchive> archive_;
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::unique_ptr<render::PortableParticles> portable_;
    render::VkContext* vk_ = nullptr;
    const GameDir* game_ = nullptr;
    std::filesystem::path shader_dir_;
};

} // namespace hailstone::app
