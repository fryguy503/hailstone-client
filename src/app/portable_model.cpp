#include "app/model_renderer.h"

#include <utility>

#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "render/portable_effects.h"
#include "assets/zone.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "game/effect_hooks.h"
#include "game/view_distance.h"
#include "platform/window.h"
#include "render/actor_draw.h"
#include "render/atmosphere.h"
#include "render/camera.h"
#include "render/portable_actors.h"
#include "render/portable_particles.h"
#include "render/portable_zone.h"
#include "render/readback.h"
#include "render/renderer.h"
#include "render/renderer_choice.h"
#include "render/scene_lighting.h"

namespace hailstone::app {
namespace {

void deliver(ModelCapture capture, std::vector<std::byte> rgba, render::ImageExtent size) {
    if (capture.sink) {
        size = render::prepare_readback(rgba, size, false, capture.max_width);
        capture.sink(std::move(rgba), size.width, size.height);
        return;
    }
    core::file_writer().post(capture.path, [path = capture.path, rgba = std::move(rgba), size,
                                          width = capture.max_width, comment = std::move(capture.comment)]() mutable {
        render::save_readback(std::move(path), std::move(rgba), size, false, width, false, 0, comment);
    });
}

class PortableModels final : public ModelRenderer {
public:
    PortableModels(render::RendererChoice& choice, const ModelScene& scene)
        : scene_(scene), renderer_(choice.start(scene.window, false, scene.validation)) {
        renderer_->set_msaa(scene.viewer ? scene.viewer->scene.msaa : render::SceneOptions{}.msaa);
        trim();
        if (!scene.viewer) return;
        if (scene.viewer->screenshot_generated)
            log::warn("--screenshot-generated: {} has no frame generation, saving the real frame", renderer_->name());
        if (scene.zone)
            zone_ = std::make_unique<render::PortableZone>(*renderer_, *scene.zone);
        else if (scene.viewer->modern)
            // The atlas still needs to include the actors when there is no surrounding scenery.
            zone_ = std::make_unique<render::PortableZone>(*renderer_, assets::Zone{});
        emitters_ = std::make_unique<ActorEmitters>(scene.game);
        glows_ = std::make_unique<ActorGlows>();
        sprites_ = std::make_unique<render::PortableParticles>(*renderer_, scene.game);
        clouds_ = std::make_unique<render::PortableParticles>(*renderer_, scene.game,
            [library = scene.library](const std::string& name) { return library->read_file(name); });
        glow_sprites_ = effect_sprites();
    }

    void trim() override {
        spell_.reset();
        actors_.reset();
        actors_ = std::make_unique<render::PortableActors>(*renderer_, scene_.library);
    }

    ActorEmitters& emitters() override { return *emitters_; }
    ActorGlows& glows() override { return *glows_; }
    std::optional<glm::vec3> texture_color(const std::string& name, bool cloud) const override {
        return (cloud ? clouds_ : sprites_)->texture_color(name);
    }
    bool dressed() const override { return actors_->instances() != 0; }

    bool begin(const game::ParticleSystem* particles, bool capture, int& width, int& height) override {
        scene_.window.framebuffer_size(size_.width, size_.height);
        if (!size_.width || !size_.height) return false;
        width = static_cast<int>(size_.width);
        height = static_cast<int>(size_.height);
        if (particles) {
            if (!spell_) spell_ = effect_sprites();
            spell_->request_textures(*particles);
        }
        if (emitters_) {
            sprites_->request_textures(emitters_->simulation());
            clouds_->request_textures(emitters_->cloud_simulation());
            glow_sprites_->request_textures(glows_->simulation());
        }
        // Only an explicit offline capture waits for sprites. Interactive frames use the latest completed uploads.
        auto upload = [capture](render::PortableParticles& system) {
            if (capture) system.wait_idle();
            system.upload_textures();
        };
        if (particles) upload(*spell_);
        if (emitters_) {
            upload(*sprites_);
            upload(*clouds_);
            upload(*glow_sprites_);
        }
        return true;
    }

