#pragma once

// The native scene's UI resources are owned by the module that made its
// device. These calls share the scene's build and lifetime.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

#include <volk.h>
#include <vk_mem_alloc.h>

struct ImDrawData;
namespace hailstone::assets { struct Image; }
namespace hailstone::render {
class VkContext;
struct Buffer;
struct FrameInfo;
struct Texture;
}
namespace hailstone::app {
class ItemPreviewTargets;
class NameplateLayer;
}

namespace hailstone::ui {

class SceneImGui {
public:
    virtual ~SceneImGui() = default;
    virtual void attach(render::VkContext& vk) = 0;
    virtual void release(render::VkContext& vk) = 0;
    virtual void new_frame(render::VkContext& vk) = 0;
    // A failed capture must never be reused as a cached HUD.
    virtual bool draw(ImDrawData& data, const render::FrameInfo& frame) = 0;
};

struct SceneServices {
    std::unique_ptr<SceneImGui> (*imgui)();
    std::unique_ptr<app::NameplateLayer> (*nameplates)(render::VkContext&, const std::filesystem::path&);
    std::unique_ptr<app::ItemPreviewTargets> (*preview)(render::VkContext&, const std::filesystem::path&);

    VkSampler (*create_sampler)(render::VkContext&, const char*);
    void (*destroy_sampler)(render::VkContext&, VkSampler);
    VkDescriptorSet (*upload)(render::VkContext&, const assets::Image&, render::Texture&);
    void (*destroy)(render::VkContext&, VkDescriptorSet, render::Texture&);
    void (*retire)(render::VkContext&, VkDescriptorSet, render::Texture, std::uint32_t frames_ahead);

    VkDescriptorSet (*add_texture)(VkImageView, VkImageLayout);
    void (*remove_texture)(VkDescriptorSet);
    void (*create_web_image)(render::VkContext&, std::uint16_t, std::uint16_t, VkImage&, VmaAllocation&, VkImageView&);
    void (*destroy_web_image)(render::VkContext&, VkImage, VmaAllocation, VkImageView);
    VkResult (*ensure_web_staging)(render::VkContext&, VkDeviceSize, render::Buffer&, void*&);
    VkResult (*flush_web_staging)(render::VkContext&, const render::Buffer&, VkDeviceSize);
    void (*destroy_web_staging)(render::VkContext&, render::Buffer&);
    void (*copy_web_pixels)(VkCommandBuffer, VkBuffer, VkImage, bool, std::span<const VkBufferImageCopy>);
};

// Module-side factories. Client code gets the table via VkContext::services().
std::unique_ptr<app::NameplateLayer> make_nameplates(render::VkContext&, const std::filesystem::path&);
std::unique_ptr<app::ItemPreviewTargets> make_preview_targets(render::VkContext&, const std::filesystem::path&);
const SceneServices& scene_services();

} // namespace hailstone::ui
