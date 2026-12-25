#pragma once

// Private to the same-build scene adapters. Each device returns its owning
// module's factories, so the client never links the renderer's code.
#include <type_traits>
#include <utility>

#include "render/actor_renderer.h"
#include "render/point_shadow_pass.h"
#include "render/scene_device.h"
#include "render/sky_renderer.h"
#include "render/upscaler_provider.h"
#include "render/zone_renderer.h"

namespace hailstone::ui { struct SceneServices; }

namespace hailstone::render {

class FireRenderer;
class FloraRenderer;
class ObjectRenderer;
class ParticleRenderer;
class SceneRecorder;
class SpawnRenderer;
class SpellFxRenderer;
class SunShadows;
class TargetRingRenderer;
class WeatherRenderer;
class WorldDecalRenderer;
class WorldGeometryRenderer;
class UploadBatch;

struct SceneServices {
    using Path = std::filesystem::path;
    const ui::SceneServices& (*ui)();
    decltype(&render::load_upscaler_setting) load_upscaler_setting;
    std::vector<BuiltInUpscaler> (*built_in_upscalers)(); // the renderer's own, beside the client's
    decltype(&render::zone_render_options) zone_render_options;
    decltype(&ZoneRenderer::device_inputs) zone_device_inputs;
    ZoneRenderer::Prepare prepare_zone;
    decltype(&render::sync_point_shadows) sync_point_shadows;
    decltype(&render::apply_point_shadows) apply_point_shadows;
    decltype(&render::plan_point_shadows) plan_point_shadows;
    decltype(&render::draw_point_shadows) draw_point_shadows;
    decltype(&render::record_shadow_maps) record_shadow_maps;
    decltype(&ActorRenderer::render_pose) render_pose;

    virtual platform::VulkanWindowView window(const platform::Window&) const = 0;
    virtual std::unique_ptr<SceneDevice> device(const platform::Window&, bool, DeviceOptions,
        std::unique_ptr<UpscalerProvider>, VkContextIO) const = 0;
    virtual std::unique_ptr<VkContext> context(const platform::Window&, bool,
        std::unique_ptr<UpscalerProvider>, DeviceOptions, VkContextIO) const = 0;

    virtual std::unique_ptr<FireRenderer> create(std::type_identity<FireRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<WorldGeometryRenderer> create(std::type_identity<WorldGeometryRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<WorldDecalRenderer> create(std::type_identity<WorldDecalRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<WeatherRenderer> create(std::type_identity<WeatherRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<SpawnRenderer> create(std::type_identity<SpawnRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<TargetRingRenderer> create(std::type_identity<TargetRingRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<SpellFxRenderer> create(std::type_identity<SpellFxRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<ObjectRenderer> create(std::type_identity<ObjectRenderer>, VkContext& vk, const Path& shaders) const = 0;
    virtual std::unique_ptr<UploadBatch> create(std::type_identity<UploadBatch>, VkContext& vk) const = 0;
    virtual std::unique_ptr<SceneRecorder> create(std::type_identity<SceneRecorder>, VkContext& vk, bool scene = true) const = 0;
    virtual std::unique_ptr<SunShadows> create(std::type_identity<SunShadows>, VkContext& vk) const = 0;
    virtual std::unique_ptr<ActorRenderer> create(std::type_identity<ActorRenderer>, VkContext& vk,
        std::shared_ptr<const assets::CharacterLibrary> library, const Path& shaders,
        std::unique_ptr<ActorRenderer::Kept> kept = nullptr, bool scene = true) const = 0;
    virtual std::unique_ptr<SkyRenderer> create(std::type_identity<SkyRenderer>, VkContext& vk, const assets::Sky& sky,
        const Path& shaders, const GameDir* game = nullptr, std::string_view zone = {}, SkyRenderer::Cache* cache = nullptr) const = 0;
    virtual std::unique_ptr<FloraRenderer> create(std::type_identity<FloraRenderer>, VkContext& vk,
        const assets::Zone& zone, const Path& shaders) const = 0;
    virtual std::unique_ptr<ZoneRenderer> create(std::type_identity<ZoneRenderer>, VkContext& vk,
        const assets::Zone& zone, const Path& shaders, const ZoneRenderOptions& options = {}) const = 0;
    // From what prepare_zone built on any thread.
    virtual std::unique_ptr<ZoneRenderer> create(std::type_identity<ZoneRenderer>, VkContext& vk,
        ZoneRenderer::PreparedPtr prepared, const Path& shaders) const = 0;
    virtual std::unique_ptr<ParticleRenderer> create(std::type_identity<ParticleRenderer>, VkContext& vk,
        const GameDir& game, const Path& shaders, bool scene = true) const = 0;

protected:
    SceneServices();
    ~SceneServices() = default;
};

template<class T, class... Args>
std::unique_ptr<T> make_scene_resource(VkContext& vk, Args&&... args) {
    return vk.services().create(std::type_identity<T>{}, vk, std::forward<Args>(args)...);
}

} // namespace hailstone::render
