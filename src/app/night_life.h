#pragma once

// The zone's fireflies and will-o-wisps (docs/graphics.md "Fireflies and wisps"): the frame's glows and lights
// (render/night_life.h) and the particle layer that draws them. A layer of its own, as a zone without torches has no
// renderer for its particles. Modern lighting only.

#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "assets/night_swarms.h"
#include "game/light_list.h"
#include "game/particles.h"
#include "render/night_life.h"
#include "render/portable_particles.h"

namespace hailstone { class GameDir; }
namespace hailstone::render { class VkContext; class ParticleRenderer; struct FrameInfo; struct SceneLighting; }

namespace hailstone::app {

class NightLife {
public:
    NightLife(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir);
    NightLife(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir);
    ~NightLife();

    // Outside a frame.
    void prepare();
    // This frame's glows and lights, from the swarms near the player (reordered).
    void update(std::vector<assets::NightSwarm>& swarms, const assets::NightLifeRules& rules,
                const render::NightLifeView& view);
    void clear();
    bool shows() const { return !glows_.empty(); }
    std::span<const game::LightSource> lights() const { return lights_; }

    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                render::PortableParticleFrame* frame);
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
              const render::SceneLighting* modern);

private:
    game::ParticleSystem none_; // without emitters: the layer has glows alone
    std::vector<render::NightGlow> glows_;
    std::vector<game::LightSource> lights_;
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::unique_ptr<render::PortableParticles> portable_;
};

} // namespace hailstone::app