    bool draw(const ModelFrame& data, ModelCapture capture) override {
        const auto& camera = data.camera;
        const auto& eye = camera.position;
        const int w = static_cast<int>(size_.width), h = static_cast<int>(size_.height);
        const auto projection = render::scene_projection(camera, w, h, data.view.far_plane);
        const auto view = camera.view();
        const auto vp = projection * view;
        const bool modern = data.lighting != nullptr;
        draws_.clear();
        if (scene_.zone)
            zone_->append(draws_, vp, eye, static_cast<std::uint64_t>(data.seconds * 1000.0),
                          modern ? render::ScenePass::Lit : render::ScenePass::Classic);
        const auto first_actor = draws_.size();
        actors_->append_models(vp, eye, data.draws, data.seconds);
        actors_->draws(draws_, modern); // a module without rhi::Actors: skinned on the CPU
        if (emitters_) {
            sprites_->append(draws_, vp, view, emitters_->simulation(), modern);
            clouds_->append(draws_, vp, view, emitters_->cloud_simulation(), modern);
            glow_sprites_->append(draws_, vp, view, glows_->simulation(), modern);
        }
        if (data.particles) spell_->append(draws_, vp, view, *data.particles, modern);

        const render::rhi::Effects* passes = nullptr;
        if (modern)
            passes = effects_.compose(draws_, *zone_, first_actor, camera, projection, w, h, data.seconds,
                                      scene_.viewer->scene, *data.lighting, {}, *data.sky, 0.0f, {}, true);
        // The characters (render/portable_actors.h), in the viewer's lighting: the modern one with the frame's shadow
        // atlas, else the classic full bright one with its armour floor.
        render::SceneLighting lighting = modern ? *data.lighting
                                                : scene_.viewer ? scene_.viewer->classic_lighting()
                                                                : render::classic_full_bright();
        render::ActorScene actor_scene;
        actor_scene.lighting = &lighting;
        actor_scene.view = data.view;
        actor_scene.opaque_at = static_cast<std::uint32_t>(first_actor);
        actor_scene.translucent_at = actor_scene.opaque_at;
        if (passes) {
            effects_.atlas_shadows(lighting);
            actor_scene.opaque_at = effects_.composed_before(first_actor);
            actor_scene.translucent_at = effects_.blended_begin();
            actor_scene.cascades = effects_.shadow_views();
            actor_scene.mirror = effects_.mirror_view();
        }
        if (scene_.viewer) {
            actor_scene.dye_boost = scene_.viewer->dye_boost;
            actor_scene.materials = modern && scene_.viewer->scene.quality.materials;
        }
        const auto* actors = actors_->finish(actor_scene);
        if (data.report)
            log::info("actors: {} instances, {} parts", actors_->instances(), actors ? actors->part_count : 0u);

        const auto& bg = data.view.fog_color;
        const float clear[]{bg.r, bg.g, bg.b, 1.0f};
        std::vector<std::byte> rgba;
        if (capture.requested()) rgba.resize(std::size_t{size_.width} * size_.height * 4);
        const auto pixels = std::span(reinterpret_cast<std::uint8_t*>(rgba.data()), rgba.size());
        if (!renderer_->present(size_.width, size_.height, draws_, clear, pixels, passes, nullptr, nullptr, actors))
            return false;
        if (!rgba.empty()) deliver(std::move(capture), std::move(rgba), size_);
        return true;
    }

private:
    std::unique_ptr<render::PortableParticles> effect_sprites() {
        return std::make_unique<render::PortableParticles>(*renderer_, scene_.game,
            [](const std::string& name) { return game::read_extra_effect_texture(name); });
    }

    ModelScene scene_;
    std::unique_ptr<render::Renderer> renderer_;
    std::unique_ptr<render::PortableZone> zone_;
    std::unique_ptr<render::PortableActors> actors_;
    std::unique_ptr<ActorEmitters> emitters_;
    std::unique_ptr<ActorGlows> glows_;
    std::unique_ptr<render::PortableParticles> sprites_, clouds_, glow_sprites_, spell_;
    render::ImageExtent size_{};
    std::vector<render::rhi::Draw> draws_;
    render::PortableEffects effects_;
};

} // namespace

std::unique_ptr<ModelRenderer> make_model_renderer(render::RendererChoice& choice, const ModelScene& scene) {
    if (choice.portable()) return std::make_unique<PortableModels>(choice, scene);
    return make_scene_model_renderer(choice.scene(), scene);
}

} // namespace hailstone::app
