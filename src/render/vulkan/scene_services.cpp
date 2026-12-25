#include "render/scene_services.h"

#include "render/gpu.h"
#include "render/fire_renderer.h"
#include "render/flora_renderer.h"
#include "render/object_renderer.h"
#include "render/particle_renderer.h"
#include "render/scene_recorder.h"
#include "render/spawn_renderer.h"
#include "render/spell_fx_renderer.h"
#include "render/sun_shadow_pass.h"
#include "render/target_ring_renderer.h"
#include "render/weather_renderer.h"
#include "render/world_decal_renderer.h"
#include "render/world_geometry_renderer.h"
#ifdef HAILSTONE_METAL_MODULE
#include "render/metal/metalfx.h"
#endif

namespace hailstone::ui { const SceneServices& scene_services(); }

namespace hailstone::render {

SceneServices::SceneServices()
    : ui(ui::scene_services),
#ifdef HAILSTONE_METAL_MODULE
      // Third-party providers accept Vulkan handles. The native device has its own (render/metal/metalfx.h).
      load_upscaler_setting(metal::load_upscaler),
      built_in_upscalers(metal::built_in_upscalers),
#else
      load_upscaler_setting(render::load_upscaler_setting),
      built_in_upscalers([] { return std::vector<BuiltInUpscaler>{}; }),
#endif
      zone_render_options(render::zone_render_options),
      zone_device_inputs(ZoneRenderer::device_inputs),
      prepare_zone(ZoneRenderer::prepare),
      sync_point_shadows(render::sync_point_shadows),
      apply_point_shadows(render::apply_point_shadows),
      plan_point_shadows(render::plan_point_shadows),
      draw_point_shadows(render::draw_point_shadows),
      record_shadow_maps(render::record_shadow_maps),
      render_pose(ActorRenderer::render_pose) {}

namespace {

class VulkanServices final : public SceneServices {
public:
    platform::VulkanWindowView window(const platform::Window& host) const override { return host; }
    std::unique_ptr<SceneDevice> device(const platform::Window& host, bool validation, DeviceOptions options,
            std::unique_ptr<UpscalerProvider> provider, VkContextIO io) const override {
        return std::make_unique<SceneDevice>(host, validation, options, std::move(provider), std::move(io));
    }
    std::unique_ptr<VkContext> context(const platform::Window& host, bool validation,
            std::unique_ptr<UpscalerProvider> provider, DeviceOptions options, VkContextIO io) const override {
        return std::make_unique<VkContext>(host, validation, std::move(provider), options, std::move(io));
    }

    std::unique_ptr<FireRenderer> create(std::type_identity<FireRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<FireRenderer>(vk, shaders);
    }
    std::unique_ptr<WorldGeometryRenderer> create(std::type_identity<WorldGeometryRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<WorldGeometryRenderer>(vk, shaders);
    }
    std::unique_ptr<WorldDecalRenderer> create(std::type_identity<WorldDecalRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<WorldDecalRenderer>(vk, shaders);
    }
    std::unique_ptr<WeatherRenderer> create(std::type_identity<WeatherRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<WeatherRenderer>(vk, shaders);
    }
    std::unique_ptr<SpawnRenderer> create(std::type_identity<SpawnRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<SpawnRenderer>(vk, shaders);
    }
    std::unique_ptr<TargetRingRenderer> create(std::type_identity<TargetRingRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<TargetRingRenderer>(vk, shaders);
    }
    std::unique_ptr<SpellFxRenderer> create(std::type_identity<SpellFxRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<SpellFxRenderer>(vk, shaders);
    }
    std::unique_ptr<ObjectRenderer> create(std::type_identity<ObjectRenderer>, VkContext& vk, const Path& shaders) const override {
        return std::make_unique<ObjectRenderer>(vk, shaders);
    }
    std::unique_ptr<UploadBatch> create(std::type_identity<UploadBatch>, VkContext& vk) const override {
        return std::make_unique<UploadBatch>(vk);
    }
    std::unique_ptr<SceneRecorder> create(std::type_identity<SceneRecorder>, VkContext& vk, bool scene) const override {
        return std::make_unique<SceneRecorder>(vk, scene);
    }
    std::unique_ptr<SunShadows> create(std::type_identity<SunShadows>, VkContext&) const override {
        return std::make_unique<SunShadows>();
    }
    std::unique_ptr<ActorRenderer> create(std::type_identity<ActorRenderer>, VkContext& vk,
        std::shared_ptr<const assets::CharacterLibrary> library, const Path& shaders,
        std::unique_ptr<ActorRenderer::Kept> kept, bool scene) const override {
        return std::make_unique<ActorRenderer>(vk, std::move(library), shaders, std::move(kept), scene);
    }
    std::unique_ptr<SkyRenderer> create(std::type_identity<SkyRenderer>, VkContext& vk, const assets::Sky& sky,
        const Path& shaders, const GameDir* game, std::string_view zone, SkyRenderer::Cache* cache) const override {
        return std::make_unique<SkyRenderer>(vk, sky, shaders, game, zone, cache);
    }
    std::unique_ptr<FloraRenderer> create(std::type_identity<FloraRenderer>, VkContext& vk,
        const assets::Zone& zone, const Path& shaders) const override {
        return std::make_unique<FloraRenderer>(vk, zone, shaders);
    }
    std::unique_ptr<ZoneRenderer> create(std::type_identity<ZoneRenderer>, VkContext& vk,
        const assets::Zone& zone, const Path& shaders, const ZoneRenderOptions& options) const override {
        return std::make_unique<ZoneRenderer>(vk, zone, shaders, options);
    }
    std::unique_ptr<ZoneRenderer> create(std::type_identity<ZoneRenderer>, VkContext& vk,
        ZoneRenderer::PreparedPtr prepared, const Path& shaders) const override {
        return std::make_unique<ZoneRenderer>(vk, std::move(prepared), shaders);
    }
    std::unique_ptr<ParticleRenderer> create(std::type_identity<ParticleRenderer>, VkContext& vk,
        const GameDir& game, const Path& shaders, bool scene) const override {
        return std::make_unique<ParticleRenderer>(vk, game, shaders, scene);
    }
};

} // namespace

const SceneServices& scene_services() {
    static const VulkanServices services;
    return services;
}

const SceneServices& VkContext::services() const { return scene_services(); }

} // namespace hailstone::render
