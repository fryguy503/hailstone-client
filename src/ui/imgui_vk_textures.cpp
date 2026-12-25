#include "ui/imgui_vk_textures.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui_impl_vulkan.h>

#include "core/gpu_memory.h"
#include "core/log.h"
#include "render/gpu.h"
#include "render/vk_context.h"
#include "render/vulkan/ui_resources.h"
#include "ui/scene_services.h"
#include "ui/descriptor_pool_book.h"

namespace hailstone::ui {

namespace {

// The attachment format must outlive ImGui's backend initialization.
class ImGuiVulkanBackend final : public SceneImGui {
public:
    void attach(render::VkContext& vk) override;
    void release(render::VkContext& vk) override;
    void new_frame(render::VkContext& vk) override;
    bool draw(ImDrawData& data, const render::FrameInfo& frame) override;

private:
    VkFormat color_format_ = VK_FORMAT_UNDEFINED;
    std::uint32_t min_images_ = 0;
};

thread_local bool vulkan_backend_failed = false;

void check_vk(VkResult r) {
    if (r == VK_SUCCESS) return;
    vulkan_backend_failed = true;
    log::error("imgui vulkan backend: VkResult {}", static_cast<int>(r));
}

// Sets per pool: the stock UI's art (ui/ui_textures.h), the item and spell icon sheets and the browser's tabs fit in a
// few.
constexpr std::uint32_t kSetsPerPool = 256;

struct State {
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    DescriptorPoolBook<VkDescriptorPool> pools{kSetsPerPool};
    std::vector<VkDescriptorPool> all; // every pool made and not yet destroyed, for shutdown
    std::unordered_map<VkDescriptorSet, VkDescriptorPool> owner;
    std::chrono::steady_clock::time_point retry{};
};

State& state() {
    static State s;
    return s;
}

VkDescriptorPool make_pool(VkDevice device) {
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSetsPerPool};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pi.maxSets = kSetsPerPool;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (VkResult r = vkCreateDescriptorPool(device, &pi, nullptr, &pool); r != VK_SUCCESS) {
        log::error("ui textures: no descriptor pool (VkResult {})", static_cast<int>(r));
        return VK_NULL_HANDLE;
    }
    return pool;
}

VkResult allocate(State& s, VkDescriptorPool pool, VkDescriptorSet& set) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &s.layout;
    VkDescriptorSet candidate = VK_NULL_HANDLE;
    VkResult result = vkAllocateDescriptorSets(s.device, &ai, &candidate);
    if (result == VK_SUCCESS) set = candidate;
    return result;
}

} // namespace

void ImGuiVulkanBackend::attach(render::VkContext& vk) {
    // The backend's own textures (the font atlas, made again as it grows).
    // Client textures come from the separate, growing descriptor pools below.
    constexpr std::uint32_t kBackendSets = 32;

    // The UI draws in the frame's overlay pass (render::VkContext::begin_overlay):
    // the swapchain image, one sample, no depth.
    color_format_ = vk.color_format(); // the backend keeps a pointer to it
    min_images_ = vk.min_image_count();
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = vk.instance();
    info.PhysicalDevice = vk.physical_device();
    info.Device = vk.device();
    info.QueueFamily = vk.queue_family();
    info.Queue = vk.queue();
    info.DescriptorPoolSize = kBackendSets;
    info.PipelineCache = vk.pipeline_cache();
    info.MinImageCount = min_images_;
    // RenderDrawData rotates its buffers once per call. A cached frame can submit the HUD and both live lists.
    info.ImageCount = std::max({vk.image_count(), 3 * render::VkContext::kFramesInFlight, min_images_});
    info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &color_format_;
    info.CheckVkResultFn = check_vk;
    if (!ImGui_ImplVulkan_Init(&info)) throw std::runtime_error("ImGui_ImplVulkan_Init failed");
    init_imgui_textures(vk.device());
}

void ImGuiVulkanBackend::release(render::VkContext& vk) {
    vk.wait_idle();
    shutdown_imgui_textures();
    // ImGui asks for the font atlas again once the replacement backend is up.
    ImGui_ImplVulkan_Shutdown();
}

void ImGuiVulkanBackend::new_frame(render::VkContext& vk) {
    const auto images = vk.min_image_count();
    if (images != min_images_) {
        min_images_ = images;
        ImGui_ImplVulkan_SetMinImageCount(images);
    }
    ImGui_ImplVulkan_NewFrame();
}

bool ImGuiVulkanBackend::draw(ImDrawData& data, const render::FrameInfo& frame) {
    vulkan_backend_failed = false;
    ImGui_ImplVulkan_RenderDrawData(&data, frame.cmd);
    return !vulkan_backend_failed;
}

void init_imgui_textures(VkDevice device) {
    State& s = state();
    if (s.device) return;
    // As the backend's own (imgui_impl_vulkan.cpp, ImGui_ImplVulkan_CreateDeviceObjects): sets of identically
    // defined layouts bind with its pipeline layout. Since ImGui 1.92.8 that is a sampled image alone; the sampler is
    // the backend's, in a set of its own.
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &binding;
    if (VkResult r = vkCreateDescriptorSetLayout(device, &li, nullptr, &s.layout); r != VK_SUCCESS) {
        log::error("ui textures: no descriptor set layout (VkResult {})", static_cast<int>(r));
        s.layout = VK_NULL_HANDLE;
        return;
    }
    s.device = device;
}

