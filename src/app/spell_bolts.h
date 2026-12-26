#pragma once

// The modern lighting's spell bolts and comets in the game (game/spell_projectiles.h): fed the spell effect cues
// before SpellParticles takes them (the impact stage of another's projectile waits for it to arrive: the cue's
// delay), the player's own casts and the server's spell missiles; drawn by render::SpellFxRenderer; lighting what
// they pass. Nothing of it in the classic lighting.

#include <cstdint>
#include <functional>
#include <optional>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "game/light_list.h"
#include "game/spell_projectiles.h"
#include "render/fx_geometry.h"
#include "render/portable_fx.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class VkContext; class SpellFxRenderer; struct FrameInfo; struct SceneLighting; }

namespace hailstone::net { class GameConnection; struct SpellEffectCue; }

namespace hailstone::app {

// The projectiles' pieces to draw at `now` (appended to `out`), and their lights, the `max` brightest: shared by the
// game and the viewer's --spell-bolt.
void projectile_pieces(const game::SpellProjectiles& projectiles, double now, std::vector<render::SpellFxPiece>& out);
std::vector<game::LightSource> projectile_lights(const game::SpellProjectiles& projectiles, double now, std::size_t max,
                                                std::optional<glm::vec3> camera = std::nullopt);

class SpellBolts {
public:
    SpellBolts(render::VkContext& vk, const std::filesystem::path& shader_dir);
    SpellBolts(render::Renderer& renderer, const std::filesystem::path& shader_dir);
    ~SpellBolts();

    // --spell-bolt has no server missile. Throw the spell across the view every 2.5 seconds.
    bool set_viewer_spell(const GameDir& game, int spell);
    void update_viewer(const glm::vec3& eye, const glm::vec3& forward, double now);
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& camera);

    // The frame's cues, before the spell particles take them: sets the impact cues' delays.
    void take_cues(const net::GameConnection& conn, std::span<net::SpellEffectCue> cues, double now);
    // A server missile was added (MissileList serial): true when a spell projectile follows it instead of its model.
    bool missile(std::uint32_t serial, std::uint32_t source, std::uint32_t target, double now);
    // `missile_at`: a followed missile's place, while it flies.
    void update(const net::GameConnection& conn, double now,
                const std::function<std::optional<glm::vec3>(std::uint32_t serial)>& missile_at);
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
              const render::SceneLighting& lighting, float glow);
    bool shows() const { return renderer_ && !pieces_.empty(); } // anything to draw
    void clear();

    bool follows(std::uint32_t serial) const { return projectiles_.follows(serial); }
    // game::SpellProjectiles::set_wanted.
    void set_wanted(game::SpellProjectiles::Wanted wanted) { projectiles_.set_wanted(std::move(wanted)); }
    const game::SpellProjectiles& projectiles() const { return projectiles_; }
    // Hides a projectile an extension's look flies in place of (SpellParticles::update_projectiles), then makes
    // the frame's pieces again.
    void hide(std::span<const std::uint32_t> ids);
    // Their light: one at each projectile's head, a flash at each burst, strongest round the camera first.
    std::vector<game::LightSource> lights(std::size_t max, const glm::vec3& camera) const;

private:
    void step(double now, const game::ProjectileWorld& world);
    game::SpellProjectiles projectiles_;
    std::vector<render::SpellFxPiece> pieces_;
    std::unique_ptr<render::SpellFxRenderer> renderer_;
    std::unique_ptr<render::PortableFx> portable_;
    std::uint32_t viewer_spell_ = 0;
    game::ProjectileStyle viewer_style_;
    glm::vec3 viewer_from_{0.0f}, viewer_to_{0.0f};
    double viewer_next_ = 0.0;
    bool was_casting_ = false;
    double now_ = 0.0;
};

} // namespace hailstone::app
