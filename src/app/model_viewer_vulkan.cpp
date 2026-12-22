#include "render/scene_services.h"
#include "app/model_renderer.h"

#include <stdexcept>
#include <utility>

#include "app/actor_emitters.h"
#include "app/actor_glows.h"
#include "core/log.h"
#include "game/effect_hooks.h"
#include "game/view_distance.h"
#include "platform/paths.h"
#include "render/actor_renderer.h"
#include "render/camera.h"
#include "render/particle_renderer.h"
#include "render/scene_lighting.h"
#include "render/temporal.h"
#include "render/scene_abi.h"
#include "render/scene_device.h"
#include "render/shadows.h"
#include "render/zone_renderer.h"

namespace hailstone::app {
namespace {

class VulkanModels final : public ModelRenderer {
public:
    VulkanModels(const render::SceneApi& pipeline, const ModelScene& scene)
        : pipeline_(pipeline), scene_(scene),
          context_(pipeline.services().context(scene.window, scene.validation, nullptr, {}, render::default_vk_context_io())),
          vk_(*context_), shaders_(platform::shaders_dir()) {
        if (scene.viewer) vk_.set_scene_options(scene.viewer->scene, shaders_);
        else vk_.set_scene_options(render::SceneOptions{}, shaders_);
        if (scene.zone) zone_ = render::make_scene_resource<render::ZoneRenderer>(vk_, *scene.zone, shaders_);
        trim();
        if (scene.viewer) {
            emitters_ = std::make_unique<ActorEmitters>(vk_, scene.game, shaders_);
            emitters_->set_texture_reader([library = scene.library](const std::string& name) {
                return library->read_file(name);
            }, true);
            glows_ = std::make_unique<ActorGlows>(vk_, scene.game, shaders_);
        }
    }

    void trim() override {
        spell_.reset();
        actors_.reset();
        actors_ = render::make_scene_resource<render::ActorRenderer>(vk_, scene_.library, shaders_);
        if (!scene_.viewer) return;
        actors_->set_dye_boost(scene_.viewer->dye_boost);
        if (!scene_.viewer->modern) actors_->set_lighting(scene_.viewer->classic_lighting());
    }

    ActorEmitters& emitters() override { return *emitters_; }
    ActorGlows& glows() override { return *glows_; }
    std::optional<glm::vec3> texture_color(const std::string& name, bool cloud) const override {
        return emitters_->texture_color(name, cloud);
    }
    std::uint32_t shadow_size() const override { return vk_.shadows_enabled() ? vk_.shadow_size() : 0; }
    bool dressed() const override { return actors_->stats().undressed == 0; }

    bool begin(const game::ParticleSystem* particles, bool, int& width, int& height) override {
        if (particles) {
            if (!spell_) {
                spell_ = render::make_scene_resource<render::ParticleRenderer>(vk_, scene_.game, shaders_);
                spell_->set_texture_reader([](const std::string& name) {
                    return game::read_extra_effect_texture(name);
                }, true);
            }
            spell_->prepare(*particles);
        }
        frame_ = vk_.begin_frame_commands();
        if (!frame_) return false;
        width = static_cast<int>(frame_->extent.width);
        height = static_cast<int>(frame_->extent.height);
        return true;
    }