void shutdown_imgui_textures() {
    State& s = state();
    if (!s.device) return;
    for (VkDescriptorPool p : s.all) vkDestroyDescriptorPool(s.device, p, nullptr);
    for (const auto& kv : s.owner) texture_id_removed(reinterpret_cast<const void*>(kv.first));
    vkDestroyDescriptorSetLayout(s.device, s.layout, nullptr);
    s = State{};
}

VkDescriptorSet add_imgui_texture(VkImageView view, VkImageLayout layout) {
    State& s = state();
    if (!s.device) {
        log::error("ui textures: a texture asked for before the UI is up");
        return VK_NULL_HANDLE;
    }
    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    if (now < s.retry) return VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorPool from = VK_NULL_HANDLE;
    for (VkDescriptorPool pool : s.pools.with_room()) {
        const VkResult result = allocate(s, pool, set);
        if (result == VK_SUCCESS) {
            from = pool;
            break;
        }
        // Only pool exhaustion can be helped by a fresh pool. A browser tab retries on every frame.
        if (result != VK_ERROR_FRAGMENTED_POOL && result != VK_ERROR_OUT_OF_POOL_MEMORY) {
            s.retry = now + std::chrono::milliseconds(250);
            log::error("ui textures: descriptor allocation failed (VkResult {})", static_cast<int>(result));
            return VK_NULL_HANDLE;
        }
    }
    if (!set) {
        if (VkDescriptorPool pool = make_pool(s.device)) {
            if (allocate(s, pool, set) == VK_SUCCESS) {
                s.pools.added(pool);
                s.all.push_back(pool);
                from = pool;
            } else {
                vkDestroyDescriptorPool(s.device, pool, nullptr);
            }
        }
    }
    if (!set) {
        s.retry = now + std::chrono::milliseconds(250);
        log::error("ui textures: no descriptor set left ({} in {} pools)", s.owner.size(), s.pools.pool_count());
        return VK_NULL_HANDLE;
    }
    s.pools.allocated(from);
    update_imgui_texture(set, view, layout);
    s.owner.emplace(set, from);
    texture_id_added(reinterpret_cast<const void*>(set));
    return set;
}

void update_imgui_texture(VkDescriptorSet set, VkImageView view, VkImageLayout layout) {
    VkDescriptorImageInfo image{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set;
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    w.pImageInfo = &image;
    vkUpdateDescriptorSets(state().device, 1, &w, 0, nullptr);
}

void remove_imgui_texture(VkDescriptorSet set) {
    texture_id_removed(reinterpret_cast<const void*>(set));
    State& s = state();
    if (!s.device || !set) return;
    auto it = s.owner.find(set);
    if (it == s.owner.end()) return;
    const VkDescriptorPool pool = it->second;
    vkFreeDescriptorSets(s.device, pool, 1, &set);
    s.owner.erase(it);
    s.retry = {};
    // Its last set gone and a newer pool up: destroyed now. No frame in flight draws a freed set (see the header), so
    // none still refers to the pool.
    if (std::optional<VkDescriptorPool> empty = s.pools.freed(pool)) {
        vkDestroyDescriptorPool(s.device, *empty, nullptr);
        s.all.erase(std::find(s.all.begin(), s.all.end(), *empty));
    }
}

namespace {

void retire_texture(render::VkContext& vk, VkDescriptorSet set, render::Texture texture, std::uint32_t frames_ahead) {
    vk.retire([set, texture = std::move(texture), device = vk.device(), allocator = vk.allocator()]() mutable {
        if (set) remove_imgui_texture(set);
        texture.destroy(device, allocator);
    }, frames_ahead);
}

VkDescriptorSet upload_texture(render::VkContext& vk, const assets::Image& image, render::Texture& texture) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Interface);
    render::UploadBatch batch(vk);
    texture = batch.texture(image);
    try {
        batch.submit();
        return add_imgui_texture(texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    } catch (...) {
        retire_texture(vk, VK_NULL_HANDLE, std::move(texture), 0);
        throw;
    }
}

} // namespace

const SceneServices& scene_services() {
    static constexpr SceneServices services{
        .imgui = []() -> std::unique_ptr<SceneImGui> { return std::make_unique<ImGuiVulkanBackend>(); },
        .nameplates = make_nameplates,
        .preview = make_preview_targets,
        .create_sampler = render::create_ui_sampler,
        .destroy_sampler = render::destroy_ui_sampler,
        .upload = upload_texture,
        .destroy = [](render::VkContext& vk, VkDescriptorSet set, render::Texture& texture) {
            if (set) remove_imgui_texture(set);
            texture.destroy(vk.device(), vk.allocator());
        },
        .retire = retire_texture,
        .add_texture = add_imgui_texture,
        .remove_texture = remove_imgui_texture,
        .create_web_image = render::create_web_image,
        .destroy_web_image = render::destroy_web_image,
        .ensure_web_staging = render::ensure_web_staging,
        .flush_web_staging = render::flush_web_staging,
        .destroy_web_staging = [](render::VkContext& vk, render::Buffer& buffer) { buffer.destroy(vk.allocator()); },
        .copy_web_pixels = render::copy_web_pixels
    };
    return services;
}

} // namespace hailstone::ui
