#include "render/metal/native.h"

#include <pthread.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include "core/env.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "metal_shaders.h"
#include "platform/paths.h"
#include "render/metal/archive_name.h"
#include "render/metal/drawable.h"
#include "render/metal/fetch_ahead.h"
#include "render/metal/zone_icb.h"
#include "render/vk_context.h"

struct VkInstance_T {};
struct VkSurfaceKHR_T {
    hailstone::platform::VulkanWindowView window;
    CAMetalLayer* layer;
};

struct VkSwapchainKHR_T {
    VkSurfaceKHR surface;
    VkExtent2D size;
    struct Slot {
        VkImage_T image{nil, VK_FORMAT_B8G8R8A8_UNORM};
        id<CAMetalDrawable> drawable = nil;
        bool readable = true;
    };
    std::vector<Slot> slots;
    std::uint32_t next = 0;
    bool read_next = false;
    bool interactive = false;
    // Presented callbacks can outlive the swapchain or a timing session. They own only this record.
    struct Presentations {
        std::mutex mutex;
        hailstone::render::PresentationTimes times;
    };
    std::shared_ptr<Presentations> presentations;
    // Hidden windows, throughput tests and captures can draw offscreen. The frames using this image share one queue.
    id<MTLTexture> own = nil;
    // Vertical sync off: the display's images, asked for ahead of the frame.
    std::unique_ptr<hailstone::render::metal::FetchAhead<id<CAMetalDrawable>>> ahead;
    std::chrono::steady_clock::time_point shown{}; // when the last frame that is shown got its image
};