    bool draw(const ModelFrame& data, ModelCapture capture) override {
        if (capture.requested()) {
            using Mode = render::VkContext::ScreenshotMode;
            vk_.screenshot_generated(capture.generated);
            const bool asked = capture.sink ? vk_.request_frame(std::move(capture.sink))
                : vk_.request_screenshot(std::move(capture.path), capture.max_width,
                                         capture.synchronous ? Mode::Capture : Mode::File, std::move(capture.comment));
            if (!asked) throw std::runtime_error("This display's frames cannot be saved");
        }

        const int width = static_cast<int>(frame_->extent.width), height = static_cast<int>(frame_->extent.height);
        const auto& camera = data.camera;
        const auto& view = data.view;
        const auto draws = data.draws;
        const double t = data.seconds;
        const bool modern = data.lighting != nullptr;
        const glm::mat4 plain_proj = camera.projection(width, height, view.far_plane);
        const glm::mat4 vp = render::jittered(plain_proj, vk_.projection_jitter()) * camera.view();
        const auto prepare = [&] {
            actors_->set_time(t);
            if (zone_) zone_->stream_textures(*frame_, camera.position);
            if (!modern) return;
            auto& lighting = *data.lighting;
            if (zone_) {
                zone_->update_ray_light(*frame_, lighting);
                zone_->set_lighting(lighting);
                zone_->share_light_grid(*frame_);
                zone_->set_shadow_time(t);
            }
            actors_->set_lighting(lighting);
            actors_->prepare(*frame_, draws);
            if (lighting.shadow_params.x > 0.0f) {
                render::ShadowMoverPlan every_cascade;
                render::ShadowMovers{}.plan_whole((1u << render::kShadowCascades) - 1u, every_cascade);
                pipeline_.services().record_shadow_maps(vk_, *frame_, nullptr, false, zone_.get(), actors_.get(), nullptr,
                                           &every_cascade, false, false, nullptr);
            }
        };
        const auto reflection = [&] {
            vk_.set_temporal_view(camera.view(), plain_proj);
            if (zone_ && modern) zone_->prepare_reflection(*frame_, vp, camera.position, {}, actors_.get());
        };
        const auto begin_scene = [&] {
            vk_.begin_scene(*frame_, glm::vec4(view.fog_color, 1.0f));
            if (modern) vk_.set_ao_view(camera.ao_view(width, height, view.far_plane));
        };
        pipeline_.prepare({prepare, {}, {}, reflection, begin_scene});
        const bool mirror = zone_ && modern && scene_.viewer->scene.quality.reflections && zone_->water_in_view(vp);
        const auto depth = [&] {
            if (!zone_ || !modern || !scene_.viewer->scene.depth_prepass) return;
            zone_->draw_depth(*frame_, vp, camera.position, view, t);
            if (zone_->gpu_visibility()) zone_->cull_opaque(*frame_);
            zone_->draw_depth_late(*frame_, vp, camera.position, view, t);
        };
        const auto colour = [&] {
            if (zone_) zone_->draw(*frame_, vp, camera.position, view, t,
                                   mirror ? render::ZonePhase::Opaque : render::ZonePhase::All);
        };
        const auto actors = [&] {
            if (modern) actors_->draw_prepared(*frame_, vp, camera.position, view);
            else actors_->draw(*frame_, vp, camera.position, view, draws);
        };
        const auto snapshot = [&] { if (mirror) vk_.begin_translucent(*frame_, true); };
        const auto water = [&] {
            if (mirror) zone_->draw(*frame_, vp, camera.position, view, t, render::ZonePhase::Translucent);
        };
        const auto effects = [&] {
            const float glow = modern ? render::kParticleGlow : 1.0f;
            if (emitters_) emitters_->draw(*frame_, vp, camera.view(), glow);
            if (glows_) glows_->draw(*frame_, vp, camera.view(), glow);
            if (data.particles) spell_->draw(*frame_, vp, camera.view(), *data.particles, glow);
        };
        pipeline_.record({modern}, {{}, depth, colour, {}, actors, {}, snapshot, {}, water, effects, {}});
        vk_.end_frame(*frame_);
        if (data.report)
            log::info("actors: {} instances, {} draws, {} textures, {:.3f} ms CPU", actors_->stats().instances,
                      actors_->stats().draws, actors_->stats().textures, actors_->stats().cpu_ms);
        return true;
    }

private:
    const render::SceneApi& pipeline_;
    ModelScene scene_;
    std::unique_ptr<render::VkContext> context_;
    render::VkContext& vk_;
    std::filesystem::path shaders_;
    std::optional<render::FrameInfo> frame_;
    std::unique_ptr<render::ZoneRenderer> zone_;
    std::unique_ptr<render::ActorRenderer> actors_;
    std::unique_ptr<render::ParticleRenderer> spell_;
    std::unique_ptr<ActorEmitters> emitters_;
    std::unique_ptr<ActorGlows> glows_;
};

} // namespace

std::unique_ptr<ModelRenderer> make_scene_model_renderer(const render::SceneApi& api, const ModelScene& scene) {
    return std::make_unique<VulkanModels>(api, scene);
}

} // namespace hailstone::app
