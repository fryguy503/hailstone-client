#pragma once

// The zone's standing particle emitters: the flames and smoke of torches,
// lanterns and braziers (classic zones' 0x34 particle clouds on the placed
// objects' skeleton nodes; assets/wld_particles.h, Zone::particle_fixtures)
// and an EQG zone's environment emitters (assets/zone_fires.h). One
// persistent game::ParticleSystem emitter per fixture, emitting at the
// distance-scaled rate, drawn by render::ParticleRenderer with the textures
// from the zone's archives. Unlike the spell particles they ignore the ini's
// SpellParticleDensity / SpellParticleOpacity (the WLD list is created without
// them).
//
// The flame clouds (assets::flame_emitter_hue) are kept apart from the rest, so
// the modern lighting can leave them out for its own flames (fires(): each one's
// size, measured by running its cloud for one particle lifetime: measure_flame_cloud).

#include <filesystem>
#include <memory>
#include <string_view>
#include <map>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "assets/zone_fires.h"
#include "game/login_scene_camera.h"
#include "game/particles.h"
#include "render/portable_particles.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class VkContext; class ParticleRenderer; struct FrameInfo; struct SceneLighting; }
namespace hailstone::assets { struct Zone; }

namespace hailstone::app {

// The longest a flame cloud is burnt before it is measured, s.
inline constexpr float kMaxFlameWarmup = 8.0f;

// A flame cloud's flame (base relative to the node's origin): a fresh emitter of `definition` at the node's rotation
// in `sim` (cleared first), burnt for one particle lifetime (at least 1 s, at most kMaxFlameWarmup) and then measured
// over a second of its bright particles. The sprites are teardrops filling about the middle of their quads. A default
// ZoneFire when the definition is out of range or shows nothing bright.
assets::ZoneFire measure_flame_cloud(game::ParticleSystem& sim, std::uint32_t definition, const glm::mat4& node);

class ZoneParticles {
public:
    // The simulation is independent of the device. The first constructor needs no renderer.
    explicit ZoneParticles(const assets::Zone& zone);
    // `zone` must outlive this (its archives supply the textures).
    ZoneParticles(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                  const assets::Zone& zone);
    ZoneParticles(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir,
                  const assets::Zone& zone);
    ~ZoneParticles();
    // The renderer of a simulation made without one (it may be made on another thread), on the device's thread.
    void make_renderer(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir);
    void make_renderer(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir);
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view, bool modern,
                render::PortableParticleFrame* frame = nullptr);

    bool empty() const { return particles_.emitters().empty(); }
    std::size_t emitters() const { return particles_.emitters().size(); }
    // Advances the emitters by dt seconds for a viewer at `viewer`, then loads
    // any texture they need (call outside a frame).
    // True once when a timed flame finishes emitting.
    bool update(float dt, const glm::vec3& viewer);
    // Without `flames`, the flame clouds are left out. `modern`: render::ParticleRenderer::draw's.
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view, float glow = 1.0f,
              bool flames = true, const render::SceneLighting* modern = nullptr);
    // Whether any particle but the flame clouds' shows in the modern stream (render::particles_in_view).
    bool in_view(const glm::mat4& view_proj) const;
    // EnvironmentParticleDensity: what the clouds emit from now on scales with it (0 nothing).
    void set_density(float density) {
        density_ = density;
        particles_.set_fixture_density(density);
    }
    // Named replacements keep their particle sprites. Their light follows the measured flame.
    struct Replacement {
        std::string name;
        glm::vec3 position{};
        double seconds = -1.0; // stopped, 0 persistent, positive remaining time
    };
    using Replacements = std::map<std::uint32_t, Replacement>;
    const Replacements& replacements() const { return replaced_; }
    void restore(const Replacements& changes);
    std::vector<assets::ZoneFire> light_sources(const std::vector<assets::ZoneFire>& meshes) const;
    bool update_named_emitter(std::string_view name, const glm::vec3& position, std::int32_t lifetime_ms,
                              float remaining_seconds = 0.0f);
    // The flame clouds as flames: where each stands and how big it burns.
    const std::vector<assets::ZoneFire>& fires() const { return fires_; }
    // The zone's emitters as spheres the login camera keeps out of: each at its place with half its largest particle
    // size (width, height and their ends) for a radius. Fixed once the emitters are made.
    std::vector<game::SceneObstacle> obstacles() const;

private:
    game::ParticleSystem particles_;
    const assets::Zone& zone_;
    float density_ = 1.0f;
    std::vector<std::uint8_t> flame_definitions_;
    std::vector<std::uint8_t> flame_; // per emitter: 1 a flame cloud
    std::vector<assets::ZoneFire> fires_;
    std::vector<std::uint32_t> fire_fixture_keys_;
    Replacements replaced_;
    std::map<std::uint32_t, assets::ZoneFire> measured_; // named flames relative to their original node
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::unique_ptr<render::PortableParticles> portable_;
};

} // namespace hailstone::app