namespace hailstone::render {
namespace metal {

PresentationTimes prepare_drawable(VkSwapchainKHR chain, bool readback, bool interactive, bool timed) {
    chain->read_next = readback;
    chain->interactive = interactive;
    auto& record = chain->presentations;
    if (!timed) {
        record.reset();
        return {};
    }
    if (!record) record = std::make_shared<VkSwapchainKHR_T::Presentations>();
    std::lock_guard lock(record->mutex);
    return record->times;
}

bool drawable_readable(VkSwapchainKHR chain, std::uint32_t index) { return chain->slots[index].readable; }

bool drawable_shown(VkSwapchainKHR chain, std::uint32_t index) { return chain->slots[index].drawable != nil; }

namespace {

VkResult acquire(VkDevice device, VkSwapchainKHR chain, std::uint64_t, VkSemaphore, VkFence, std::uint32_t* index) {
    @autoreleasepool {
        if (device->lost->load()) return VK_ERROR_DEVICE_LOST;
        auto& slot = chain->slots[chain->next];
        const auto [w, h] = chain->size;
        id<CAMetalDrawable> drawable = nil;
        if (!chain->surface->window.hidden()) {
            // Only drawn into, the display's images can stay compressed and go to the display as they are. A frame
            // that is read back gets one that can be copied.
            auto layer = chain->surface->layer;
            const BOOL only_drawn = chain->read_next ? NO : YES;
            if (layer.framebufferOnly != only_drawn) layer.framebufferOnly = only_drawn;
            if (chain->ahead) {
                using namespace std::chrono;
                const auto wait = image_wait(duration_cast<microseconds>(steady_clock::now() - chain->shown),
                                             chain->surface->window.refresh_rate(), chain->interactive);
                drawable = chain->ahead->take(wait);
                // No slot consumed, no fence reset. Run updates again without drawing into a private image.
                if (!drawable && chain->interactive) return VK_NOT_READY;
                // One asked for before the frame was to be read back. The renderer's own does as well, but is not shown.
                if (drawable && chain->read_next && drawable.texture.framebufferOnly) drawable = chain->ahead->take(wait);
                if (drawable) chain->shown = steady_clock::now();
            } else {
                drawable = [layer nextDrawable];
                if (!drawable) return VK_TIMEOUT;
            }
            if (drawable && (drawable.texture.width != w || drawable.texture.height != h)) return VK_ERROR_OUT_OF_DATE_KHR;
        }
        if (!drawable && !chain->own) {
            auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                            width:w height:h mipmapped:NO];
            desc.storageMode = MTLStorageModePrivate;
            desc.usage = MTLTextureUsageRenderTarget;
            chain->own = [device->gpu newTextureWithDescriptor:desc];
            if (!chain->own) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        slot.drawable = drawable;
        slot.readable = !drawable || !drawable.texture.framebufferOnly;
        slot.image.texture = drawable ? drawable.texture : chain->own;
        slot.image.drawable_view->texture = slot.image.texture;
        *index = chain->next;
        if (++chain->next == chain->slots.size()) chain->next = 0;
        return VK_SUCCESS;
    }
}

VkResult present(VkQueue queue, const VkPresentInfoKHR* info) {
    @autoreleasepool {
        auto& slot = info->pSwapchains[0]->slots[info->pImageIndices[0]];
        if (slot.drawable) {
            // All command buffers use one ordered queue. The scene, overlay,
            // optional readback and present share the drawable's texture.
            id<MTLCommandBuffer> commands = [queue->queue commandBuffer];
            if (!commands) return VK_ERROR_DEVICE_LOST;
            if (auto record = info->pSwapchains[0]->presentations) {
                [slot.drawable addPresentedHandler:^(id<MTLDrawable> image) {
                    const double time = image.presentedTime;
                    std::lock_guard lock(record->mutex);
                    record->times.add(time);
                }];
            }
            [commands presentDrawable:slot.drawable];
            const auto lost = queue->lost;
            [commands addCompletedHandler:^(id<MTLCommandBuffer> completed) {
                if (completed.status == MTLCommandBufferStatusError) lost->store(true);
            }];
            [commands commit];
            slot.drawable = nil;
            slot.image.texture = nil;
            slot.image.drawable_view->texture = nil;
        }
        return queue->lost->load() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    }
}

void install_display() {
    vkDestroyInstance = [](VkInstance instance, const VkAllocationCallbacks*) { delete instance; };
    vkDestroySurfaceKHR = [](VkInstance, VkSurfaceKHR surface, const VkAllocationCallbacks*) {
        surface->layer.device = nil;
        delete surface;
    };
    vkDestroyDevice = [](VkDevice device, const VkAllocationCallbacks*) { delete static_cast<VkQueue>(device); };
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR = [](VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR* caps) {
        *caps = {};
        caps->minImageCount = 2;
        // Up to two output references per frame in flight. CAMetalLayer
        // controls the actual drawable pool independently.
        caps->maxImageCount = 2 * VkContext::kFramesInFlight;
        caps->currentExtent = {UINT32_MAX, UINT32_MAX};
        caps->minImageExtent = {1, 1};
        caps->maxImageExtent = {16384, 16384};
        caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        return VK_SUCCESS;
    };
    vkGetPhysicalDeviceSurfaceFormatsKHR = [](VkPhysicalDevice, VkSurfaceKHR, std::uint32_t* n, VkSurfaceFormatKHR* p) {
        *n = 1;
        if (p) *p = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        return VK_SUCCESS;
    };
    vkGetPhysicalDeviceSurfacePresentModesKHR = [](VkPhysicalDevice, VkSurfaceKHR, std::uint32_t* n, VkPresentModeKHR* p) {
        *n = 2;
        if (p) {
            p[0] = VK_PRESENT_MODE_FIFO_KHR;
            p[1] = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
        return VK_SUCCESS;
    };
    vkCreateSwapchainKHR = [](VkDevice device, const VkSwapchainCreateInfoKHR* info, const VkAllocationCallbacks*,
                              VkSwapchainKHR* out) {
        auto chain = std::make_unique<VkSwapchainKHR_T>();
        chain->surface = info->surface;
        chain->size = info->imageExtent;
        chain->slots.resize(info->minImageCount);
        auto layer = info->surface->layer;
        if (info->oldSwapchain) info->oldSwapchain->ahead.reset(); // its images are of the old size
        layer.device = device->gpu;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES; // acquire
        layer.allowsNextDrawableTimeout = YES;
        layer.maximumDrawableCount = 3;
        layer.displaySyncEnabled = info->presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR;
        layer.drawableSize = CGSizeMake(chain->size.width, chain->size.height);
        if (!layer.displaySyncEnabled)
            chain->ahead = std::make_unique<FetchAhead<id<CAMetalDrawable>>>(
                [layer, named = false]() mutable -> id<CAMetalDrawable> {
                    if (!std::exchange(named, true)) {
                        pthread_setname_np("hailstone.images");
                        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
                    }
                    @autoreleasepool { return [layer nextDrawable]; }
                });
        *out = chain.release();
        return VK_SUCCESS;
    };
    vkGetSwapchainImagesKHR = [](VkDevice, VkSwapchainKHR chain, std::uint32_t* count, VkImage* images) {
        *count = static_cast<std::uint32_t>(chain->slots.size());
        if (images)
            for (std::uint32_t i = 0; i < *count; ++i) images[i] = &chain->slots[i].image;
        return VK_SUCCESS;
    };
    vkDestroySwapchainKHR = [](VkDevice, VkSwapchainKHR chain, const VkAllocationCallbacks*) { delete chain; };
    vkAcquireNextImageKHR = acquire;
    vkQueuePresentKHR = present;
    // ImGui checks for the two dynamic-rendering functions when it starts.
    vkGetDeviceProcAddr = [](VkDevice, const char* name) -> PFN_vkVoidFunction {
        if (!std::strcmp(name, "vkCmdBeginRendering") || !std::strcmp(name, "vkCmdBeginRenderingKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(vkCmdBeginRendering);
        if (!std::strcmp(name, "vkCmdEndRendering") || !std::strcmp(name, "vkCmdEndRenderingKHR"))
            return reinterpret_cast<PFN_vkVoidFunction>(vkCmdEndRendering);
        return nullptr;
    };
    vkGetPhysicalDeviceProperties = [](VkPhysicalDevice gpu, VkPhysicalDeviceProperties* props) {
        *props = {};
        std::snprintf(props->deviceName, sizeof(props->deviceName), "%s", gpu->gpu.name.UTF8String);
        props->limits.minUniformBufferOffsetAlignment = 256;
        props->limits.nonCoherentAtomSize = 1;
        props->limits.maxImageDimension2D = 16384;
    };
    vkGetPhysicalDeviceFeatures = [](VkPhysicalDevice, VkPhysicalDeviceFeatures* features) {
        *features = {};
        features->shaderStorageImageExtendedFormats = VK_TRUE;
    };
    vkGetPhysicalDeviceProperties2 = [](VkPhysicalDevice gpu, VkPhysicalDeviceProperties2* props) {
        vkGetPhysicalDeviceProperties(gpu, &props->properties);
        for (auto* p = static_cast<VkBaseOutStructure*>(props->pNext); p; p = p->pNext) {
            if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) {
                auto* sg = reinterpret_cast<VkPhysicalDeviceSubgroupProperties*>(p);
                sg->supportedStages = VK_SHADER_STAGE_COMPUTE_BIT;
                sg->supportedOperations = VK_SUBGROUP_FEATURE_QUAD_BIT;
            }
        }
    };
}

} // namespace

id<MTLDevice> select_gpu() {
    if (const char* name = core::env("GPU_NAME"); name && *name) {
        id<MTLDevice> selected = nil;
        for (id<MTLDevice> gpu in MTLCopyAllDevices()) {
            if (std::strcmp(gpu.name.UTF8String, name)) continue;
            if (selected) throw std::runtime_error("More than one Metal device has the requested name");
            selected = gpu;
        }
        if (!selected) throw std::runtime_error("Requested Metal device not found");
        return selected;
    }
    return MTLCreateSystemDefaultDevice();
}

namespace {

// The timestamp counters, where they can be sampled between an encoder's stages (every Apple silicon Mac; not a
// virtual machine's GPU).
id<MTLCounterSet> stage_timestamps(id<MTLDevice> gpu) {
    if (![gpu supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) return nil;
    for (id<MTLCounterSet> set in gpu.counterSets)
        if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) return set;
    return nil;
}

} // namespace
} // namespace metal

void VkContext::create_metal_device(bool validation) {
    @autoreleasepool {
        if (@available(macOS 14.0, *)) {
            // The library uses Metal 3.1 texture atomics.
        } else {
            throw std::runtime_error("Metal requires macOS 14 or later");
        }
        if (!window_.metal_layer()) throw std::runtime_error("Missing Metal layer");
        auto native = std::make_unique<VkQueue_T>();
        auto gpu = metal::select_gpu();
        if (!gpu || ![gpu supportsFamily:MTLGPUFamilyApple7] || gpu.argumentBuffersSupport != MTLArgumentBuffersTier2)
            throw std::runtime_error("Metal needs an Apple Silicon GPU with tier 2 argument buffers");
        native->gpu = gpu;
        native->validation = validation;
        native->timestamps = metal::stage_timestamps(gpu);
        native->queue = [gpu newCommandQueue];
        if (!native->queue) throw std::runtime_error("Cannot create Metal command queue");
        const auto path = path_utf8(platform::shaders_dir() / "hailstone.metallib");
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        NSError* error = nil;
        native->library = [gpu newLibraryWithURL:url error:&error];
        if (!native->library)
            throw std::runtime_error(std::string("Cannot open hailstone.metallib: ") +
                                     (error ? error.localizedDescription.UTF8String : "unknown error"));
        if (metal::zone_icb_requested(core::env("METAL_ICB"))) {
            // Outside the normal archive. This profiling kernel has no SPIR-V entry in its library hash.
            native->zone_icb_function = [native->library newFunctionWithName:@"hs_zone_icb"];
            if (native->zone_icb_function)
                native->zone_icb = [gpu newComputePipelineStateWithFunction:native->zone_icb_function error:&error];
            if (!native->zone_icb)
                log::warn("Metal zone ICB unavailable, using ordinary indirect draws ({})",
                          error ? error.localizedDescription.UTF8String : "kernel missing");
        }
        std::string archives;
        if (!io_.cache_path.empty()) {
            const std::array hashes{metal::library_hash};
            archives = metal::archive_name(gpu.name.UTF8String,
                                           NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String, hashes);
        }
        native->pipelines = std::make_unique<metal::PipelineStore>(gpu, io_.cache_path.parent_path(), archives);
        metal::install_resources();
        metal::install_commands();
        metal::install_pipelines();
        metal::install_descriptors();
        metal::install_display();
        instance_ = new VkInstance_T;
        surface_ = new VkSurfaceKHR_T{window_, (__bridge CAMetalLayer*)window_.metal_layer()};
        queue_ = native.release();
        device_ = queue_;
        physical_ = queue_;
        VmaAllocatorCreateInfo ai{};
        ai.device = device_;
        ai.physicalDevice = physical_;
        vk_check(vmaCreateAllocator(&ai, &allocator_), "Metal allocator");
        depth_format_ = VK_FORMAT_D32_SFLOAT;
        caps_.bc_textures = gpu.supportsBCTextureCompression && !fallbacks_.no_bc;
        caps_.srgb_mip_blit = !fallbacks_.no_mip_blit;
        caps_.independent_blend = !fallbacks_.no_independent_blend;
        caps_.indirect_count = UINT32_MAX;
        caps_.max_anisotropy = 16;
        caps_.max_image_2d = 16384;
        caps_.max_sampled_images = 16384;
        caps_.memory_budget = true;
        caps_.tile_memory = true;
        for (unsigned n : {2u, 4u, 8u})
            if ([gpu supportsTextureSampleCount:n]) caps_.msaa_counts |= n;
        caps_.fsr3 = gpu.readWriteTextureSupport == MTLReadWriteTextureTier2 && Fsr3Upscaler::supported(physical_);
        gpu_name_ = gpu.name.UTF8String;
        gpu_description_ = gpu_name_ + " (Metal)";
        gpu_profile_.name = gpu_name_;
        gpu_profile_.kind = GpuKind::Integrated;
        gpu_profile_.vendor_id = kVendorApple;
        gpu_profile_.device_local_bytes = gpu.recommendedMaxWorkingSetSize;
        if (provider_) { // built in (render/metal/metalfx.h): add-ons are for Vulkan
            HailstoneUpscalerDevice d{};
            d.size = sizeof d;
            d.device = device_;
            d.flags = caps_.independent_blend ? HAILSTONE_UPSCALER_DEVICE_REACTIVE : 0u;
            if (provider_->create(d))
                log::info("upscaler {}: {} is ready", provider_->name(), provider_->label());
            else
                drop_provider("it did not start");
        }
        log::info("Metal presentation: {}, {} MiB recommended working set, {} textures per array",
                  gpu_name_, gpu_profile_.device_local_bytes >> 20, caps_.max_sampled_images);
        if (validation) log::info("For Metal API validation launch with MTL_DEBUG_LAYER=1");
    }
}

} // namespace hailstone::render
