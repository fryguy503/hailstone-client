#include "app/night_life.h"

#include "core/game_dir.h"
#include "render/particle_renderer.h"
#include "render/scene_services.h"

namespace hailstone::app {

NightLife::NightLife(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir)
    : renderer_(render::make_scene_resource<render::ParticleRenderer>(vk, game, shader_dir)) {}

NightLife::NightLife(render::Renderer& renderer, const GameDir& game, const std::filesystem::path&)
    : portable_(std::make_unique<render::PortableParticles>(renderer, game)) {}

NightLife::~NightLife() = default;

void NightLife::prepare() {
    if (renderer_) renderer_->prepare(none_); // lets go of the buffers the glows outgrew
}

void NightLife::update(std::vector<assets::NightSwarm>& swarms, const assets::NightLifeRules& rules,
                       const render::NightLifeView& view) {
    render::night_glows(swarms, rules, view, glows_);
    render::night_lights(swarms, rules, view, lights_);
}

void NightLife::clear() {
    glows_.clear();
    lights_.clear();
}

void NightLife::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                       render::PortableParticleFrame* frame) {
    if (portable_ && shows()) portable_->append(draws, view_proj, view, none_, true, {}, frame, false, {}, glows_);
}

void NightLife::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                     const render::SceneLighting* modern) {
    if (renderer_ && shows())
        renderer_->draw(frame, view_proj, view, none_, render::kParticleGlow, {}, modern, false, {}, glows_);
}

} // namespace hailstone::app
