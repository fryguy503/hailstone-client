#define VOLK_IMPLEMENTATION
#include "render/vk_context.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "core/env.h"
#include "core/frame_sections.h"
#include "core/gpu_memory.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/profile.h"
#include "platform/process.h"
#include "render/contact_sun.h"
#include "render/debug_labels.h"
#include "render/descriptor_limits.h"
#include "render/depth_snapshot.h"
#include "render/device_build.h"
#include "render/ground_shade_renderer.h"
#include "render/device_fault.h"
#include "render/far_skip.h"
#include "render/frame_gen_logic.h"
#include "render/frame_sync.h"
#include "render/gpu_requirements.h"
#include "render/gpu_shared_cache.h"
#ifdef HAILSTONE_METAL_MODULE
#include "render/metal/drawable.h"
#include "render/metal/fetch_ahead.h"
#include "render/metal/frame_time.h"
#include "render/metal/sample_pass.h"
#include "render/metal/scale_targets.h"
#endif
#include "render/scene_lighting.h"
#include "render/swapchain_size.h"
#include "render/pipeline_objects.h"
#include "render/vk_util.h"
#include "render/vulkan/frame_buffers.h"
#include "render/zone_texture_stream.h"
#include "assets/texture.h"

namespace hailstone::render {

// The AO depth mips' layout and constants: the shaders' own (shaders/ao_depth_mips.glsl), compiled here with GLM.
namespace ao_mips {
using glm::clamp;
using glm::findMSB;
using glm::ivec2;
using glm::min;
using glm::vec2;
#include "../../shaders/ao_depth_mips.glsl"
} // namespace ao_mips

// The half-size AO's layout (shaders/ao_half.glsl, with the packing it includes), compiled here with GLM.
namespace ao_half_maths {
using glm::clamp;
using glm::floatBitsToUint;
using glm::ivec2;
using glm::uintBitsToFloat;
using glm::uvec4;
using glm::vec2;
using std::abs;
using std::exp;
using std::floor;
using uint = glm::uint;
#include "../../shaders/ao_half.glsl"
} // namespace ao_half_maths

// Optional per-family timing. The driver's hit bit specifically describes reuse of the application cache.
template <class Info, class Create>
static VkResult timed_pipeline(VkDevice device, VkPipelineCache cache, Info info, VkPipeline* out,
                               const char* family, Create create) {
    static const bool timing = core::env("PIPELINE_TIMING") != nullptr;
    VkPipelineCreationFeedback feedback{};
    VkPipelineCreationFeedbackCreateInfo request{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    std::chrono::steady_clock::time_point started;
    const core::profile::Zone timed(family);
    const bool profiled = core::profile::connected();
    if (timing || profiled) {
        request.pNext = info.pNext;
        request.pPipelineCreationFeedback = &feedback;
        info.pNext = &request;
        started = std::chrono::steady_clock::now();
    }
    VkPipeline pipeline{};
    const auto r = create(device, cache, 1, &info, nullptr, &pipeline);
    *out = r == VK_SUCCESS ? pipeline : VK_NULL_HANDLE;
    name_pipeline(device, *out, family); // the capture tools' name (render/debug_labels.h)
    const bool valid = r == VK_SUCCESS && (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT);
    const bool hit = valid && (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT);
    if (profiled && valid && !hit)
        core::profile::message(core::profile::Severity::Info, std::string("pipeline not in the cache: ") + (family ? family : "?"));
    if (timing) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        log::info("pipeline {} CPU {:.3f} ms, driver {} ns, application cache {}, result {}", family, ms,
                  valid ? std::to_string(feedback.duration) : "unknown", valid ? (hit ? "hit" : "miss") : "unknown",
                  static_cast<int>(r));
    }
    return r;
}

VkResult make_pipeline(VkDevice device, VkPipelineCache cache, const VkGraphicsPipelineCreateInfo& info,
                       VkPipeline* out, const char* family) {
    return timed_pipeline(device, cache, info, out, family, vkCreateGraphicsPipelines);
}

VkResult make_pipeline(VkDevice device, VkPipelineCache cache, const VkComputePipelineCreateInfo& info,
                       VkPipeline* out, const char* family) {
    return timed_pipeline(device, cache, info, out, family, vkCreateComputePipelines);
}

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                              VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        log::error("vulkan: {}", data->pMessage);
    else
        log::warn("vulkan: {}", data->pMessage);
    return VK_FALSE;
}

// VMA's view of the memory types under the non-coherent fallback (render/gpu_fallbacks.h): the driver's, with
// HOST_COHERENT dropped. A plain function pointer, so the choice is a file-level flag; one VkContext sets it before
// it creates its allocator.
bool g_hide_coherent = false;
VKAPI_ATTR void VKAPI_CALL memory_properties_without_coherent(VkPhysicalDevice device,
                                                             VkPhysicalDeviceMemoryProperties* properties) {
    vkGetPhysicalDeviceMemoryProperties(device, properties);
    GpuFallbacks forced;
    forced.non_coherent = g_hide_coherent;
    for (std::uint32_t i = 0; i < properties->memoryTypeCount; ++i)
        properties->memoryTypes[i].propertyFlags =
            memory_flags_seen(properties->memoryTypes[i].propertyFlags, forced);
}
static_assert(kHostCoherentBit == VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

bool has_layer(const char* name) {
    const auto layers = enumerate_vk<VkLayerProperties>(vkEnumerateInstanceLayerProperties, "instance layers");
    return std::any_of(layers.begin(), layers.end(),
                       [&](const VkLayerProperties& l) { return std::strcmp(l.layerName, name) == 0; });
}

// The samplers of the post pass's set (create_post_pipeline).
constexpr std::uint32_t kPostBindings = 8;

// shaders/post.frag's flags for steady_post.frag alone (HAILSTONE_FAR_STEADY).
constexpr std::uint32_t kPostFarSkipped = 512;

// shaders/post.frag's push constants.
struct PostPush {
    float exposure = 1.0f; // linear scale, 2^EV
    std::uint32_t tonemap = 0;
    std::uint32_t flags = 0;
    std::uint32_t frame = 0;
    // View depth = y / (d + x). z: the view depth where kPostFog starts, or in the calm distance's pass the edge fog's
    // clear distance, -1 without that fog (shaders/post.frag); w: far.
    glm::vec4 depth{0.0f};
    glm::vec4 grade{0.0f, 1.0f, 1.0f, 0.0f}; // brightness, contrast, gamma; w: the bloom's share (0 none)
    glm::vec4 sun{0.0f};       // the shafts: the sun's UV, strength (0 none)
    glm::vec4 sun_color{0.0f}; // their light, linear; w: the contact shadows' sun (render/contact_sun.h)
    glm::vec4 offset{0.0f};    // the scene's place on the image (xy, pixels): gl_FragCoord - offset is its texel
    glm::vec4 mood{1.0f};      // the colour grade (set_color_grade): rgb the tint before the tonemap, w saturation
    glm::uvec4 zone_effects{0}; // packed strengths and tint of the zone effects
};
static_assert(sizeof(PostPush) <= 128);

// shaders/fsr_easu.frag's and fsr_rcas.frag's push constants.
struct UpscalePush {
    glm::vec4 sizes{0.0f};  // EASU: the source's width and height, the output's width and height
    glm::vec4 offset{0.0f}; // RCAS: the 3D view's place on the image (xy, pixels)
    float sharpness = 0.0f; // RCAS: 0 none .. 1 the most
    std::uint32_t flags = 0; // RCAS: kPostEncodeOutput, kPostDither
    std::uint32_t frame = 0; // RCAS: the dither's
    std::uint32_t pad = 0;
};

// shaders/smaa_common.glsl's push constants (smaa_edges.frag, smaa_weights.frag, smaa_blend.frag).
struct SmaaPush {
    glm::vec4 metrics{0.0f}; // 1 / width, 1 / height, width, height of the picture (SMAA_RT_METRICS)
    glm::vec4 offset{0.0f};  // the blend: the 3D view's place on the image it draws into (xy, pixels)
    std::uint32_t flags = 0; // the blend: kPostEncodeOutput where its target is UNORM
    std::uint32_t pad[3]{};
};
static_assert(sizeof(SmaaPush) <= 128);

// SMAA's push constants for a picture of `extent`.
SmaaPush smaa_push(VkExtent2D extent) {
    SmaaPush push;
    const glm::vec2 size(static_cast<float>(extent.width), static_cast<float>(extent.height));
    push.metrics = glm::vec4(1.0f / size, size);
    return push;
}

// shaders/temporal_prep.frag's push constants.
struct PrepPush {
    glm::mat4 reproject{1.0f}; // this frame's clip space (unjittered) to the last frame's (render/temporal.h)
    // View depth terms x, y (as PostPush::depth); z: unused, pushed 0; w: 0 off, 1 full, 2 half-size AO.
    glm::vec4 depth{0.0f};
    glm::vec4 jitter{0.0f};    // xy: this frame's jitter in NDC
    // sun x: the contact shadows' sun (render/contact_sun.h); w: 1 with world light.
    glm::vec4 offset{0.0f}, sun{0.0f};
};
static_assert(sizeof(PrepPush) <= 128);

// shaders/taa_resolve.frag's push constants.
struct ResolvePush {
    glm::vec4 sizes{0.0f};  // the scene's width and height, the view's
    glm::vec4 jitter{0.0f}; // xy: the jitter in scene pixels; z: the exposure (linear); w: 1 to drop the history
    glm::vec4 params{0.0f}; // x: the most weight the history keeps
};
// The history keeps at most this many frames' worth of weight: each new frame is at least 1/12 of the result.
constexpr float kHistoryMaxWeight = 12.0f;

// shaders/far_history.frag's push constants.
struct FarHistoryPush {
    glm::mat4 reproject{1.0f}; // this frame's clip space (unjittered) to the last frame's (render/temporal.h)
    // View depth terms x, y (as PostPush::depth); z: 0 off, 1 full, 2 half-size AO; w: the cosine at the corners.
    glm::vec4 depth{0.0f};
    glm::vec4 params{0.0f}; // x: 1 to take this frame alone; y: exposure; z: the edge fog's clear distance, -1 none
};
static_assert(sizeof(FarHistoryPush) <= 128);
// Its set: the scene, the AO, the depth, the other picture (linear, then nearest) and the edge's fog.
constexpr std::uint32_t kFarBindings = 6;
// The calm distance's jitter repeats after this many frames, well inside the history's sixteen, and stands still after
// this many frames in a row with the camera at rest: the history has settled by then, and stays.
constexpr std::uint32_t kFarPhases = 8;
constexpr std::uint32_t kFarRestFrames = 8;

// VMA gives a block back only once nothing lies in it. After a crowded zone the few textures that stay (the player's,
// some effects') lie scattered over the blocks: with 64 MiB ones, 432 MiB were kept for 167 MiB in use. Small blocks
// empty more often. Anything over half a block gets memory of its own; VMA uses this size only for heaps over 1 GiB.
// A full 16 GiB is about 2048 blocks, under the 4096 allocations every device allows.
constexpr VkDeviceSize kMemoryBlockBytes = VkDeviceSize{8} * 1024 * 1024;

// shaders/ao.frag's push constants.
struct AoPush {
    glm::vec4 projection{0.0f}; // tan_half_x, tan_half_y, depth terms x, y (as PostPush::depth)
    glm::vec4 params{0.0f};     // radius (world units), fade end, max radius in pixels, horizon phase plus one
    glm::vec4 options{0.0f};    // x: the depth mips' bias (kAoMipBiasOff or more: none); y: bits, 1 the reference,
                                // 2 the shade under characters drawn;
                                // z: the highest mip level a sample reads (0 none); w: 1 at half size (ao_half_)
};
static_assert(sizeof(AoPush) <= 128);

// A full-screen triangle into colour attachments of `formats` (shaders/post.vert with `fragment`), added onto what
// is there when `additive`.
VkPipeline fullscreen_pipeline(VkDevice device, VkPipelineCache cache, VkPipelineLayout layout, VkShaderModule vertex,
                               VkShaderModule fragment, std::span<const VkFormat> formats, bool additive = false,
                               const VkPipelineColorBlendAttachmentState* blend = nullptr,
                               const VkPipelineDepthStencilStateCreateInfo* depth = nullptr,
                               VkFormat depth_format = VK_FORMAT_UNDEFINED) {
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    if (depth) dss = *depth;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 0xf;
    if (additive) {
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.srcAlphaBlendFactor = ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.colorBlendOp = ba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    if (blend) ba = *blend;
    const std::vector<VkPipelineColorBlendAttachmentState> blends(formats.size(), ba);
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = static_cast<std::uint32_t>(blends.size());
    cb.pAttachments = blends.data();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = static_cast<std::uint32_t>(formats.size());
    ri.pColorAttachmentFormats = formats.data();
    ri.depthAttachmentFormat = depth_format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout;
    VkPipeline pipeline;
    vk_check(make_pipeline(device, cache, info, &pipeline, "fullscreen"),
             "vkCreateGraphicsPipelines (full screen)");
    return pipeline;
}
VkPipeline fullscreen_pipeline(VkDevice device, VkPipelineCache cache, VkPipelineLayout layout, VkShaderModule vertex,
                               VkShaderModule fragment, VkFormat format, bool additive = false,
                               const VkPipelineDepthStencilStateCreateInfo* depth = nullptr,
                               VkFormat depth_format = VK_FORMAT_UNDEFINED) {
    return fullscreen_pipeline(device, cache, layout, vertex, fragment, std::span<const VkFormat>(&format, 1), additive,
                               nullptr, depth, depth_format);
}

} // namespace

VkExtent2D scaled_extent(VkExtent2D view, float scale) {
    scale = std::clamp(scale, kMinRenderScale, 1.0f);
    auto side = [scale](std::uint32_t n) {
        return static_cast<std::uint32_t>(std::max(1L, std::lround(static_cast<double>(n) * scale)));
    };
    return {side(view.width), side(view.height)};
}

VkExtent2D at_most_upscaled(VkExtent2D scene, VkExtent2D view, float most) {
    if (most < 1.0f) return scene;
    auto side = [most](std::uint32_t n, std::uint32_t full) {
        return std::max(n, static_cast<std::uint32_t>(std::ceil(static_cast<double>(full) / most)));
    };
    return {side(scene.width, view.width), side(scene.height, view.height)};
}

VkExtent2D shafts_extent(VkExtent2D scene) {
    return {shafts_side(scene.width), shafts_side(scene.height)};
}

VkPipelineRenderingCreateInfo VkContext::zone_light_rendering() const {
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &kZoneLightFormat;
    ri.depthAttachmentFormat = depth_format_;
    return ri;
}

VkPipelineRenderingCreateInfo VkContext::scene_rendering(bool scene) const {
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = scene && scene_motion() ? 3u : 1u;
    ri.pColorAttachmentFormats = scene_color_formats_.data();
    ri.depthAttachmentFormat = depth_format_;
    return ri;
}

SceneBlends VkContext::scene_blends(const VkPipelineColorBlendAttachmentState& color, SceneOutput output,
                                    bool scene) const {
    return make_scene_blends(color, output, scene && scene_motion());
}

SceneBlends make_scene_blends(const VkPipelineColorBlendAttachmentState& color, SceneOutput output, bool motion_on) {
    SceneBlends out;
    out.states[0] = color;
    if (!motion_on) return out;
    out.count = 3;
    // The motion is written as it is (the last draw over a pixel is the one in front, as the depth test keeps it);
    // the reactive mask keeps the largest of what was drawn over the pixel.
    VkPipelineColorBlendAttachmentState motion{};
    // A see-through part with motion of its own also writes its depth in blue (kMotionFormat): it writes no depth.
    const bool see_through = output == SceneOutput::MotionReactive || output == SceneOutput::MotionReactiveWhereSeen;
    const bool writes_motion = output == SceneOutput::Motion || output == SceneOutput::MotionMark || see_through;
    motion.colorWriteMask = writes_motion ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT : 0u;
    if (see_through) motion.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
    if (output == SceneOutput::MotionReactiveWhereSeen) {
        // The shader's alpha is 0 or 1: the motion is replaced or kept, never mixed.
        motion.blendEnable = VK_TRUE;
        motion.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        motion.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        motion.colorBlendOp = VK_BLEND_OP_ADD;
        motion.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        motion.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        motion.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendAttachmentState reactive{};
    if (output == SceneOutput::Reactive || output == SceneOutput::MotionMark || see_through) {
        reactive.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        reactive.blendEnable = VK_TRUE;
        reactive.srcColorBlendFactor = reactive.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        reactive.srcAlphaBlendFactor = reactive.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        reactive.colorBlendOp = reactive.alphaBlendOp = VK_BLEND_OP_MAX;
    }
    out.states[1] = motion;
    out.states[2] = reactive;
    return out;
}

namespace {
std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& n : names) out += (out.empty() ? "" : ", ") + n;
    return out;
}
} // namespace

VkContext::VkContext(platform::VulkanWindowView window, bool validation,
                     std::unique_ptr<UpscalerProvider> upscaler, DeviceOptions options, VkContextIO io)
    : window_(window), io_(std::move(io)), provider_(std::move(upscaler)) {
    const core::profile::Zone timed("graphics device");
    disable_sharing_ = options.disable_sharing;
    // A failure part way (a driver still starting after a GPU reset, ClientApp::recover_device) lets go of what was
    // made, so a try can follow.
    try {
        const char* benchmark = core::env("GPU_BENCHMARK");
        gpu_benchmark_ = benchmark && std::strcmp(benchmark, "1") == 0;
        // A developer's setting (docs/graphics.md "Forcing the GPU fallbacks"): unset for every player.
        if (const char* forced = core::env("GPU_FALLBACKS")) {
            const GpuFallbackParse parsed = parse_gpu_fallbacks(forced);
            for (const std::string& word : parsed.unknown)
                log::warn("HAILSTONE_GPU_FALLBACKS: no fallback is called \"{}\"", word);
            fallbacks_ = parsed.forced;
            if (fallbacks_.any()) log::warn("GPU fallbacks forced: {}", gpu_fallback_names(fallbacks_));
        }
#ifdef HAILSTONE_METAL_MODULE
        // Native Metal owns the queue and its drawables. The pass code below
        // uses the module's private dispatch table without opening a loader.
        create_metal_device(validation);
#else
        if (auto loader = window_.loader())
            volkInitializeCustom(loader); // Use SDL's loader for a borrowed window or the bundled MoltenVK.
        else
            vk_check(volkInitialize(), "volkInitialize (is a Vulkan driver installed?)");
        create_instance(validation);
        surface_ = window_.create_surface(instance_);
        pick_physical_device();
        create_device(options.ray_light);
        if (provider_) {
            HailstoneUpscalerDevice d{};
            d.size = sizeof d;
            d.api_version = VK_API_VERSION_1_3;
            d.instance = instance_;
            d.physical_device = physical_;
            d.device = device_;
            d.queue = queue_;
            d.queue_family = queue_family_;
            // The reactive mask is drawn beside the colour only with independentBlend (scene_motion()).
            d.flags = caps_.independent_blend ? HAILSTONE_UPSCALER_DEVICE_REACTIVE : 0u;
            d.get_instance_proc_addr = reinterpret_cast<void*>(vkGetInstanceProcAddr);
            d.get_device_proc_addr = reinterpret_cast<void*>(vkGetDeviceProcAddr);
            if (provider_->create(d))
                log::info("upscaler {}: {} is ready", provider_->name(), provider_->label());
            else
                drop_provider("it did not start");
        }
#endif
        create_swapchain();
        create_frames();
        create_shadow_resources();
        initialized_ = true;
    } catch (...) {
        destroy();
        throw;
    }
}

VkContext::VkContext(platform::VulkanWindowView window, Unusable) noexcept : window_(window) {
    device_lost_ = true;
    device_lost_reason_ = "no device";
}

void VkContext::run_provider(VkCommandBuffer cmd, const FrameInfo& frame, const Image& depth, bool keep,
                             std::uint32_t phases, float near_plane, float far_plane, float fov_y, float exposure,
                             float sharpness, std::chrono::steady_clock::time_point now) {
    // What the provider reads was last written by draws; it may read it from any stage (compute, transfers), and its
    // output was last read by the post pass a frame ago.
    {
        VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        m.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        m.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        m.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        m.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &m;
        vkCmdPipelineBarrier2(cmd, &dep);
    }
    image_barrier(cmd, fsr3_output_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                  VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    auto image = [](const Image& i, VkFormat format, VkExtent2D extent, VkImageUsageFlags usage, VkImageLayout layout,
                    VkImageAspectFlags aspect) {
        HailstoneUpscalerImage out{};
        if (!i.image) return out;
        out.image = reinterpret_cast<std::uint64_t>(i.image);
        out.view = reinterpret_cast<std::uint64_t>(i.view);
        out.format = static_cast<std::uint32_t>(format);
        out.width = extent.width;
        out.height = extent.height;
        out.usage = usage;
        out.layout = static_cast<std::uint32_t>(layout);
        out.aspect = aspect;
        return out;
    };
    constexpr VkImageUsageFlags kInput = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    HailstoneUpscalerFrame f{};
    f.size = sizeof f;
    f.flags = keep ? 0u : HAILSTONE_UPSCALER_FRAME_RESET;
    f.command_buffer = cmd;
    f.color = image(lit_, kSceneFormat, scene_extent_, kInput | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT);
    f.depth = image(depth, depth_format_, scene_extent_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
    f.motion = image(motion_, prepared_motion_format_, scene_extent_, kInput, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_IMAGE_ASPECT_COLOR_BIT);
    f.reactive = image(reactive_, kReactiveFormat, scene_extent_, kInput, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_IMAGE_ASPECT_COLOR_BIT);
    f.output = image(fsr3_output_, kSceneFormat, view_extent_,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_COLOR_BIT);
    f.jitter_x = jitter_px_.x;
    f.jitter_y = jitter_px_.y;
    f.jitter_phases = phases;
    f.frame_slot = frame.frame_slot;
    f.frames_in_flight = kFramesInFlight;
    f.motion_scale_x = static_cast<float>(scene_extent_.width);
    f.motion_scale_y = static_cast<float>(scene_extent_.height);
    f.near_plane = near_plane;
    f.far_plane = far_plane;
    f.fov_y = fov_y;
    f.exposure = exposure;
    f.frame_seconds = provider_last_.time_since_epoch().count() != 0
                          ? std::chrono::duration<float>(now - provider_last_).count()
                          : 1.0f / 60.0f;
    provider_last_ = now;
    f.sharpness = sharpness;
    if (!provider_->evaluate(f)) {
        // The provider may have written nothing. Use the resolved scene immediately.
        provider_failed_ = true;
        resize_pending_ = true;
    }
    image_barrier(cmd, fsr3_output_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

bool VkContext::provider_in_between(VkCommandBuffer cmd, std::uint32_t slot) {
    if (scene_options_.upscaler != Upscaler::External || !provider_ || provider_failed_ || !provider_->interpolates())
        return false;
    image_barrier(cmd, generated_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                  VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    const bool made = provider_->interpolate(
        {cmd, pictures_[slot ^ 1u].image, pictures_[slot].image, generated_.image});
    image_barrier(cmd, generated_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    return made;
}

VkExtent2D VkContext::scene_size(const SceneOptions& options) const {
    return at_most_upscaled(scaled_extent(view_extent_, options.render_scale), view_extent_,
                            options.upscaler == Upscaler::External && provider_ ? provider_->max_upscale() : 0.0f);
}

void VkContext::drop_provider(std::string_view why) {
    if (!provider_) return;
    log::warn("upscaler {}: not used, {}; the client's own upscaler is used instead", provider_->name(), why);
    provider_.reset(); // destroys it when it was made: every caller has the device idle
}

VkContext::~VkContext() { destroy(); }

void VkContext::destroy() {
    // A lost device returns at once from the wait; destroying its objects is still valid (Vulkan spec, "Lost
    // Device"). Without a device (Unusable, or a constructor that failed before it) only the instance's part goes.
    if (device_) {
        const bool clean = idle_result() == VK_SUCCESS;
        if (!clean) device_lost_ = true;
        // Every upload is done and every retired object can go (before the allocator does).
        uploads_.all_done([this](const Upload& u) { recycle_upload(u); });
        retired_.flush();
        if (gpu_shared_requested_) {
            const auto stats = gpu_shared_cache_ ? gpu_shared_cache_->stats() : GpuSharedCache::Stats{};
            log::info("GPU asset sharing totals: shared bindings {}, unique imports {}, local hits {}, broker hits {}, "
                      "private fallbacks {}, shared frames {}, imported allocation bytes {}",
                      gpu_shared_bindings_, stats.imports, stats.local_hits, stats.broker_hits, gpu_shared_fallbacks_,
                      gpu_shared_frames_, stats.imported_allocation_bytes);
        }
        // Imported owners retired by the renderers are released before the importing device.
        gpu_shared_cache_.reset();
        if (gpu_queries_) vkDestroyQueryPool(device_, gpu_queries_, nullptr);
        pass_counters_.destroy();
        frame_dump_.destroy();
        for (VkFence f : free_fences_) vkDestroyFence(device_, f, nullptr);
        free_fences_.clear();
        if (upload_pool_) vkDestroyCommandPool(device_, upload_pool_, nullptr);
        for (auto& f : frames_) {
            if (f.in_flight) vkDestroyFence(device_, f.in_flight, nullptr);
            if (f.image_available) vkDestroySemaphore(device_, f.image_available, nullptr);
            if (f.generated_available) vkDestroySemaphore(device_, f.generated_available, nullptr);
            if (f.pool) vkDestroyCommandPool(device_, f.pool, nullptr);
        }
        destroy_swapchain();
        fsr3_.reset();
        provider_.reset();
        destroy_frame_gen();
        destroy_smaa();
        destroy_post_pipeline();
        destroy_shadow_map();
        destroy_point_shadow_map();
        if (shadow_pool_) vkDestroyDescriptorPool(device_, shadow_pool_, nullptr);
        if (zone_scene_layout_) vkDestroyDescriptorSetLayout(device_, zone_scene_layout_, nullptr);
        if (empty_grid_buffer_) vmaDestroyBuffer(allocator_, empty_grid_buffer_, empty_grid_alloc_);
        if (shadow_set_layout_) vkDestroyDescriptorSetLayout(device_, shadow_set_layout_, nullptr);
        if (shadow_sampler_) vkDestroySampler(device_, shadow_sampler_, nullptr);
        if (water_sampler_) vkDestroySampler(device_, water_sampler_, nullptr);
        if (water_depth_sampler_) vkDestroySampler(device_, water_depth_sampler_, nullptr);
        temporal_frames_.reset();
        if (temporal_buffer_) vmaDestroyBuffer(allocator_, temporal_buffer_, temporal_alloc_);
        // A lost device's cache data may be anything: the file on disk is kept as it was.
        if (clean && initialized_ && !device_lost_) save_pipeline_cache_file();
        if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
        if (allocator_) vmaDestroyAllocator(allocator_);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    set_debug_utils({}); // its functions go with the instance
    if (instance_) vkDestroyInstance(instance_, nullptr);
}

void VkContext::create_instance(bool validation) {
    std::uint32_t version = 0;
    vk_check(vkEnumerateInstanceVersion(&version), "Vulkan loader version");
    if (version < VK_API_VERSION_1_3)
        throw std::runtime_error("Vulkan 1.3 is required; the loader reports " +
                                 std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
                                 std::to_string(VK_API_VERSION_MINOR(version)));

    // What the window needs, as the library offers it (render/gpu_requirements.h: the portability opt-in only where
    // the loader has it, a missing one named).
    std::vector<std::string> wanted;
    for (const char* name : platform::required_instance_extensions()) wanted.emplace_back(name);
    headless_surface_ = render::headless_surface(wanted); // the free function, not the accessor of that name
    const auto offered_props = enumerate_vk<VkExtensionProperties>(
        [](auto* count, VkExtensionProperties* entries) {
            return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
        }, "instance extensions");
    std::vector<std::string> offered;
    for (const VkExtensionProperties& e : offered_props) offered.emplace_back(e.extensionName);
    const InstanceExtensions chosen = choose_instance_extensions(wanted, offered);
    if (!chosen.missing.empty()) {
        std::string names;
        for (const std::string& name : chosen.missing) names += (names.empty() ? "" : ", ") + name;
        throw std::runtime_error("vkCreateInstance: the Vulkan library lacks " + names);
    }
    // An upscaler provider's own (render/upscaler_provider.h): one the loader lacks keeps it out, not the client.
    std::vector<std::string> provider_extensions;
    if (provider_) {
        std::uint32_t min_api = 0;
        if (!provider_->instance_requirements(provider_extensions, min_api))
            drop_provider("it cannot run here");
        else if (min_api > VK_API_VERSION_1_3)
            drop_provider(std::format("it needs Vulkan {}.{}", VK_API_VERSION_MAJOR(min_api), VK_API_VERSION_MINOR(min_api)));
        else if (const auto missing = missing_names(provider_extensions, offered); !missing.empty())
            drop_provider("the Vulkan library lacks " + joined(missing));
        if (!provider_) provider_extensions.clear();
    }
    std::vector<const char*> extensions;
    for (const std::string& name : chosen.enable) extensions.push_back(name.c_str());
    for (const std::string& name : provider_extensions)
        if (std::find(chosen.enable.begin(), chosen.enable.end(), name) == chosen.enable.end())
            extensions.push_back(name.c_str());
    auto optional_instance_extension = [&](const char* ext) {
        if (std::find(offered.begin(), offered.end(), ext) == offered.end()) return false;
        if (std::none_of(extensions.begin(), extensions.end(), [ext](const char* name) {
                return std::strcmp(name, ext) == 0;
            })) extensions.push_back(ext);
        return true;
    };
    if (optional_instance_extension(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
        surface_maintenance_khr_ = optional_instance_extension(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        surface_maintenance_ext_ = optional_instance_extension(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
    }
    // The capture tools' labels and names (render/debug_labels.h), wherever the loader has them.
    bool debug_utils = optional_instance_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    std::vector<const char*> layers;
    VkInstanceCreateFlags flags = chosen.portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0;

    if (validation) {
        if (has_layer("VK_LAYER_KHRONOS_validation")) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            if (!std::exchange(debug_utils, true)) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        } else {
            log::warn("validation requested but VK_LAYER_KHRONOS_validation is not installed");
            validation = false;
        }
    }
    {
        std::string names;
        for (const char* name : extensions) names += (names.empty() ? "" : " ") + std::string(name);
        log::info("Vulkan instance extensions: {}", names);
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Hailstone";
    app.applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
    app.pEngineName = "Hailstone";
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.flags = flags;
    info.pApplicationInfo = &app;
    info.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
    info.ppEnabledLayerNames = layers.data();
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    VkInstance instance{};
    vk_check(vkCreateInstance(&info, nullptr, &instance), "vkCreateInstance");
    instance_ = instance;
    volkLoadInstance(instance_);
    set_debug_utils(debug_utils ? load_debug_utils(vkGetInstanceProcAddr, instance_) : DebugUtilsApi{});

    if (validation) {
        VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        m.pfnUserCallback = debug_callback;
        check_created(vkCreateDebugUtilsMessengerEXT(instance_, &m, nullptr, &messenger_), messenger_, "vkCreateDebugUtilsMessengerEXT");
    }
}

void VkContext::pick_physical_device() {
    const auto devices = enumerate_vk<VkPhysicalDevice>(
        [&](auto* count, VkPhysicalDevice* entries) {
            return vkEnumeratePhysicalDevices(instance_, count, entries);
        }, "physical devices");

    // Each GPU's support is kept so that, when none qualifies, the error names what each one lacks
    // (render/gpu_requirements.h); app/startup_error.h turns it into the player's dialog.
    std::vector<GpuSupport> seen;
    std::vector<std::uint32_t> queue_families(devices.size(), UINT32_MAX);
    for (std::size_t device_index = 0; device_index < devices.size(); ++device_index) {
        VkPhysicalDevice pd = devices[device_index];
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(pd, &props);
        GpuSupport& gpu = seen.emplace_back();
        gpu.name = props.deviceName;
        gpu.kind = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? GpuKind::Discrete
                   : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? GpuKind::Integrated : GpuKind::Other;
        gpu.api_major = VK_API_VERSION_MAJOR(props.apiVersion);
        gpu.api_minor = VK_API_VERSION_MINOR(props.apiVersion);
        // The 1.2 and 1.3 feature structs are only valid to query on a 1.3 device.
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        f12.pNext = &f13;
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &f12;
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        gpu.dynamic_rendering = f13.dynamicRendering == VK_TRUE;
        gpu.synchronization2 = f13.synchronization2 == VK_TRUE;
        gpu.runtime_descriptor_array = f12.runtimeDescriptorArray == VK_TRUE;
        gpu.dynamic_sampled_image_indexing = f2.features.shaderSampledImageArrayDynamicIndexing == VK_TRUE;
        gpu.nonuniform_sampled_image_indexing = f12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
        gpu.descriptor_binding_partially_bound = f12.descriptorBindingPartiallyBound == VK_TRUE;
        gpu.descriptor_binding_variable_count = f12.descriptorBindingVariableDescriptorCount == VK_TRUE;
        gpu.separate_depth_stencil_layouts = f12.separateDepthStencilLayouts == VK_TRUE;

        // All command pools use this family, including the cloud and upscaler compute passes.
        std::uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> families(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, families.data());
        std::vector<SceneQueue> support(qcount);
        for (std::uint32_t i = 0; i < qcount; ++i) {
            VkBool32 present = VK_FALSE;
            vk_check(vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface_, &present), "query queue presentation");
            support[i] = {(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0,
                          (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0, present == VK_TRUE};
        }
        if (const auto family = choose_scene_queue(support)) {
            gpu.presents = true;
            queue_families[device_index] = static_cast<std::uint32_t>(*family);
        }
    }
    const char* requested_name = core::env("GPU_NAME");
    const GpuSelection selected = choose_gpu(seen, requested_name ? requested_name : "");
    if (!selected.index) throw std::runtime_error(selected.error);
    physical_ = devices[*selected.index];
    queue_family_ = queue_families[*selected.index];

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical_, &props);
    VkPhysicalDeviceFeatures features;
    vkGetPhysicalDeviceFeatures(physical_, &features);
    // A forced fallback (fallbacks_) turns a capability off as a GPU without it reports it, before anything reads it.
    if (features.multiDrawIndirect && features.drawIndirectFirstInstance)
        caps_.indirect_count = props.limits.maxDrawIndirectCount;
    caps_.bc_textures = features.textureCompressionBC == VK_TRUE && !fallbacks_.no_bc;
    caps_.independent_blend = features.independentBlend == VK_TRUE && !fallbacks_.no_independent_blend;
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(physical_, VK_FORMAT_R8G8B8A8_SRGB, &fp);
        constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                              VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        caps_.srgb_mip_blit = (fp.optimalTilingFeatures & need) == need && !fallbacks_.no_mip_blit;
    }
    caps_.max_anisotropy = features.samplerAnisotropy ? props.limits.maxSamplerAnisotropy : 0.0f;
    caps_.max_image_2d = props.limits.maxImageDimension2D;
    // Frame generation's GPU time (the performance window): every graphics queue can time where this is set.
    timestamp_period_ns_ = props.limits.timestampComputeAndGraphics ? props.limits.timestampPeriod : 0.0f;
    {
        std::uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> families(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qcount, families.data());
        timestamp_bits_ = queue_family_ < qcount ? families[queue_family_].timestampValidBits : 0u;
        if (timestamp_bits_ == 0) timestamp_period_ns_ = 0.0f;
    }
    caps_.msaa_counts = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    caps_.sampled_depth_counts = props.limits.sampledImageDepthSampleCounts;
    caps_.fsr3 = Fsr3Upscaler::supported(physical_);
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    p12.pNext = &driver;
    VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(physical_, &props2);
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(physical_, &f2);
    caps_.compact_indirect = f12.drawIndirectCount == VK_TRUE;
    caps_.farthest_depth_resolve = (p12.supportedDepthResolveModes & VK_RESOLVE_MODE_MIN_BIT) != 0;
    // Tried on a GPU of the usual kind only by name (render/gpu_fallbacks.h tile-memory).
    caps_.tile_memory = fallbacks_.tile_memory && f12.shaderOutputLayer == VK_TRUE;
    // The texture arrays (render/descriptor_limits.h): update-after-bind where the device has it, for its limits.
    caps_.update_after_bind =
        f12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE && !fallbacks_.no_update_after_bind;
    const VkPhysicalDeviceLimits& l = props.limits;
    caps_.max_sampled_images =
        caps_.update_after_bind
            ? texture_array_limit({p12.maxPerStageDescriptorUpdateAfterBindSamplers,
                                   p12.maxPerStageDescriptorUpdateAfterBindSampledImages,
                                   p12.maxPerStageUpdateAfterBindResources, p12.maxDescriptorSetUpdateAfterBindSamplers,
                                   p12.maxDescriptorSetUpdateAfterBindSampledImages})
            : texture_array_limit({l.maxPerStageDescriptorSamplers, l.maxPerStageDescriptorSampledImages,
                                   l.maxPerStageResources, l.maxDescriptorSetSamplers,
                                   l.maxDescriptorSetSampledImages});
    if (!caps_.max_sampled_images) throw std::runtime_error("no usable GPU: insufficient texture descriptors");
    caps_.max_pool_descriptors = caps_.update_after_bind ? p12.maxUpdateAfterBindDescriptorsInAllPools : 0;
    gpu_name_ = props.deviceName;
    gpu_profile_.name = props.deviceName;
    gpu_profile_.kind = seen[*selected.index].kind;
    gpu_profile_.vendor_id = props.vendorID;
    {
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(physical_, &memory);
        for (std::uint32_t i = 0; i < memory.memoryHeapCount; ++i)
            if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                gpu_profile_.device_local_bytes = std::max<std::uint64_t>(gpu_profile_.device_local_bytes,
                                                                          memory.memoryHeaps[i].size);
    }
    gpu_description_ = std::format("{} ({}, {}), Vulkan {}.{}.{}", props.deviceName, driver.driverName, driver.driverInfo,
                                   VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
                                   VK_API_VERSION_PATCH(props.apiVersion));
    log::info("GPU: {} (Vulkan {}.{}.{}), BC textures: {}, textures per array: {}{}", props.deviceName,
              VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
              VK_API_VERSION_PATCH(props.apiVersion), caps_.bc_textures ? "yes" : "no", caps_.max_sampled_images,
              caps_.update_after_bind ? " (update after bind)" : "");
}

void VkContext::create_device(bool ray_light) {
    std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    const auto available = enumerate_vk<VkExtensionProperties>(
        [&](auto* count, VkExtensionProperties* entries) {
            return vkEnumerateDeviceExtensionProperties(physical_, nullptr, count, entries);
        }, "device extensions");
    for (const auto& e : available)
        if (std::strcmp(e.extensionName, "VK_KHR_portability_subset") == 0) extensions.push_back("VK_KHR_portability_subset");

    caps_.memory_budget = std::any_of(available.begin(), available.end(), [](const auto& e) {
        return std::strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0;
    });
    if (caps_.memory_budget) extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    gpu_shared_requested_ = !disable_sharing_ && GpuSharedCache::requested();
    const char* shared_extension = gpu_shared_requested_ ? GpuSharedCache::device_extension() : nullptr;
    const bool shared_supported = shared_extension &&
        std::any_of(available.begin(), available.end(), [shared_extension](const VkExtensionProperties& e) {
            return std::strcmp(e.extensionName, shared_extension) == 0;
        });
    if (shared_supported) extensions.push_back(shared_extension);
    else if (gpu_shared_requested_)
        log::warn("GPU asset sharing: external-memory transport unavailable; immutable assets remain private");

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = queue_family_;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    // The client's features, then an upscaler provider's beside them (render/upscaler_provider.h DeviceFeatures).
    DeviceFeatures features;
    VkPhysicalDeviceVulkan13Features& f13 = features.f13;
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE; // required in 1.3; glslc emits it for discard
    VkPhysicalDeviceVulkan12Features& f12 = features.f12;
    f12.drawIndirectCount = caps_.compact_indirect ? VK_TRUE : VK_FALSE;
    f12.shaderOutputLayer = caps_.tile_memory ? VK_TRUE : VK_FALSE; // the lamps' cubes in layers
    f12.runtimeDescriptorArray = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE; // nonuniformEXT in zone.frag and particle.frag
    f12.descriptorBindingPartiallyBound = VK_TRUE;
    f12.descriptorBindingVariableDescriptorCount = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind = caps_.update_after_bind ? VK_TRUE : VK_FALSE;
    // The depth format may fall back to one with stencil (below); every barrier on the depth images names the depth
    // aspect alone with DEPTH_ATTACHMENT_OPTIMAL, which on such a format is valid only with this feature.
    f12.separateDepthStencilLayouts = VK_TRUE;
    VkPhysicalDeviceFeatures2& f2 = features.f2;
    f2.features.shaderSampledImageArrayDynamicIndexing = VK_TRUE; // texture_indexing.glsl
    f2.features.multiDrawIndirect = f2.features.drawIndirectFirstInstance = caps_.indirect_count ? VK_TRUE : VK_FALSE;
    f2.features.textureCompressionBC = caps_.bc_textures ? VK_TRUE : VK_FALSE;
    f2.features.samplerAnisotropy = caps_.max_anisotropy > 0.0f ? VK_TRUE : VK_FALSE;
    f2.features.independentBlend = caps_.independent_blend ? VK_TRUE : VK_FALSE;
    // FSR 3.1's storage images in R8, R16F, RG16F ... (Fsr3Upscaler::supported requires it for DeviceCaps::fsr3).
    f2.features.shaderStorageImageExtendedFormats = caps_.fsr3 ? VK_TRUE : VK_FALSE;
    {
        VkPhysicalDeviceFeatures have{};
        vkGetPhysicalDeviceFeatures(physical_, &have);
        f2.features.pipelineStatisticsQuery = have.pipelineStatisticsQuery; // VulkanFrameDump, PassCounters
        if constexpr (core::profile::kEnabled) {
            if (!have.pipelineStatisticsQuery)
                log::warn("Profiler: no pixels a pass, the device cannot count them");
        }
    }

    // An upscaler provider's extensions and features: one the GPU lacks keeps the provider out, not the client.
    std::vector<std::string> provider_extensions;
    if (provider_) {
        DeviceFeatures wanted;
        if (!provider_->device_requirements(instance_, physical_, provider_extensions, wanted)) {
            drop_provider("this GPU cannot run it");
        } else {
            std::vector<std::string> offered;
            for (const auto& e : available) offered.emplace_back(e.extensionName);
            std::vector<std::string> missing = missing_names(provider_extensions, offered);
            DeviceFeatures have;
            vkGetPhysicalDeviceFeatures2(physical_, &have.f2);
            for (std::string& m : missing_features(wanted, have)) missing.push_back(std::move(m));
            if (!missing.empty())
                drop_provider("the GPU lacks " + joined(missing));
            else
                add_features(features, wanted);
        }
        if (!provider_) provider_extensions.clear();
    }
    for (const std::string& name : provider_extensions)
        if (std::none_of(extensions.begin(), extensions.end(),
                         [&name](const char* e) { return name == e; }))
            extensions.push_back(name.c_str());

    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    auto offers = [&](const char* ext) {
        return std::any_of(available.begin(), available.end(), [ext](const auto& e) {
            return std::strcmp(e.extensionName, ext) == 0;
        });
    };
    // Ray lighting is opt-in. Keep any provider's feature chain intact and
    // fall back to raster lighting if it already owns either feature.
    const auto* setting = core::env("RAY_LIGHT");
    const bool requested = setting ? std::string_view(setting) == "1" : ray_light;
    bool testing = false;
#ifdef HAILSTONE_RENDER_PROBES
    testing = !provider_ && core::env("TEST_SHADER_DIR") && core::env("TEST_RAY_QUERY");
#endif
    VkPhysicalDeviceRayQueryFeaturesKHR rays{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    auto* provider_chain = f13.pNext;
    const auto provider_address = f12.bufferDeviceAddress;
    const auto required_extensions = static_cast<std::uint32_t>(extensions.size());
    if (requested || testing) {
        bool owned = false;
        for (auto* link = static_cast<VkBaseOutStructure*>(provider_chain); link; link = link->pNext)
            owned |= link->sType == structures.sType || link->sType == rays.sType;
        const char* needed[]{VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                             VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
        if (!owned && std::all_of(std::begin(needed), std::end(needed), offers)) {
            VkPhysicalDeviceVulkan12Features address{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceFeatures2 available_features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            available_features.pNext = &address;
            address.pNext = &structures;
            structures.pNext = &rays;
            vkGetPhysicalDeviceFeatures2(physical_, &available_features);
            if (address.bufferDeviceAddress && structures.accelerationStructure && rays.rayQuery) {
                for (auto* name : needed)
                    if (std::find(provider_extensions.begin(), provider_extensions.end(), name) == provider_extensions.end())
                        extensions.push_back(name);
                structures = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
                structures.accelerationStructure = VK_TRUE;
                structures.pNext = &rays;
                rays.pNext = provider_chain;
                f13.pNext = &structures;
                f12.bufferDeviceAddress = VK_TRUE;
                caps_.ray_light = true;
            }
        }
        if (testing && !caps_.ray_light) throw std::runtime_error("Ray query probe missing GPU features");
        if (!caps_.ray_light) log::warn("Ray lighting unavailable, using raster lighting");
    }
    const char* maintenance = nullptr;
    if (surface_maintenance_khr_ && offers(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
        maintenance = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
    else if (surface_maintenance_ext_ && offers(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
        maintenance = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR present_feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
    void* feature_chain = &features.f2;
    if (maintenance && std::none_of(provider_extensions.begin(), provider_extensions.end(), [](const auto& name) {
            return name == VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME || name == VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
        })) {
        VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        have.pNext = &present_feature;
        vkGetPhysicalDeviceFeatures2(physical_, &have);
        if (present_feature.swapchainMaintenance1) {
            present_feature.pNext = feature_chain;
            feature_chain = &present_feature;
            extensions.push_back(maintenance);
        }
    }
    // The pipeline's own fragment shading rate (DeviceCaps::shading_rate), where offered and not forced off; a
    // provider that asks for the extension itself owns its settings.
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR shading_rate{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
    caps_.shading_rate = false;
    if (!fallbacks_.no_shading_rate && offers(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME) &&
        std::none_of(provider_extensions.begin(), provider_extensions.end(),
                     [](const auto& name) { return name == VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME; })) {
        VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        have.pNext = &shading_rate;
        vkGetPhysicalDeviceFeatures2(physical_, &have);
        if (shading_rate.pipelineFragmentShadingRate) {
            // The pipeline's rate alone: no rate image, no rate per primitive.
            shading_rate.primitiveFragmentShadingRate = VK_FALSE;
            shading_rate.attachmentFragmentShadingRate = VK_FALSE;
            shading_rate.pNext = feature_chain;
            feature_chain = &shading_rate;
            extensions.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
            caps_.shading_rate = true;
        }
    }
    info.pNext = feature_chain;
    if constexpr (core::profile::kEnabled) {
        gpu_clock_ = offers(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        if (!gpu_clock_)
            log::warn("Profiler: no GPU passes, the driver has no {}", VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        else if (std::find(provider_extensions.begin(), provider_extensions.end(),
                           VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == provider_extensions.end())
            extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    }
    // Keep the provider's feature chain intact. A provider already requesting the extension owns its settings.
    VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    if (std::find(provider_extensions.begin(), provider_extensions.end(), VK_EXT_DEVICE_FAULT_EXTENSION_NAME) ==
            provider_extensions.end() &&
        std::any_of(available.begin(), available.end(), [](const auto& e) {
            return std::strcmp(e.extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME) == 0;
        })) {
        VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        have.pNext = &fault;
        vkGetPhysicalDeviceFeatures2(physical_, &have);
        if (fault.deviceFault) {
            fault.deviceFaultVendorBinary = VK_FALSE;
            fault.pNext = feature_chain;
            info.pNext = &fault;
            extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        }
    }
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    VkDevice made{};
    VkResult created = vkCreateDevice(physical_, &info, nullptr, &made);
    if ((info.enabledExtensionCount > required_extensions || caps_.ray_light) &&
        (created == VK_ERROR_FEATURE_NOT_PRESENT || created == VK_ERROR_EXTENSION_NOT_PRESENT)) {
        log::warn("Retrying device creation without optional device features");
        f13.pNext = provider_chain;
        f12.bufferDeviceAddress = provider_address;
        caps_.ray_light = false;
        info.pNext = &features.f2;
        info.enabledExtensionCount = required_extensions;
        fault.deviceFault = VK_FALSE;
        present_feature.swapchainMaintenance1 = VK_FALSE;
        caps_.shading_rate = false;
        gpu_clock_ = false;
        created = vkCreateDevice(physical_, &info, nullptr, &made);
    }
    vk_check(created, "vkCreateDevice");
    device_ = made;
    present_fences_enabled_ = present_feature.swapchainMaintenance1 == VK_TRUE;
    if (present_fences_enabled_) log::info("Presentation fences enabled via {}", maintenance);
    if (caps_.shading_rate) log::info("Pipeline fragment shading rate enabled ({})",
                                      VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
    volkLoadDevice(device_);
    if (f2.features.pipelineStatisticsQuery) pass_counters_.create(device_);
    frame_dump_.create(device_, f2.features.pipelineStatisticsQuery == VK_TRUE);
    if (fault.deviceFault) fault_query_ = vkGetDeviceFaultInfoEXT;
    if (fault_query_) log::info("GPU fault reporting: VK_EXT_device_fault enabled");
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VmaVulkanFunctions fns{};
    fns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    fns.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    if (fallbacks_.non_coherent) {
        // VMA reads the memory types once, here; from then on it treats host-visible memory as a GPU without coherent
        // memory would have it. The memory itself is still coherent, so a missing flush shows no wrong pixels here.
        g_hide_coherent = true;
        fns.vkGetPhysicalDeviceMemoryProperties = memory_properties_without_coherent;
    }
    VmaAllocatorCreateInfo ai{};
    ai.preferredLargeHeapBlockSize = kMemoryBlockBytes;
    ai.vulkanApiVersion = VK_API_VERSION_1_3;
    if (caps_.ray_light) {
        ai.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
        log::info("Vulkan ray queries enabled");
    }
    if (caps_.memory_budget) ai.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    ai.physicalDevice = physical_;
    ai.device = device_;
    ai.instance = instance_;
    ai.pVulkanFunctions = &fns;
    check_created(vmaCreateAllocator(&ai, &allocator_), allocator_, "vmaCreateAllocator");

    {
        // D32_SFLOAT, else a format with stencil (render/gpu_fallbacks.h DepthCandidate's order); a forced fallback
        // skips the preferred ones.
        constexpr std::array<VkFormat, 3> kFormats{VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                                                   VK_FORMAT_D24_UNORM_S8_UINT};
        std::array<bool, 3> usable{};
        for (std::size_t i = 0; i < kFormats.size(); ++i) {
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(physical_, kFormats[i], &fp);
            constexpr VkFormatFeatureFlags kNeed =
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
            usable[i] = (fp.optimalTilingFeatures & kNeed) == kNeed;
        }
        const DepthChoice depth = choose_depth_format(usable, fallbacks_);
        if (!depth.note.empty()) log::warn("GPU fallbacks: {}", depth.note);
        if (depth.format) {
            depth_format_ = kFormats[static_cast<std::size_t>(*depth.format)];
            if (fallbacks_.depth_stencil || fallbacks_.depth_d24)
                log::info("GPU fallbacks: depth format {}", depth_candidate_name(*depth.format));
        }
    }
    if (depth_format_ == VK_FORMAT_UNDEFINED) throw std::runtime_error("no usable depth format");
    create_pipeline_cache();
    if (shared_supported) {
        try {
            gpu_shared_cache_ = std::make_unique<GpuSharedCache>(physical_, device_, queue_family_, gpu_name_, instance_);
            log::info("GPU asset sharing: connected to the texture broker");
        } catch (const std::exception& e) {
            // Sharing is an extra: without it every texture is the client's own, as with sharing off.
            log::warn("GPU asset sharing: not started ({}); textures stay private", e.what());
            gpu_shared_cache_.reset();
        }
    }
}

void VkContext::note_shared_gpu_texture(bool imported) {
    if (!gpu_shared_requested_) return;
    std::uint64_t& count = imported ? gpu_shared_bindings_ : gpu_shared_fallbacks_;
    ++count;
    // Sparse coverage logs let native test automation distinguish actual imports from private fallback.
    if (count == 1 || (count & (count - 1)) == 0) {
        const auto stats = gpu_shared_cache_ ? gpu_shared_cache_->stats() : GpuSharedCache::Stats{};
        log::info("GPU asset sharing coverage: shared bindings {}, unique imports {}, local hits {}, broker hits {}, "
                  "private fallbacks {}", gpu_shared_bindings_, stats.imports, stats.local_hits, stats.broker_hits,
                  gpu_shared_fallbacks_);
    }
}

void VkContext::create_pipeline_cache() {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical_, &props);
    cache_device_.vendor_id = props.vendorID;
    cache_device_.device_id = props.deviceID;
    cache_device_.driver_version = props.driverVersion;
    std::memcpy(cache_device_.uuid.data(), props.pipelineCacheUUID, cache_device_.uuid.size());
    std::vector<std::byte> data;
    try {
        if (io_.load_cache) data = io_.load_cache(io_.cache_path, cache_device_);
    } catch (const std::exception& e) {
        log::warn("Starting without the saved pipeline cache ({})", e.what());
    }
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = data.size();
    info.pInitialData = data.empty() ? nullptr : data.data();
    const auto result = create_optional_cache(pipeline_cache_, info, [&](const auto* create, auto* out) {
        if (!create->initialDataSize && !data.empty())
            log::warn("Driver rejected saved pipeline data, starting empty");
        return vkCreatePipelineCache(device_, create, nullptr, out);
    });
    if (result == VK_ERROR_DEVICE_LOST) vk_check(result, "create pipeline cache");
    if (!pipeline_cache_) log::warn("Pipeline cache unavailable (VkResult {})", static_cast<int>(result));
}

void VkContext::save_pipeline_cache_file() try {
    if (!pipeline_cache_ || !io_.save_cache) return;
    std::size_t size = 0;
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, nullptr) != VK_SUCCESS || size == 0) return;
    std::vector<std::byte> data(size);
    if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, data.data()) != VK_SUCCESS) return;
    if (!size || size > data.size()) return;
    data.resize(size);
    if (!io_.save_cache(io_.cache_path, data, cache_device_))
        log::warn("could not write the pipeline cache {}", path_utf8(io_.cache_path));
} catch (const std::exception& e) {
    // Cache export is optional even during a low-memory shutdown.
    log::warn("Skipping pipeline cache export ({})", e.what());
}

void VkContext::create_swapchain(VkSwapchainKHR old, const VkSurfaceCapabilitiesKHR* known_caps,
                                 VkExtent2D framebuffer) {
    VkSurfaceCapabilitiesKHR caps;
    if (known_caps)
        caps = *known_caps;
    else
        check_surface(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps), "surface capabilities");

    const auto formats = surface_entries<VkSurfaceFormatKHR>(
        [&](std::uint32_t* count, VkSurfaceFormatKHR* entries) {
            return vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, count, entries);
        }, "surface formats");
    const VkSurfaceFormatKHR chosen = surface_format(formats, swapchain_format_);
    swapchain_format_ = chosen.format;

    // The window's size this swapchain was made for: begin_frame_commands makes it again when that changes. Not
    // extent_, which the surface may set to another size (currentExtent) for as long as the window keeps this one;
    // when the two differ the surface is watched for a while (render/swapchain_size.h), in case it was still at the
    // old size of a resize.
    // A replacement owns the old handle already. Use the same validated snapshot
    // even when SDL reports a minimize between the check and this call.
    if (!known_caps) window_.framebuffer_size(framebuffer.width, framebuffer.height);
    made_for_ = framebuffer;
    const bool paused = surface_paused(caps, made_for_);
    if (caps.currentExtent.width != UINT32_MAX) {
        extent_ = caps.currentExtent;
        surface_watch_ = surface_watch_frames(Extent{extent_.width, extent_.height},
                                              Extent{made_for_.width, made_for_.height});
    } else if (!paused) {
        surface_watch_ = 0;
        extent_ = made_for_;
        extent_.width = std::clamp(extent_.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent_.height = std::clamp(extent_.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    min_image_count_ = std::max(caps.minImageCount, 2u);
    // A surface with no size (Windows: a window started minimised, or minimised when the device is made again after
    // a loss) cannot have a swapchain: imageExtent may not be zero, and AMD's Windows driver is not safe to give one.
    // The scene targets are made at the window's size so everything that names them has something to hold, and the
    // swapchain is made by the first frame the surface has a size again (begin_frame_commands, recreate_swapchain).
    if (paused) {
        extent_ = {std::max(made_for_.width, 1u), std::max(made_for_.height, 1u)};
        surface_watch_ = 0;
        resize_pending_ = true;
        log::info("swapchain: the window has no size yet (minimised); made when it has one");
        create_scene_targets();
        return;
    }
    // One more image under frame generation, which holds two per real frame, and kHeadlessSwapchainImages on a
    // headless surface (render/frame_gen_logic.h).
    const std::uint32_t image_count = swapchain_image_count(caps.minImageCount, caps.maxImageCount,
                                                            scene_options_.frame_gen, headless_surface_);

    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_;
    info.minImageCount = image_count;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = extent_;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                     (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    screenshots_supported_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (!screenshots_supported_) log::warn("swapchain: the surface cannot be copied from; screenshots are off");
    // The readback (end_frame) is 4 bytes a pixel in BGRA or RGBA order: a fallback format (formats[0] above, say
    // FP16 or 10-bit HDR) is not, and copying it would overrun the buffer.
    if (screenshots_supported_ && !screenshot_format_supported(chosen.format)) {
        screenshots_supported_ = false;
        log::warn("swapchain: format {} is not 8-bit RGBA or BGRA; screenshots are off", static_cast<int>(chosen.format));
    }
#ifndef HAILSTONE_METAL_MODULE
    stream_filter_.reset();
    if (screenshots_supported_) {
        // Nearest is the fallback for a format without linear filtering. Native copies need neither.
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(physical_, chosen.format, &fp);
        constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                              VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((fp.optimalTilingFeatures & need) == need)
            stream_filter_ = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                                 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    }
#endif
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = surface_alpha(caps.supportedCompositeAlpha);
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR; // always available
    {
        const auto modes = surface_entries<VkPresentModeKHR>(
            [&](std::uint32_t* count, VkPresentModeKHR* entries) {
                return vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, count, entries);
            }, "present modes");
        auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
        // Frame generation keeps FIFO whatever the vsync setting: it paces the generated frame and the real one a
        // refresh apart.
        if (scene_options_.frame_gen) {
        } else if (vsync_ == Vsync::Off) {
            if (has(VK_PRESENT_MODE_IMMEDIATE_KHR)) info.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            else if (has(VK_PRESENT_MODE_MAILBOX_KHR)) info.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (vsync_ == Vsync::Adaptive && has(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
            info.presentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        }
    }
    // Both stream copies and screenshots need defined pixels under other windows, including our own output.
    info.clipped = screenshots_supported_ ? VK_FALSE : VK_TRUE;
    info.oldSwapchain = old; // retired by this call, whether it succeeds or not
    VkSwapchainKHR chain = VK_NULL_HANDLE;
    const VkResult made = vkCreateSwapchainKHR(device_, &info, nullptr, &chain);
    if (made == VK_ERROR_OUT_OF_DATE_KHR && known_caps) return; // a resize raced the capabilities query
    check_surface(made, "vkCreateSwapchainKHR");
    swapchain_ = chain;
    switch (info.presentMode) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: present_mode_ = "immediate"; break;
    case VK_PRESENT_MODE_MAILBOX_KHR: present_mode_ = "mailbox"; break;
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: present_mode_ = "FIFO relaxed (adaptive vsync)"; break;
    default: present_mode_ = "FIFO (vsync)"; break;
    }
    // At each size a window is dragged to, only for a debugging log.
    if (const std::string mode = std::format("{}, vertical sync {}{}", present_mode_,
                                             vsync_ == Vsync::Off        ? "off"
                                             : vsync_ == Vsync::Adaptive ? "adaptive"
                                                                         : "on",
                                             scene_options_.frame_gen ? " (frame generation keeps it on)" : "");
        std::exchange(presentation_logged_, mode) != mode)
        log::info("swapchain: {}x{}, {} images, present mode {}", extent_.width, extent_.height, image_count, mode);
    else
        log::debug("swapchain: {}x{}, present mode {}", extent_.width, extent_.height, mode);

    images_ = surface_entries<VkImage>(
        [&](std::uint32_t* count, VkImage* entries) {
            return vkGetSwapchainImagesKHR(device_, swapchain_, count, entries);
        }, "swapchain images");
    if constexpr (core::profile::kEnabled) {
        std::uint64_t bytes = 0;
        for (VkImage image : images_) {
            VkMemoryRequirements needs{};
            vkGetImageMemoryRequirements(device_, image, &needs);
            bytes += needs.size;
        }
        core::profile::gpu_memory_taken(swapchain_, bytes, core::profile::GpuMemory::Swapchain);
    }
    const auto count = static_cast<std::uint32_t>(images_.size());
    if (headless_surface_) log::info("swapchain: headless surface, {} images", count);
    presentation_.begin_chain(count);
    views_.resize(count);
    render_finished_.resize(count);
    if (present_fences_enabled_) present_fences_.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        views_[i] = create_image_view(device_, images_[i], swapchain_format_, VK_IMAGE_ASPECT_COLOR_BIT, 1);
        VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        vk_check(vkCreateSemaphore(device_, &s, nullptr, &semaphore), "vkCreateSemaphore");
        render_finished_[i] = semaphore;
        if (present_fences_enabled_) {
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            VkFence fence{};
            vk_check(vkCreateFence(device_, &fi, nullptr, &fence), "create presentation fence");
            present_fences_[i].handle = fence;
        }
    }

    create_scene_targets();
}

VkContext::Image VkContext::create_target(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples,
                                          VkImageAspectFlags aspect, VkExtent2D extent,
                                          const VkImageFormatListCreateInfo* view_formats) {
    if (extent.width == 0) extent = scene_extent_;
#ifdef HAILSTONE_METAL_MODULE
    if (recycling_targets_ && samples == VK_SAMPLE_COUNT_1_BIT && !view_formats) {
        for (auto it = scale_targets_.begin(); it != scale_targets_.end(); ++it) {
            if (!metal::matches_target(it->image, format, usage, extent)) continue;
            const Image target = *it;
            scale_targets_.erase(it);
            return target;
        }
    }
#endif
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    if (view_formats) {
        ii.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ii.pNext = view_formats;
    }
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {extent.width, extent.height, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = samples;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    Image out;
    vk_check(vmaCreateImage(allocator_, &ii, &ai, &out.image, &out.alloc, nullptr), "create render target");
    try {
        out.view = create_image_view(device_, out.image, format, aspect, 1);
    } catch (...) {
        destroy_target(out);
        throw;
    }
    return out;
}

void VkContext::name_target(const Image& image, const char* name) const {
    if (image.image) name_image(device_, image.image, image.view, name);
}

void VkContext::name_scene_targets() const {
    const std::pair<const Image*, const char*> targets[] = {
        {&scene_msaa_, "scene colour (multisampled)"}, {&scene_resolved_, "scene colour"}, {&depth_, "scene depth"},
        {&depth_resolved_, "scene depth (resolved)"}, {&depth_far_, "scene depth (farthest)"},
        {&water_color_, "opaque colour copy"},
        {&water_depth_, "opaque depth copy"}, {&ao_, "ambient occlusion"}, {&ao_depth_, "ambient occlusion depth"},
        {&fog_half_, "zone fog (half size)"}, {&sky_cover_, "sun shafts sky cover"},
        {&shafts_image_, "sun shafts"}, {&upscale_source_, "upscale source"}, {&upscaled_, "upscaled"},
        {&object_motion_, "object motion"}, {&reactive_, "reactive mask"}, {&lit_, "temporal colour"},
        {&motion_, "motion"}, {&fsr3_output_, "FSR 3 output"}, {&generated_, "generated frame"},
        {&overlay_, "UI (frame generation)"}, {&zone_light_, "zone light"},
        {&smaa_color_, "SMAA picture"}, {&smaa_edges_, "SMAA edges"},
        {&smaa_weights_, "SMAA weights"},
    };
    for (const auto& [image, name] : targets) name_target(*image, name);
    for (const Image& h : history_) name_target(h, "temporal history");
    for (const Image& p : pictures_) name_target(p, "frame generation picture");
}

void VkContext::discard_scale_targets(std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        auto& entry = scale_targets_[i];
        vkDestroyImageView(device_, entry.view, nullptr);
        vmaDestroyImage(allocator_, entry.image, entry.alloc);
    }
    scale_targets_.erase(scale_targets_.begin(), scale_targets_.begin() + static_cast<std::ptrdiff_t>(count));
}

void VkContext::destroy_target(Image& image) {
#ifdef HAILSTONE_METAL_MODULE
    if (recycling_targets_ && image.image && image.view) {
        scale_targets_.push_back(image);
        image = {};
        return;
    }
#endif
    if (image.view) vkDestroyImageView(device_, image.view, nullptr);
    if (image.image) vmaDestroyImage(allocator_, image.image, image.alloc);
    image = {};
}

void VkContext::create_hud_cache() {
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    hud_cache_ = create_target(swapchain_format_, usage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, extent_);
    const VkDescriptorImageInfo image{post_sampler_, hud_cache_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = hud_cache_set_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

void VkContext::destroy_hud_cache() {
    destroy_target(hud_cache_);
    hud_cache_valid_ = false;
    hud_cache_initialized_ = false;
    hud_cache_failed_ = false;
}

VkRect2D VkContext::scene_area() const {
    VkRect2D r = scene_rect_;
    if (r.extent.width == 0 || r.extent.height == 0) return {{0, 0}, extent_};
    r.extent.width = std::min(r.extent.width, extent_.width);
    r.extent.height = std::min(r.extent.height, extent_.height);
    r.offset.x = std::clamp(r.offset.x, 0, static_cast<std::int32_t>(extent_.width - r.extent.width));
    r.offset.y = std::clamp(r.offset.y, 0, static_cast<std::int32_t>(extent_.height - r.extent.height));
    return r;
}

void VkContext::create_bloom_targets(bool full) {
    bloom_full_ = full;
    const VkExtent2D extent = full ? scene_extent_ : VkExtent2D{1, 1};
    for (std::uint32_t i = 0; i < kBloomLevels; ++i) {
        bloom_extent_[i] = {std::max(1u, extent.width >> (i + 1)), std::max(1u, extent.height >> (i + 1))};
        bloom_[i] = create_target(kSceneFormat,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                      (caps_.tile_memory ? VkImageUsageFlags{VK_IMAGE_USAGE_STORAGE_BIT} : VkImageUsageFlags{0}),
                                  VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, bloom_extent_[i]);
        name_target(bloom_[i], "bloom level");
    }
}

void VkContext::create_water_copy() {
    water_copy_full_ = scene_options_.modern_lighting && water_copy_wanted_;
    const VkExtent2D extent = water_copy_full_ ? scene_extent_ : VkExtent2D{1, 1};
    water_color_ = create_target(kSceneFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, extent);
    name_target(water_color_, "opaque colour copy");
    log::debug("opaque colour copy: {} x {}", extent.width, extent.height);
}

void VkContext::create_scene_targets() {
    scene_area_ = scene_area();
    view_extent_ = scene_area_.extent;
    scene_extent_ = scene_size(scene_options_);
    if (scene_samples_ != VK_SAMPLE_COUNT_1_BIT)
        scene_msaa_ = create_target(kSceneFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                    scene_samples_, VK_IMAGE_ASPECT_COLOR_BIT);
    scene_resolved_ = create_target(kSceneFormat,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                    VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    // Multisampled, the resolved depth is depth_resolved_ (the snapshot of the opaque world on demand, sample 0);
    // water_depth_ is only made where the depth it is a copy of goes on being drawn into: at one sample, and with
    // Metal (kDepthResolvedOnDemand).
    bool msaa = scene_samples_ != VK_SAMPLE_COUNT_1_BIT;
    // Sampled when multisampled too, though only the resolve reads it: without that usage RADV keeps the depth in a
    // compression shaders cannot read and unpacks the whole image before every resolve.
    VkImageUsageFlags depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (!msaa) depth_usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!msaa || (kDepthResolvedOnDemand && (caps_.sampled_depth_counts & scene_samples_)))
        depth_usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    depth_ = create_target(depth_format_, depth_usage,
                           scene_samples_, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (msaa)
        depth_resolved_ = create_target(depth_format_,
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    const auto use = scene_target_use(scene_options_);
    constexpr VkExtent2D placeholder{1, 1};
    create_water_copy();
    if (!msaa || !kDepthResolvedOnDemand)
        water_depth_ = create_target(depth_format_, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                     VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    write_water_descriptors();
    if (zone_light_wanted())
        zone_light_ = create_target(kZoneLightFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                    VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    ao_half_ = use.ao_half;
    const glm::ivec2 half_texels = ao_half_maths::ao_half_size(
        glm::ivec2(static_cast<int>(scene_extent_.width), static_cast<int>(scene_extent_.height)));
    ao_extent_ = !use.ao    ? placeholder
                 : ao_half_ ? VkExtent2D{static_cast<std::uint32_t>(half_texels.x),
                                         static_cast<std::uint32_t>(half_texels.y)}
                            : scene_extent_;
    ao_ = create_target(kAoFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, ao_extent_);
    const glm::ivec2 mips = ao_mips::ao_mip_image_size(
        glm::ivec2(static_cast<int>(scene_extent_.width), static_cast<int>(scene_extent_.height)));
    ao_ground_ = create_target(GroundShadeRenderer::kFormat,
                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT, ao_extent_);
    ao_depth_extent_ = use.ao ? VkExtent2D{static_cast<std::uint32_t>(mips.x), static_cast<std::uint32_t>(mips.y)}
                              : placeholder;
    ao_depth_ = create_target(kAoDepthFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, ao_depth_extent_);
    float_stand_in_ = create_target(kReactiveFormat, VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT, placeholder);
    const glm::uvec2 fog_half = zone_fog_half_size({scene_extent_.width, scene_extent_.height});
    fog_half_extent_ = use.modern ? VkExtent2D{fog_half.x, fog_half.y} : placeholder;
    fog_half_ = create_target(kSceneFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, fog_half_extent_);
    create_bloom_targets(use.bloom || zone_post_effects_.w != 0);
    shafts_extent_ = use.modern ? shafts_extent(scene_extent_) : placeholder;
    sky_cover_ = create_target(VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                               VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, shafts_extent_);
    shafts_image_ = create_target(VK_FORMAT_R16_SFLOAT,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                  VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, shafts_extent_);
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    // An upscaler provider that failed, or cannot upscale between these sizes, gives way to the client's own
    // temporal upscaler: its targets are made below instead. Every caller has waited for the frames in flight
    // (uploads do not touch these targets), so nothing still uses the old ones.
    if (scene_options_.upscaler == Upscaler::External) {
        if (provider_failed_)
            drop_provider("it failed");
        else if (provider_ && !provider_->resize(scene_extent_, view_extent_))
            drop_provider(std::format("it cannot upscale {}x{} to {}x{}", scene_extent_.width, scene_extent_.height,
                                      view_extent_.width, view_extent_.height));
        if (!provider_) {
            provider_failed_ = true;
            scene_options_.upscaler = Upscaler::Taa;
        }
    }
    const bool taa = scene_options_.upscaler == Upscaler::Taa;
    const bool fsr3 = scene_options_.upscaler == Upscaler::Fsr3 && fsr3_;
    const bool external = scene_options_.upscaler == Upscaler::External && provider_;
    if (upscaling())
        upscale_source_ = create_target(kUpscaleFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    if (needs_sharpen_target(scene_options_.upscaler, upscaling(), external && provider_->sharpens()))
        upscaled_ = create_target(kUpscaleFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                                  fast_upscale() ? scene_extent_ : view_extent_);
    if (scene_motion()) {
        object_motion_ = create_target(kMotionFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        reactive_ = create_target(kReactiveFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (taa || fsr3 || external) { // the temporal inputs (temporal_prep.frag), for any resolve
        // A provider may copy the colour (sdk/hailstone_upscaler.h: TRANSFER_SRC).
        lit_ = create_target(kSceneFormat, kUsage | (external ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_SRC_BIT} : VkImageUsageFlags{0}),
                             VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        prepared_motion_format_ = kMotionFormat;
#ifdef HAILSTONE_METAL_MODULE
        if (external && metal_compact_motion(scene_options_.upscaler, provider_->name(), scene_options_.frame_gen))
            prepared_motion_format_ = VK_FORMAT_R16G16_SFLOAT;
#endif
        motion_ = create_target(prepared_motion_format_, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (taa)
        for (Image& h : history_)
            h = create_target(kSceneFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, view_extent_);
    if (fsr3 || external) {
        fsr3_output_ = create_target(kSceneFormat,
                                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                         (external ? VkImageUsageFlags{VK_IMAGE_USAGE_TRANSFER_DST_BIT} : VkImageUsageFlags{0}),
                                     VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, view_extent_);
        if (fsr3) fsr3_->resize(scene_extent_, view_extent_); // every caller has waited for the frames in flight
    }
    if (frame_gen_ && (taa || fsr3 || external)) {
        // Frame generation's pictures at the view's size, and the UI's image at the window's.
        for (Image& p : pictures_)
            p = create_target(kUpscaleFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, view_extent_);
        const VkImageUsageFlags written = external && provider_->interpolates()
                                              ? VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0;
        generated_ = create_target(kUpscaleFormat, kUsage | written, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                                   view_extent_);
        overlay_ = create_target(swapchain_format_, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, extent_);
        frame_gen_->resize(scene_extent_);
    }
    if (smaa_preset_ != SmaaPreset::Off) create_smaa_targets();
    if (far_steady_) create_far_targets();
    create_far_depth();
    name_scene_targets();
    ++scene_targets_made_;
    history_valid_ = false; // new targets hold nothing
    picture_ready_ = false;
    write_post_descriptors();
    bind_frame_gen();
}

void VkContext::destroy_scene_targets() {
#ifdef HAILSTONE_METAL_MODULE
    if (!recycling_targets_) discard_scale_targets(scale_targets_.size());
#endif
    destroy_target(scene_msaa_);
    destroy_target(scene_resolved_);
    destroy_target(depth_);
    destroy_target(depth_resolved_);
    destroy_target(depth_far_);
    scene_depth_kept_ = false;
    destroy_target(ao_);
    ao_extent_ = {1, 1};
    ao_half_ = false;
    destroy_target(ao_ground_);
    destroy_target(ao_depth_);
    ao_depth_extent_ = {1, 1};
    destroy_target(float_stand_in_);
    destroy_target(fog_half_);
    destroy_target(sky_cover_);
    destroy_target(shafts_image_);
    shafts_extent_ = {1, 1};
    for (Image& level : bloom_) destroy_target(level);
    destroy_target(water_color_);
    destroy_target(water_depth_);
    destroy_target(zone_light_);
    opaque_copies_initialized_ = false;
    destroy_target(upscale_source_);
    destroy_target(upscaled_);
    destroy_target(lit_);
    destroy_target(motion_);
    destroy_target(object_motion_);
    destroy_target(reactive_);
    for (Image& h : history_) destroy_target(h);
    destroy_target(fsr3_output_);
    for (Image& p : pictures_) destroy_target(p);
    destroy_target(generated_);
    destroy_target(overlay_);
    destroy_smaa_targets();
    destroy_far_targets();
}

void VkContext::set_scene_options(const SceneOptions& options, const std::filesystem::path& shader_dir) {
    // A lost device is made again with the settings applied anew (ClientApp::recover_device): nothing here is worth
    // rebuilding on this one.
    if (device_lost_) return;
    const VkExtent2D scaled = scene_size(options);
    const bool rescaled = scaled.width != scene_extent_.width || scaled.height != scene_extent_.height;
    SceneOptions chosen = lighting_budgets(options);
    const bool targets_changed = scene_target_use(chosen) != scene_target_use(scene_options_);
    if (chosen.upscaler == Upscaler::External && (!provider_ || provider_failed_)) {
        chosen.upscaler = provider_fallback(provider_failed_, caps_.fsr3);
        if (!provider_fallback_logged_)
            log::warn("upscaler: the chosen upscaler provider is not running, using {}", upscaler_name(chosen.upscaler));
        provider_fallback_logged_ = true;
    }
    if (chosen.upscaler == Upscaler::Fsr3 && !caps_.fsr3) {
        if (!fsr3_fallback_logged_)
            log::warn("upscaler: AMD FSR 3.1 needs storage images in its formats and quad subgroup operations, which "
                      "this GPU lacks; the temporal upscaler (taa) is used");
        fsr3_fallback_logged_ = true;
        chosen.upscaler = Upscaler::Taa;
    }
    if (chosen.ao_test.term && chosen.upscaler != Upscaler::Fsr1 && !ao_term_logged_) {
        log::warn("--ao-term works without a temporal upscaler only; the normal picture is shown");
        ao_term_logged_ = true;
    }
    const bool upscaler_changed = chosen.upscaler != scene_options_.upscaler;
    const bool fast_changed = chosen.fast_upscale != scene_options_.fast_upscale;
    frame_gen_requested_ = chosen.frame_gen;
    // Frame generation follows the temporal upscaler's motion: without one it is off.
    if (chosen.frame_gen && chosen.upscaler == Upscaler::Fsr1) {
        if (!frame_gen_fallback_logged_)
            log::warn("frame generation needs a temporal upscaler (display.upscaler taa or fsr3); it stays off");
        frame_gen_fallback_logged_ = true;
        chosen.frame_gen = false;
    }
    const bool frame_gen_changed = chosen.frame_gen != scene_options_.frame_gen;
    const bool new_shadow = chosen.shadow_size != scene_options_.shadow_size || !shadow_request_applied_;
    const bool new_point = chosen.light_shadows != scene_options_.light_shadows ||
                           chosen.light_shadow_size != scene_options_.light_shadow_size || !shadow_request_applied_;
    // The calm distance's history holds the picture as the last options drew it.
    if (!(chosen == scene_options_)) reset_far_history();
    scene_options_ = chosen;
    // The largest supported count not above the request; one under the temporal upscaler, which resolves the edges
    // itself (and whose motion and depth are taken per pixel).
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    for (std::uint32_t n = 2; n <= kMaxMsaa && n <= options.msaa && scene_options_.upscaler == Upscaler::Fsr1; n *= 2)
        if (caps_.msaa_counts & n) samples = static_cast<VkSampleCountFlagBits>(n);
    if (!post_pipeline_) create_post_pipeline(shader_dir);
    if (frame_gen_changed) { // after the post pipelines: its RCAS uses their layout
        if (!wait_idle("wait idle (frame generation)")) return;
        if (scene_options_.frame_gen)
            create_frame_gen(shader_dir);
        else
            destroy_frame_gen();
        resize_pending_ = true; // the swapchain's image count and present mode
    }
    if (scene_options_.upscaler == Upscaler::Fsr3 && !fsr3_) {
        if (!wait_idle("wait idle (fsr3)")) return;
        fsr3_ = std::make_unique<Fsr3Upscaler>(device_, allocator_, pipeline_cache_, shader_dir);
        // HAILSTONE_FSR3_TIMING: each pass's GPU time (Fsr3Upscaler::timing_summary, logged by the viewer's --frames).
        if (core::env("FSR3_TIMING")) fsr3_->enable_timing(timestamp_period_ns_, timestamp_bits_);
    }
    std::uint32_t shadow = sun_shadow_needed_ ? sun_shadow_map_size() : 1u;
    if (new_shadow && shadow != shadow_size_) {
        if (!wait_idle("wait idle (shadow)")) return;
        create_shadow_map(shadow);
    }
    std::uint32_t point_slots = std::min(chosen.light_shadows, kMaxPointShadows);
    std::uint32_t point_size = point_slots ? std::clamp(options.light_shadow_size, 128u, 1024u) : 1u;
    if (new_point && (point_slots != point_slots_ || point_size != point_size_)) {
        if (!wait_idle("wait idle (shadow)")) return;
        create_point_shadow_map(point_size, point_slots);
    }
    if (device_lost_) return;
    shadow_request_applied_ = true;
    // SMAA follows the sample count and the upscaler settled above (none for the viewer's AO term picture); a new
    // preset makes its edge and weight pipelines again, and its targets come and go with the scene's.
    const SmaaPreset smaa = chosen.ao_test.term ? SmaaPreset::Off
                                                : smaa_running(chosen.smaa, static_cast<std::uint32_t>(samples),
                                                               scene_options_.upscaler);
    const bool smaa_targets_changed = (smaa != SmaaPreset::Off) != (smaa_preset_ != SmaaPreset::Off);
    if (smaa != SmaaPreset::Off && smaa != smaa_pipelines_preset_) {
        if (!wait_idle("wait idle (smaa)")) return;
        create_smaa(smaa, shader_dir);
    }
    smaa_preset_ = smaa;
    // Not on a GPU with tile memory (Metal): the shaders there are builds of their own (post_shader, the zone's tile
    // builds), and the passes would each store and load the whole screen.
    const bool steady = !caps_.tile_memory &&
                        far_steady_wanted(scene_options_.modern_lighting, scene_options_.far_steady, smaa) &&
                        create_far_steady(shader_dir);
    const bool far_steady_changed = steady != far_steady_;
    far_steady_ = steady;
    if (frame_gen_changed) {
        // The pending swapchain recreation also builds the targets, including any new resolve mode.
        scene_samples_ = samples;
    } else if (samples != scene_samples_ || rescaled || upscaler_changed || fast_changed || targets_changed ||
               smaa_targets_changed || far_steady_changed) {
#ifdef HAILSTONE_METAL_MODULE
        // Ordinary Metal command buffers retain their encoded resources, and all targets
        // use tracked hazards on the same queue. Only a pure input-size change qualifies.
        // An exact-size pair avoids sampling unused borders in AO, bloom and temporal prep.
        const auto area = scene_area().extent;
        if (rescaled && !upscaler_changed && !targets_changed && !smaa_targets_changed && !resize_pending_ &&
            samples == scene_samples_ && samples == VK_SAMPLE_COUNT_1_BIT && !scene_options_.frame_gen &&
            area.width == view_extent_.width && area.height == view_extent_.height &&
            scene_options_.upscaler == Upscaler::External && provider_ && provider_->name() == "metalfx" &&
            !core::env("METAL_NO_TARGET_CACHE")) {
            scale_targets_.reserve(scale_targets_.size() + 48);
            recycling_targets_ = true;
            try {
                destroy_scene_targets();
                create_scene_targets();
            } catch (...) {
                recycling_targets_ = false;
                discard_scale_targets(scale_targets_.size());
                throw;
            }
            recycling_targets_ = false;
            // Retain at most one alternate set, dropping the oldest images first.
            auto budget = metal::scale_budget(device_);
            std::size_t drop = scale_targets_.size();
            while (drop && scale_targets_.size() - drop < 32) {
                const auto bytes = metal::target_bytes(scale_targets_[drop - 1].image);
                if (bytes > budget) break;
                budget -= bytes;
                --drop;
            }
            discard_scale_targets(drop);
        } else
#endif
        {
            if (!wait_idle("wait idle (scene options)")) return;
            destroy_scene_targets();
            scene_samples_ = samples;
            create_scene_targets();
        }
    }
    const char* const shadow_note = sun_shadow_needed_ ? "" : " (not needed now)";
    log::info("scene: {}x MSAA, upscaler {}{}, render scale {:.2f} ({}x{}), tonemap {}, exposure {:+.2f} EV, "
              "shadows {}{}, light shadows {} x {}, grade {:+.2f} / {:.2f} / {:.2f}, SMAA {}{}",
              static_cast<int>(scene_samples_), upscaler_name(scene_options_.upscaler),
              scene_options_.frame_gen ? " + frame generation" : "",
              std::clamp(options.render_scale, kMinRenderScale, 1.0f), scene_extent_.width,
              scene_extent_.height, static_cast<int>(options.tonemap), options.exposure,
              shadows_enabled() ? shadow_size_ : 0u, shadow_note, point_slots_, point_slots_ ? point_size_ : 0u,
              options.brightness, options.contrast, options.gamma, smaa_preset_name(smaa_preset_),
              far_steady_ ? ", calm distance" : "");
}

void VkContext::create_post_pipeline(const std::filesystem::path& shader_dir) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_NEAREST;
    si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check_created(vkCreateSampler(device_, &si, nullptr, &post_sampler_), post_sampler_, "vkCreateSampler (post)");
    si.magFilter = VK_FILTER_LINEAR; // the scene, for the distance blur's taps
    si.minFilter = VK_FILTER_LINEAR;
    check_created(vkCreateSampler(device_, &si, nullptr, &post_linear_sampler_), post_linear_sampler_, "vkCreateSampler (post, linear)");

    // The post set: 0 the scene, 1 the AO (packed, kAoFormat), 2 the depth, 3 the bloom, 4 the object motion and 5
    // the reactive mask (temporal_prep.frag's; float_stand_in_ where they are not made); the AO set: 0 the depth; the
    // bloom sets (the AO's layout): 0 the level read; then FSR 1's two (the AO's layout): EASU's source, RCAS's; then
    // the temporal upscaler's four (the post set's layout): the two resolve sets, the two post sets; then FSR 3.1's
    // post set. Binding 6 of the post set's layout is the sun shafts; their own set (shafts_set_, the AO's
    // layout) holds the sky cover. Binding 7 is the zone's fog, for post_fused.frag.
    VkDescriptorSetLayoutBinding b[kPostBindings];
    for (std::uint32_t i = 0; i < kPostBindings; ++i)
        b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = kPostBindings;
    li.pBindings = b;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &post_set_layout_), post_set_layout_, "vkCreateDescriptorSetLayout (post)");
    li.bindingCount = 1;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &ao_set_layout_), ao_set_layout_, "vkCreateDescriptorSetLayout (AO)");
    // The AO pass's own set (ao_pass_set_): the depth, the depth mips and the shade under characters.
    constexpr std::uint32_t kAoPassBindings = 3;
    li.bindingCount = kAoPassBindings;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &ao_pass_set_layout_), ao_pass_set_layout_,
                  "vkCreateDescriptorSetLayout (AO pass)");
    constexpr std::uint32_t kSets = 2 + kBloomLevels + 1 + 2 + 4 + 1;
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6 * kPostBindings + 1 + kBloomLevels + 1 + 2};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    const bool cache_hud = screenshot_format_supported(swapchain_format_); // 8-bit RGB and 8-bit alpha
    const std::uint32_t hud_sets = cache_hud ? 1u : 0u;
    pi.maxSets = kSets + hud_sets + 2; // the AO pass's set and the sun shafts'
    size.descriptorCount += hud_sets + kAoPassBindings + 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &post_pool_), post_pool_, "vkCreateDescriptorPool (post)");
    std::array<VkDescriptorSetLayout, kSets> layouts;
    layouts.fill(ao_set_layout_);
    layouts[0] = post_set_layout_;
    for (std::uint32_t i = kSets - 5; i < kSets; ++i) layouts[i] = post_set_layout_;
    std::array<VkDescriptorSet, kSets> sets;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = post_pool_;
    ai.descriptorSetCount = kSets;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(device_, &ai, sets.data()), "vkAllocateDescriptorSets (post)");
    post_set_ = sets[0];
    ao_set_ = sets[1];
    std::copy(sets.begin() + 2, sets.begin() + 2 + bloom_sets_.size(), bloom_sets_.begin());
    easu_set_ = sets[kSets - 7];
    rcas_set_ = sets[kSets - 6];
    resolve_sets_ = {sets[kSets - 5], sets[kSets - 4]};
    post_taa_sets_ = {sets[kSets - 3], sets[kSets - 2]};
    post_fsr3_set_ = sets[kSets - 1];
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &ao_pass_set_layout_;
    vk_check(vkAllocateDescriptorSets(device_, &ai, &ao_pass_set_), "vkAllocateDescriptorSets (AO pass)");
    ai.pSetLayouts = &ao_set_layout_;
    vk_check(vkAllocateDescriptorSets(device_, &ai, &shafts_set_), "vkAllocateDescriptorSets (sun shafts)");
    if (cache_hud) {
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &ao_set_layout_;
        vk_check(vkAllocateDescriptorSets(device_, &ai, &hud_cache_set_), "vkAllocateDescriptorSets (HUD)");
    }
    write_post_descriptors();

    VkPushConstantRange pc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostPush)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &post_set_layout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &post_layout_), post_layout_, "vkCreatePipelineLayout (post)");
    VkPushConstantRange apc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(AoPush)};
    pli.pSetLayouts = &ao_pass_set_layout_;
    pli.pPushConstantRanges = &apc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &ao_layout_), ao_layout_, "vkCreatePipelineLayout (AO)");
    // The depth mips: the depth (ao_set_), and the view depth terms.
    VkPushConstantRange mpc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(glm::vec4)};
    pli.pSetLayouts = &ao_set_layout_;
    pli.pPushConstantRanges = &mpc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &ao_mips_layout_), ao_mips_layout_,
                  "vkCreatePipelineLayout (AO depth mips)");
    VkPushConstantRange bpc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BloomPush)};
    pli.pPushConstantRanges = &bpc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &bloom_layout_), bloom_layout_, "vkCreatePipelineLayout (bloom)");
    VkPushConstantRange upc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UpscalePush)};
    pli.pPushConstantRanges = &upc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &upscale_layout_), upscale_layout_, "vkCreatePipelineLayout (FSR)");
    pli.pSetLayouts = &post_set_layout_;
    VkPushConstantRange ppc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PrepPush)};
    pli.pPushConstantRanges = &ppc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &prep_layout_), prep_layout_, "vkCreatePipelineLayout (TAA prep)");
    VkPushConstantRange rpc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ResolvePush)};
    pli.pPushConstantRanges = &rpc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &resolve_layout_), resolve_layout_, "vkCreatePipelineLayout (TAA resolve)");

    const PipelineShader vs(device_, shader_dir / "post.vert.spv");
    const PipelineShader fs(device_, shader_dir / post_shader());
    const PipelineShader ao(device_, shader_dir / "ao.frag.spv");
    post_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, post_layout_, vs, fs, swapchain_format_);
    ao_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, ao_layout_, vs, ao, kAoFormat);
    // Optional, as an install may keep older shaders: without it every AO sample reads the full-size depth.
    const std::filesystem::path mips_shader = shader_dir / "ao_depth_mips.frag.spv";
    std::error_code missing;
    if (std::filesystem::exists(mips_shader, missing)) {
        const PipelineShader mips(device_, mips_shader);
        ao_mips_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, ao_mips_layout_, vs, mips, kAoDepthFormat);
    } else {
        log::warn("ambient occlusion: no {}; every sample reads the full-size depth", path_utf8(mips_shader));
    }
    const PipelineShader cover(device_, shader_dir / "sky_cover.frag.spv");
    const PipelineShader march(device_, shader_dir / "sun_shafts.frag.spv");
    sky_cover_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, ao_mips_layout_, vs, cover, VK_FORMAT_R8_UNORM);
    sun_shafts_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, ao_mips_layout_, vs, march,
                                               VK_FORMAT_R16_SFLOAT);
    const PipelineShader down(device_, shader_dir / "bloom_down.frag.spv");
    const PipelineShader up(device_, shader_dir / "bloom_up.frag.spv");
    bloom_down_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, bloom_layout_, vs, down, kSceneFormat);
    bloom_up_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, bloom_layout_, vs, up, kSceneFormat, true);
    if (caps_.tile_memory) bloom_compute_ = std::make_unique<BloomCompute>(device_, pipeline_cache_, shader_dir);
    post_upscale_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, post_layout_, vs, fs, kUpscaleFormat);
    const PipelineShader easu(device_, shader_dir / "fsr_easu.frag.spv");
    const PipelineShader rcas(device_, shader_dir / "fsr_rcas.frag.spv");
    easu_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, upscale_layout_, vs, easu, kUpscaleFormat);
    rcas_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, upscale_layout_, vs, rcas, swapchain_format_);
    const PipelineShader bilinear(device_, shader_dir / "upscale_bilinear.frag.spv");
    upscale_bilinear_pipeline_ =
        fullscreen_pipeline(device_, pipeline_cache_, upscale_layout_, vs, bilinear, swapchain_format_);
    fast_rcas_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, upscale_layout_, vs, rcas, kUpscaleFormat);
    const PipelineShader prep(device_, shader_dir / "temporal_prep.frag.spv");
    const PipelineShader resolve(device_, shader_dir / "taa_resolve.frag.spv");
    const VkFormat prep_formats[2] = {kSceneFormat, kMotionFormat};
    prep_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, prep_layout_, vs, prep, prep_formats);
#ifdef HAILSTONE_METAL_MODULE
    if (provider_ && provider_->name() == "metalfx") {
        const VkFormat compact_formats[2] = {kSceneFormat, VK_FORMAT_R16G16_SFLOAT};
        compact_prep_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, prep_layout_, vs, prep, compact_formats);
    }
#endif
    resolve_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, resolve_layout_, vs, resolve, kSceneFormat);
    ground_shade_ = std::make_unique<GroundShadeRenderer>(device_, allocator_, pipeline_cache_, ao_set_layout_, shader_dir);
    if (cache_hud) {
        VkPipelineLayoutCreateInfo hud_layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        hud_layout.setLayoutCount = 1;
        hud_layout.pSetLayouts = &ao_set_layout_;
        check_created(vkCreatePipelineLayout(device_, &hud_layout, nullptr, &hud_cache_layout_), hud_cache_layout_,
                 "vkCreatePipelineLayout (HUD)");
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = 0xf;
        const PipelineShader hud(device_, shader_dir / "hud_cache.frag.spv");
        hud_cache_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, hud_cache_layout_, vs, hud,
                                                  std::span<const VkFormat>(&swapchain_format_, 1), false, &blend);
        hud_cache_format_ = swapchain_format_;
    }

    // The zone's fog: two samplers (the depth, the field), a set per field from a pool of its own.
    VkDescriptorSetLayoutBinding fb[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo fli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    fli.bindingCount = 2;
    fli.pBindings = fb;
    check_created(vkCreateDescriptorSetLayout(device_, &fli, nullptr, &zone_fog_set_layout_), zone_fog_set_layout_,
             "vkCreateDescriptorSetLayout (zone fog)");
    // A field's set is retired with it while the next one is in use: a few at once; and the upsample's set.
    constexpr std::uint32_t kFogSets = 5;
    VkDescriptorPoolSize fsize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kFogSets};
    VkDescriptorPoolCreateInfo fpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    fpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    fpi.maxSets = kFogSets;
    fpi.poolSizeCount = 1;
    fpi.pPoolSizes = &fsize;
    check_created(vkCreateDescriptorPool(device_, &fpi, nullptr, &zone_fog_pool_), zone_fog_pool_, "vkCreateDescriptorPool (zone fog)");
    VkPushConstantRange fpc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ZoneFogPush)};
    VkPipelineLayoutCreateInfo fpli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    fpli.setLayoutCount = 1;
    fpli.pSetLayouts = &zone_fog_set_layout_;
    fpli.pushConstantRangeCount = 1;
    fpli.pPushConstantRanges = &fpc;
    check_created(vkCreatePipelineLayout(device_, &fpli, nullptr, &zone_fog_layout_), zone_fog_layout_, "vkCreatePipelineLayout (zone fog)");
    VkPushConstantRange fog_up_pc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(glm::vec4)};
    fpli.pPushConstantRanges = &fog_up_pc;
    check_created(vkCreatePipelineLayout(device_, &fpli, nullptr, &zone_fog_up_layout_), zone_fog_up_layout_,
             "vkCreatePipelineLayout (zone fog upsample)");
    VkDescriptorSetAllocateInfo uai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    uai.descriptorPool = zone_fog_pool_;
    uai.descriptorSetCount = 1;
    uai.pSetLayouts = &zone_fog_set_layout_;
    vk_check(vkAllocateDescriptorSets(device_, &uai, &zone_fog_up_set_), "vkAllocateDescriptorSets (zone fog upsample)");
    write_post_descriptors(); // the call above ran before this set was made
    // Over the scene: rgb the fog's light + the scene x what shows through (the shader's alpha); the fog's cover
    // lowers the alpha, the share of a pixel the AO may darken.
    VkPipelineColorBlendAttachmentState over{};
    over.blendEnable = VK_TRUE;
    over.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    over.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    over.colorBlendOp = VK_BLEND_OP_ADD;
    over.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    over.dstAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    over.alphaBlendOp = VK_BLEND_OP_ADD;
    over.colorWriteMask = 0xf;
    const PipelineShader fvs(device_, shader_dir / "post.vert.spv");
    const PipelineShader fog(device_, shader_dir / "zone_fog.frag.spv");
    const PipelineShader fog_up(device_, shader_dir / "zone_fog_up.frag.spv");
    // The march writes fog_half_ as it is; the upsample blends over the scene.
    zone_fog_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, zone_fog_layout_, fvs, fog,
                                             std::span<const VkFormat>(&kSceneFormat, 1));
    zone_fog_up_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, zone_fog_up_layout_, fvs, fog_up,
                                                std::span<const VkFormat>(&kSceneFormat, 1), false, &over);
}

void VkContext::write_post_descriptors() {
    if (!post_set_) return;
    const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    struct Write { VkDescriptorSet set; std::uint32_t binding; VkDescriptorImageInfo image; };
    std::vector<Write> writes = {
        {post_set_, 0, {post_linear_sampler_, scene_resolved_.view, kRead}},
        {post_set_, 1, {post_sampler_, ao_.view, kRead}},
        {post_set_, 2, {post_sampler_, depth.view, kRead}},
        {post_set_, 3, {post_linear_sampler_, bloom_[0].view, kRead}},
        {ao_set_, 0, {post_sampler_, depth.view, kRead}},
        {ao_pass_set_, 0, {post_sampler_, depth.view, kRead}},
        {ao_pass_set_, 1, {post_sampler_, ao_depth_.view, kRead}},
        {ao_pass_set_, 2, {post_sampler_, ao_ground_.view, kRead}},
        {bloom_sets_[0], 0, {post_linear_sampler_, scene_resolved_.view, kRead}},
    };
    writes.push_back({shafts_set_, 0, {post_linear_sampler_, sky_cover_.view, kRead}});
    for (std::uint32_t i = 0; i < kBloomLevels; ++i)
        writes.push_back({bloom_sets_[i + 1], 0, {post_linear_sampler_, bloom_[i].view, kRead}});
    if (zone_fog_set_) writes.push_back({zone_fog_set_, 0, {post_sampler_, depth.view, kRead}});
    if (zone_fog_up_set_ && fog_half_.view) {
        writes.push_back({zone_fog_up_set_, 0, {post_sampler_, depth.view, kRead}});
        writes.push_back({zone_fog_up_set_, 1, {post_sampler_, fog_half_.view, kRead}});
    }
    // Every set of the post set's layout: the object motion and the reactive mask (a float stand-in without them:
    // the AO image is an integer one).
    const VkImageView object_motion = object_motion_.view ? object_motion_.view : float_stand_in_.view;
    const VkImageView reactive = reactive_.view ? reactive_.view : float_stand_in_.view;
    for (VkDescriptorSet set :
         {post_set_, resolve_sets_[0], resolve_sets_[1], post_taa_sets_[0], post_taa_sets_[1], post_fsr3_set_}) {
        writes.push_back({set, 4, {post_sampler_, object_motion, kRead}});
        writes.push_back({set, 5, {post_sampler_, reactive, kRead}});
        writes.push_back({set, 6, {post_linear_sampler_, shafts_image_.view, kRead}});
        writes.push_back({set, 7, {post_sampler_, fog_half_.view, kRead}});
    }
    // FSR 1's and the sharpening's, while their images exist.
    if (upscale_source_.view) writes.push_back({easu_set_, 0, {post_linear_sampler_, upscale_source_.view, kRead}});
    if (upscaled_.view) writes.push_back({rcas_set_, 0, {post_linear_sampler_, upscaled_.view, kRead}});
    // The temporal upscaler's, under it: resolve set i writes history i and reads the other.
    if (lit_.view && history_[0].view)
        for (std::uint32_t i = 0; i < 2; ++i) {
            writes.push_back({resolve_sets_[i], 0, {post_linear_sampler_, lit_.view, kRead}});
            writes.push_back({resolve_sets_[i], 1, {post_sampler_, motion_.view, kRead}});
            writes.push_back({resolve_sets_[i], 2, {post_sampler_, depth.view, kRead}});
            writes.push_back({resolve_sets_[i], 3, {post_linear_sampler_, history_[i ^ 1].view, kRead}});
            writes.push_back({post_taa_sets_[i], 0, {post_linear_sampler_, history_[i].view, kRead}});
            writes.push_back({post_taa_sets_[i], 1, {post_sampler_, ao_.view, kRead}});
            writes.push_back({post_taa_sets_[i], 2, {post_sampler_, depth.view, kRead}});
            writes.push_back({post_taa_sets_[i], 3, {post_linear_sampler_, bloom_[0].view, kRead}});
        }
    // FSR 3.1's output in the scene's place, under it.
    if (fsr3_output_.view) {
        writes.push_back({post_fsr3_set_, 0, {post_linear_sampler_, fsr3_output_.view, kRead}});
        writes.push_back({post_fsr3_set_, 1, {post_sampler_, ao_.view, kRead}});
        writes.push_back({post_fsr3_set_, 2, {post_sampler_, depth.view, kRead}});
        writes.push_back({post_fsr3_set_, 3, {post_linear_sampler_, bloom_[0].view, kRead}});
    }
    // The calm distance's: pass set i writes picture i and reads the other; post set i reads picture i.
    if (far_history_[0].view && far_history_sets_[0])
        for (std::uint32_t i = 0; i < 2; ++i) {
            const VkImageView other = far_history_[i ^ 1].view;
            const VkDescriptorSet pass = far_history_sets_[i];
            writes.push_back({pass, 0, {post_sampler_, scene_resolved_.view, kRead}});
            writes.push_back({pass, 1, {post_sampler_, ao_.view, kRead}});
            writes.push_back({pass, 2, {post_sampler_, depth.view, kRead}});
            writes.push_back({pass, 3, {post_linear_sampler_, other, kRead}});
            writes.push_back({pass, 4, {post_sampler_, other, kRead}});
            writes.push_back({pass, 5, {post_linear_sampler_, fog_half_.view, kRead}});
            const VkDescriptorSet skip = far_skip_sets_[i];
            writes.push_back({skip, 0, {post_sampler_, scene_resolved_.view, kRead}});
            writes.push_back({skip, 1, {post_sampler_, ao_.view, kRead}});
            writes.push_back({skip, 2, {post_sampler_, depth.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL}});
            writes.push_back({skip, 3, {post_linear_sampler_, other, kRead}});
            writes.push_back({skip, 4, {post_sampler_, other, kRead}});
            writes.push_back({skip, 5, {post_linear_sampler_, fog_half_.view, kRead}});
            const VkDescriptorSet post = far_post_sets_[i];
            writes.push_back({post, 0, {post_linear_sampler_, scene_resolved_.view, kRead}});
            writes.push_back({post, 1, {post_sampler_, ao_.view, kRead}});
            writes.push_back({post, 2, {post_sampler_, depth.view, kRead}});
            writes.push_back({post, 3, {post_linear_sampler_, bloom_[0].view, kRead}});
            writes.push_back({post, 4, {post_linear_sampler_, far_history_[i].view, kRead}});
            writes.push_back({post, 5, {post_linear_sampler_, fog_half_.view, kRead}});
            writes.push_back({post, 6, {post_linear_sampler_, shafts_image_.view, kRead}});
        }
    std::vector<VkWriteDescriptorSet> w(writes.size());
    for (std::size_t i = 0; i < w.size(); ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = writes[i].set;
        w[i].dstBinding = writes[i].binding;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &writes[i].image;
    }
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(w.size()), w.data(), 0, nullptr);
    if (bloom_compute_) {
        BloomCompute::Levels levels;
        for (std::uint32_t i = 0; i < kBloomLevels; ++i) levels[i] = {bloom_[i].image, bloom_[i].view, bloom_extent_[i]};
        bloom_compute_->set_images(post_linear_sampler_, scene_resolved_.view, fog_half_.view, levels);
    }
}

const char* VkContext::post_shader() const { return caps_.tile_memory ? "post_fused.frag.spv" : "post.frag.spv"; }

void VkContext::set_zone_fog_field(const ZoneFogField& field) {
    // The old field and its set go once the frames that may draw with them are done.
    if (zone_fog_set_ || zone_fog_texture_.image) {
        retire([this, set = zone_fog_set_, texture = std::move(zone_fog_texture_)]() mutable {
            if (set) vkFreeDescriptorSets(device_, zone_fog_pool_, 1, &set);
            texture.destroy(device_, allocator_);
        });
        zone_fog_set_ = VK_NULL_HANDLE;
        zone_fog_texture_ = {};
    }
    zone_fog_shape_ = zone_fog_shape(field); // empty for an invalid field
    if (!field.valid() || !zone_fog_pool_) return;
    assets::Image image;
    image.width = static_cast<std::uint32_t>(field.nx);
    image.height = static_cast<std::uint32_t>(field.ny);
    std::vector<std::byte> texels(field.texels.size() * 4);
    for (std::size_t i = 0; i < field.texels.size(); ++i)
        for (std::size_t c = 0; c < 4; ++c) texels[i * 4 + c] = static_cast<std::byte>((field.texels[i] >> (8 * c)) & 0xffu);
    image.mips.push_back(std::move(texels));
    UploadBatch batch(*this);
    zone_fog_texture_ = batch.texture(image, TextureUse::Data);
    batch.submit();
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = zone_fog_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &zone_fog_set_layout_;
    if (vkAllocateDescriptorSets(device_, &ai, &zone_fog_set_) != VK_SUCCESS) {
        log::warn("the zone's fog: no descriptor set left; it is not drawn");
        zone_fog_set_ = VK_NULL_HANDLE;
        return;
    }
    const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
    const VkDescriptorImageInfo images[2] = {
        {post_sampler_, depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {post_linear_sampler_, zone_fog_texture_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet w[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = zone_fog_set_;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
}

float VkContext::draw_zone_fog(const FrameInfo& frame, const AoView& view, float depth_x, float depth_y, bool fused,
                               bool keep_alpha) {
    const ZoneFogPushes pushes = zone_fog_pushes(zone_fog_shape_, *zone_fog_view_, {view.tan_half_x, view.tan_half_y},
                                                 {depth_x, depth_y}, view.far_plane);
    zone_fog_clear_ = pushes.over.z;
    VkCommandBuffer cmd = frame.cmd;
    gpu_pass(frame, "zone fog (half size)");
    // The march, at half the scene's size: every texel written (the last frame's upsample read it).
    image_barrier(cmd, fog_half_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    auto begin = [&](VkImageView target_view, VkAttachmentLoadOp load, VkExtent2D extent) {
        VkRenderingAttachmentInfo target{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        target.imageView = target_view;
        target.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        target.loadOp = load;
        target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, extent};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &target;
        vkCmdBeginRendering(cmd, &ri);
        VkViewport vp{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    };
    begin(fog_half_.view, VK_ATTACHMENT_LOAD_OP_DONT_CARE, fog_half_extent_);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, zone_fog_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, zone_fog_layout_, 0, 1, &zone_fog_set_, 0, nullptr);
    vkCmdPushConstants(cmd, zone_fog_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pushes.march), &pushes.march);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    gpu_mark(frame, "zone fog (half size)");
    image_barrier(cmd, fog_half_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      (fused ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VkPipelineStageFlags2{0}),
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    if (fused) return pushes.over.z;
    gpu_pass(frame, "zone fog (over the scene)");

    // Over the scene: the resolve (or the scene's own drawing) wrote its colour; the upsample blends over it.
    image_barrier(cmd, scene_resolved_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    begin(scene_resolved_.view, VK_ATTACHMENT_LOAD_OP_LOAD, frame.extent);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      keep_alpha ? zone_fog_up_steady_pipeline_ : zone_fog_up_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, zone_fog_up_layout_, 0, 1, &zone_fog_up_set_, 0,
                            nullptr);
    vkCmdPushConstants(cmd, zone_fog_up_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pushes.over), &pushes.over);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    gpu_mark(frame, "zone fog (over the scene)");
    return pushes.over.z;
}

void VkContext::destroy_post_pipeline() {
    destroy_far_steady();
    if (zone_fog_pipeline_) vkDestroyPipeline(device_, zone_fog_pipeline_, nullptr);
    if (zone_fog_layout_) vkDestroyPipelineLayout(device_, zone_fog_layout_, nullptr);
    if (zone_fog_up_pipeline_) vkDestroyPipeline(device_, zone_fog_up_pipeline_, nullptr);
    if (zone_fog_up_layout_) vkDestroyPipelineLayout(device_, zone_fog_up_layout_, nullptr);
    zone_fog_up_pipeline_ = VK_NULL_HANDLE;
    zone_fog_up_layout_ = VK_NULL_HANDLE;
    zone_fog_up_set_ = VK_NULL_HANDLE; // freed with the pool
    if (zone_fog_pool_) vkDestroyDescriptorPool(device_, zone_fog_pool_, nullptr); // its sets with it
    if (zone_fog_set_layout_) vkDestroyDescriptorSetLayout(device_, zone_fog_set_layout_, nullptr);
    zone_fog_texture_.destroy(device_, allocator_);
    zone_fog_texture_ = {};
    zone_fog_pipeline_ = VK_NULL_HANDLE;
    zone_fog_layout_ = VK_NULL_HANDLE;
    zone_fog_pool_ = VK_NULL_HANDLE;
    zone_fog_set_layout_ = VK_NULL_HANDLE;
    zone_fog_set_ = VK_NULL_HANDLE;
    if (post_pipeline_) vkDestroyPipeline(device_, post_pipeline_, nullptr);
    if (post_layout_) vkDestroyPipelineLayout(device_, post_layout_, nullptr);
    if (ao_pipeline_) vkDestroyPipeline(device_, ao_pipeline_, nullptr);
    if (ao_layout_) vkDestroyPipelineLayout(device_, ao_layout_, nullptr);
    ground_shade_.reset();
    if (ao_mips_pipeline_) vkDestroyPipeline(device_, ao_mips_pipeline_, nullptr);
    if (ao_mips_layout_) vkDestroyPipelineLayout(device_, ao_mips_layout_, nullptr);
    ao_mips_pipeline_ = VK_NULL_HANDLE;
    ao_mips_layout_ = VK_NULL_HANDLE;
    if (hud_cache_pipeline_) vkDestroyPipeline(device_, hud_cache_pipeline_, nullptr);
    if (hud_cache_layout_) vkDestroyPipelineLayout(device_, hud_cache_layout_, nullptr);
    hud_cache_pipeline_ = VK_NULL_HANDLE;
    hud_cache_layout_ = VK_NULL_HANDLE;
    hud_cache_set_ = VK_NULL_HANDLE;
    hud_cache_format_ = VK_FORMAT_UNDEFINED;
    if (sky_cover_pipeline_) vkDestroyPipeline(device_, sky_cover_pipeline_, nullptr);
    if (sun_shafts_pipeline_) vkDestroyPipeline(device_, sun_shafts_pipeline_, nullptr);
    sky_cover_pipeline_ = sun_shafts_pipeline_ = VK_NULL_HANDLE;
    shafts_set_ = VK_NULL_HANDLE; // freed with the pool
    if (bloom_down_pipeline_) vkDestroyPipeline(device_, bloom_down_pipeline_, nullptr);
    if (bloom_up_pipeline_) vkDestroyPipeline(device_, bloom_up_pipeline_, nullptr);
    bloom_compute_.reset();
    if (bloom_layout_) vkDestroyPipelineLayout(device_, bloom_layout_, nullptr);
    bloom_down_pipeline_ = bloom_up_pipeline_ = VK_NULL_HANDLE;
    if (post_upscale_pipeline_) vkDestroyPipeline(device_, post_upscale_pipeline_, nullptr);
    if (easu_pipeline_) vkDestroyPipeline(device_, easu_pipeline_, nullptr);
    if (rcas_pipeline_) vkDestroyPipeline(device_, rcas_pipeline_, nullptr);
    if (upscale_bilinear_pipeline_) vkDestroyPipeline(device_, upscale_bilinear_pipeline_, nullptr);
    if (fast_rcas_pipeline_) vkDestroyPipeline(device_, fast_rcas_pipeline_, nullptr);
    post_upscale_pipeline_ = easu_pipeline_ = rcas_pipeline_ = upscale_bilinear_pipeline_ = fast_rcas_pipeline_ =
        VK_NULL_HANDLE;
    if (upscale_layout_) vkDestroyPipelineLayout(device_, upscale_layout_, nullptr);
    upscale_layout_ = VK_NULL_HANDLE;
    easu_set_ = rcas_set_ = VK_NULL_HANDLE;
    if (compact_prep_pipeline_) vkDestroyPipeline(device_, compact_prep_pipeline_, nullptr);
    compact_prep_pipeline_ = VK_NULL_HANDLE;
    if (prep_pipeline_) vkDestroyPipeline(device_, prep_pipeline_, nullptr);
    if (resolve_pipeline_) vkDestroyPipeline(device_, resolve_pipeline_, nullptr);
    if (prep_layout_) vkDestroyPipelineLayout(device_, prep_layout_, nullptr);
    if (resolve_layout_) vkDestroyPipelineLayout(device_, resolve_layout_, nullptr);
    prep_pipeline_ = resolve_pipeline_ = VK_NULL_HANDLE;
    prep_layout_ = resolve_layout_ = VK_NULL_HANDLE;
    resolve_sets_ = {};
    post_taa_sets_ = {};
    post_fsr3_set_ = VK_NULL_HANDLE;
    bloom_layout_ = VK_NULL_HANDLE;
    bloom_sets_ = {};
    if (ao_set_layout_) vkDestroyDescriptorSetLayout(device_, ao_set_layout_, nullptr);
    if (ao_pass_set_layout_) vkDestroyDescriptorSetLayout(device_, ao_pass_set_layout_, nullptr);
    ao_pipeline_ = VK_NULL_HANDLE;
    ao_layout_ = VK_NULL_HANDLE;
    ao_set_layout_ = VK_NULL_HANDLE;
    ao_set_ = VK_NULL_HANDLE;
    ao_pass_set_layout_ = VK_NULL_HANDLE;
    ao_pass_set_ = VK_NULL_HANDLE; // freed with the pool
    if (post_pool_) vkDestroyDescriptorPool(device_, post_pool_, nullptr);
    if (post_set_layout_) vkDestroyDescriptorSetLayout(device_, post_set_layout_, nullptr);
    if (post_sampler_) vkDestroySampler(device_, post_sampler_, nullptr);
    if (post_linear_sampler_) vkDestroySampler(device_, post_linear_sampler_, nullptr);
    post_linear_sampler_ = VK_NULL_HANDLE;
    post_pipeline_ = VK_NULL_HANDLE;
    post_layout_ = VK_NULL_HANDLE;
    post_pool_ = VK_NULL_HANDLE;
    post_set_ = VK_NULL_HANDLE;
    post_set_layout_ = VK_NULL_HANDLE;
    post_sampler_ = VK_NULL_HANDLE;
}

bool VkContext::create_far_steady(const std::filesystem::path& shader_dir) try {
    if (far_steady_failed_) return false;
    if (far_history_pipeline_) return true;
    // All four before any is used: the zone takes its two where far_steady() says so.
    for (const char* name :
         {"far_history.frag.spv", "steady_post.frag.spv", "steady_zone.vert.spv", "steady_zone.frag.spv"}) {
        std::error_code error;
        if (!std::filesystem::exists(shader_dir / name, error))
            throw std::runtime_error("no " + path_utf8(shader_dir / name));
    }
    std::array<VkDescriptorSetLayoutBinding, kFarBindings> b{};
    for (std::uint32_t i = 0; i < kFarBindings; ++i)
        b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = kFarBindings;
    li.pBindings = b.data();
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &far_set_layout_), far_set_layout_,
                  "vkCreateDescriptorSetLayout (far history)");
    // Two sets for the pass, two of the same layout with the depth read-only for the skipped pass, two of the post
    // set's layout for the post pass.
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * (2 * kFarBindings + kPostBindings)};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 6;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &far_pool_), far_pool_,
                  "vkCreateDescriptorPool (far history)");
    const std::array<VkDescriptorSetLayout, 6> layouts{far_set_layout_, far_set_layout_,       post_set_layout_,
                                                       post_set_layout_, far_set_layout_, far_set_layout_};
    std::array<VkDescriptorSet, 6> sets{};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = far_pool_;
    ai.descriptorSetCount = static_cast<std::uint32_t>(sets.size());
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(device_, &ai, sets.data()), "vkAllocateDescriptorSets (far history)");
    far_history_sets_ = {sets[0], sets[1]};
    far_post_sets_ = {sets[2], sets[3]};
    far_skip_sets_ = {sets[4], sets[5]};
    VkPushConstantRange pc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FarHistoryPush)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &far_set_layout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &far_layout_), far_layout_,
                  "vkCreatePipelineLayout (far history)");
    const PipelineShader vs(device_, shader_dir / "post.vert.spv");
    const PipelineShader history(device_, shader_dir / "far_history.frag.spv");
    const PipelineShader post(device_, shader_dir / "steady_post.frag.spv");
    const PipelineShader fog_up(device_, shader_dir / "zone_fog_up.frag.spv");
    far_history_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, far_layout_, vs, history, kSceneFormat);
    // The history pass's depth test: a pixel nearer than the threshold fails and stays cleared.
    VkPipelineDepthStencilStateCreateInfo far_skip_depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    far_skip_depth.depthTestEnable = VK_TRUE;
    far_skip_depth.depthWriteEnable = VK_FALSE;
    far_skip_depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
    far_skip_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, far_layout_, vs, history, kSceneFormat, false,
                                             &far_skip_depth, depth_format_);
    post_steady_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, post_layout_, vs, post, kSmaaColorFormat);
    // The edge fog's upsample again, blending the colour alone: the alpha keeps the marks.
    VkPipelineColorBlendAttachmentState over{};
    over.blendEnable = VK_TRUE;
    over.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    over.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    over.colorBlendOp = VK_BLEND_OP_ADD;
    over.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    zone_fog_up_steady_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, zone_fog_up_layout_, vs, fog_up,
                                                       std::span<const VkFormat>(&kSceneFormat, 1), false, &over);
    return true;
} catch (const DeviceLost&) {
    destroy_far_steady();
    throw;
} catch (const std::exception& e) {
    destroy_far_steady(); // what was made before the step that failed
    drop_far_steady(e.what());
    return false;
}

void VkContext::destroy_far_steady() {
    for (VkPipeline* p :
         {&far_history_pipeline_, &far_skip_pipeline_, &post_steady_pipeline_, &zone_fog_up_steady_pipeline_}) {
        if (*p) vkDestroyPipeline(device_, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (far_layout_) vkDestroyPipelineLayout(device_, far_layout_, nullptr);
    if (far_pool_) vkDestroyDescriptorPool(device_, far_pool_, nullptr); // its sets with it
    if (far_set_layout_) vkDestroyDescriptorSetLayout(device_, far_set_layout_, nullptr);
    far_layout_ = VK_NULL_HANDLE;
    far_pool_ = VK_NULL_HANDLE;
    far_set_layout_ = VK_NULL_HANDLE;
    far_history_sets_ = {};
    far_skip_sets_ = {};
    far_post_sets_ = {};
}

void VkContext::create_far_targets() try {
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (Image& h : far_history_) {
        h = create_target(kSceneFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        name_target(h, "far history");
    }
} catch (const DeviceLost&) {
    throw;
} catch (const std::exception& e) {
    destroy_far_targets();
    drop_far_steady(e.what()); // the pipelines stay, unused
}

void VkContext::destroy_far_targets() {
    for (Image& h : far_history_) destroy_target(h);
    reset_far_history(); // new pictures hold nothing
    far_history_index_ = 0;
}

void VkContext::drop_far_steady(const char* why) {
    far_steady_ = false;
    far_steady_failed_ = true;
    log::warn("SMAA goes on without its calm distance: {}", why);
}

VkDescriptorSet VkContext::draw_far_history(const FrameInfo& frame, const glm::mat4& view, const glm::mat4& proj,
                                            const AoView& ao_view, glm::vec2 depth_terms, bool ao, float fog_clear,
                                            bool skip) {
    VkCommandBuffer cmd = frame.cmd;
    const std::uint32_t write = far_history_index_;
    const bool keep = far_history_valid_ && far_history_frame_ + 1 == frames_begun_ &&
                      !camera_cut(far_prev_view_.view, view);
    // The picture read: one never written (or dropped) is only made readable; the pass does not look at it.
    if (!far_history_valid_)
        image_barrier(cmd, far_history_[write ^ 1].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    FarHistoryPush push;
    if (keep) push.reproject = reprojection(far_prev_view_.view, far_prev_view_.proj, view, proj);
    const float corner = 1.0f / std::sqrt(1.0f + ao_view.tan_half_x * ao_view.tan_half_x +
                                          ao_view.tan_half_y * ao_view.tan_half_y);
    push.depth = glm::vec4(depth_terms, ao ? (ao_half_ ? 2.0f : 1.0f) : 0.0f, corner);
    push.params = glm::vec4(keep ? 0.0f : 1.0f, std::exp2(scene_options_.exposure), fog_clear, 0.0f);
    gpu_pass(frame, "far history");
    if (skip) {
        const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
        draw_far_history_skip(cmd, far_history_[write], depth, far_skip_sets_[write], &push, sizeof(push),
                              far_skip_depth(corner, depth_terms));
    } else {
        draw_into(cmd, far_history_[write], scene_extent_, far_history_pipeline_, far_layout_, far_history_sets_[write],
                  &push, sizeof(push));
    }
    gpu_mark(frame, "far history");
    const bool rests = keep && camera_rests(far_prev_view_.view, far_prev_view_.proj, view, proj);
    far_rest_frames_ = rests ? std::min(far_rest_frames_ + 1, kFarRestFrames) : 0;
    far_prev_view_ = {view, proj};
    far_history_frame_ = frames_begun_;
    far_history_valid_ = true;
    far_history_index_ = write ^ 1;
    return far_post_sets_[write];
}

void VkContext::draw_far_history_skip(VkCommandBuffer cmd, const Image& target, const Image& depth, VkDescriptorSet set,
                                      const void* push, std::uint32_t push_size, float depth_value) {
    // The target was the last pass's history, read by shaders: a fresh rendering writes all of it.
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    // The depth is the pass's read-only attachment and its shader's, so its read-only layout.
    image_barrier(cmd, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    VkRenderingAttachmentInfo depth_attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth_attachment.imageView = depth.view;
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{0, 0}, scene_extent_};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &color;
    r.pDepthAttachment = &depth_attachment;
    vkCmdBeginRendering(cmd, &r);
    // post.vert gives z 0; the viewport's depth range is the pass's depth (reverse Z).
    VkViewport vp{0.0f, 0.0f, static_cast<float>(scene_extent_.width), static_cast<float>(scene_extent_.height),
                  depth_value, depth_value};
    VkRect2D scissor{{0, 0}, scene_extent_};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, far_skip_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, far_layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, far_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, push_size, push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    // Readable again by the post pass and the next frame's history read.
    image_barrier(cmd, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    image_barrier(cmd, target.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

// One second: the wait slice for presentation fences, as acquire and resize waits.
constexpr std::uint64_t kWaitSliceNs = 1'000'000'000;

void VkContext::destroy_present_fences(std::vector<PresentFence>& fences) {
    for (auto& f : fences) {
        if (f.pending && f.handle && !f.may_stall) {
            // Final teardown only, after destroy() waited for the device to be idle or lost. Ordinary fences (also
            // replaced older fences) are awaited in full (a simulated loss or surface restart still needs real
            // completion); a lost device ends the wait immediately. Drivers may never signal an OUT_OF_DATE fence
            // (may_stall): that fence is deliberately destroyed without waiting, below, as a documented exception
            // to the Vulkan rule that a fence must not be in use when destroyed, because waiting on the driver bug
            // could hang shutdown.
            int waited_s = 0;
            for (;;) {
                const VkResult r = vkWaitForFences(device_, 1, &f.handle, VK_TRUE, kWaitSliceNs);
                if (r == VK_SUCCESS || r == VK_ERROR_DEVICE_LOST) break;
                if (r == VK_TIMEOUT) {
                    if (++waited_s == 2)
                        log::warn("GPU not responding: presentation fence at teardown has waited {} s; still waiting",
                                  waited_s);
                    continue;
                }
                // A failed allocation is not a completion signal: keep trying, as the old teardown loop did.
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        if (f.handle) vkDestroyFence(device_, f.handle, nullptr);
    }
    fences.clear();
}

bool VkContext::poll_older_fences(std::vector<PresentFence>& fences) {
    bool signalled = true;
    for (auto it = fences.begin(); it != fences.end();) {
        if (!it->pending) {
            ++it;
            continue;
        }
        const VkResult r = vkGetFenceStatus(device_, it->handle);
        if (r == VK_NOT_READY) {
            signalled = false;
            ++it;
            continue;
        }
        vk_check(r, "poll older presentation fence");
        if (it->handle) vkDestroyFence(device_, it->handle, nullptr);
        it = fences.erase(it);
    }
    return signalled;
}

void VkContext::release_retired_swapchain(RetiredSwapchain& old) {
    destroy_present_fences(old.fences);
    destroy_present_fences(old.older_fences);
    for (VkSemaphore s : old.semaphores) vkDestroySemaphore(device_, s, nullptr);
    core::profile::gpu_memory_freed(old.chain);
    if (old.chain) vkDestroySwapchainKHR(device_, old.chain, nullptr);
    old.semaphores.clear();
    old.chain = VK_NULL_HANDLE;
}

void VkContext::collect_old_swapchains() {
    // Quarantined chains never block a replacement: poll them and release those whose fences all signalled.
    for (auto it = quarantined_swapchains_.begin(); it != quarantined_swapchains_.end();) {
        bool signalled = true;
        for (auto& f : it->fences) {
            if (!f.pending) continue;
            const VkResult r = vkGetFenceStatus(device_, f.handle);
            if (r == VK_NOT_READY) {
                signalled = false;
                continue;
            }
            vk_check(r, "poll quarantined presentation");
            f.pending = false;
            f.may_stall = false;
        }
        signalled = poll_older_fences(it->older_fences) && signalled;
        if (!signalled) {
            ++it;
            continue;
        }
        release_retired_swapchain(*it);
        it = quarantined_swapchains_.erase(it);
    }
    // The current chain's fences replaced on reuse go once they signal, not only with the chain.
    poll_older_fences(older_present_fences_);
    if (old_swapchains_.empty()) return;
    if (!present_fences_enabled_) {
        if (presentation_.completed(frames_done_)) release_old_swapchains();
        return;
    }
    bool blocked = false;
    for (auto it = old_swapchains_.begin(); it != old_swapchains_.end();) {
        bool stalled = false, chain_blocked = false;
        for (auto& f : it->fences) {
            if (!f.pending) continue;
            const VkResult r = vkGetFenceStatus(device_, f.handle);
            if (r == VK_SUCCESS) {
                f.pending = false;
                f.may_stall = false;
                continue;
            }
            if (r == VK_NOT_READY) {
                if (presentation_fence_blocks_retirement(f.pending, f.may_stall)) chain_blocked = true;
                else {
                    stalled = true;
                    break;
                }
                continue;
            }
            vk_check(r, "poll retired presentation");
        }
        if (!stalled && !poll_older_fences(it->older_fences)) stalled = true;
        if (stalled) {
            if (quarantined_swapchains_.size() >= ReplacementGate::limit)
                throw SurfaceChanged("swapchain replacements cannot finish presentation");
            quarantined_swapchains_.push_back(std::move(*it));
            it = old_swapchains_.erase(it);
            continue;
        }
        blocked |= chain_blocked;
        ++it;
    }
    if (!blocked) release_old_swapchains();
}

void VkContext::release_old_swapchains() {
    for (auto& old : old_swapchains_) release_retired_swapchain(old);
    old_swapchains_.clear();
}

void VkContext::destroy_swapchain() {
    // Only at device teardown. A failed or unsubmitted capture has no readable pixels.
    if (!device_lost_) drain_screenshots();
    for (auto& frame : frames_) {
        finish_readback(frame.readback, false);
        release_stream(frame.stream);
    }
    release_old_swapchains();
    for (auto& old : quarantined_swapchains_) release_retired_swapchain(old);
    quarantined_swapchains_.clear();
    destroy_present_fences(present_fences_);
    destroy_present_fences(older_present_fences_);
    destroy_scene_targets();
    destroy_hud_cache();
    for (VkSemaphore s : render_finished_) vkDestroySemaphore(device_, s, nullptr);
    render_finished_.clear();
    for (VkImageView v : views_) vkDestroyImageView(device_, v, nullptr);
    views_.clear();
    images_.clear();
    core::profile::gpu_memory_freed(swapchain_);
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
}

bool VkContext::recreate_swapchain() {
    // Asked before anything is let go: a surface minimised since the window's state was last read (Windows: 0x0)
    // cannot have a swapchain, and a throw from vkCreateSwapchainKHR would leave none and no scene targets. The
    // frame is skipped and resize_pending_ stays set, so the next frame asks again.
    VkSurfaceCapabilitiesKHR caps;
    check_surface(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps), "surface capabilities");
    VkExtent2D framebuffer;
    window_.framebuffer_size(framebuffer.width, framebuffer.height);
    if (surface_paused(caps, framebuffer)) return false;
    collect_old_swapchains();
    if (!wait_resize_frames()) return false;
    collect_old_swapchains();
    if (!replacement_gate_.ready(old_swapchains_.size(),
            {{framebuffer.width, framebuffer.height}, {caps.currentExtent.width, caps.currentExtent.height},
             static_cast<int>(vsync_), scene_options_.frame_gen})) return false;
    // A surface that repeatedly becomes unusable before even one reacquire
    // needs the normal surface restart. Never discard pending presentation waits.
    if (old_swapchains_.size() >= ReplacementGate::limit)
        throw SurfaceChanged("swapchain replacements cannot finish presentation");
    // Allocate the retirement record before transferring ownership. A graphics fence alone cannot prove
    // that presentation has released the semaphores (render/swapchain_lifecycle.h).
    if (swapchain_) {
        auto& retired = old_swapchains_.emplace_back();
        retired.chain = swapchain_;
        retired.semaphores.swap(render_finished_);
        retired.fences.swap(present_fences_);
        retired.older_fences.swap(older_present_fences_);
    }
    VkSwapchainKHR old = std::exchange(swapchain_, VK_NULL_HANDLE);
    // All slots are idle. Their mapped copies belong to the old swapchain's size and channel order.
    for (auto& frame : frames_) release_stream(frame.stream);
    destroy_scene_targets();
    destroy_hud_cache();
    for (VkImageView v : views_) vkDestroyImageView(device_, v, nullptr);
    views_.clear();
    images_.clear();
    presentation_.begin_chain(0);
    create_swapchain(old, &caps, framebuffer);
    if (!swapchain_) return false;
    resize_pending_ = false;
    return true;
}

void VkContext::create_frames() {
    for (auto& f : frames_) {
        VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        p.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        p.queueFamilyIndex = queue_family_;
        check_created(vkCreateCommandPool(device_, &p, nullptr, &f.pool), f.pool, "vkCreateCommandPool");
        VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        a.commandPool = f.pool;
        a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        a.commandBufferCount = 1;
        vk_check(vkAllocateCommandBuffers(device_, &a, &f.cmd), "vkAllocateCommandBuffers");
        VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check_created(vkCreateSemaphore(device_, &s, nullptr, &f.image_available), f.image_available, "vkCreateSemaphore");
        check_created(vkCreateSemaphore(device_, &s, nullptr, &f.generated_available), f.generated_available, "vkCreateSemaphore");
        VkFenceCreateInfo fe{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fe.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check_created(vkCreateFence(device_, &fe, nullptr, &f.in_flight), f.in_flight, "vkCreateFence");
    }
    VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    p.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    p.queueFamilyIndex = queue_family_;
    check_created(vkCreateCommandPool(device_, &p, nullptr, &upload_pool_), upload_pool_, "vkCreateCommandPool");
}

void VkContext::remember_marker(std::string_view name) {
    const auto count = std::min(name.size(), last_marker_.size() - 1);
    std::copy_n(name.begin(), count, last_marker_.begin());
    last_marker_[count] = '\0';
}

void VkContext::note_device_lost(std::string_view where, bool simulated) {
    if (device_lost_) return;
    device_lost_ = true;
    device_lost_reason_ = std::string(where);
    // What waits on the GPU (uploads, retired objects) stays queued: it is let go when the context is destroyed, after
    // the objects holding the device's handles, so nothing a frame being recorded still names goes first.
    log::error("GPU reset: GPU device lost ({}), {} at frame {}, last CPU marker '{}', scene {}x{}, swapchain {}x{}, "
               "{}x MSAA, upscaler {}, frame generation {}, shadows {}, point {} x {}", where,
               simulated ? "simulation" : "detected", frames_begun_, last_marker_.data(), scene_extent_.width,
               scene_extent_.height, extent_.width, extent_.height, static_cast<int>(scene_samples_),
               upscaler_name(scene_options_.upscaler), frame_gen_active(), shadow_size_, point_slots_, point_size_);
    if (fault_query_ && !simulated)
        log::error("GPU fault at frame {}: {}", frames_begun_, device_fault_summary(device_, fault_query_));
}

void VkContext::check_device(std::string_view stage) const {
    if (device_lost_) throw DeviceLost(std::string(stage) + ": " + device_lost_reason_);
}

void VkContext::simulate_device_lost() { simulate_lost_pending_ = true; }

void VkContext::dump_next_frame(std::filesystem::path folder, std::vector<std::string> header) {
    frame_dump_.request(std::move(folder), std::move(header));
}

// Waits for as long as the GPU takes. It does not give up on its own: past a timeout the work may still be running,
// and destroying what it uses (the recovery's teardown) could fault in the driver. A hung GPU is ended by the
// driver's own reset (Windows' TDR, amdgpu's lockup timeout), which reports VK_ERROR_DEVICE_LOST here
// (docs/research/device-loss.md).
void VkContext::wait_fence(VkFence fence, const char* what) {
    const core::profile::Zone zone(what);
    constexpr std::uint64_t kSlice = 1'000'000'000; // 1 s
    int waited_s = 0;
    for (;;) {
        const VkResult r = vkWaitForFences(device_, 1, &fence, VK_TRUE, kSlice);
        if (r == VK_TIMEOUT) {
            if (++waited_s == 2) log::warn("GPU not responding: {} has waited {} s; still waiting", what, waited_s);
            continue;
        }
        if (r == VK_SUCCESS && waited_s >= 2) log::info("GPU responding again after {} s ({})", waited_s, what);
        vk_check(r, what);
        return;
    }
}

VkResult VkContext::idle_result() const {
    VkResult result = vkDeviceWaitIdle(device_);
    if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) return result;
    // A failed allocation is not a completion signal. All work goes to this one queue.
    // A destructor cannot throw or free pending resources, so keep trying until there is proof.
    log::warn("Device wait failed ({}), waiting for the graphics queue", static_cast<int>(result));
    for (;;) {
        result = queue_ ? vkQueueWaitIdle(queue_) : vkDeviceWaitIdle(device_);
        if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) return result;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

bool VkContext::wait_idle(const char* what) {
    if (device_lost_) return false;
    if (!recording_ && last_idle_frame_ == frames_begun_ && uploads_.pending() == 0) return true;
    const core::profile::Zone zone(what ? what : "wait idle");
    const auto started = std::chrono::steady_clock::now();
    const VkResult result = idle_result();
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
    core::profile::plot("wait idle", ms);
    if (result != VK_SUCCESS) {
        note_device_lost("vkDeviceWaitIdle");
        return false;
    }
    frames_done_ = recording_ ? frames_begun_ - 1 : frames_begun_;
    if (!recording_) last_idle_frame_ = frames_done_;
    uploads_.all_done([this](const Upload& u) { recycle_upload(u); });
    retired_.collect({frames_done_, uploads_.completed()});
    drain_screenshots();
    return !device_lost_;
}

bool VkContext::wait_resize_frames() {
    if (recording_ || device_lost_) return false;
    const core::profile::Zone zone("vkWaitForFences (resize)");
    for (const auto& frame : frames_) {
        const VkResult r = vkWaitForFences(device_, 1, &frame.in_flight, VK_TRUE, kWaitSliceNs);
        if (r == VK_TIMEOUT) return false; // skip the frame; nothing is destroyed and resize_pending_ stays set
        vk_check(r, "vkWaitForFences (resize)");
    }
    frames_done_ = frames_begun_;
    retired_.collect({frames_done_, uploads_.completed()});
    drain_screenshots();
    return !device_lost_;
}

void VkContext::request_renderer_restart(std::string_view reason, bool disable_sharing) {
    disable_sharing_ |= disable_sharing;
    if (!wait_idle("wait idle (renderer restart)")) return;
    restart_requested_ = true;
    device_lost_reason_ = std::string(reason);
    device_lost_ = true;
    log::warn("Restarting renderer ({})", reason);
}

void VkContext::retire(std::function<void()> release, std::uint32_t frames_ahead) {
    const GpuPoint at{frames_begun_ + frames_ahead, uploads_.last()};
    // Nothing in flight can use it (right after wait_idle, between frames): it goes now, as it did after a wait.
    if (gpu_point_reached(at, {frames_done_, uploads_.completed()})) {
        if (release) release();
        return;
    }
    retired_.push(at, std::move(release));
}

void VkContext::recycle_upload(const Upload& u) {
    if (u.release) u.release();
    vkFreeCommandBuffers(device_, upload_pool_, 1, &u.cmd);
    if (free_fences_.size() < free_fences_.capacity() && vkResetFences(device_, 1, &u.fence) == VK_SUCCESS)
        free_fences_.push_back(u.fence);
    else vkDestroyFence(device_, u.fence, nullptr);
}

void VkContext::collect_retired() {
    if (device_lost_) return;
    uploads_.poll([this](const Upload& u) {
        const VkResult r = vkGetFenceStatus(device_, u.fence);
        if (r == VK_ERROR_DEVICE_LOST) note_device_lost("vkGetFenceStatus (upload)");
        else if (r != VK_NOT_READY) vk_check(r, "vkGetFenceStatus (upload)");
        return r == VK_SUCCESS;
    }, [this](const Upload& u) { recycle_upload(u); });
    if (device_lost_) return;
    retired_.collect({frames_done_, uploads_.completed()});
}

bool VkContext::submit_upload(const std::function<void(VkCommandBuffer)>& record, VkDeviceSize staging_bytes,
                              std::function<void()> release) {
    if (device_lost_) return false;
    // Run fallible bookkeeping before accepting new work. The batch retains staging on failure.
    release_finished_uploads(staging_bytes < kMaxStagingInFlight ? kMaxStagingInFlight - staging_bytes : 1);
    if (device_lost_) return false;
    if (free_fences_.capacity() == 0) free_fences_.reserve(16);
    try {
        VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        a.commandPool = upload_pool_;
        a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        a.commandBufferCount = 1;
        Upload u;
        vk_check(vkAllocateCommandBuffers(device_, &a, &u.cmd), "vkAllocateCommandBuffers");
        try {
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vk_check(vkBeginCommandBuffer(u.cmd, &begin), "vkBeginCommandBuffer");
            record(u.cmd);
            vk_check(vkEndCommandBuffer(u.cmd), "vkEndCommandBuffer");
            if constexpr (core::profile::kEnabled) uploaded_bytes_ += staging_bytes;
            if (!free_fences_.empty()) {
                u.fence = free_fences_.back();
                free_fences_.pop_back();
            } else {
                VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                VkFence fence{};
                vk_check(vkCreateFence(device_, &fi, nullptr, &fence), "vkCreateFence");
                u.fence = fence;
            }
            VkCommandBufferSubmitInfo cmd_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            cmd_info.commandBuffer = u.cmd;
            VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            submit.commandBufferInfoCount = 1;
            submit.pCommandBufferInfos = &cmd_info;
            uploads_.submitted(Upload{u.fence, u.cmd, std::move(release)}, staging_bytes);
            VkResult result;
            {
                const core::profile::Zone zone("vkQueueSubmit2 (upload)");
                result = vkQueueSubmit2(queue_, 1, &submit, u.fence);
            }
            if (result != VK_SUCCESS) {
                uploads_.cancel_submission();
                vk_check(result, "vkQueueSubmit2");
            }
            return true;
        } catch (...) {
            // Nothing reached the GPU: the buffer and the fence (unsignalled) can go back.
            vkFreeCommandBuffers(device_, upload_pool_, 1, &u.cmd);
            if (u.fence) vkDestroyFence(device_, u.fence, nullptr);
            throw;
        }
    } catch (const DeviceLost& e) {
        note_device_lost(e.what());
        return false;
    }
}

void VkContext::release_finished_uploads(std::uint64_t budget_bytes) {
    if (device_lost_) return;
    try {
        // Over the budget: wait for the oldest upload, so its staging goes now rather than at the next frame.
        while (budget_bytes > 0 && uploads_.bytes_in_flight() > budget_bytes && uploads_.pending() > 0) {
            uploads_.wait_oldest([this](const Upload& w) { wait_fence(w.fence, "vkWaitForFences (upload)"); },
                                 [this](const Upload& w) { recycle_upload(w); });
            retired_.collect({frames_done_, uploads_.completed()});
        }
        collect_retired();
    } catch (const DeviceLost& e) {
        note_device_lost(e.what());
    }
}

void VkContext::immediate_submit(const std::function<void(VkCommandBuffer)>& record) {
    // Use the same ownership transfer as asynchronous uploads. The caller may release its
    // resources as soon as we return, so a failed fence wait needs independent proof of completion.
    if (!submit_upload(record, 0, {})) return;
    try {
        while (uploads_.wait_oldest([this](const Upload& u) {
                   wait_fence(u.fence, "vkWaitForFences (immediate submit)");
               }, [this](const Upload& u) { recycle_upload(u); })) {}
    } catch (const DeviceLost& e) {
        note_device_lost(e.what());
    } catch (...) {
        if (idle_result() == VK_ERROR_DEVICE_LOST) {
            note_device_lost("idle wait after immediate submit");
            return;
        }
        uploads_.all_done([this](const Upload& u) { recycle_upload(u); });
        throw;
    }
}

std::uint32_t VkContext::texture_limit(VkFormat format, VkImageUsageFlags usage, VkImageCreateFlags flags) {
    for (const auto& t : texture_limits_)
        if (t.format == format && t.usage == usage && t.flags == flags) return t.size;
    VkImageFormatProperties props{};
    const VkResult r = vkGetPhysicalDeviceImageFormatProperties(physical_, format, VK_IMAGE_TYPE_2D,
                                                                VK_IMAGE_TILING_OPTIMAL, usage, flags, &props);
    if (r != VK_ERROR_FORMAT_NOT_SUPPORTED) vk_check(r, "texture format limits");
    const std::uint32_t size = r == VK_SUCCESS ? std::min({caps_.max_image_2d, props.maxExtent.width,
                                                          props.maxExtent.height}) : 0;
    texture_limits_.push_back({format, usage, flags, size});
    return size;
}

std::uint64_t VkContext::texture_allowance(bool actors, std::uint64_t resident) {
    detail_pools_[actors ? 1 : 0] = {frames_begun_, resident};
    auto other = detail_pools_[actors ? 0 : 1];
    const bool active = other.frame && frames_begun_ - other.frame <= 24;
    std::uint64_t largest = 0, budget = 0;
    for (const auto& heap : heap_use()) {
        if (!heap.device_local || heap.budget <= largest) continue;
        largest = heap.budget;
        // All other allocations (including render targets and shadow maps) remain charged.
        budget = zone_stream::detail_budget(heap.budget, heap.usage, resident + (active ? other.bytes : 0));
    }
    return zone_stream::pool_share(budget, actors, active, other.bytes);
}

void VkContext::profile_memory() {
#ifdef HAILSTONE_TRACY
    core::profile::gpu_memory_frame();
#endif
    core::profile::plot_memory("uploaded a frame", std::exchange(uploaded_bytes_, 0));
    core::profile::plot_memory("upload staging in flight", uploads_.bytes_in_flight());
    core::profile::plot("uploads pending", static_cast<float>(uploads_.pending()));
    if (!core::profile::sampling()) return;
    std::uint64_t vram = 0, budget = 0, allocations = 0;
    for (const HeapUse& heap : heap_use())
        if (heap.device_local) {
            vram += heap.usage;
            budget += heap.budget;
            allocations += heap.allocations;
        }
    core::profile::plot_memory("video memory", vram);
    core::profile::plot_memory("video memory budget", budget);
    core::profile::plot("video memory allocations", static_cast<float>(allocations));
    core::profile::plot("video memory percent", budget == 0 ? 0.0f
        : static_cast<float>(static_cast<double>(vram) * 100.0 / static_cast<double>(budget)));
    const FrameGenStats fg = frame_gen_stats();
    core::profile::plot("frame generation images", static_cast<float>(fg.images));
    core::profile::plot("frame generation generated", static_cast<float>(fg.generated));
    core::profile::plot("frame generation skipped", static_cast<float>(fg.skipped_cut + fg.skipped_no_image));
    core::profile::plot("frame generation active", fg.active ? 1.0f : 0.0f);
#ifdef HAILSTONE_TRACY
    core::profile::plot_memory("video memory by kind", core::profile::gpu_memory_on_card());
    // What the allocator's blocks hold and nothing uses.
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(allocator_, &memory);
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator_, budgets.data());
    std::uint64_t unused = 0;
    for (std::uint32_t h = 0; h < memory->memoryHeapCount; ++h)
        if (memory->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            unused += budgets[h].statistics.blockBytes - budgets[h].statistics.allocationBytes;
    core::profile::plot_memory("video memory kept unused", unused);
#endif
    if (const auto resident = platform::resident_memory()) core::profile::plot_memory("resident memory", *resident);
}

std::vector<VkContext::HeapUse> VkContext::heap_use() const {
    std::vector<HeapUse> out;
    if (!allocator_) return out;
    const VkPhysicalDeviceMemoryProperties* mem = nullptr;
    vmaGetMemoryProperties(allocator_, &mem);
    if (!mem) return out;
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator_, budgets.data());
    for (std::uint32_t h = 0; h < mem->memoryHeapCount; ++h) {
        const VmaBudget& b = budgets[h];
        out.push_back({(mem->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0, b.usage, b.budget,
                       b.statistics.allocationBytes, b.statistics.allocationCount});
    }
    return out;
}

MemoryReport VkContext::memory_report() const {
    MemoryReport report;
    report.heaps = heap_use();
    report.budget_known = caps().memory_budget;
    if (!allocator_) return report;
    const auto size = [&](VmaAllocation allocation) -> std::uint64_t {
        if (!allocation) return 0;
        VmaAllocationInfo info{};
        vmaGetAllocationInfo(allocator_, allocation, &info);
        return info.size;
    };
    report.items.push_back({"sun shadow map", size(shadow_alloc_)});
    report.items.push_back({"lamp shadow map", size(point_alloc_)});
    report.items.push_back({"opaque colour copy", size(water_color_.alloc)});
    report.items.push_back({"opaque depth copy", size(water_depth_.alloc)});
    if (depth_far_.image) report.items.push_back({"farthest depth", size(depth_far_.alloc)});
    // What VMA's blocks on the card hold, and what lies in them: the difference is kept and unused (a block goes back
    // only when nothing lies in it, kMemoryBlockBytes).
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(allocator_, &memory);
    if (!memory) return report;
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(allocator_, budgets.data());
    std::uint64_t blocks = 0, used = 0;
    for (std::uint32_t h = 0; h < memory->memoryHeapCount; ++h)
        if (memory->memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            blocks += budgets[h].statistics.blockBytes;
            used += budgets[h].statistics.allocationBytes;
        }
    report.items.push_back({"allocator blocks on the card", blocks});
    report.items.push_back({"in use in them", used});
    report.items.push_back({"kept unused", blocks > used ? blocks - used : 0});
    return report;
}

// Make a copy's writes available to the host, which reads the buffer after the slot's fence.
static void readback_barrier(VkCommandBuffer cmd, VkBuffer buffer) {
    VkBufferMemoryBarrier2 host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = buffer;
    host.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &host;
    vkCmdPipelineBarrier2(cmd, &dep);
}

Extent VkContext::stream_output_size(int max_height) const {
#ifdef HAILSTONE_METAL_MODULE
    // A Metal drawable must be made readable before acquire. This path is for Vulkan swapchain images only.
    (void)max_height;
    return {};
#else
    // The frame generator renders the world into a separate image and composites only after the UI.
    if (device_lost_ || !swapchain_ || !screenshots_supported_ || frame_gen_active()) return {};
    const Extent source{extent_.width, extent_.height};
    const Extent size = stream_extent(source, max_height);
    // Never fall back to a full-size readback when the player asked for a smaller one.
    if (size != source && !stream_filter_) return {};
    if (std::uint64_t{size.width} * size.height > SIZE_MAX / 4) return {};
    return size;
#endif
}

bool VkContext::stream_supported(int max_height) const { return stream_output_size(max_height).width != 0; }

void VkContext::release_stream(StreamReadback& stream) {
    if (stream.scaled) vmaDestroyImage(allocator_, stream.scaled, stream.scaled_allocation);
    if (stream.buffer) vmaDestroyBuffer(allocator_, stream.buffer, stream.allocation);
    stream = {};
}

bool VkContext::stream_frame(const FrameInfo& frame, bool capture, std::uint64_t epoch, const StreamConsumer& consume,
                             int max_height) {
    if (!recording_ || frame.frame_slot != frame_index_ || frame.cmd != frames_[frame_index_].cmd) return false;
    StreamReadback& stream = frames_[frame_index_].stream;
    if (!stream.slot.open()) return false; // too late or already requested
    const Extent size = stream_output_size(max_height);
    const int height = epoch && size.width ? max_height : -1;
    if (stream_height_ != height) {
        // A quick switch back can reach a matching old slot even though its picture is no longer current.
        // Invalidate both now, but resize each slot's allocation only after its own fence.
        stream_height_ = height;
        for (auto& f : frames_) f.stream.slot.invalidate();
    }
    if (!epoch || !size.width) {
        release_stream(stream);
        return !epoch;
    }
    if (stream.size != size) {
        release_stream(stream);
        stream.size = size;
        stream.slot.acquired();
    }

    // begin_frame_commands has waited for this slot's fence. The consumer finishes before the next copy.
    const std::size_t bytes = std::size_t{size.width} * size.height * 4;
    if (stream.slot.request(capture, epoch) && consume) {
        const VkResult result = vmaInvalidateAllocation(allocator_, stream.allocation, 0, VK_WHOLE_SIZE);
        if (result != VK_SUCCESS) {
            release_stream(stream);
            if (result == VK_ERROR_DEVICE_LOST) vk_check(result, "invalidate stream readback");
            log::warn("stream readback failed to invalidate (VkResult {})", static_cast<int>(result));
            return false;
        }
        const bool bgra = swapchain_format_ == VK_FORMAT_B8G8R8A8_UNORM || swapchain_format_ == VK_FORMAT_B8G8R8A8_SRGB;
        consume({stream.mapped, bytes}, size.width, size.height, bgra, epoch);
    }
    if (!capture || stream.buffer) return true;

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo out{};
    const VkResult made = vmaCreateBuffer(allocator_, &bi, &ai, &stream.buffer, &stream.allocation, &out);
    if (made != VK_SUCCESS) {
        stream = {};
        if (made == VK_ERROR_DEVICE_LOST) vk_check(made, "stream readback");
        log::warn("stream readback could not allocate a buffer (VkResult {})", static_cast<int>(made));
        return false;
    }
    stream.mapped = static_cast<const std::byte*>(out.pMappedData);
    if (!stream.mapped) {
        release_stream(stream);
        return false;
    }
    if (size != Extent{extent_.width, extent_.height}) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = swapchain_format_;
        ii.extent = {size.width, size.height, 1};
        ii.mipLevels = 1;
        ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo image_memory{};
        image_memory.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        VkImage image{};
        VmaAllocation allocation{};
        const VkResult result = vmaCreateImage(allocator_, &ii, &image_memory, &image, &allocation, nullptr);
        if (result != VK_SUCCESS) {
            release_stream(stream);
            if (result == VK_ERROR_DEVICE_LOST) vk_check(result, "stream downscale");
            log::warn("stream readback could not allocate a smaller image (VkResult {})", static_cast<int>(result));
            return false;
        }
        stream.scaled = image;
        stream.scaled_allocation = allocation;
    }
    return true;
}

void VkContext::copy_stream(const FrameInfo& frame, StreamReadback& stream) {
    const VkImage image = images_[frame.image_index];
    const VkCommandBuffer cmd = frame.cmd;
    const auto read_stage = stream.scaled ? VK_PIPELINE_STAGE_2_BLIT_BIT : VK_PIPELINE_STAGE_2_COPY_BIT;
    vkCmdEndRendering(cmd);
    image_barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, read_stage, VK_ACCESS_2_TRANSFER_READ_BIT);
    if (stream.scaled) {
        // The slot fence covers the last copy. Discard its image and overwrite every pixel before reading.
        image_barrier(cmd, stream.scaled, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                      VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<std::int32_t>(extent_.width), static_cast<std::int32_t>(extent_.height), 1};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(stream.size.width),
                              static_cast<std::int32_t>(stream.size.height), 1};
        vkCmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stream.scaled,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, *stream_filter_);
        image_barrier(cmd, stream.scaled, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    }
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {stream.size.width, stream.size.height, 1};
    vkCmdCopyImageToBuffer(cmd, stream.scaled ? stream.scaled : image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           stream.buffer, 1, &region);
    readback_barrier(cmd, stream.buffer);
    image_barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, read_stage, VK_ACCESS_2_TRANSFER_READ_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    begin_overlay_rendering(cmd, views_[frame.image_index], VK_ATTACHMENT_LOAD_OP_LOAD, 1.0f);
    stream.slot.copied();
}

void VkContext::finish_readback(Readback& shot, bool save) noexcept {
    if (!shot.buffer) return;
    // Called with proof of completion, or to discard an unsubmitted capture or a lost device's buffer.
    if (save && shot.submitted) {
        try {
            vk_check(vmaInvalidateAllocation(allocator_, shot.allocation, 0, VK_WHOLE_SIZE), "invalidate readback");
            const std::size_t size = std::size_t{shot.extent.width} * shot.extent.height * 4;
            const bool bgra = shot.format == VK_FORMAT_B8G8R8A8_UNORM || shot.format == VK_FORMAT_B8G8R8A8_SRGB;
            for (std::size_t i = 0; i < (shot.pair ? 2u : 1u); ++i) {
                auto path = shot.path;
                if (i == 1) {
                    auto name = path.stem();
                    name += "_real";
                    name += path.extension();
                    path.replace_filename(name);
                }
                const auto* start = static_cast<const std::byte*>(shot.mapped) + size * i;
                std::vector<std::byte> rgba(start, start + size);
                if (shot.sink) {
                    const auto extent = prepare_readback(rgba, {shot.extent.width, shot.extent.height}, bgra, shot.max_width);
                    shot.sink(std::move(rgba), extent.width, extent.height);
                    break;
                }
                io_.post_screenshot(std::move(path), std::move(rgba), {shot.extent.width, shot.extent.height},
                                    bgra, shot.max_width, shot.mode == ScreenshotMode::Automatic, shot.taken, shot.comment);
            }
        } catch (const DeviceLost& e) {
            note_device_lost(e.what());
        } catch (const std::exception& e) {
            log::error("screenshot readback failed: {}", e.what());
        }
    }
    vmaDestroyBuffer(allocator_, shot.buffer, shot.allocation);
    shot = {};
}

void VkContext::drain_screenshots() noexcept {
    for (std::uint32_t i = 0; i < kFramesInFlight; ++i) {
        Readback& shot = frames_[(frame_index_ + i) % kFramesInFlight].readback;
        if (shot.submitted) finish_readback(shot, !device_lost_);
    }
}

bool VkContext::request_screenshot(std::filesystem::path path, std::uint32_t max_width, ScreenshotMode mode,
                                  std::string comment) {
    if (!io_.post_screenshot) return false;
    return request_readback(std::move(path), max_width, mode, std::move(comment), {});
}

bool VkContext::request_frame(FrameSink sink, std::uint32_t max_width) {
    if (!sink) return false;
    return request_readback("(frame)", max_width, ScreenshotMode::Capture, {}, std::move(sink));
}

bool VkContext::request_readback(std::filesystem::path path, std::uint32_t max_width, ScreenshotMode mode,
                                std::string comment, FrameSink sink) {
    if (!screenshots_supported_) {
        log::warn("screenshot {} not taken: the swapchain's images cannot be copied from or are not 8-bit RGBA",
                  path_utf8(path));
        return false;
    }
    screenshot_path_ = std::move(path);
    screenshot_max_width_ = max_width;
    screenshot_mode_ = mode;
    screenshot_comment_ = std::move(comment);
    screenshot_sink_ = std::move(sink);
    return true;
}

std::optional<FrameInfo> VkContext::begin_frame_commands() {
    if (simulate_lost_pending_ && !device_lost_) {
        simulate_lost_pending_ = false;
        wait_idle("wait idle (simulate loss)"); // a real loss here takes precedence over the simulation
        note_device_lost("simulated by /debug_gpulost", true);
    }
    if (device_lost_) return std::nullopt;
    if (caps_.memory_budget) vmaSetCurrentFrameIndex(allocator_, static_cast<std::uint32_t>(frames_begun_));
    try {
        return begin_frame_commands_impl();
    } catch (const SurfaceChanged& e) {
        request_renderer_restart(e.what());
        return std::nullopt;
    } catch (const DeviceLost& e) {
        note_device_lost(e.what());
        return std::nullopt;
    }
}

std::optional<FrameInfo> VkContext::begin_frame_commands_impl() {
    if (gpu_shared_cache_) {
        gpu_shared_cache_->keep_alive();
        if (!gpu_shared_cache_->active() && !gpu_shared_cache_->snapshot().empty()) {
            // Detached imports cannot be read, even to make a private copy. Reload from the CPU source.
            request_renderer_restart(gpu_shared_cache_->detach_reason(), true);
            return std::nullopt;
        }
    }
    if (window_.minimized()) return std::nullopt;

    std::uint32_t w = 0, h = 0;
    window_.framebuffer_size(w, h);
    if (w == 0 || h == 0) return std::nullopt;
    std::optional<Extent> surface;
    if (!resize_pending_ && surface_watch_ > 0) {
        --surface_watch_;
        VkSurfaceCapabilitiesKHR caps;
        check_surface(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps), "surface watch");
        if (caps.currentExtent.width != UINT32_MAX)
            surface = Extent{caps.currentExtent.width, caps.currentExtent.height};
    }
    if (swapchain_outdated({w, h}, {made_for_.width, made_for_.height}, surface, {extent_.width, extent_.height}))
        resize_pending_ = true;
    if (resize_pending_ && !recreate_swapchain()) return std::nullopt;
    // The 3D view's rectangle (set_scene_rect): a new size makes the scene targets again, once it has settled
    // (render/swapchain_size.h SceneResizeDebounce): dragging a /viewport edge would otherwise wait for the device
    // and rebuild every target every frame. Until then the old rectangle is drawn whole; a move alone is taken at
    // once.
    if (VkRect2D area = scene_area(); scene_resize_.update(Extent{area.extent.width, area.extent.height},
                                                           Extent{view_extent_.width, view_extent_.height})) {
        if (!wait_idle("wait idle (scene-resize)")) return std::nullopt;
        destroy_scene_targets();
        create_scene_targets();
    } else if (area.extent.width == view_extent_.width && area.extent.height == view_extent_.height) {
        scene_area_ = area;
    }

    // A zone can request bloom even in Classic or when the slider is off.
    // Grow once before recording, then keep the chain through the effect's
    // fades until the next target rebuild.
    if (zone_post_effects_.w && !bloom_full_) {
        wait_idle("wait idle (bloom)");
        if (device_lost_) return std::nullopt;
        for (Image& level : bloom_) destroy_target(level);
        create_bloom_targets(true);
        write_post_descriptors();
    }

    // The colour copy is made at the scene's size only where the zone has water; a zone change is the one time it
    // changes.
    if (const bool wanted = scene_options_.modern_lighting && water_copy_wanted_; wanted != water_copy_full_) {
        wait_idle("wait idle (water)");
        if (device_lost_) return std::nullopt;
        destroy_target(water_color_);
        create_water_copy();
        write_water_descriptors();
        opaque_copies_initialized_ = false;
    }

    using Clock = std::chrono::steady_clock;
    const auto waited = [](Clock::time_point since) {
        return std::chrono::duration<float, std::milli>(Clock::now() - since).count();
    };
    Frame& f = frames_[frame_index_];
    const auto fence_from = Clock::now();
    {
        const core::frame_sections::Timed wait(time_frame_waits_ ? "Frame fence" : nullptr);
        wait_fence(f.in_flight, "vkWaitForFences (frame)");
    }
    const float gpu_wait = waited(fence_from);
    finish_readback(f.readback, true);
    if (device_lost_) return std::nullopt;
    // That fence was the frame kFramesInFlight before this one's: it and every frame before it are done.
    frames_done_ = std::max(frames_done_, frames_done_at(frames_begun_ + 1, kFramesInFlight));
    collect_old_swapchains();
    collect_retired();
    if (device_lost_) return std::nullopt;

#ifdef HAILSTONE_METAL_MODULE
    const bool need_drawable =
        metal::require_drawable(interactive_pacing_, !screenshot_path_.empty(), frame_gen_active(), gpu_benchmark_);
    frame_waits_.presentation =
        metal::prepare_drawable(swapchain_, !screenshot_path_.empty(), need_drawable, time_frame_waits_);
#endif
    std::uint32_t image_index = 0;
    // Bounded: a present engine that holds every image (a hidden or occluded window on some drivers) skips the frame
    // instead of stopping the client, whose window would stop answering. Nothing is signalled on a timeout, and the
    // fence is not reset yet, so the next frame starts the same way.
    constexpr std::uint64_t kAcquireTimeout = 1'000'000'000; // 1 s
    VkResult r = VK_SUCCESS;
    const auto acquire_from = Clock::now();
    {
        const core::profile::Zone zone("vkAcquireNextImageKHR");
        const core::frame_sections::Timed acquire(time_frame_waits_ ? "Acquire image" : nullptr);
        r = vkAcquireNextImageKHR(device_, swapchain_, kAcquireTimeout, f.image_available, VK_NULL_HANDLE, &image_index);
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        resize_pending_ = true;
        return std::nullopt;
    }
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
#ifdef HAILSTONE_METAL_MODULE
        if (r == VK_NOT_READY && need_drawable) {
            ++frame_waits_.no_drawable;
            return std::nullopt;
        }
#endif
        log::debug("swapchain: no image within 1 s; the frame is skipped");
        return std::nullopt;
    }
    if (r == VK_SUBOPTIMAL_KHR) resize_pending_ |= suboptimal_.observe();
    else check_surface(r, "vkAcquireNextImageKHR");
#ifdef HAILSTONE_METAL_MODULE
    frame_waits_.add(gpu_wait, waited(acquire_from), metal::drawable_shown(swapchain_, image_index));
#else
    frame_waits_.add(gpu_wait, waited(acquire_from));
#endif

    vk_check(vkResetFences(device_, 1, &f.in_flight), "vkResetFences");
    vk_check(vkResetCommandBuffer(f.cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(f.cmd, &begin), "vkBeginCommandBuffer");

    ++frames_begun_;
    if constexpr (core::profile::kEnabled) profile_memory();
    remember_marker("frame start");
    if (recording_) ++abandoned_frames_; // the last frame's commands were never submitted
    recording_ = true;
    f.stream.slot.acquired();
    pass_label_.reset(); // one left open went with an abandoned frame's commands (its buffer is reset)
    // The passes' GPU time: the slot's last frame is done (its fence above), so its timestamps are read, then the
    // slot starts again.
#ifdef HAILSTONE_METAL_MODULE
    frame_waits_.command_ms = metal::begin_frame_timing(f.in_flight, f.cmd, time_frame_waits_, gpu_sections_);
    if (frame_waits_.command_ms > 0.0f) {
        frame_waits_.splits = f.splits;
        ++gpu_sections_serial_;
    }
#else
    read_gpu_marks(frame_index_);
    if (gpu_timing_ && !gpu_queries_) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = (kMaxGpuMarks + 1) * kFramesInFlight;
        const auto result = vkCreateQueryPool(device_, &qi, nullptr, &gpu_queries_);
        if (result != VK_SUCCESS) {
            gpu_queries_ = VK_NULL_HANDLE;
            if (result == VK_ERROR_DEVICE_LOST) vk_check(result, "GPU timestamp queries");
            gpu_queries_failed_ = true;
            gpu_timing_ = false;
        }
    }
    if (gpu_timing_ && gpu_queries_) {
        const std::uint32_t first = (kMaxGpuMarks + 1) * frame_index_;
        vkCmdResetQueryPool(f.cmd, gpu_queries_, first, kMaxGpuMarks + 1);
        vkCmdWriteTimestamp2(f.cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gpu_queries_, first);
        gpu_started_[frame_index_] = true;
    }
    pass_counters_.begin_frame(f.cmd, frame_index_);
#endif
    frame_dump_.begin_frame(f.cmd, frame_index_);
    if (frame_dump_.recording())
        frame_dump_.line(std::format("frame {} slot {} scene {}x{} samples {} motion {} gpu {}", frames_begun_, frame_index_,
                                     scene_extent_.width, scene_extent_.height, static_cast<int>(scene_samples_),
                                     scene_motion(), gpu_name_));
    // The temporal upscaler's jitter for this frame: a cycle as long as the upscale asks (render/temporal.h).
    if (temporal()) {
        const float scale = static_cast<float>(scene_extent_.width) / static_cast<float>(std::max(view_extent_.width, 1u));
        jitter_px_ = jitter_offset(frames_begun_, jitter_phases(scale));
    } else {
        jitter_px_ = glm::vec2(0.0f);
    }
    jitter_ndc_ = jitter_ndc(jitter_px_, scene_extent_.width, scene_extent_.height);
    // The calm distance's own jitter, of the far ground and buildings alone; none while the camera rests.
    far_jitter_ndc_ = far_steady_ && far_rest_frames_ < kFarRestFrames
                          ? jitter_ndc(jitter_offset(frames_begun_, kFarPhases), scene_extent_.width,
                                       scene_extent_.height)
                          : glm::vec2(0.0f);
    temporal_view_.reset();
    FrameInfo info{f.cmd, scene_extent_, scene_area_.offset, image_index, frame_index_};
#ifdef HAILSTONE_METAL_MODULE
    if (time_frame_waits_) {
        f.splits = SceneSplits{frames_begun_, scene_extent_.width * scene_extent_.height};
        info.split_stats = &f.splits;
    }
#endif
    return info;
}

std::optional<FrameInfo> VkContext::begin_frame(const glm::vec4& clear_color) {
    auto frame = begin_frame_commands();
    if (frame) begin_scene(*frame, clear_color);
    return frame;
}

void VkContext::begin_scene(const FrameInfo& frame, const glm::vec4& clear_color) {
    opaque_depth_snapshot_ready_ = false;
    scene_split_ = false;
    scene_late_depth_ = true;
    depth_in_place_ = false;
    VkCommandBuffer cmd = frame.cmd;
    // The scene target is shared by the frames in flight: the previous frame's post pass read it.
    constexpr VkPipelineStageFlags2 kColorStages =
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    image_barrier(cmd, scene_resolved_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kColorStages, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    if (scene_msaa_.image)
        image_barrier(cmd, scene_msaa_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    // The depth targets: the previous frame's AO and post passes read them, and this frame's clouds (last_scene_depth).
    // Where the resolved depth is made on demand it rests readable between its resolves (resolve_scene).
    const auto depth_sync = depth_frame_sync(scene_samples_);
    auto prepare_depth = [&](VkImage image, AttachmentSync sync) {
        image_barrier(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      sync.stages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      sync.access, sync.stages, sync.access);
    };
    scene_depth_kept_ = false;
    prepare_depth(depth_.image, depth_sync.attachment);
    if (depth_resolved_.image && !kDepthResolvedOnDemand) prepare_depth(depth_resolved_.image, depth_sync.sampled);

    if (!opaque_copies_initialized_) {
        // The snapshot copies restore this layout after writing, the resolved depth rests in it between resolves, and
        // the float stand-in is only ever read. Set it once, while the targets are new.
        const VkImage resolved_depth = kDepthResolvedOnDemand ? depth_resolved_.image : VK_NULL_HANDLE;
        for (VkImage copy : {water_color_.image, water_depth_.image, resolved_depth, float_stand_in_.image})
            if (copy)
                image_barrier(cmd, copy,
                              copy == water_depth_.image || copy == resolved_depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                                          : VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                              VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        opaque_copies_initialized_ = true;
    }
    // The object motion and the reactive mask (under scene_motion()): the previous frame's prep pass read them.
    for (const Image* extra : {&object_motion_, &reactive_})
        if (extra->image)
            image_barrier(cmd, extra->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kColorStages, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    write_temporal_block(cmd);
    begin_scene_rendering(frame, false, clear_color);
    scene_open_ = true;
}

void VkContext::write_temporal_block(VkCommandBuffer cmd) {
    // Only the motion builds of the scene shaders read it, the temporal upscaler's prep pass, and the ground for its
    // rings.
    const std::size_t rings = std::exchange(ground_ring_count_, 0);
    const auto slot = temporal_slot();
    if (!temporal() && rings == 0 && !ground_rings_written_[slot]) return;
    ground_rings_written_[slot] = rings != 0;
    // This frame's camera and the last one's (set_temporal_view; the same without a history, so only what moves on
    // its own has a motion), for the scene shaders' motion (shaders/motion.glsl).
    TemporalBlock block;
    if (temporal_view_) {
        block.view_proj = temporal_view_->proj * temporal_view_->view;
        block.prev_view_proj = history_valid_ && !camera_cut(prev_view_.view, temporal_view_->view)
            ? prev_view_.proj * prev_view_.view : block.view_proj;
    }
    block.info.x = object_motion_.image ? 1.0f : 0.0f;
    block.ring_info.x = static_cast<float>(rings);
    std::copy_n(ground_rings_.begin(), rings, block.rings.begin());
    if (temporal_frames_) {
        // begin_frame_commands waited for this slot's fence. Metal can start this scene without a blit
        // waiting for the previous scene's last reader of its camera or rings.
        temporal_frames_->write(slot, &block, sizeof(block));
        return;
    }
    // After the last frame's scene read it; before this frame's does.
    constexpr VkPipelineStageFlags2 kReaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkBufferMemoryBarrier2 bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    // vkCmdUpdateBuffer is a transfer command of its own stage (not a copy): ALL_TRANSFER covers it.
    bb.srcStageMask = kReaders | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; // the last frame's reads, and its own update
    bb.srcAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    bb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    bb.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = temporal_buffer_;
    bb.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &bb;
    vkCmdPipelineBarrier2(cmd, &dep);
    vkCmdUpdateBuffer(cmd, temporal_buffer_, 0, sizeof(block), &block);
    bb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    bb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    bb.dstStageMask = kReaders;
    bb.dstAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT;
    vkCmdPipelineBarrier2(cmd, &dep);
}

void VkContext::begin_scene_rendering(const FrameInfo& frame, bool load, const glm::vec4& clear_color, bool last) {
    VkCommandBuffer cmd = frame.cmd;
    scene_last_ = last;
    auto linear = [](float c) {
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.clearValue.color = {{linear(clear_color.r), linear(clear_color.g), linear(clear_color.b), clear_color.a}};
#ifdef HAILSTONE_METAL_MODULE
    // Stored, multisampled too: begin_translucent goes on drawing into the same targets. After the last rendering only
    // the resolved images are read: the multisampled ones need not be written back.
    // The opaque world's samples were resolved when its rendering ended (end_scene_rendering): the rest is drawn over
    // the resolved targets, with one sample. Its pipelines have that state too (render/metal/native.h single_sample).
    // Whether anything reads the resolved colour is known only at the end (end_scene_rendering), so it can always
    // resolve.
    const bool early = draws_tile_part(tile_part::kEarlyResolve);
    const bool multisampled = scene_msaa_.image && !(last && load && early);
    metal::name_pass(cmd, last ? "scene, see-through" : load ? "scene, after a split" : "scene");
    // Bind the resolve target up front for a possible water read or a skipped split. With early resolve,
    // end_samples can still suppress the colour resolve when a depth-only split resumes these samples.
    const bool resolves = last || !frame.depth_only_snapshot || early || draws_tile_part(tile_part::kMergedPasses);
    const SceneRenderingEnds ends{resolves, !(multisampled && last), !(multisampled && last)};
#else
    const bool multisampled = scene_msaa_.image != VK_NULL_HANDLE;
    // Stored as the resolves after the rendering need (frame_sync.h scene_rendering_ends). Multisampled depth is never
    // resolved by a rendering: resolve_scene does it when it is read, and the colour where nobody reads it yet.
    const SceneRenderingEnds ends =
        scene_rendering_ends(scene_samples_, last, scene_options_.modern_lighting, scene_late_depth_);
#endif
    color.storeOp = ends.store_color ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    scene_color_resolved_ = !multisampled;
    scene_depth_resolved_ = false;
    if (multisampled) {
        color.imageView = scene_msaa_.view;
        if (ends.resolve_color) {
            color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            color.resolveImageView = scene_resolved_.view;
            color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            scene_color_resolved_ = true;
        }
    } else {
        color.imageView = scene_resolved_.view;
    }
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = multisampled || !depth_resolved_.image ? depth_.view : depth_resolved_.view;
    // In place the depth is read by the resumed rendering's tests and shaders, which write none of it.
    depth.imageLayout = depth_in_place_ ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = load || depth_in_place_ ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.clearValue.depthStencil = {0.0f, 0}; // reverse Z
    depth.storeOp = depth_in_place_ ? VK_ATTACHMENT_STORE_OP_NONE
                                    : ends.store_depth ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    if (multisampled && depth_resolved_.image && !kDepthResolvedOnDemand) {
        depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        depth.resolveImageView = depth_resolved_.view;
        depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }

    // Under scene_motion(): the object motion (cleared to kMotionUnset) and the reactive mask (cleared to 0).
    VkRenderingAttachmentInfo colors[3] = {color, color, color};
    std::uint32_t count = 1;
    if (object_motion_.image) {
        for (std::uint32_t i = 1; i < 3; ++i) {
            colors[i].imageView = i == 1 ? object_motion_.view : reactive_.view;
            colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE; // the temporal upscaler reads them
            colors[i].resolveMode = VK_RESOLVE_MODE_NONE;
            colors[i].resolveImageView = VK_NULL_HANDLE;
        }
        colors[1].clearValue.color = {{kMotionUnset, kMotionUnset, 0.0f, 0.0f}};
        colors[2].clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        count = 3;
    }
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, scene_extent_};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = count;
    rendering.pColorAttachments = colors;
    rendering.pDepthAttachment = &depth;
    // Drawn from secondary command buffers (set_scene_secondary): the primary then holds only their execution, and
    // each secondary sets the dynamic state itself (set_scene_state).
    if (scene_secondary_) rendering.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
    vkCmdBeginRendering(cmd, &rendering);
    if (!scene_secondary_) set_scene_state(cmd);
}

void VkContext::end_scene_rendering(VkCommandBuffer cmd, bool last) {
#ifdef HAILSTONE_METAL_MODULE
    // With one sample left (and with one sample from the start) there is nothing to choose.
    if (scene_msaa_.image && draws_tile_part(tile_part::kEarlyResolve))
        metal::end_samples(cmd, last ? metal::SampleUse::Done : metal::SampleUse::Resumed);
#else
    static_cast<void>(last);
#endif
    vkCmdEndRendering(cmd);
}

void VkContext::resolve_scene(VkCommandBuffer cmd, bool color, bool depth) {
    // What the resolves after the last rendering need; the depth only where depth_resolved_ holds a snapshot of it.
    const bool want_color = color && !scene_color_resolved_;
    const bool want_depth = kDepthResolvedOnDemand && depth && depth_resolved_.image && !scene_depth_resolved_;
    if (!want_color && !want_depth) return;
    const auto depth_sync = depth_frame_sync(scene_samples_);
    const AttachmentSync sampled_read{VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    if (want_color) {
        // The multisampled colour was stored, not resolved: its writes go before this resolve's reads and writes.
        image_barrier(cmd, scene_msaa_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    }
    if (want_depth) {
        // The ended rendering's depth writes before the resolve's read of depth_.
        image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, depth_sync.attachment.stages,
                      depth_sync.attachment.access, depth_sync.attachment.stages, depth_sync.attachment.access);
        // depth_resolved_ is SHADER_READ_ONLY between resolves: its last readers, and the last resolve's write,
        // before this resolve writes it as a depth attachment again.
        image_barrier(cmd, depth_resolved_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, depth_sync.sampled.stages | sampled_read.stages,
                      depth_sync.sampled.access | sampled_read.access, depth_sync.sampled.stages,
                      depth_sync.sampled.access);
    }
    // An empty rendering resolves the due attachments with the same fixed-function resolves as begin_scene_rendering:
    // colour average, depth sample 0; no draws, not from secondary buffers, so the picture stays identical.
    VkRenderingAttachmentInfo color_attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color_attachment.imageView = scene_msaa_.view;
    color_attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_attachment.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
    color_attachment.resolveImageView = scene_resolved_.view;
    color_attachment.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkRenderingAttachmentInfo depth_attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth_attachment.imageView = depth_.view;
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth_attachment.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
    depth_attachment.resolveImageView = depth_resolved_.view;
    depth_attachment.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, scene_extent_};
    rendering.layerCount = 1;
    if (want_color) {
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color_attachment;
    }
    if (want_depth) rendering.pDepthAttachment = &depth_attachment;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdEndRendering(cmd);
    if (want_color) scene_color_resolved_ = true;
    if (want_depth) {
        // Readable again by fragment readers and after_zone_depth's compute pass.
        image_barrier(cmd, depth_resolved_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, depth_sync.sampled.stages,
                      depth_sync.sampled.access, sampled_read.stages, sampled_read.access);
        scene_depth_resolved_ = true;
    }
}

void VkContext::set_scene_state(VkCommandBuffer cmd) const {
    // Flip Y so that +Y is up in clip space, as in GL-style projections.
    VkViewport vp{0.0f, static_cast<float>(scene_extent_.height), static_cast<float>(scene_extent_.width),
                  -static_cast<float>(scene_extent_.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, scene_extent_};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

VkCommandBufferInheritanceRenderingInfo VkContext::scene_inheritance() const {
    // As begin_scene_rendering renders: the colour, and under the motion targets the object motion and the reactive
    // mask; the depth alone (no stencil attachment, whatever the depth format holds).
    VkCommandBufferInheritanceRenderingInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO};
    info.colorAttachmentCount = object_motion_.image ? 3u : 1u;
    info.pColorAttachmentFormats = scene_color_formats_.data();
    info.depthAttachmentFormat = depth_format_;
    info.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
    info.rasterizationSamples = scene_samples_;
    return info;
}

bool VkContext::after_zone_depth(const FrameInfo& frame, const DepthPass& pass) {
    return copy_opaque_scene(frame, false, "zone visibility", false, pass);
}

std::optional<VkDescriptorImageInfo> VkContext::last_scene_depth(const FrameInfo& frame) {
    if (!scene_depth_kept_ || scene_open_) return std::nullopt;
    const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
    const auto sync = depth_frame_sync(scene_samples_).sampled;
    image_barrier(frame.cmd, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, sync.stages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  sync.access, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    return VkDescriptorImageInfo{water_depth_sampler_, depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
}

void VkContext::begin_translucent(const FrameInfo& frame, bool copy_color) {
    const bool late_depth = std::exchange(late_depth_, true);
    // A split has a GPU with tile memory store and load the whole screen, for a depth nobody reads.
    if (frame.snapshot_unread && draws_tile_part(tile_part::kMergedPasses)) {
        if (frame.split_stats) frame.split_stats->mark(SceneSplits::Skipped);
        return;
    }
    const DepthSnapshot snapshot =
        depth_snapshot(caps_.tile_memory, scene_samples_ == VK_SAMPLE_COUNT_1_BIT, late_depth, frame.snapshot_unread);
    if (snapshot == DepthSnapshot::Skip) {
        if (frame.split_stats) frame.split_stats->mark(SceneSplits::Skipped);
        return;
    }
    const bool color = copy_color && water_copy_full_ && !frame.depth_only_snapshot;
    scene_late_depth_ = late_depth;
    scene_split_ = true;
    const bool in_place = snapshot == DepthSnapshot::InPlace;
    if (copy_opaque_scene(frame, color, "opaque resolve, copies", true, {}, in_place) && frame.split_stats) {
        frame.split_stats->mark(SceneSplits::Snapshot);
        if (color) frame.split_stats->mark(SceneSplits::Color);
    }
}

bool VkContext::begin_depth_projectors(const FrameInfo& frame) {
    if (!copy_opaque_scene(frame, false, "world before projectors", false)) return false;
    if (frame.split_stats) frame.split_stats->mark(SceneSplits::Projectors);
    return true;
}

bool VkContext::copy_opaque_scene(const FrameInfo& frame, bool copy_color, const char* timing_section, bool last,
                                  const DepthPass& pass, bool depth_in_place) {
    if (!scene_open_ || !frame.cmd) return false;
    // The scene's last rendering has begun (begin_translucent): nothing may split the scene after it.
    if (scene_last_) {
        static bool warned = false;
        if (!std::exchange(warned, true))
            log::warn("VkContext: the scene split after its last rendering ({}); not split", timing_section);
        return false;
    }
    depth_in_place_ = depth_in_place;
    VkCommandBuffer cmd = frame.cmd;
    // A scene drawn from secondary buffers has nothing but their execution in its rendering: no label there.
    if (!scene_secondary_) gpu_pass(frame, timing_section);
    end_scene_rendering(cmd, last);
    // Colour is resolved at the split only when the water's colour copy reads it, otherwise at the scene's end; the
    // depth snapshot for every reader here (copied, or depth_ itself in place).
    resolve_scene(cmd, copy_color, !pass);
    const bool far_depth = pass && resolve_far_depth(cmd);
    // Multisampled, after_zone_depth without a farthest depth reads sample 0 from depth_resolved_.
    if (pass && scene_msaa_.image && !far_depth) resolve_scene(cmd, false, true);
    // The split's resolve and copies, timed on their own.
    gpu_mark(frame, timing_section);
    // The copies (or the compute pass's own labels) under a label of their own, outside the timer's rows.
    if (!pass) begin_debug_label(cmd, "scene copies");
    // Resolved depth uses sample zero. Decals need just the depth snapshot;
    // water uses both copies after the opaque actors have been drawn.
    const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
    const auto depth_sync = depth_frame_sync(scene_samples_);
    struct Copy { VkImage from, to; VkImageAspectFlags aspect; VkImageLayout layout; VkPipelineStageFlags2 stages;
                  VkAccessFlags2 access; };
    const Copy copies[2] = {
        {scene_resolved_.image, water_color_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT},
        {depth.image, water_depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
         depth_sync.sampled.stages, depth_sync.sampled.access},
    };
    for (const Copy& c : copies) {
        if (!copy_color && c.aspect == VK_IMAGE_ASPECT_COLOR_BIT) continue;
        if (depth_in_place && c.aspect == VK_IMAGE_ASPECT_DEPTH_BIT) continue;
        if (kDepthResolvedOnDemand && c.aspect == VK_IMAGE_ASPECT_DEPTH_BIT && scene_msaa_.image) {
            // Multisampled there is no depth copy: depth_resolved_ (or the farthest depth) is the snapshot itself.
            if (pass) {
                const Image& proof = far_depth ? depth_far_ : depth;
                pass({water_depth_sampler_, proof.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            }
            continue;
        }
        if (pass) {
            // Single-sample prepass depth can be read in place between dynamic renderings.
            image_barrier(cmd, c.from, c.aspect, c.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          c.stages, c.access, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            pass({water_depth_sampler_, depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            image_barrier(cmd, c.from, c.aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, c.layout,
                          VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, c.stages, c.access);
            continue;
        }
        image_barrier(cmd, c.from, c.aspect, c.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.stages, c.access,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        image_barrier(cmd, c.to, c.aspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkImageCopy region{};
        region.srcSubresource = {c.aspect, 0, 0, 1};
        region.dstSubresource = {c.aspect, 0, 0, 1};
        region.extent = {scene_extent_.width, scene_extent_.height, 1};
        vkCmdCopyImage(cmd, c.from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                       &region);
        image_barrier(cmd, c.to, c.aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        // Back to an attachment: the next rendering loads (the single-sampled targets) or resolves into it again.
        image_barrier(cmd, c.from, c.aspect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.layout,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, c.stages, c.access);
    }
    if (depth_in_place) {
        // No depth copy: depth_ rests read-only for the resumed rendering's tests and the shaders that sample it.
        image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL, depth_sync.attachment.stages,
                      depth_sync.attachment.access,
                      VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    if (!copy_color)
        image_barrier(cmd, scene_resolved_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    // The object motion and the reactive mask go on as they are, as do the multisampled targets (stored by the first
    // rendering, loaded by the next).
    keep_scene_motion(cmd);
    if (scene_msaa_.image)
        image_barrier(cmd, scene_msaa_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    if (depth_resolved_.image)
        image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, depth_sync.attachment.stages,
                      depth_sync.attachment.access, depth_sync.attachment.stages, depth_sync.attachment.access);
    if (!pass) end_debug_label(cmd);
    begin_scene_rendering(frame, true, glm::vec4(0.0f), last);
    if (!pass) opaque_depth_snapshot_ready_ = true;
    return true;
}

bool VkContext::zone_light_wanted() const {
    // The target where some frame can run the pass: whether the light in view pays is the frame's to decide.
    ZoneLightConditions can;
    can.rate = scene_options_.zone_light;
    can.shading_rate = caps_.shading_rate;
    can.samples = static_cast<std::uint32_t>(scene_samples_);
    can.depth_prepass = scene_options_.depth_prepass;
    can.modern_lighting = scene_options_.modern_lighting;
    can.light_pays = true;
    return zone_light_pass_runs(can);
}

VkDescriptorImageInfo VkContext::zone_light_image() const {
    return {water_depth_sampler_, zone_light_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
}

bool VkContext::zone_light_pass(const FrameInfo& frame, const std::function<void(VkCommandBuffer)>& draws) {
    if (!zone_light_.image || !scene_open_ || !frame.cmd || scene_last_) return false;
    if (frame.split_stats) frame.split_stats->mark(SceneSplits::LampLight);
    VkCommandBuffer cmd = frame.cmd;
    vkCmdEndRendering(cmd);
    gpu_pass(frame, kZoneLightSection);
    // The depth the pre-pass (and what followed it) wrote, read by this pass's tests; the target, read by the last
    // frame's zone colour pass, written again (nothing kept).
    const AttachmentSync depth_sync = depth_frame_sync(scene_samples_).attachment;
    image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, depth_sync.stages, depth_sync.access, depth_sync.stages,
                  depth_sync.access);
    image_barrier(cmd, zone_light_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = zone_light_.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = depth_.view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE; // only read: what the scene's rendering stored stays
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, scene_extent_};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    set_scene_state(cmd);
    draws(cmd);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, zone_light_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // The scene's colour and depth, loaded again by the resumed rendering after the last one stored them; the depth
    // tests above before the scene's next writes.
    image_barrier(cmd, scene_resolved_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    image_barrier(cmd, depth_.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, depth_sync.stages, depth_sync.access, depth_sync.stages,
                  depth_sync.access);
    // Under a temporal upscaler the scene's rendering has the motion and reactive targets too: kept the same way.
    keep_scene_motion(cmd);
    gpu_mark(frame, kZoneLightSection);
    begin_scene_rendering(frame, true, glm::vec4(0.0f), false);
    return true;
}

void VkContext::keep_scene_motion(VkCommandBuffer cmd) const {
    for (const Image* extra : {&object_motion_, &reactive_})
        if (extra->image)
            image_barrier(cmd, extra->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
}

void VkContext::set_zone_post_effects(const std::array<float, 6>& levels, std::uint32_t tint_rgb) {
    zone_post_effects_ = pack_zone_post_effects(levels, tint_rgb);
}

void VkContext::set_ground_shades(const glm::mat4& view, std::span<const GroundShade> shades) {
    if (ground_shade_) ground_shade_->set(view, shades);
}

void VkContext::begin_overlay(const FrameInfo& frame) {
    if (!scene_open_) {
        depth_in_place_ = false;
        return;
    }
    scene_open_ = false;
    const bool depth_in_place = std::exchange(depth_in_place_, false);
    StreamReadback& stream = frames_[frame.frame_slot].stream;
    if (stream.slot.open()) release_stream(stream); // no request this frame
    // The next frame's scene says again (set_scene_secondary).
    const bool scene_secondary = std::exchange(scene_secondary_, false);
    // This frame's AO view (set_ao_view), used up here.
    const std::optional<AoView> taken = scene_options_.modern_lighting ? ao_view_ : std::nullopt;
    ao_view_.reset();
    const std::optional<SunShafts> shafts = shafts_;
    shafts_.reset();
    const bool zone_fog =
        taken && zone_fog_view_ && zone_fog_set_ && zone_fog_pipeline_ && zone_fog_up_pipeline_ && fog_half_.image;
    const std::optional<glm::vec4> mood = mood_;
    mood_.reset();
    const auto zone_effects = std::exchange(zone_post_effects_, glm::uvec4(0));
    // The temporal upscaler runs in frames that gave their camera (set_temporal_view); any other drops the history.
    const std::optional<TemporalView> view = temporal_view_;
    temporal_view_.reset();
    const bool taa = view && temporal() && prep_pipeline_;
    if (!taa) history_valid_ = false;
    VkCommandBuffer cmd = frame.cmd;
    if (!scene_secondary) gpu_pass(frame, "scene end (resolve)");
    end_scene_rendering(cmd, true);
    // The colour, and the depth where nothing has it yet: after the scene the overlay's depth (the name plates) and,
    // with an AO view, the AO and post passes read depth_resolved_. A split already resolved the depth and nothing
    // wrote depth after it when no late depth was expected.
    const bool end_depth = !scene_split_ || scene_late_depth_;
    resolve_scene(cmd, true, end_depth);
    // The scene's last resolve (a worker-recorded scene's passes are marked inside its buffers: reserve_gpu_mark).
    gpu_mark(frame, "scene end (resolve)");

    const bool ao = taken && scene_options_.ambient_occlusion && ao_pipeline_;
    // The depth for the AO and the post pass (a depth resolve runs in the colour output stage); multisampled,
    // depth_resolved_ rests SHADER_READ_ONLY_OPTIMAL from its resolve.
    const Image& depth = depth_resolved_.image ? depth_resolved_ : depth_;
    const auto depth_sync = depth_frame_sync(scene_samples_).sampled;
    if (!depth_resolved_.image || !kDepthResolvedOnDemand)
        image_barrier(cmd, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT,
                      depth_in_place ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, depth_sync.stages, depth_sync.access,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    scene_depth_kept_ = true;
    if (ao && depth_resolved_.image) {
        // An unconfirmed driver workaround: this repeats the scopes of resolve_scene's closing barrier on
        // depth_resolved_ (frame_sync.h depth_frame_sync(...).sampled: the resolve's colour-output writes before
        // fragment sampled reads), so by the Vulkan spec it adds nothing. It is kept because the AO flicker over
        // grass on Radeon RX 9070 XT was reported gone with it, but the same change also stopped faded lawn blades
        // sending NaN (shaders/lawn.vert blade_at), the more likely cure. docs/unknowns.md "World rendering" says
        // what would settle it.
        VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dependency);
    }
    // The ambient occlusion (shaders/ao.frag), when this frame's view was given.
    float depth_x = 0.0f, depth_y = 0.0f; // view depth = y / (d + x), reverse Z (FlyCamera::projection)
    if (taken) {
        float n = taken->near_plane, f = taken->far_plane;
        depth_x = n / (f - n);
        depth_y = f * n / (f - n);
    }
    // Whether this frame runs the calm distance's pass (SMAA's, so never under a temporal upscaler).
    const bool far = far_steady_ && view && taken && !taa && far_history_[0].image && far_history_[1].image &&
                     smaa_color_.image;
    // Its history pass leaves the near pixels out unless the zone's edge blur runs: that reads four taps of the
    // history for every pixel, near ones too, by plain sampling. Then the old path runs with every pixel kept, and
    // the distance blur's taps rebuild skipped texels from the scene otherwise (shaders/post.frag).
    const bool far_skip = far && zone_effects.y == 0u;
    if (!far) reset_far_history();
    // The fog past the zone's edge, over the scene before anything reads it (render/zone_fog.h).
    // Where only the bloom and the final pass read the scene, those lay it over what they read instead, and the scene
    // is neither loaded nor stored for it (tile_part::kMergedPasses).
    const bool merged = bloom_compute_ && draws_tile_part(tile_part::kMergedPasses);
    const bool fused_fog = zone_fog && merged && !taa && !scene_options_.quality.indirect && zone_effects.y == 0 &&
                           !scene_options_.ao_test.term;
    float fog_from = 0.0f;
    if (zone_fog) fog_from = draw_zone_fog(frame, *taken, depth_x, depth_y, fused_fog, far);
    // The tile-memory final pass (post_shader) binds the fog's image whether or not this frame marched any: make it
    // readable. Nothing reads it then (no kPostFog), so what it held can go.
    else if (caps_.tile_memory && fog_half_.image)
        image_barrier(cmd, fog_half_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    zone_fog_view_.reset();
    // The AO's depth mips (shaders/ao_depth_mips.glsl), right before the AO reads them. Without their pipeline the
    // image is only made readable (ao_pass_set_ holds it) and the AO reads none of it.
    const AoTestOptions& ao_test = scene_options_.ao_test;
    const bool mips = ao && ao_mips_pipeline_ && !scene_options_.quality.horizons && !ao_test.reference;
    if (mips) {
        gpu_pass(frame, "ambient occlusion depth");
        const glm::vec4 terms(depth_x, depth_y, 0.0f, 0.0f);
        draw_into(cmd, ao_depth_, ao_depth_extent_, ao_mips_pipeline_, ao_mips_layout_, ao_set_, &terms, sizeof(terms));
        gpu_mark(frame, "ambient occlusion depth");
    } else if (ao) {
        image_barrier(cmd, ao_depth_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    // The shade under the characters in view, which the AO pass reads (its set holds the image either way).
    bool ground = false;
    if (ao && ground_shade_) {
        ground = ground_shade_->prepare(taken->tan_half_x, taken->tan_half_y, taken->near_plane);
        GroundShadeRenderer::Frame shade{ao_ground_.image, ao_ground_.view, ao_extent_, ao_set_, frame.frame_slot};
        shade.tan_half_x = taken->tan_half_x;
        shade.tan_half_y = taken->tan_half_y;
        shade.depth_x = depth_x;
        shade.depth_y = depth_y;
        shade.half_mode = ao_half_ ? 1.0f : 0.0f;
        if (ground) gpu_pass(frame, "ambient occlusion ground shade");
        ground_shade_->record(cmd, shade);
        if (ground) gpu_mark(frame, "ambient occlusion ground shade");
    }
    image_barrier(cmd, ao_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    if (ao) {
        gpu_pass(frame, "ambient occlusion");
        VkRenderingAttachmentInfo target{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        target.imageView = ao_.view;
        target.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        target.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
        // The AO image's own size: half the scene's width with ao_half_ (a texel for every row and every other column).
        r.renderArea = {{0, 0}, ao_extent_};
        r.layerCount = 1;
        r.colorAttachmentCount = 1;
        r.pColorAttachments = &target;
        vkCmdBeginRendering(cmd, &r);
        VkViewport avp{0.0f, static_cast<float>(ao_extent_.height), static_cast<float>(ao_extent_.width),
                       -static_cast<float>(ao_extent_.height), 0.0f, 1.0f};
        VkRect2D ascissor{{0, 0}, ao_extent_};
        vkCmdSetViewport(cmd, 0, 1, &avp);
        vkCmdSetScissor(cmd, 0, 1, &ascissor);
        AoPush push;
        push.projection = glm::vec4(taken->tan_half_x, taken->tan_half_y, depth_x, depth_y);
        // In scene pixels at either size: the pass works on the full-size depth.
        push.params = glm::vec4(taken->radius, taken->fade_end, 0.1f * static_cast<float>(scene_extent_.height),
                                scene_options_.quality.horizons ? 1.0f + static_cast<float>(taa ? post_frame_ % 8 : 0) : 0.0f);
        // Without the mips drawn every sample reads the full-size depth.
        const int bias = ao_test.mip_bias < 0 ? ao_mips::kAoMipBias : std::min(ao_test.mip_bias, ao_mips::kAoMipBiasOff);
        const int levels = ao_test.mip_levels < 0 ? ao_mips::kAoDepthMipLevels
                                                  : std::min(ao_test.mip_levels, ao_mips::kAoDepthMipLevels);
        push.options = glm::vec4(static_cast<float>(mips ? bias : ao_mips::kAoMipBiasOff),
                                 static_cast<float>((ao_test.reference ? 1 : 0) | (ground ? 2 : 0)),
                                 static_cast<float>(levels), ao_half_ ? 1.0f : 0.0f);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao_layout_, 0, 1, &ao_pass_set_, 0, nullptr);
        vkCmdPushConstants(cmd, ao_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        gpu_mark(frame, "ambient occlusion");
    }
    image_barrier(cmd, ao_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    image_barrier(cmd, scene_resolved_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                      (merged ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VkPipelineStageFlags2{0}),
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    for (const Image* extra : {&object_motion_, &reactive_})
        if (extra->image)
            image_barrier(cmd, extra->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // The calm distance's history, over the scene with its ambient occlusion, before the bloom. Its sets hold the
    // edge fog's picture, so a frame without fog only makes that readable.
    const float fog_clear = zone_fog ? zone_fog_clear_ : -1.0f;
    VkDescriptorSet far_post_set = VK_NULL_HANDLE;
    if (far) {
        if (!zone_fog)
            image_barrier(cmd, fog_half_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        far_post_set =
            draw_far_history(frame, view->view, view->proj, *taken, {depth_x, depth_y}, ao, fog_clear, far_skip);
    }
    // The bloom, with the AO's frames; otherwise its first level is only made readable (the post set holds it).
    const float weather_bloom = static_cast<float>(zone_effects.w) / 255.0f;
    const float scene_bloom = taken ? scene_options_.bloom : 0.0f;
    const bool bloom = bloom_full_ && (weather_bloom > 0.0f || scene_bloom > 0.0f) && bloom_down_pipeline_;
    if (bloom) {
        gpu_pass(frame, "bloom");
        if (merged) bloom_compute_->record(cmd, scene_extent_, fused_fog);
        else draw_bloom(cmd);
        gpu_mark(frame, "bloom");
    } else {
        image_barrier(cmd, bloom_[0].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    // The sun shafts, which the post pass adds; in frames without them their image is only made readable (the post
    // sets hold it).
    const bool shafts_run = taken && shafts && sun_shafts_run(shafts->strength);
    if (shafts_run) {
        gpu_pass(frame, "sun shafts");
        draw_sun_shafts(cmd, *shafts);
        gpu_mark(frame, "sun shafts");
    } else {
        image_barrier(cmd, shafts_image_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    // The upscalers' passes and the post pass, to the first "upscale and post" mark below.
    gpu_pass(frame, "upscale and post");
    // The 3D view fills its rectangle (/viewport, set_scene_rect); the rest of the image is black under the UI.
    const VkRect2D area = scene_area_;
    PostPush push;
    push.exposure = std::exp2(scene_options_.exposure);
    push.tonemap = static_cast<std::uint32_t>(scene_options_.tonemap);
    push.flags = (swapchain_format_ == VK_FORMAT_B8G8R8A8_SRGB || swapchain_format_ == VK_FORMAT_R8G8B8A8_SRGB
                      ? 0u : kPostEncodeOutput) |
                 (scene_options_.dither ? kPostDither : 0u) | (ao && !taa ? kPostAo : 0u) |
                 (taken && scene_options_.distance_blur ? kPostBlur : 0u) | (ao && ao_half_ ? kPostAoHalf : 0u);
    if (far_skip) push.flags |= kPostFarSkipped;
    // The viewer's --ao-term, on the plain path: no dither (nor any other effect; post.frag returns the term).
    if (ao_test.term && !taa)
        push.flags = (push.flags & (kPostEncodeOutput | kPostAo | kPostAoHalf)) | kPostAoTerm;
    push.frame = post_frame_++;
    push.depth = glm::vec4(depth_x, depth_y, 0.0f, taken ? taken->far_plane : 0.0f);
    // The bloom is mixed in at up to 8 %.
    push.grade = glm::vec4(scene_options_.brightness, scene_options_.contrast, std::max(scene_options_.gamma, 0.1f),
                           bloom ? std::max(std::min(scene_bloom, 1.0f) * 0.08f, weather_bloom * 0.25f) : 0.0f);
    push.zone_effects = zone_effects;
    push.offset = glm::vec4(static_cast<float>(area.offset.x), static_cast<float>(area.offset.y), 0.0f, 0.0f);
    if (taken && scene_options_.quality.indirect) {
        if (!taa) push.flags |= kPostLightingPlus;
        push.offset.z = taken->tan_half_x;
        push.offset.w = taken->tan_half_y;
    }
    if (taken && mood && scene_options_.color_grade) push.mood = *mood;
    if (shafts_run) {
        push.sun = glm::vec4(shafts->uv, shafts->strength, 0.0f);
        push.sun_color = glm::vec4(shafts->color, 0.0f);
    }
    if (taken && scene_options_.quality.world_light) push.sun.w = 1.0f;
    if (fused_fog) {
        push.flags |= kPostFog;
        push.depth.z = fog_from;
    }
    if (taken && scene_options_.quality.indirect) push.sun_color.w = pack_contact_sun(taken->to_sun);
    // The temporal upscaler: temporal_prep.frag applies the AO and writes the motion at the scene's size,
    // taa_resolve.frag accumulates that into this frame's history at the view's, and the post pass below reads the
    // history in the scene's place (post_taa_sets_), at the view's size.
    VkDescriptorSet post_set = post_set_;
    // Under FSR 3.1 its upscaler takes the resolve's place (render/fsr3_upscaler.h), on the same inputs; so does an
    // upscaler provider (render/upscaler_provider.h) under External.
    const bool external = taa && scene_options_.upscaler == Upscaler::External && provider_ && !provider_failed_ &&
                          fsr3_output_.image;
    const bool fsr3 = taa && !external && scene_options_.upscaler == Upscaler::Fsr3 && fsr3_ && fsr3_output_.image;
    bool kept_history = false; // the temporal history went on from the last frame's (frame generation's test)
    if (taa) {
        const bool keep = history_valid_ && !camera_cut(prev_view_.view, view->view);
        kept_history = keep;
        fg_camera_steady_ = !history_valid_ || !camera_cut(prev_view_.view, view->view, kFrameGenMaxStep, kFrameGenMaxTurn);
        PrepPush prep;
        if (history_valid_) prep.reproject = reprojection(prev_view_.view, prev_view_.proj, view->view, view->proj);
        fg_reproject_ = prep.reproject;
        prep.depth = glm::vec4(depth_x, depth_y, 0.0f, ao ? (ao_half_ ? 2.0f : 1.0f) : 0.0f);
        // z: the draws' own motion and the reactive mask were drawn (scene_motion()); else those bindings hold float_stand_in_.
        if (taken && scene_options_.quality.indirect) {
            prep.offset = glm::vec4(taken->far_plane, static_cast<float>(push.frame % 8), push.offset.z, push.offset.w);
            prep.sun = glm::vec4(push.sun_color.w, 0.0f, 0.0f, push.sun.w);
        }
        prep.jitter = glm::vec4(jitter_ndc_, object_motion_.image ? 1.0f : 0.0f,
                                taken && scene_options_.quality.world_light ? 1.0f : 0.0f);
        const Image* prep_targets[2] = {&lit_, &motion_};
        const VkPipeline pipeline = prepared_motion_format_ == kMotionFormat ? prep_pipeline_ : compact_prep_pipeline_;
        draw_into(cmd, prep_targets, scene_extent_, pipeline, prep_layout_, post_set_, &prep, sizeof(prep));
        if (fsr3 || external) {
            const float scale = static_cast<float>(scene_extent_.width) / static_cast<float>(std::max(view_extent_.width, 1u));
            const std::uint32_t phases = jitter_phases(scale);
            // The camera's planes and vertical field of view, from the plain projection (FlyCamera::projection:
            // reverse Z, p[2][2] = n / (f - n), p[3][2] = f n / (f - n)).
            float near_plane = 1.0f, far_plane = 1000.0f, fov_y = 1.0f;
            const glm::mat4& pr = view->proj;
            if (pr[2][2] > 0.0f && pr[1][1] > 0.0f) {
                far_plane = pr[3][2] / pr[2][2];
                near_plane = pr[2][2] * far_plane / (1.0f + pr[2][2]);
                fov_y = 2.0f * std::atan(1.0f / pr[1][1]);
            }
            const auto now = std::chrono::steady_clock::now();
            const float sharpness = std::clamp(scene_options_.sharpness, 0.0f, 1.0f);
            if (fsr3) {
                Fsr3Upscaler::Inputs in;
                in.color = lit_.view;
                in.depth = depth.view;
                in.motion = motion_.view;
                // The reactive mask (R8 at the scene's size, 0..1, SHADER_READ_ONLY_OPTIMAL): the blended and additive
                // draws' (scene_motion()); none without independentBlend, FSR's default 0.
                in.reactive = reactive_.view;
                in.output = fsr3_output_.image;
                in.output_view = fsr3_output_.view;
                Fsr3Upscaler::Params fp;
                fp.frame_slot = frame.frame_slot;
                fp.jitter = jitter_px_;
                fp.jitter_phases = phases;
                fp.near_plane = near_plane;
                fp.far_plane = far_plane;
                fp.fov_y = fov_y;
                if (fsr3_last_.time_since_epoch().count() != 0)
                    fp.frame_seconds = std::chrono::duration<float>(now - fsr3_last_).count();
                fsr3_last_ = now;
                if (temporal_frame_seconds_ > 0.0f) fp.frame_seconds = temporal_frame_seconds_;
                fp.reset = !keep;
                // FSR's own RCAS stays off: the client's sharpens after the post pass (temporal_sharpening).
                fp.sharpness = 0.0f;
                fsr3_->dispatch(cmd, in, fp);
            } else {
                run_provider(cmd, frame, depth, keep, phases, near_plane, far_plane, fov_y, push.exposure, sharpness, now);
            }
            if (external && provider_failed_) {
                kept_history = false;
                fg_camera_steady_ = false;
                if (ao) push.flags |= kPostAo;
                if (taken && scene_options_.quality.indirect) push.flags |= kPostLightingPlus;
            } else {
                post_set = post_fsr3_set_;
            }
        } else {
            // The history read: one never written (or dropped) is only made readable; the resolve does not look at it.
            const Image& prev = history_[history_index_ ^ 1];
            if (!keep)
                image_barrier(cmd, prev.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            ResolvePush resolve;
            resolve.sizes = glm::vec4(static_cast<float>(scene_extent_.width), static_cast<float>(scene_extent_.height),
                                      static_cast<float>(view_extent_.width), static_cast<float>(view_extent_.height));
            resolve.jitter = glm::vec4(jitter_px_, push.exposure, keep ? 0.0f : 1.0f);
            resolve.params = glm::vec4(kHistoryMaxWeight, 0.0f, 0.0f, 0.0f);
            draw_into(cmd, history_[history_index_], view_extent_, resolve_pipeline_, resolve_layout_,
                      resolve_sets_[history_index_], &resolve, sizeof(resolve));
            post_set = post_taa_sets_[history_index_];
            history_index_ ^= 1;
        }
        prev_view_ = *view;
        history_valid_ = !(external && provider_failed_);
    }
    // Below a render scale of 1 without it, FSR 1: the post pass's picture at the scene's size (encoded, as EASU wants
    // it; the dither waits for the last pass, or EASU would enlarge it), EASU's upscale of it to the view's size, then
    // RCAS sharpens that into the swapchain below. Fast (fast_upscale()) leaves out EASU: RCAS sharpens the post
    // pass's picture at the scene's size and upscale_bilinear.frag brings it to the swapchain. Under a temporal
    // upscaler (FSR 3.1's included) RCAS alone sharpens the post pass's picture at the view's size, when sharpness is
    // above 0 (temporal_sharpening).
    // The non-temporal path post-processes at scene resolution before scaling. Direct texelFetch at
    // view resolution would read past the scene when a provider fails below native scale.
    const bool temporal_output = taa && !(external && provider_failed_);
    const bool fsr = !temporal_output && upscaling() && post_pipeline_;
    const bool fast = fsr && fast_upscale();
    // A provider that sharpens itself (HAILSTONE_UPSCALER_SHARPENS) has done it; any other temporal upscaler gets RCAS.
    const bool provider_sharpens = external && provider_ && provider_->sharpens();
    const Sharpening sharpening =
        temporal_sharpening(scene_options_.upscaler, provider_sharpens, scene_options_.sharpness);
    const bool client_rcas = sharpening == Sharpening::ClientRcas;
    const bool sharpen = fsr || (temporal_output && client_rcas && upscaled_.image);
    UpscalePush up;
    if (temporal_output && sharpen) {
        PostPush source = push;
        source.flags = (push.flags & ~kPostDither) | kPostEncodeOutput;
        source.offset.x = source.offset.y = 0.0f;
        draw_into(cmd, upscaled_, view_extent_, post_upscale_pipeline_, post_layout_, post_set, &source, sizeof(source));
    }
    if (sharpen) {
        up.offset = push.offset;
        up.sharpness = std::clamp(scene_options_.sharpness, 0.0f, 1.0f);
        up.flags = push.flags & (kPostEncodeOutput | kPostDither);
        up.frame = push.frame;
    }
    // SMAA (smaa_preset_): the post pass draws into smaa_color_ instead, at the scene's size and display-encoded
    // (dithered unless FSR 1's RCAS dithers at the end), and SMAA's blend writes where the post pass would have:
    // FSR 1's source here, or the swapchain below. Its passes are timed as "smaa".
    const bool smaa = smaa_preset_ != SmaaPreset::Off && smaa_color_.image && !temporal_output;
    if (smaa) {
        PostPush source = push;
        source.flags = (fsr ? push.flags & ~kPostDither : push.flags) | kPostEncodeOutput;
        source.offset.x = source.offset.y = 0.0f;
        if (far) source.depth.z = fog_clear; // steady_post.frag's alone
        draw_into(cmd, smaa_color_, scene_extent_, far ? post_steady_pipeline_ : post_smaa_pipeline_, post_layout_,
                  far ? far_post_set : post_set_, &source, sizeof(source));
        gpu_mark(frame, "upscale and post");
        gpu_pass(frame, "smaa");
        draw_smaa_weights(cmd);
        if (fsr) {
            draw_smaa_blend(cmd, &upscale_source_, glm::vec2(0.0f), kPostEncodeOutput);
            gpu_mark(frame, "smaa");
            gpu_pass(frame, "upscale and post");
        }
    }
    if (fsr) {
        if (!smaa) {
            PostPush source = push;
            source.flags = (push.flags & ~kPostDither) | kPostEncodeOutput;
            source.offset.x = source.offset.y = 0.0f;
            draw_into(cmd, upscale_source_, scene_extent_, post_upscale_pipeline_, post_layout_, post_set_, &source,
                      sizeof(source));
        }
        up.sizes = glm::vec4(static_cast<float>(scene_extent_.width), static_cast<float>(scene_extent_.height),
                             static_cast<float>(view_extent_.width), static_cast<float>(view_extent_.height));
        if (fast) {
            if (up.sharpness > 0.0f) {
                UpscalePush into = up;
                into.offset = glm::vec4(0.0f);
                into.flags = kPostEncodeOutput; // the bilinear pass adds the dither
                draw_into(cmd, upscaled_, scene_extent_, fast_rcas_pipeline_, upscale_layout_, easu_set_, &into,
                          sizeof(into));
            }
        } else {
            draw_into(cmd, upscaled_, view_extent_, easu_pipeline_, upscale_layout_, easu_set_, &up, sizeof(up));
        }
    }

    if (frame_gen_active()) {
        // Frame generation: the picture without the UI into this frame's picture (display-encoded, dithered), and the
        // UI into its own image below instead of the swapchain; end_frame composites them (finish_frame_gen).
        const Image& picture = pictures_[picture_index_];
        if (sharpen) {
            UpscalePush into = up;
            into.offset = glm::vec4(0.0f);
            into.flags = kPostEncodeOutput | (push.flags & kPostDither);
            draw_into(cmd, picture, view_extent_, rcas_picture_pipeline_, upscale_layout_, rcas_set_, &into, sizeof(into));
        } else {
            PostPush into = push;
            into.flags |= kPostEncodeOutput;
            into.offset.x = into.offset.y = 0.0f;
            draw_into(cmd, picture, view_extent_, post_upscale_pipeline_, post_layout_, post_set, &into, sizeof(into));
        }
        gpu_mark(frame, "upscale and post");
        gpu_pass(frame, "UI"); // to end_frame's mark
        fg_temporal_ = temporal_output;
        fg_history_kept_ = kept_history;
        // The UI's image: cleared to nothing; the UI's blending leaves its colour premultiplied and its alpha the
        // coverage (fg_composite.frag).
        image_barrier(cmd, overlay_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        begin_overlay_rendering(cmd, overlay_.view, VK_ATTACHMENT_LOAD_OP_CLEAR, 0.0f);
        VkViewport uvp{static_cast<float>(area.offset.x), static_cast<float>(area.offset.y + static_cast<std::int32_t>(area.extent.height)),
                       static_cast<float>(area.extent.width), -static_cast<float>(area.extent.height), 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &uvp);
        vkCmdSetScissor(cmd, 0, 1, &area);
        overlay_open_ = true;
        return;
    }

    image_barrier(cmd, images_[frame.image_index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const bool whole = area.extent.width == extent_.width && area.extent.height == extent_.height;
    // A streamed frame must contain no pixels left by a previous UI, even if a post pass is unavailable.
    const VkAttachmentLoadOp load = whole && !stream.slot.requested() ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                                                                     : VK_ATTACHMENT_LOAD_OP_CLEAR;
    begin_overlay_rendering(cmd, views_[frame.image_index], load, 1.0f); // the post pass covers the 3D view

    VkViewport vp{static_cast<float>(area.offset.x), static_cast<float>(area.offset.y + static_cast<std::int32_t>(area.extent.height)),
                  static_cast<float>(area.extent.width), -static_cast<float>(area.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &area);
    if (sharpen && fast) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upscale_bilinear_pipeline_);
        VkDescriptorSet source = up.sharpness > 0.0f ? rcas_set_ : easu_set_;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upscale_layout_, 0, 1, &source, 0, nullptr);
        vkCmdPushConstants(cmd, upscale_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(up), &up);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    } else if (sharpen) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rcas_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, upscale_layout_, 0, 1, &rcas_set_, 0, nullptr);
        vkCmdPushConstants(cmd, upscale_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(up), &up);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    } else if (smaa) {
        draw_smaa_blend(cmd, nullptr, glm::vec2(static_cast<float>(area.offset.x), static_cast<float>(area.offset.y)),
                        push.flags & kPostEncodeOutput);
    } else if (post_pipeline_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, post_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout_, 0, 1, &post_set, 0, nullptr);
        vkCmdPushConstants(cmd, post_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    gpu_mark(frame, smaa && !fsr ? "smaa" : "upscale and post");
    if (stream.slot.requested()) {
        gpu_pass(frame, "stream readback");
        copy_stream(frame, stream);
        gpu_mark(frame, "stream readback");
    }
    gpu_pass(frame, "UI"); // the UI draws into this rendering, to end_frame's mark
}

void VkContext::begin_overlay_rendering(VkCommandBuffer cmd, VkImageView view, VkAttachmentLoadOp load,
                                        float clear_alpha) {
    VkRenderingAttachmentInfo target{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    target.imageView = view;
    target.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    target.loadOp = load;
    target.clearValue.color = {{0.0f, 0.0f, 0.0f, clear_alpha}};
    target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, extent_};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &target;
    vkCmdBeginRendering(cmd, &rendering);
}

bool VkContext::begin_hud_cache(const FrameInfo& frame) {
    if (!hud_cache_supported()) return false;
    if (!hud_cache_.image) {
        try {
            create_hud_cache();
        } catch (const std::exception& e) {
            hud_cache_failed_ = true;
            log::warn("HUD refresh limit: could not allocate its image ({}); drawing directly", e.what());
            return false;
        }
    }
    begin_overlay(frame);
    vkCmdEndRendering(frame.cmd);
    hud_cache_valid_ = false;
    // Prior frames can still be sampling the same image on this queue. Wait for their shader reads before repainting.
    image_barrier(frame.cmd, hud_cache_.image, VK_IMAGE_ASPECT_COLOR_BIT,
                  hud_cache_initialized_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  hud_cache_initialized_ ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE,
                  hud_cache_initialized_ ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : VK_ACCESS_2_NONE,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    begin_overlay_rendering(frame.cmd, hud_cache_.view, VK_ATTACHMENT_LOAD_OP_CLEAR, 0.0f);
    return true;
}

void VkContext::end_hud_cache(const FrameInfo& frame) {
    vkCmdEndRendering(frame.cmd);
    image_barrier(frame.cmd, hud_cache_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    hud_cache_initialized_ = hud_cache_valid_ = true;

    // Load the scene (or the transparent frame-generation overlay) that begin_overlay left behind.
    const VkImage target = overlay_open_ ? overlay_.image : images_[frame.image_index];
    const VkImageView view = overlay_open_ ? overlay_.view : views_[frame.image_index];
    image_barrier(frame.cmd, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    begin_overlay_rendering(frame.cmd, view, VK_ATTACHMENT_LOAD_OP_LOAD, 0.0f);
}

void VkContext::composite_hud_cache(const FrameInfo& frame) {
    if (!hud_cache_valid_) return;
    begin_overlay(frame);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f,
                              1.0f};
    const VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(frame.cmd, 0, 1, &viewport);
    vkCmdSetScissor(frame.cmd, 0, 1, &scissor);
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_cache_pipeline_);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_cache_layout_, 0, 1, &hud_cache_set_, 0,
                            nullptr);
    vkCmdDraw(frame.cmd, 3, 1, 0, 0);
}

void VkContext::draw_into(VkCommandBuffer cmd, const Image& target, VkExtent2D extent, VkPipeline pipeline,
                          VkPipelineLayout layout, VkDescriptorSet set, const void* push, std::uint32_t push_size) {
    const Image* targets[1] = {&target};
    draw_into(cmd, targets, extent, pipeline, layout, set, push, push_size);
}

void VkContext::draw_into(VkCommandBuffer cmd, std::span<const Image* const> targets, VkExtent2D extent,
                          VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet set, const void* push,
                          std::uint32_t push_size) {
    // At most kMaxDrawTargets attachments (the temporal prep writes two): a fixed array, as this runs several
    // times a frame.
    std::array<VkRenderingAttachmentInfo, kMaxDrawTargets> atts{};
    std::uint32_t att_count = 0;
    if (targets.size() > kMaxDrawTargets) throw std::logic_error("draw_into: too many targets");
    for (const Image* target : targets) {
        // The previous frame read it.
        image_barrier(cmd, target->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = target->view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        atts[att_count++] = att;
    }
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{0, 0}, extent};
    r.layerCount = 1;
    r.colorAttachmentCount = att_count;
    r.pColorAttachments = atts.data();
    vkCmdBeginRendering(cmd, &r);
    VkViewport vp{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, push_size, push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    for (const Image* target : targets)
        image_barrier(cmd, target->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void VkContext::draw_sun_shafts(VkCommandBuffer cmd, const SunShafts& shafts) {
    const float aspect = static_cast<float>(scene_extent_.width) / static_cast<float>(scene_extent_.height);
    const glm::vec4 sun(shafts.uv, aspect, 0.0f);
    draw_into(cmd, sky_cover_, shafts_extent_, sky_cover_pipeline_, ao_mips_layout_, ao_set_, &sun, sizeof(sun));
    draw_into(cmd, shafts_image_, shafts_extent_, sun_shafts_pipeline_, ao_mips_layout_, shafts_set_, &sun,
              sizeof(sun));
}

void VkContext::draw_bloom(VkCommandBuffer cmd) {
    auto pass = [&](VkPipeline pipeline, std::uint32_t target, std::uint32_t source_set, VkExtent2D source,
                    bool load, bool first) {
        VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = bloom_[target].view;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        const VkExtent2D e = bloom_extent_[target];
        VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
        r.renderArea = {{0, 0}, e};
        r.layerCount = 1;
        r.colorAttachmentCount = 1;
        r.pColorAttachments = &att;
        vkCmdBeginRendering(cmd, &r);
        VkViewport vp{0.0f, 0.0f, static_cast<float>(e.width), static_cast<float>(e.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, e};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        BloomPush push;
        push.texel = glm::vec2(1.0f / static_cast<float>(source.width), 1.0f / static_cast<float>(source.height));
        push.target = glm::vec2(1.0f / static_cast<float>(e.width), 1.0f / static_cast<float>(e.height));
        push.first = first ? 1u : 0u;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bloom_layout_, 0, 1, &bloom_sets_[source_set], 0,
                                nullptr);
        vkCmdPushConstants(cmd, bloom_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        image_barrier(cmd, bloom_[target].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    };
    // Down: the scene into level 0, each level into the next.
    for (std::uint32_t i = 0; i < kBloomLevels; ++i) {
        image_barrier(cmd, bloom_[i].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        pass(bloom_down_pipeline_, i, i, i == 0 ? scene_extent_ : bloom_extent_[i - 1], false, i == 0);
    }
    // Up: each level spread onto the one above it.
    for (std::uint32_t i = kBloomLevels - 1; i-- > 0;) {
        image_barrier(cmd, bloom_[i].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        pass(bloom_up_pipeline_, i, i + 2, bloom_extent_[i + 1], true, false);
    }
}

void VkContext::create_smaa(SmaaPreset preset, const std::filesystem::path& shader_dir) try {
    if (!smaa_layout_) {
        // One layout for the three passes: three samplers, each pass reading what it needs (smaa_sets_).
        std::array<VkDescriptorSetLayoutBinding, kSmaaBindings> b{};
        for (std::uint32_t i = 0; i < kSmaaBindings; ++i)
            b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = kSmaaBindings;
        li.pBindings = b.data();
        check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &smaa_set_layout_), smaa_set_layout_,
                      "vkCreateDescriptorSetLayout (SMAA)");
        const auto sets = static_cast<std::uint32_t>(kSmaaSets);
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * kSmaaBindings};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = sets;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &size;
        check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &smaa_pool_), smaa_pool_,
                      "vkCreateDescriptorPool (SMAA)");
        std::array<VkDescriptorSetLayout, kSmaaSets> layouts;
        layouts.fill(smaa_set_layout_);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = smaa_pool_;
        ai.descriptorSetCount = sets;
        ai.pSetLayouts = layouts.data();
        vk_check(vkAllocateDescriptorSets(device_, &ai, smaa_sets_.data()), "vkAllocateDescriptorSets (SMAA)");
        VkPushConstantRange pc{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SmaaPush)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &smaa_set_layout_;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pc;
        check_created(vkCreatePipelineLayout(device_, &pli, nullptr, &smaa_layout_), smaa_layout_,
                      "vkCreatePipelineLayout (SMAA)");
        UploadBatch batch(*this);
        smaa_area_ = batch.texture(smaa_area_image(), TextureUse::Data);
        smaa_search_ = batch.texture(smaa_search_image(), TextureUse::Data);
        batch.submit();
        const PipelineShader vs(device_, shader_dir / "post.vert.spv");
        const PipelineShader post(device_, shader_dir / post_shader());
        const PipelineShader blend(device_, shader_dir / "smaa_blend.frag.spv");
        post_smaa_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, post_layout_, vs, post, kSmaaColorFormat);
        smaa_blend_pipeline_ =
            fullscreen_pipeline(device_, pipeline_cache_, smaa_layout_, vs, blend, swapchain_format_);
        smaa_blend_source_pipeline_ =
            fullscreen_pipeline(device_, pipeline_cache_, smaa_layout_, vs, blend, kUpscaleFormat);
        write_smaa_descriptors();
    }
    create_smaa_pipelines(preset, shader_dir);
} catch (...) {
    // Made again whole by the next try: the one-time part is skipped once smaa_layout_ is set.
    destroy_smaa();
    throw;
}

void VkContext::create_smaa_pipelines(SmaaPreset preset, const std::filesystem::path& shader_dir) {
    if (smaa_edges_pipeline_) vkDestroyPipeline(device_, smaa_edges_pipeline_, nullptr);
    if (smaa_weights_pipeline_) vkDestroyPipeline(device_, smaa_weights_pipeline_, nullptr);
    smaa_edges_pipeline_ = smaa_weights_pipeline_ = VK_NULL_HANDLE;
    smaa_pipelines_preset_ = SmaaPreset::Off;
    // cmake/Shaders.cmake's names: smaa_<pass>_<preset>.frag.spv.
    const std::string name(smaa_preset_name(preset));
    const PipelineShader vs(device_, shader_dir / "post.vert.spv");
    const PipelineShader edges(device_, shader_dir / std::format("smaa_edges_{}.frag.spv", name));
    const PipelineShader weights(device_, shader_dir / std::format("smaa_weights_{}.frag.spv", name));
    smaa_edges_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, smaa_layout_, vs, edges, kSmaaEdgesFormat);
    smaa_weights_pipeline_ =
        fullscreen_pipeline(device_, pipeline_cache_, smaa_layout_, vs, weights, kSmaaWeightsFormat);
    smaa_pipelines_preset_ = preset;
}

void VkContext::destroy_smaa() {
    for (VkPipeline* p : {&post_smaa_pipeline_, &smaa_edges_pipeline_, &smaa_weights_pipeline_, &smaa_blend_pipeline_,
                          &smaa_blend_source_pipeline_}) {
        if (*p) vkDestroyPipeline(device_, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (smaa_layout_) vkDestroyPipelineLayout(device_, smaa_layout_, nullptr);
    if (smaa_pool_) vkDestroyDescriptorPool(device_, smaa_pool_, nullptr); // its sets with it
    if (smaa_set_layout_) vkDestroyDescriptorSetLayout(device_, smaa_set_layout_, nullptr);
    smaa_layout_ = VK_NULL_HANDLE;
    smaa_pool_ = VK_NULL_HANDLE;
    smaa_set_layout_ = VK_NULL_HANDLE;
    smaa_sets_ = {};
    smaa_area_.destroy(device_, allocator_);
    smaa_search_.destroy(device_, allocator_);
    smaa_area_ = {};
    smaa_search_ = {};
    smaa_pipelines_preset_ = SmaaPreset::Off;
}

void VkContext::create_smaa_targets() {
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    // The picture is written and its edges read as UNORM (display values), the blend reads it as sRGB (linear).
    const std::array<VkFormat, 2> color_views{kSmaaColorFormat, kSmaaColorSrgbFormat};
    VkImageFormatListCreateInfo view_list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    view_list.viewFormatCount = static_cast<std::uint32_t>(color_views.size());
    view_list.pViewFormats = color_views.data();
    smaa_color_ = create_target(kSmaaColorFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, {},
                                &view_list);
    smaa_color_srgb_ =
        create_image_view(device_, smaa_color_.image, kSmaaColorSrgbFormat, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    smaa_edges_ = create_target(kSmaaEdgesFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    smaa_weights_ = create_target(kSmaaWeightsFormat, kUsage, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    write_smaa_descriptors();
}

void VkContext::destroy_smaa_targets() {
    if (smaa_color_srgb_) vkDestroyImageView(device_, smaa_color_srgb_, nullptr);
    smaa_color_srgb_ = VK_NULL_HANDLE;
    destroy_target(smaa_color_);
    destroy_target(smaa_edges_);
    destroy_target(smaa_weights_);
}

void VkContext::write_smaa_descriptors() {
    if (!smaa_sets_[0] || !smaa_color_srgb_ || !smaa_edges_.view || !smaa_weights_.view) return;
    // Linear and clamped throughout, as the reference asks: its reads land on texel centres where they want one
    // texel, and between two where they mix them.
    constexpr VkImageLayout kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkSampler sampler = post_linear_sampler_;
    const std::array<std::array<VkImageView, kSmaaBindings>, kSmaaSets> views{{
        {smaa_color_.view, smaa_area_.view, smaa_search_.view},    // the edges (the last two unread)
        {smaa_edges_.view, smaa_area_.view, smaa_search_.view},    // the weights
        {smaa_color_srgb_, smaa_weights_.view, smaa_search_.view}, // the blend (the last unread)
    }};
    constexpr std::size_t kWrites = kSmaaSets * kSmaaBindings;
    std::array<VkDescriptorImageInfo, kWrites> images{};
    std::array<VkWriteDescriptorSet, kWrites> w{};
    std::size_t n = 0;
    for (std::size_t set = 0; set < views.size(); ++set)
        for (std::size_t binding = 0; binding < views[set].size(); ++binding, ++n) {
            images[n] = {sampler, views[set][binding], kRead};
            w[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[n].dstSet = smaa_sets_[set];
            w[n].dstBinding = static_cast<std::uint32_t>(binding);
            w[n].descriptorCount = 1;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[n].pImageInfo = &images[n];
        }
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(n), w.data(), 0, nullptr);
}

void VkContext::draw_smaa_weights(VkCommandBuffer cmd) {
    SmaaPush push = smaa_push(scene_extent_);
    // The edges: cleared, as the pass leaves the pixels without one.
    image_barrier(cmd, smaa_edges_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = smaa_edges_.view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{0, 0}, scene_extent_};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &att;
    vkCmdBeginRendering(cmd, &r);
    VkViewport vp{0.0f, 0.0f, static_cast<float>(scene_extent_.width), static_cast<float>(scene_extent_.height), 0.0f,
                  1.0f};
    VkRect2D scissor{{0, 0}, scene_extent_};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_edges_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout_, 0, 1, &smaa_sets_[0], 0, nullptr);
    vkCmdPushConstants(cmd, smaa_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, smaa_edges_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // The weights: every pixel written.
    draw_into(cmd, smaa_weights_, scene_extent_, smaa_weights_pipeline_, smaa_layout_, smaa_sets_[1], &push,
              sizeof(push));
}

void VkContext::draw_smaa_blend(VkCommandBuffer cmd, const Image* target, glm::vec2 origin, std::uint32_t flags) {
    SmaaPush push = smaa_push(scene_extent_);
    push.offset = glm::vec4(origin, 0.0f, 0.0f);
    push.flags = flags;
    if (target) {
        draw_into(cmd, *target, scene_extent_, smaa_blend_source_pipeline_, smaa_layout_, smaa_sets_[2], &push,
                  sizeof(push));
        return;
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_blend_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, smaa_layout_, 0, 1, &smaa_sets_[2], 0, nullptr);
    vkCmdPushConstants(cmd, smaa_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void VkContext::create_frame_gen(const std::filesystem::path& shader_dir) {
    frame_gen_ = std::make_unique<FrameGen>(device_, allocator_, pipeline_cache_, shader_dir);
    const PipelineShader vs(device_, shader_dir / "post.vert.spv");
    const PipelineShader synth(device_, shader_dir / "fg_synth.frag.spv");
    const PipelineShader composite(device_, shader_dir / "fg_composite.frag.spv");
    const PipelineShader rcas(device_, shader_dir / "fsr_rcas.frag.spv");
    fg_synth_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, frame_gen_->synth_layout(), vs, synth, kUpscaleFormat);
    fg_composite_pipeline_ =
        fullscreen_pipeline(device_, pipeline_cache_, frame_gen_->composite_layout(), vs, composite, swapchain_format_);
    rcas_picture_pipeline_ = fullscreen_pipeline(device_, pipeline_cache_, upscale_layout_, vs, rcas, kUpscaleFormat);
    if (timestamp_period_ns_ > 0.0f) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 2 * kFramesInFlight;
        const auto result = vkCreateQueryPool(device_, &qi, nullptr, &fg_queries_);
        if (result != VK_SUCCESS) {
            fg_queries_ = VK_NULL_HANDLE;
            if (result == VK_ERROR_DEVICE_LOST) vk_check(result, "frame generation queries");
        }
    }
    fg_query_state_.fill(0);
    fg_stats_ = FrameGenStats{};
}

void VkContext::destroy_frame_gen() {
    for (VkPipeline* p : {&fg_synth_pipeline_, &fg_composite_pipeline_, &rcas_picture_pipeline_}) {
        if (*p) vkDestroyPipeline(device_, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    frame_gen_.reset();
    if (fg_queries_) vkDestroyQueryPool(device_, fg_queries_, nullptr);
    fg_queries_ = VK_NULL_HANDLE;
    picture_ready_ = false;
}

std::string VkContext::fsr3_timing() const {
    return fsr3_ ? fsr3_->timing_summary() : std::string{};
}

void VkContext::read_frame_gen_time(std::uint32_t frame_slot) {
    // The slot's last frame is done (begin_frame waited for its fence), so its timestamps are there unless the
    // device dropped them; nothing is waited for.
    if (!fg_queries_ || fg_query_state_[frame_slot] == 0) return;
    std::array<std::uint64_t, 2> t{};
    if (vkGetQueryPoolResults(device_, fg_queries_, 2 * frame_slot, 2, sizeof t, t.data(), sizeof(std::uint64_t),
                              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return;
    const auto ticks = gpu_tick_delta(t[0], t[1], timestamp_bits_);
    const float ms = static_cast<float>(static_cast<double>(ticks) * timestamp_period_ns_ / 1.0e6);
    (fg_query_state_[frame_slot] == 2 ? fg_stats_.gpu_ms : fg_stats_.gpu_real_ms) = ms;
}

void VkContext::gpu_pass(const FrameInfo& frame, const char* name) {
    if (recording_ && name) pass_label_.open(frame.cmd, name);
}

void VkContext::end_gpu_pass(const FrameInfo& frame, const char* name) {
    const char* open = pass_label_.name();
    if (pass_label_.close(frame.cmd, name) || !name) return;
    static bool warned = false;
    if (!std::exchange(warned, true))
        log::warn("VkContext: the pass label \"{}\" was closed by the mark \"{}\"", open, name);
}

void VkContext::gpu_mark(const FrameInfo& frame, const char* name) {
    if (recording_) end_gpu_pass(frame, name);
    if (recording_ && name) remember_marker(name);
    if (recording_) pass_counters_.mark(frame.cmd, name);
    if (name && frame_dump_.recording()) frame_dump_.line(std::format("pass {}", name));
    if (!recording_ || !gpu_timing_ || !gpu_started_[frame.frame_slot]) return;
    auto& marks = gpu_marks_[frame.frame_slot];
    if (marks.size() >= kMaxGpuMarks) return;
    marks.push_back(name);
    vkCmdWriteTimestamp2(frame.cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gpu_queries_,
                         (kMaxGpuMarks + 1) * frame.frame_slot + static_cast<std::uint32_t>(marks.size()));
}

int VkContext::reserve_gpu_mark(const FrameInfo& frame, const char* name) {
    if (recording_ && name) remember_marker(name);
    if (name && frame_dump_.recording()) frame_dump_.line(std::format("pass {}", name));
    if (!recording_ || !gpu_timing_ || !gpu_started_[frame.frame_slot]) return -1;
    auto& marks = gpu_marks_[frame.frame_slot];
    if (marks.size() >= kMaxGpuMarks) return -1;
    marks.push_back(name);
    return static_cast<int>((kMaxGpuMarks + 1) * frame.frame_slot + static_cast<std::uint32_t>(marks.size()));
}

void VkContext::write_gpu_mark(VkCommandBuffer cmd, int query) const {
    if (query < 0) return;
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, gpu_queries_, static_cast<std::uint32_t>(query));
}

void VkContext::read_gpu_marks(std::uint32_t frame_slot) {
    auto& marks = gpu_marks_[frame_slot];
    const bool started = gpu_started_[frame_slot];
    gpu_started_[frame_slot] = false;
    if (!started || marks.empty() || !gpu_queries_) {
        marks.clear();
        return;
    }
    // Done, as read_frame_gen_time's: nothing is waited for, and a result the device did not give is dropped.
    std::array<std::uint64_t, kMaxGpuMarks + 1> ticks{};
    const auto n = static_cast<std::uint32_t>(marks.size()) + 1u;
    if (vkGetQueryPoolResults(device_, gpu_queries_, (kMaxGpuMarks + 1) * frame_slot, n, sizeof(std::uint64_t) * n,
                              ticks.data(), sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        render::gpu_sections(marks, std::span(ticks).first(n), timestamp_period_ns_, timestamp_bits_, gpu_sections_);
        ++gpu_sections_serial_;
        if (gpu_clock_ && core::profile::connected()) profile_gpu_marks(marks, std::span(ticks).first(n));
    }
    marks.clear();
}

void VkContext::profile_gpu_marks(std::span<const char* const> names, std::span<const std::uint64_t> ticks) const {
    using Clock = std::chrono::steady_clock;
    VkCalibratedTimestampInfoEXT info{VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT};
    info.timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
    std::uint64_t now_tick = 0, deviation = 0;
    const auto before = Clock::now();
    if (vkGetCalibratedTimestampsEXT(device_, 1, &info, &now_tick, &deviation) != VK_SUCCESS) return;
    // The counter was read somewhere in that call: its middle is off by half of it at most.
    const auto read_at = before + (Clock::now() - before) / 2;
    std::array<std::int64_t, kMaxGpuMarks + 1> times{};
    render::gpu_times(ticks, now_tick, timestamp_period_ns_, timestamp_bits_,
                      std::chrono::nanoseconds(read_at.time_since_epoch()).count(), times);
    core::profile::gpu_passes(names, std::span(times).first(ticks.size()));
}

FrameGenStats VkContext::frame_gen_stats() const {
    FrameGenStats s = fg_stats_;
    s.requested = frame_gen_requested_;
    s.active = frame_gen_active();
    s.no_motion = frame_gen_requested_ && !scene_options_.frame_gen;
    s.images = static_cast<std::uint32_t>(images_.size());
    s.min_images = min_image_count_;
    s.waits = frame_gen_fits(s.images, s.min_images);
    s.present_mode = present_mode_;
    return s;
}

void VkContext::bind_frame_gen() {
    if (!frame_gen_ || !overlay_.image) return;
    FrameGen::Views v;
    v.depth = (depth_resolved_.image ? depth_resolved_ : depth_).view;
    v.motion = motion_.view;
    v.reactive = reactive_.view;
    v.placeholder = float_stand_in_.view;
    v.pictures = {pictures_[0].view, pictures_[1].view};
    v.generated = generated_.view;
    v.overlay = overlay_.view;
    v.nearest = post_sampler_;
    v.linear = post_linear_sampler_;
    frame_gen_->bind(v);
}

void VkContext::composite_into(VkCommandBuffer cmd, std::uint32_t image_index, VkDescriptorSet set) {
    image_barrier(cmd, images_[image_index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = views_[image_index];
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // the composite covers the whole image
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{0, 0}, extent_};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &color;
    vkCmdBeginRendering(cmd, &r);
    VkViewport vp{0.0f, 0.0f, static_cast<float>(extent_.width), static_cast<float>(extent_.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    FrameGen::CompositePush push;
    push.area[0] = static_cast<float>(scene_area_.offset.x);
    push.area[1] = static_cast<float>(scene_area_.offset.y);
    push.area[2] = static_cast<float>(scene_area_.extent.width);
    push.area[3] = static_cast<float>(scene_area_.extent.height);
    push.flags = swapchain_format_ == VK_FORMAT_B8G8R8A8_SRGB || swapchain_format_ == VK_FORMAT_R8G8B8A8_SRGB ? 1u : 0u;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fg_composite_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, frame_gen_->composite_layout(), 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, frame_gen_->composite_layout(), VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

std::optional<std::uint32_t> VkContext::finish_frame_gen(const FrameInfo& frame, bool readback, bool& synthesized) {
    VkCommandBuffer cmd = frame.cmd;
    image_barrier(cmd, overlay_.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    const std::uint32_t slot = picture_index_;
    read_frame_gen_time(frame.frame_slot);
    if (fg_queries_) {
        vkCmdResetQueryPool(cmd, fg_queries_, 2 * frame.frame_slot, 2);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, fg_queries_, 2 * frame.frame_slot);
    }
    fg_stats_.pacing_wait_ms = 0.0f;
    FrameGenState state;
    state.enabled = true;
    state.temporal_frame = fg_temporal_;
    state.history_kept = fg_history_kept_;
    state.camera_steady = fg_camera_steady_;
    state.previous_ready = picture_ready_;
    std::optional<std::uint32_t> generated;
    const bool ready = frame_gen_ready(state);
    if (ready || frame_gen_repeat(state)) {
        // A second image for the in-between frame (or the real one again). With min + 2 images it may be waited for (FIFO frees one each
        // refresh: that wait is what holds the game at half the refresh); with fewer, only taken when free.
        const std::uint64_t timeout =
            frame_gen_fits(static_cast<std::uint32_t>(images_.size()), min_image_count_) ? 1'000'000'000u : 0;
        std::uint32_t index = 0;
        const auto wait_from = std::chrono::steady_clock::now();
        const VkResult r = vkAcquireNextImageKHR(device_, swapchain_, timeout,
                                                 frames_[frame.frame_slot].generated_available, VK_NULL_HANDLE, &index);
        fg_stats_.pacing_wait_ms =
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - wait_from).count();
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
            if (r == VK_SUBOPTIMAL_KHR) resize_pending_ |= suboptimal_.observe();
            if (ready && !provider_in_between(cmd, slot)) {
                frame_gen_->record_motion(cmd, kFrameGenTime, fg_reproject_, jitter_ndc_);
                FrameGen::SynthPush push;
                push.view_w = static_cast<float>(view_extent_.width);
                push.view_h = static_cast<float>(view_extent_.height);
                push.t = kFrameGenTime;
                push.reactive = reactive_.image ? 1.0f : 0.0f;
                draw_into(cmd, generated_, view_extent_, fg_synth_pipeline_, frame_gen_->synth_layout(),
                          frame_gen_->synth_set(slot), &push, sizeof(push));
            }
            composite_into(cmd, index, frame_gen_->composite_set(slot, ready));
            // Its second scope reaches the copy stage when end_frame may read it back: that barrier's first scope
            // (the copy stage) then follows this layout transition. A second scope of NONE orders nothing after it.
            image_barrier(cmd, images_[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                          readback ? VK_PIPELINE_STAGE_2_COPY_BIT : VK_PIPELINE_STAGE_2_NONE, 0);
            generated = index;
            synthesized = ready;
        } else if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            resize_pending_ = true;
            ++fg_stats_.skipped_no_image;
        } else if (r != VK_TIMEOUT && r != VK_NOT_READY) {
            check_surface(r, "vkAcquireNextImageKHR (frame generation)");
        } else {
            ++fg_stats_.skipped_no_image;
        }
    }
    // The real frame, left as the frame's own image always is at this point (the screenshot and the present follow).
    composite_into(cmd, frame.image_index, frame_gen_->composite_set(slot, false));
    if (fg_queries_) {
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, fg_queries_, 2 * frame.frame_slot + 1);
        // A shown-twice frame (frame_gen_repeat) also sets `generated` but synthesises nothing: only a synthesised
        // in-between frame's GPU time is the generated one.
        fg_query_state_[frame.frame_slot] = synthesized ? 2 : 1;
    }
    picture_ready_ = true;
    picture_index_ ^= 1u;
    return generated;
}

FrameOutcome VkContext::end_frame(const FrameInfo& frame) {
    if (device_lost_) return {};
    FrameOutcome outcome;
    try {
        end_frame_impl(frame, outcome);
    } catch (const SurfaceChanged& e) {
        // A failed second acquire still leaves the real image's signal to consume.
        if (recording_) consume_acquires(frame.frame_slot, false);
        request_renderer_restart(e.what());
    } catch (const DeviceLost& e) {
        note_device_lost(e.what());
    }
    return outcome;
}

void VkContext::consume_acquires(std::uint32_t slot, bool generated) {
    // The frame is abandoned, but a successful acquire still signals a semaphore. Drain the signals before
    // destroying their owner. This empty submission never touches imported resources or presents the image.
    ++abandoned_frames_;
    Frame& f = frames_[slot];
    VkSemaphoreSubmitInfo waits[2]{};
    for (auto& wait : waits) {
        wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    waits[0].semaphore = f.image_available;
    waits[1].semaphore = f.generated_available;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount = generated ? 2u : 1u;
    submit.pWaitSemaphoreInfos = waits;
    const VkResult result = vkQueueSubmit2(queue_, 1, &submit, f.in_flight);
    if (result == VK_ERROR_DEVICE_LOST) {
        note_device_lost("abandon acquired images");
        return;
    }
    vk_check(result, "abandon acquired images");
    recording_ = false;
}

void VkContext::end_frame_impl(const FrameInfo& frame, FrameOutcome& outcome) {
    Frame& f = frames_[frame.frame_slot];
    VkImage image = images_[frame.image_index];
    begin_overlay(frame);
    vkCmdEndRendering(frame.cmd);
    gpu_mark(frame, "UI");
    // Frame generation: the UI went into its own image; the real frame and the in-between one are composited now.
    std::optional<std::uint32_t> generated;
    const bool frame_gen = overlay_open_;
    bool synthesized = false;
    if (frame_gen) {
        overlay_open_ = false;
        gpu_pass(frame, "frame generation");
        // A --screenshot-generated readback may follow (shot_generated below, which needs this too).
        generated = finish_frame_gen(frame, !screenshot_path_.empty() && screenshot_generated_ && !screenshot_sink_, synthesized);
        gpu_mark(frame, "frame generation");
    } else {
        picture_ready_ = false; // a frame without its picture: the next one has nothing to start from
    }

    // Optional screenshot: copy the finished image into a host-visible buffer.
    VkBuffer readback = VK_NULL_HANDLE;
    VmaAllocation readback_alloc = VK_NULL_HANDLE;
#ifdef HAILSTONE_METAL_MODULE
    // One asked for since this frame began waits for the next, whose image can be copied (begin_frame_commands).
    const std::filesystem::path next_screenshot =
        metal::drawable_readable(swapchain_, frame.image_index) ? std::filesystem::path{}
                                                                : std::exchange(screenshot_path_, {});
#endif
    if (!screenshot_path_.empty() && !screenshots_supported_) {
        // Asked before a swapchain made without TRANSFER_SRC: the copy would be invalid.
        log::warn("screenshot {} not taken: the swapchain's images cannot be copied from or are not 8-bit RGBA",
                  path_utf8(screenshot_path_));
        screenshot_path_.clear();
    }
    // --screenshot-generated: the in-between frame saved as asked and the real one beside it (the two are one frame
    // apart; the real one before the in-between came from the last frame).
    const bool shot_generated =
        !screenshot_path_.empty() && screenshot_generated_ && !screenshot_sink_ && generated.has_value() && synthesized;
    const VkDeviceSize shot_bytes = VkDeviceSize{extent_.width} * extent_.height * 4;
    if (!screenshot_path_.empty()) {
        // The command buffer is open: a failure here is logged and the frame goes on without the copy (a throw
        // would leave it half recorded).
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = shot_bytes * (shot_generated ? 2 : 1);
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        if (VkResult made = vmaCreateBuffer(allocator_, &bi, &ai, &readback, &readback_alloc, &out); made != VK_SUCCESS) {
            log::error("screenshot {} not taken: no readback buffer (VkResult {})", path_utf8(screenshot_path_),
                       static_cast<int>(made));
            screenshot_path_.clear();
            readback = VK_NULL_HANDLE;
            readback_alloc = VK_NULL_HANDLE;
            if (made == VK_ERROR_DEVICE_LOST) vk_check(made, "screenshot readback");
        } else {
            // Own the buffer before any further operation can throw. No pending GPU allocation lives in a
            // local variable alone, including when submission, presentation or a later fence wait fails.
            f.readback = {readback, readback_alloc, out.pMappedData, extent_, swapchain_format_,
                          std::exchange(screenshot_path_, {}), screenshot_max_width_, shot_generated, false,
                          screenshot_mode_, std::time(nullptr), std::exchange(screenshot_comment_, {}),
                          std::exchange(screenshot_sink_, {})};
        }
    }
    if (readback) {
        // The images copied: the frame's own, and first its in-between frame's (already in PRESENT_SRC:
        // finish_frame_gen) with --screenshot-generated.
        // The in-between frame's composite writes were made available by finish_frame_gen's barrier, whose second
        // scope (the copy stage, asked for by its readback flag) this one's first scope chains to; the real frame's
        // are made available here.
        struct Shot {
            VkImage image;
            VkImageLayout layout;
            VkPipelineStageFlags2 src_stage;
            VkAccessFlags2 src_access;
        };
        std::vector<Shot> shots;
        if (shot_generated)
            shots.push_back({images_[*generated], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, 0});
        shots.push_back({image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT});
        for (std::size_t i = 0; i < shots.size(); ++i) {
            image_barrier(frame.cmd, shots[i].image, VK_IMAGE_ASPECT_COLOR_BIT, shots[i].layout,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shots[i].src_stage, shots[i].src_access,
                          VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            VkBufferImageCopy region{};
            region.bufferOffset = shot_bytes * i;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {extent_.width, extent_.height, 1};
            vkCmdCopyImageToBuffer(frame.cmd, shots[i].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                                   &region);
        }
        readback_barrier(frame.cmd, readback);
        for (const Shot& shot : shots)
            image_barrier(frame.cmd, shot.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                          VK_PIPELINE_STAGE_2_NONE, 0);
    } else {
        image_barrier(frame.cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    }
    // Neighbour zones and dressed actors may add imports while the frame is recorded. Snapshot only now, so
    // their acquire runs before every recorded draw, and keep owners alive until the release has completed. The
    // barriers cover every live import, not only those this frame samples: which ones a frame samples is not
    // tracked (the renderers bind whole texture arrays), and an ownership barrier on an image in a read-only layout
    // costs little.
    const GpuSharedCache::Snapshot shared = gpu_shared_cache_ ? gpu_shared_cache_->snapshot() : GpuSharedCache::Snapshot{};
    const bool shared_frame = !shared.empty();
    if (shared_frame) {
        if (!f.shared_acquire) {
            // Only a client that imports textures needs these two.
            VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            a.commandPool = f.pool;
            a.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            a.commandBufferCount = 2;
            std::array<VkCommandBuffer, 2> commands{};
            vk_check(vkAllocateCommandBuffers(device_, &a, commands.data()), "allocate shared-image commands");
            f.shared_acquire = commands[0];
            f.shared_release = commands[1];
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkResetCommandBuffer(f.shared_acquire, 0), "reset shared-image acquire commands");
        vk_check(vkBeginCommandBuffer(f.shared_acquire, &begin), "begin shared-image acquire commands");
        gpu_shared_cache_->record_acquire(f.shared_acquire, shared);
        vk_check(vkEndCommandBuffer(f.shared_acquire), "end shared-image acquire commands");
        vk_check(vkResetCommandBuffer(f.shared_release, 0), "reset shared-image release commands");
        vk_check(vkBeginCommandBuffer(f.shared_release, &begin), "begin shared-image release commands");
        gpu_shared_cache_->record_release(f.shared_release, shared);
        vk_check(vkEndCommandBuffer(f.shared_release), "end shared-image release commands");
    }
    end_gpu_pass(frame, nullptr);
    pass_counters_.end_frame(frame.cmd);
    frame_dump_.end_frame();
    vk_check(vkEndCommandBuffer(frame.cmd), "vkEndCommandBuffer");

    // The frame's image, and under frame generation the in-between frame's too.
    std::array<VkSemaphoreSubmitInfo, 2> waits{};
    std::array<VkSemaphoreSubmitInfo, 2> signals{};
    for (auto& w : waits) {
        w.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        w.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    }
    for (auto& s : signals) {
        s.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        s.stageMask = kPresentSignalStage;
    }
    waits[0].semaphore = f.image_available;
    signals[0].semaphore = render_finished_[frame.image_index];
    if (generated) {
        waits[1].semaphore = f.generated_available;
        signals[1].semaphore = render_finished_[*generated];
    }
    const std::uint32_t semaphores = generated ? 2u : 1u;
    std::array<VkCommandBufferSubmitInfo, 3> commands{};
    for (auto& command : commands) command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    commands[0].commandBuffer = shared_frame ? f.shared_acquire : frame.cmd;
    commands[1].commandBuffer = frame.cmd;
    commands[2].commandBuffer = f.shared_release;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount = semaphores;
    submit.pWaitSemaphoreInfos = waits.data();
    submit.commandBufferInfoCount = shared_frame ? 3u : 1u;
    submit.pCommandBufferInfos = commands.data();
    submit.signalSemaphoreInfoCount = semaphores;
    submit.pSignalSemaphoreInfos = signals.data();
    if (shared_frame) {
        // Without a lease even a transfer from an import is unsafe. Consume only the acquire semaphores
        // and rebuild privately from assets if the broker cannot grant ownership.
        const auto lease_started = gpu_benchmark_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        auto lease = gpu_shared_cache_->acquire_frame();
        if (gpu_benchmark_)
            benchmark_lease_wait_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lease_started).count();
        if (!lease) {
            consume_acquires(frame.frame_slot, generated.has_value());
            request_renderer_restart(gpu_shared_cache_->detach_reason(), true);
            return;
        }
        vk_check(vkQueueSubmit2(queue_, 1, &submit, f.in_flight), "submit frame with external images");
        outcome.submitted = true;
        recording_ = false;
        const auto fence_started = gpu_benchmark_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        // Do not release a lease on a timeout. The holder must finish the EXTERNAL release barrier first.
        try {
            wait_fence(f.in_flight, "complete external-image frame");
        } catch (const DeviceLost&) {
            throw;
        } catch (...) {
            // Even a failed fence wait must keep the imports and lease alive until the GPU has stopped.
            vk_check(idle_result(), "drain shared frame after a failed fence wait");
        }
        if (gpu_benchmark_)
            benchmark_shared_fence_wait_ms_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fence_started).count();
        if (lease.finish()) ++gpu_shared_frames_;
        if (gpu_shared_frames_ == 1 && !shared_first_logged_) {
            shared_first_logged_ = true;
            log::info("GPU asset sharing: first frame completed with {} imported images", shared.size());
        }
    } else {
        const core::profile::Zone zone("vkQueueSubmit2");
        vk_check(vkQueueSubmit2(queue_, 1, &submit, f.in_flight), "vkQueueSubmit2");
        outcome.submitted = true;
        recording_ = false;
    }

    if (readback) f.readback.submitted = true;
    f.stream.slot.submitted();
    if (!old_swapchains_.empty()) presentation_.on_submit(frames_begun_, frame.image_index, generated);
    auto present_image = [&](std::uint32_t index, const char* zone_name) {
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &render_finished_[index];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain_;
        present.pImageIndices = &index;
        VkSwapchainPresentFenceInfoKHR fence_info{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR};
        if (present_fences_enabled_) {
            auto& fence = present_fences_[index];
            if (fence.pending) {
                VkResult ready = VK_SUCCESS;
                if (fence.may_stall) {
                    ready = vkGetFenceStatus(device_, fence.handle);
                    if (ready == VK_NOT_READY) ready = VK_TIMEOUT;
                } else {
                    const core::profile::Zone zone("reuse presentation fence");
                    ready = vkWaitForFences(device_, 1, &fence.handle, VK_TRUE, kWaitSliceNs);
                }
                if (presentation_fence_needs_replacement(ready)) {
                    log::warn("swapchain: presentation fence did not signal; presenting with a fresh fence");
                    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                    VkFence fresh = VK_NULL_HANDLE;
                    vk_check(vkCreateFence(device_, &fi, nullptr, &fresh), "replace presentation fence");
                    older_present_fences_.push_back(fence);
                    fence.handle = fresh;
                    fence.pending = false;
                    fence.may_stall = false;
                } else {
                    vk_check(ready, "reuse presentation fence");
                    fence.pending = false;
                    fence.may_stall = false;
                    vk_check(vkResetFences(device_, 1, &fence.handle), "reset presentation fence");
                }
            }
            fence_info.swapchainCount = 1;
            fence_info.pFences = &fence.handle;
            present.pNext = &fence_info;
        }
        const core::profile::Zone zone(zone_name);
        const VkResult result = vkQueuePresentKHR(queue_, &present);
        if (present_fences_enabled_) {
            auto& fence = present_fences_[index];
            fence.pending = presentation_enqueued(result);
            fence.may_stall = fence.pending && presentation_fence_may_stall(result);
        }
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
            resize_pending_ = true;
        } else {
            if (result == VK_SUBOPTIMAL_KHR) resize_pending_ |= suboptimal_.observe();
            else check_surface(result, "vkQueuePresentKHR");
            if (!old_swapchains_.empty()) presentation_.on_present(index);
        }
        return result;
    };
    // FIFO shows the in-between frame a refresh before the real one.
    if (generated) {
        const VkResult gr = present_image(*generated, "vkQueuePresentKHR (generated)");
        if (gr == VK_SUCCESS || gr == VK_SUBOPTIMAL_KHR) {
            outcome.generated = synthesized;
            outcome.repeated = !synthesized;
            ++(synthesized ? fg_stats_.generated : fg_stats_.skipped_cut);
        } else if (gr == VK_ERROR_OUT_OF_DATE_KHR) {
            ++fg_stats_.skipped_no_image;
        }
    }
    const VkResult r = present_image(frame.image_index, "vkQueuePresentKHR (real)");
    suboptimal_.frame_finished();

    outcome.presented = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    if (outcome.presented) last_present_ = {last_present_.count + 1, std::chrono::steady_clock::now()};
    if (frame_gen && outcome.presented) ++fg_stats_.real;
    core::profile::plot("presents a frame", static_cast<float>(outcome.images()));
    if (gpu_benchmark_ && outcome.presented) {
        const auto at = std::chrono::steady_clock::now();
        if (++benchmark_present_submissions_ == 1) gpu_benchmark_start_ = at;
        if (benchmark_present_submissions_ == 1 || benchmark_present_submissions_ % 120 == 0)
            log::info("GPU benchmark progress: gpu=\"{}\" presents={} shared_frames={} elapsed_seconds={:.3f} "
                      "shared_images_this_frame={} "
                      "lease_wait_ms={:.3f} shared_fence_wait_ms={:.3f}", gpu_name_, benchmark_present_submissions_,
                      gpu_shared_frames_, std::chrono::duration<double>(at - gpu_benchmark_start_).count(),
                      shared.size(),
                      benchmark_lease_wait_ms_, benchmark_shared_fence_wait_ms_);
    }

    if (readback && f.readback.mode == ScreenshotMode::Capture) {
        wait_fence(f.in_flight, "vkWaitForFences (capture)");
        finish_readback(f.readback, true);
    }
#ifdef HAILSTONE_METAL_MODULE
    if (!next_screenshot.empty()) screenshot_path_ = next_screenshot;
#endif

    frame_index_ = (frame_index_ + 1) % kFramesInFlight;
}

namespace {

// One cascade (array layer) of the shadow map between depth writes and sampling.
void shadow_barrier(VkCommandBuffer cmd, VkImage image, std::uint32_t first_layer, std::uint32_t layers,
                    VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                    VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, first_layer, layers};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr VkPipelineStageFlags2 kDepthStages =
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

} // namespace

void VkContext::create_shadow_resources() {
    // The sun's maps are orthographic over 2,000 to 4,500 units, so a 16-bit step is 0.03 to 0.07 units, below the
    // bias and the normal offset; half the memory.
    constexpr std::array<VkFormat, 2> kFormats{VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT};
    constexpr VkFormatFeatureFlags kNeed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                           VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                           VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    std::array<bool, 2> usable{};
    for (std::size_t i = 0; i < kFormats.size(); ++i) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(physical_, kFormats[i], &fp);
        usable[i] = (fp.optimalTilingFeatures & kNeed) == kNeed;
    }
    shadow_format_ = kFormats[static_cast<std::size_t>(choose_shadow_format(usable, fallbacks_))];

    // Hardware 2x2 comparison filtering; outside the map is lit (depth 1).
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    si.compareEnable = VK_TRUE;
    si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    check_created(vkCreateSampler(device_, &si, nullptr, &shadow_sampler_), shadow_sampler_, "vkCreateSampler (shadow)");

    VkSamplerCreateInfo wi{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    wi.magFilter = wi.minFilter = VK_FILTER_LINEAR;
    wi.addressModeU = wi.addressModeV = wi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check_created(vkCreateSampler(device_, &wi, nullptr, &water_sampler_), water_sampler_, "vkCreateSampler (water)");
    wi.magFilter = wi.minFilter = VK_FILTER_NEAREST;
    check_created(vkCreateSampler(device_, &wi, nullptr, &water_depth_sampler_), water_depth_sampler_, "vkCreateSampler (water depth)");

    // 0 the shadow map, 1 and 2 begin_translucent's colour and depth, 3 the shadow map's depths as they are (the
    // water map's), 4 the point shadow map, 5 the temporal block (TemporalBlock, shaders/motion.glsl).
    VkDescriptorSetLayoutBinding b[6];
    for (std::uint32_t i = 0; i < 5; ++i)
        b[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    b[4].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT; // the grass and plants (shaders/lawn.vert, flora.vert)
    b[5] = {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 6;
    li.pBindings = b;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &shadow_set_layout_), shadow_set_layout_, "vkCreateDescriptorSetLayout (shadow)");
    // Terrain's set 1 doubles as set 2 for actors and objects. They read only bindings 1..3, 5 and 6. The zone's lamp
    // constants (shaders/zone_lamps.comp) read the scene block and the lights, and write binding 6.
    constexpr VkShaderStageFlags kLampConstants = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding zone[7]{};
    zone[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | kLampConstants, nullptr};
    for (std::uint32_t i = 1; i < 4; ++i)
        zone[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    zone[1].stageFlags |= kLampConstants;
    zone[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}; // animated instances
    // The lamps' shadow entries this frame (render::LampShadowEntries).
    zone[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    // The lamps' linear colours and flicker this frame (ZoneRenderer::share_light_grid).
    zone[6] = {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | kLampConstants, nullptr};
    li.bindingCount = 7;
    li.pBindings = zone;
    check_created(vkCreateDescriptorSetLayout(device_, &li, nullptr, &zone_scene_layout_), zone_scene_layout_,
                  "vkCreateDescriptorSetLayout (zone scene)");
    const std::uint32_t sets = caps_.tile_memory ? kFramesInFlight : 1u;
    // Without tile memory, one more set samples depth_ in place (depth_in_place_).
    const std::uint32_t shadow_sets = sets + (caps_.tile_memory ? 0u : 1u);
    VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 5 * shadow_sets},
                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, shadow_sets + 1},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = shadow_sets + 1;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(device_, &pi, nullptr, &shadow_pool_), shadow_pool_, "vkCreateDescriptorPool (shadow)");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = shadow_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &shadow_set_layout_;
    // All slots share the images. Binding 5 stays on its own buffer for the life of the descriptor set.
    VkBufferCreateInfo tbi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    VmaAllocationCreateInfo tai{};
    tai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (caps_.tile_memory) {
        temporal_frames_ = std::make_unique<FrameBuffers>(*this, sizeof(TemporalBlock), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    } else {
        tbi.size = sizeof(TemporalBlock);
        tbi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        check_created(vmaCreateBuffer(allocator_, &tbi, &tai, &temporal_buffer_, &temporal_alloc_, nullptr),
                      temporal_buffer_, "vmaCreateBuffer (temporal block)");
    }
    VkDescriptorBufferInfo tinfo{temporal_buffer_, 0, sizeof(TemporalBlock)};
    VkWriteDescriptorSet tw{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    tw.dstBinding = 5;
    tw.descriptorCount = 1;
    tw.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    tw.pBufferInfo = &tinfo;
    for (std::uint32_t slot = 0; slot < sets; ++slot) {
        vk_check(vkAllocateDescriptorSets(device_, &ai, &shadow_sets_[slot]), "vkAllocateDescriptorSets (shadow)");
        tw.dstSet = shadow_sets_[slot];
        if (temporal_frames_) tinfo.buffer = temporal_frames_->buffer(slot);
        vkUpdateDescriptorSets(device_, 1, &tw, 0, nullptr);
    }
    if (!caps_.tile_memory) {
        vk_check(vkAllocateDescriptorSets(device_, &ai, &shadow_in_place_set_),
                 "vkAllocateDescriptorSets (shadow in place)");
        tw.dstSet = shadow_in_place_set_;
        vkUpdateDescriptorSets(device_, 1, &tw, 0, nullptr);
    }
    // Without a zone, a zero-width header selects the existing list path.
    ai.pSetLayouts = &zone_scene_layout_;
    vk_check(vkAllocateDescriptorSets(device_, &ai, &empty_grid_), "vkAllocateDescriptorSets (empty lamp grid)");
    // The grid and dimensions in light_grid.glsl (32 bytes), and as much as its lamp constants' fixed head (the scene
    // lights') and one lamp take, so binding 6 covers the block's fixed part too.
    constexpr VkDeviceSize kGridHeader = 32;
    constexpr VkDeviceSize kOneLampConstants = 2; // vec4s of LampConstantsGpu
    constexpr VkDeviceSize kLampConstantsHead = (kMaxSceneLights + kOneLampConstants) * sizeof(glm::vec4);
    tbi.size = std::max(kGridHeader, kLampConstantsHead);
    tbi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    check_created(vmaCreateBuffer(allocator_, &tbi, &tai, &empty_grid_buffer_, &empty_grid_alloc_, nullptr),
                  empty_grid_buffer_, "vmaCreateBuffer (empty lamp grid)");
    VkDescriptorBufferInfo grid_info{empty_grid_buffer_, 0, VK_WHOLE_SIZE};
    tw.dstSet = empty_grid_;
    tw.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    tw.pBufferInfo = &grid_info;
    // Bindings 1 to 3 the grid, 5 the lamps' shadow entries, 6 the lamp constants: never read with no lamps in the
    // grid.
    for (std::uint32_t i : {1u, 2u, 3u, 5u, 6u}) {
        tw.dstBinding = i;
        vkUpdateDescriptorSets(device_, 1, &tw, 0, nullptr);
    }
    immediate_submit([&](VkCommandBuffer cmd) {
        vkCmdFillBuffer(cmd, empty_grid_buffer_, 0, VK_WHOLE_SIZE, 0);
        // A fill runs in the clear stage. Publish the header before any fragment tests its width.
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = empty_grid_buffer_;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.bufferMemoryBarrierCount = 1;
        dep.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
        if (temporal_buffer_) { // FrameBuffers starts cleared
            const TemporalBlock block;
            vkCmdUpdateBuffer(cmd, temporal_buffer_, 0, sizeof(block), &block);
        }
    });
    create_shadow_map(1); // placeholders until set_scene_options gives the sizes
    create_point_shadow_map(1, 0);
    write_water_descriptors();
}

void VkContext::write_shadow_images(std::span<VkWriteDescriptorSet> writes) {
    for (VkDescriptorSet set : shadow_sets_) {
        if (!set) break;
        for (auto& write : writes) write.dstSet = set;
        vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    }
    if (!shadow_in_place_set_) return;
    // The in-place set samples depth_ itself, read-only (one sample only; otherwise it is never bound).
    VkDescriptorImageInfo in_place_depth{water_depth_sampler_, depth_.view, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL};
    std::vector<VkWriteDescriptorSet> in_place(writes.begin(), writes.end());
    for (auto& write : in_place) {
        write.dstSet = shadow_in_place_set_;
        if (write.dstBinding == 2 && scene_samples_ == VK_SAMPLE_COUNT_1_BIT && depth_.view)
            write.pImageInfo = &in_place_depth;
    }
    vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(in_place.size()), in_place.data(), 0, nullptr);
}

void VkContext::write_water_descriptors() {
    if (!shadow_set() || !water_color_.view) return;
    const Image& depth = kDepthResolvedOnDemand && depth_resolved_.image ? depth_resolved_ : water_depth_;
    VkDescriptorImageInfo ii[2] = {
        {water_sampler_, water_color_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {water_depth_sampler_, depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet w[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstBinding = i + 1;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &ii[i];
    }
    write_shadow_images(w);
}

// Make a complete replacement before releasing the old map. A failed allocation can leave
// poison in its output parameters, so take ownership only after each successful call.
bool VkContext::replace_shadow_map(std::uint32_t requested, bool point, std::uint32_t slots) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::ShadowMaps);
    const auto layers = point ? std::max(1u, point_shadow_cubes(slots)) * kPointShadowFaces : kShadowLayers;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = shadow_format_;
    ii.mipLevels = 1;
    ii.arrayLayers = layers;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT; // the cubes' caches, and what lies under the sun map's characters
    VkImageFormatProperties limits{};
    const VkResult format = vkGetPhysicalDeviceImageFormatProperties(physical_, ii.format, ii.imageType, ii.tiling,
                                                                     ii.usage, 0, &limits);
    if (format == VK_ERROR_FORMAT_NOT_SUPPORTED) return false;
    vk_check(format, "shadow map limits");
    if (limits.maxArrayLayers < layers) return false;
    const auto extent = std::min({limits.maxExtent.width, limits.maxExtent.height, caps_.max_image_2d});
    std::uint64_t available = limits.maxResourceSize;
    if (caps_.memory_budget && requested > 1) {
        std::uint64_t headroom = 0;
        for (const auto& heap : heap_use())
            if (heap.device_local && heap.budget > heap.usage)
                headroom = std::max(headroom, heap.budget - heap.usage);
        // Allow for alignment, metadata and other applications allocating between samples.
        available = std::min(available, headroom - headroom / 8);
    }
    const auto minimum = requested == 1 ? 1u : (point ? 128u : 256u);
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    for (auto size = requested; size >= minimum; size /= 2) {
        if (size > extent || static_cast<std::uint64_t>(size) * size * layers *
                                 (shadow_format_ == VK_FORMAT_D16_UNORM ? 2 : 4) > available)
            continue;
        ii.extent = {size, size, 1};
        std::vector<VkImageView> faces(point && !slots ? 0u : layers);
        VkImage image{};
        VmaAllocation allocation{};
        const VkResult result = vmaCreateImage(allocator_, &ii, &ai, &image, &allocation, nullptr);
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) continue;
        vk_check(result, "create shadow map");
        VkImageView array{};
        auto discard = [&] {
            for (auto face : faces)
                if (face) vkDestroyImageView(device_, face, nullptr);
            if (array) vkDestroyImageView(device_, array, nullptr);
            vmaDestroyImage(allocator_, image, allocation);
        };
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image = image;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        v.format = shadow_format_;
        v.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers};
        auto make_view = [&](VkImageView& out) {
            VkImageView view{};
            const auto r = vkCreateImageView(device_, &v, nullptr, &view);
            if (r == VK_SUCCESS) out = view;
            return r;
        };
        auto status = make_view(array);
        for (std::uint32_t i = 0; status == VK_SUCCESS && i < faces.size(); ++i) {
            v.viewType = VK_IMAGE_VIEW_TYPE_2D;
            v.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, i, 1};
            status = make_view(faces[i]);
        }
        if (status != VK_SUCCESS) {
            discard();
            if (status == VK_ERROR_OUT_OF_DEVICE_MEMORY || status == VK_ERROR_OUT_OF_HOST_MEMORY) continue;
            vk_check(status, "shadow map view");
        }
        try {
            immediate_submit([&](VkCommandBuffer cmd) {
                shadow_barrier(cmd, image, 0, layers, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
                VkClearDepthStencilValue one{1.0f, 0};
                VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers};
                vkCmdClearDepthStencilImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &range);
                shadow_barrier(cmd, image, 0, layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            });
        } catch (...) {
            discard();
            throw;
        }
        if (device_lost_) {
            discard();
            return false;
        }
        if (point) {
            destroy_point_shadow_map();
            point_image_ = image;
            point_alloc_ = allocation;
            point_array_view_ = array;
            point_layer_views_ = std::move(faces);
            name_image(device_, point_image_, point_array_view_, "light shadow cubes");
            point_size_ = size;
            point_slots_ = slots;
            ++point_generation_;
        } else {
            destroy_shadow_map();
            shadow_image_ = image;
            shadow_alloc_ = allocation;
            shadow_array_view_ = array;
            std::copy(faces.begin(), faces.end(), shadow_layer_views_.begin());
            name_image(device_, shadow_image_, shadow_array_view_, "sun shadow map");
            shadow_size_ = size;
            ++shadow_generation_;
        }
        if (size < requested) log::warn("Shadow map reduced from {} to {} texels per side", requested, size);
        return true;
    }
    return false;
}

std::uint32_t VkContext::sun_shadow_map_size() const {
    return scene_options_.shadow_size > 0 ? std::clamp(scene_options_.shadow_size, 256u, 8192u) : 1u;
}

void VkContext::need_sun_shadow_map(bool needed) {
    // A lost device is made again with the settings applied anew (ClientApp::recover_device): as set_scene_options.
    if (device_lost_) return;
    if (needed == sun_shadow_needed_) return;
    sun_shadow_needed_ = needed;
    const std::uint32_t size = needed ? sun_shadow_map_size() : 1u;
    if (size == shadow_size_) return;
    if (needed) log::info("sun shadow map: {} texels, this zone draws into it", size);
    else log::info("sun shadow map: let go in this zone, where nothing draws into or reads it");
    if (!wait_idle("wait idle (shadow)")) return;
    create_shadow_map(size);
}

void VkContext::create_shadow_map(std::uint32_t size) {
    if (!replace_shadow_map(size, false, 0)) {
        if (!shadow_image_) throw std::runtime_error("Cannot allocate the shadow placeholder");
        log::warn("Shadow map unavailable at {} texels, keeping {}", size, shadow_size_);
        return;
    }
    VkDescriptorImageInfo info[2] = {{shadow_sampler_, shadow_array_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                     {water_depth_sampler_, shadow_array_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkWriteDescriptorSet w[2]{};
    for (std::uint32_t i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstBinding = i == 0 ? 0u : 3u;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[i].pImageInfo = &info[i];
    }
    write_shadow_images(w);
}

void VkContext::destroy_shadow_map() {
    for (VkImageView& v : shadow_layer_views_) {
        if (v) vkDestroyImageView(device_, v, nullptr);
        v = VK_NULL_HANDLE;
    }
    if (shadow_array_view_) vkDestroyImageView(device_, shadow_array_view_, nullptr);
    if (shadow_image_) vmaDestroyImage(allocator_, shadow_image_, shadow_alloc_);
    shadow_array_view_ = VK_NULL_HANDLE;
    shadow_image_ = VK_NULL_HANDLE;
    shadow_size_ = 0;
}

void VkContext::begin_shadow_cascade(const FrameInfo& frame, std::uint32_t cascade, bool secondary, bool load) {
    VkCommandBuffer cmd = frame.cmd;
    shadow_open_ = cascade;
    // The previous frame's scene read this layer.
    // Drawn over: the world pass's depth or the texels put back must be visible to the tests.
    const VkPipelineStageFlags2 before =
        load ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | kDepthStages
             : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    const VkAccessFlags2 written =
        load ? VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0;
    shadow_barrier(cmd, shadow_image_, cascade, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, before, written, kDepthStages,
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = shadow_layer_views_[cascade];
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {shadow_size_, shadow_size_}};
    rendering.layerCount = 1;
    rendering.pDepthAttachment = &depth;
    if (secondary) rendering.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
    vkCmdBeginRendering(cmd, &rendering);
    if (!secondary) set_shadow_state(cmd, cascade);
}

VkCommandBufferInheritanceRenderingInfo VkContext::shadow_inheritance() const {
    // As begin_shadow_cascade renders: the depth alone, one sample.
    VkCommandBufferInheritanceRenderingInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO};
    info.depthAttachmentFormat = shadow_format_;
    info.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
    info.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    return info;
}

void VkContext::set_shadow_state(VkCommandBuffer cmd, std::uint32_t cascade) const {
    VkViewport vp{0.0f, 0.0f, static_cast<float>(shadow_size_), static_cast<float>(shadow_size_), 0.0f, 1.0f};
    // A cascade's casters only where the view can read it (set_shadow_scissors), inside the layer.
    VkRect2D scissor{{0, 0}, {shadow_size_, shadow_size_}};
    if (cascade < kShadowCascades) {
        const ShadowRect& r = shadow_scissor_[cascade];
        const std::uint32_t x = std::min(r.x, shadow_size_), y = std::min(r.y, shadow_size_);
        scissor = {{static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)},
                   {std::min(r.width, shadow_size_ - x), std::min(r.height, shadow_size_ - y)}};
    }
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    // Seen from straight above, steep surfaces (tree cones, leaf cards) would be pushed under the ground by a
    // slope-scaled bias: the cover and water maps have none (their readers allow a margin instead).
    if (cascade >= kCoverLayer) vkCmdSetDepthBias(cmd, 0.0f, 0.0f, 0.0f);
    else vkCmdSetDepthBias(cmd, 1.25f, 0.0f, 1.75f);
}

void VkContext::end_shadow_cascade(const FrameInfo& frame) {
    vkCmdEndRendering(frame.cmd);
    shadow_barrier(frame.cmd, shadow_image_, shadow_open_, 1, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void VkContext::copy_shadow_rects(const FrameInfo& frame, std::span<const ShadowCopy> copies) {
    if (copies.empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    // The layers read and written, a bit each.
    std::uint32_t sources = 0, targets = 0;
    for (const ShadowCopy& c : copies) {
        sources |= 1u << c.from;
        targets |= 1u << c.to;
    }
    const auto barriers = [&](bool before) {
        for (std::uint32_t layer = 0; layer < kShadowLayers; ++layer) {
            const bool source = (sources >> layer & 1u) != 0;
            if (!source && !(targets >> layer & 1u)) continue;
            const VkImageLayout transfer =
                source ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            const VkAccessFlags2 access = source ? VK_ACCESS_2_TRANSFER_READ_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT;
            if (before)
                // After the scene that sampled the layer, and an earlier copy into it.
                shadow_barrier(cmd, shadow_image_, layer, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, transfer,
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT |
                                   VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                               VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_COPY_BIT, access);
            else
                shadow_barrier(cmd, shadow_image_, layer, 1, transfer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, source ? 0 : access,
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | kDepthStages,
                               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        }
    };
    barriers(true);
    // One command a pair of layers.
    std::vector<VkImageCopy> regions;
    for (std::uint32_t from = 0; from < kShadowLayers; ++from)
        for (std::uint32_t to = 0; to < kShadowLayers; ++to) {
            regions.clear();
            for (const ShadowCopy& c : copies) {
                if (c.from != from || c.to != to) continue;
                VkImageCopy region{};
                region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, from, 1};
                region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, to, 1};
                region.srcOffset = {static_cast<std::int32_t>(c.rect.x), static_cast<std::int32_t>(c.rect.y), 0};
                region.dstOffset = {static_cast<std::int32_t>(c.x), static_cast<std::int32_t>(c.y), 0};
                region.extent = {c.rect.width, c.rect.height, 1};
                regions.push_back(region);
            }
            if (!regions.empty())
                vkCmdCopyImage(cmd, shadow_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shadow_image_,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<std::uint32_t>(regions.size()),
                               regions.data());
        }
    barriers(false);
}

void VkContext::create_point_shadow_map(std::uint32_t size, std::uint32_t slots) {
    if (!replace_shadow_map(size, true, slots)) {
        if (!point_image_) throw std::runtime_error("Cannot allocate the point shadow placeholder");
        log::warn("Point shadow map unavailable at {} texels, keeping {}", size, point_size_);
        return;
    }
    VkDescriptorImageInfo info{shadow_sampler_, point_array_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstBinding = 4;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &info;
    write_shadow_images({&w, 1});
}

void VkContext::destroy_point_shadow_map() {
    for (VkImageView v : point_layer_views_)
        if (v) vkDestroyImageView(device_, v, nullptr);
    point_layer_views_.clear();
    for (const PointRangeView& r : point_range_views_) vkDestroyImageView(device_, r.view, nullptr);
    point_range_views_.clear();
    if (point_array_view_) vkDestroyImageView(device_, point_array_view_, nullptr);
    if (point_image_) vmaDestroyImage(allocator_, point_image_, point_alloc_);
    if (point_read_buffer_) vmaDestroyBuffer(allocator_, point_read_buffer_, point_read_alloc_);
    point_read_buffer_ = VK_NULL_HANDLE;
    point_read_alloc_ = VK_NULL_HANDLE;
    point_read_data_ = nullptr;
    point_read_bytes_ = 0;
    point_read_frame_ = 0;
    point_read_failed_ = false;
    point_array_view_ = VK_NULL_HANDLE;
    point_image_ = VK_NULL_HANDLE;
    point_size_ = 0;
    point_slots_ = 0;
}

VkImageView VkContext::point_range_view(std::uint32_t first, std::uint32_t count) {
    for (const PointRangeView& r : point_range_views_)
        if (r.first == first && r.count == count) return r.view;
    VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    v.image = point_image_;
    v.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    v.format = shadow_format_;
    v.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, first, count};
    VkImageView view{};
    if (vkCreateImageView(device_, &v, nullptr, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    point_range_views_.push_back({first, count, view});
    return view;
}

bool VkContext::begin_point_shadow_layers(const FrameInfo& frame, std::uint32_t first, std::uint32_t count,
                                          bool clear) {
    if (!draws_tile_part(tile_part::kLayeredCubes) || !count || point_layers_count_) return false;
    const VkImageView view = point_range_view(first, count);
    if (!view) return false;
    VkCommandBuffer cmd = frame.cmd;
    shadow_barrier(cmd, point_image_, first, count, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, kDepthStages,
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    point_layers_first_ = first;
    point_layers_count_ = count;
    begin_point_rendering(cmd, view, count, clear);
    return true;
}

void VkContext::end_point_shadow_layers(const FrameInfo& frame) {
    vkCmdEndRendering(frame.cmd);
    shadow_barrier(frame.cmd, point_image_, point_layers_first_, point_layers_count_,
                   VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kDepthStages,
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    point_layers_count_ = 0;
}

void VkContext::begin_point_shadow(const FrameInfo& frame, std::uint32_t cube, std::uint32_t face, bool clear) {
    VkCommandBuffer cmd = frame.cmd;
    point_open_ = cube * kPointShadowFaces + face;
    if (point_layers_count_) return;
    shadow_barrier(cmd, point_image_, point_open_, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, kDepthStages,
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    begin_point_rendering(cmd, point_layer_views_[point_open_], 1, clear);
}

void VkContext::begin_point_rendering(VkCommandBuffer cmd, VkImageView view, std::uint32_t layers, bool clear) const {
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {point_size_, point_size_}};
    rendering.layerCount = layers;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    VkViewport vp{0.0f, 0.0f, static_cast<float>(point_size_), static_cast<float>(point_size_), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {point_size_, point_size_}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void VkContext::end_point_shadow(const FrameInfo& frame) {
    if (point_layers_count_) return;
    vkCmdEndRendering(frame.cmd);
    shadow_barrier(frame.cmd, point_image_, point_open_, 1, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void VkContext::share_point_shadows(const FrameInfo& frame) {
    // Chained to the barriers that left the faces to the fragment shaders, which made the writes available.
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(frame.cmd, &dep);
}

void VkContext::copy_point_shadow(const FrameInfo& frame, std::uint32_t from, std::uint32_t to,
                                  const PointShadowTouched& only) {
    VkCommandBuffer cmd = frame.cmd;
    const std::uint32_t src = from * kPointShadowFaces, dst = to * kPointShadowFaces;
    // A rectangle a face, or the six faces whole in one region.
    std::array<VkImageCopy, kPointShadowFaces> regions{};
    std::uint32_t count = 0;
    if (only.whole) {
        regions[0].srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, src, kPointShadowFaces};
        regions[0].dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, dst, kPointShadowFaces};
        regions[0].extent = {point_size_, point_size_, 1};
        count = 1;
    } else {
        for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
            PointShadowRect r = only.faces[face];
            r.x1 = std::min(r.x1, point_size_);
            r.y1 = std::min(r.y1, point_size_);
            if (r.empty()) continue;
            VkImageCopy& region = regions[count++];
            region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, src + face, 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, dst + face, 1};
            region.srcOffset = region.dstOffset = {static_cast<std::int32_t>(r.x0), static_cast<std::int32_t>(r.y0), 0};
            region.extent = {r.x1 - r.x0, r.y1 - r.y0, 1};
        }
        if (count == 0) return; // the live cube holds the cache already
    }
    shadow_barrier(cmd, point_image_, src, kPointShadowFaces, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    shadow_barrier(cmd, point_image_, dst, kPointShadowFaces, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdCopyImage(cmd, point_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, point_image_,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, regions.data());
    shadow_barrier(cmd, point_image_, src, kPointShadowFaces, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // begin_point_shadow then takes the live faces from READ_ONLY on to drawing over them.
    shadow_barrier(cmd, point_image_, dst, kPointShadowFaces, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | kDepthStages,
                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

bool VkContext::read_point_shadow(const FrameInfo& frame, std::uint32_t cube, std::uint64_t tag) {
    if (point_read_frame_ != 0 || point_read_failed_ || !point_image_ || point_slots_ == 0) return false;
    const VkDeviceSize texel = shadow_format_ == VK_FORMAT_D16_UNORM ? sizeof(std::uint16_t) : sizeof(float);
    const VkDeviceSize bytes = VkDeviceSize{point_size_} * point_size_ * kPointShadowFaces * texel;
    if (point_read_bytes_ != bytes) {
        // The command buffer is open: a failure is logged and the read left undone (a throw would leave it half
        // recorded). The buffer in use was waited for: no read is in flight.
        if (point_read_buffer_) vmaDestroyBuffer(allocator_, point_read_buffer_, point_read_alloc_);
        point_read_buffer_ = VK_NULL_HANDLE;
        point_read_alloc_ = VK_NULL_HANDLE;
        point_read_data_ = nullptr;
        point_read_bytes_ = 0;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        if (VkResult made = vmaCreateBuffer(allocator_, &bi, &ai, &buffer, &allocation, &out); made != VK_SUCCESS) {
            log::warn("light shadow occluders off: no readback buffer (VkResult {})", static_cast<int>(made));
            if (made == VK_ERROR_DEVICE_LOST) vk_check(made, "light shadow readback");
            point_read_failed_ = true; // not asked again until a new map
            return false;
        }
        point_read_buffer_ = buffer;
        point_read_alloc_ = allocation;
        point_read_data_ = static_cast<const std::byte*>(out.pMappedData);
        point_read_bytes_ = bytes;
    }
    VkCommandBuffer cmd = frame.cmd;
    const std::uint32_t first = cube * kPointShadowFaces;
    shadow_barrier(cmd, point_image_, first, kPointShadowFaces, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, first, kPointShadowFaces};
    region.imageExtent = {point_size_, point_size_, 1};
    vkCmdCopyImageToBuffer(cmd, point_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, point_read_buffer_, 1, &region);
    shadow_barrier(cmd, point_image_, first, kPointShadowFaces, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // The copy's writes made available to the host, which reads the buffer after the frame's fence.
    VkBufferMemoryBarrier2 host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = point_read_buffer_;
    host.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &host;
    vkCmdPipelineBarrier2(cmd, &dep);
    point_read_frame_ = frames_begun_;
    point_read_tag_ = tag;
    return true;
}

std::optional<VkContext::PointShadowTexels> VkContext::take_point_shadow_read() {
    if (point_read_frame_ == 0 || frames_done_ < point_read_frame_ || !point_read_data_) return std::nullopt;
    point_read_frame_ = 0;
    if (vmaInvalidateAllocation(allocator_, point_read_alloc_, 0, VK_WHOLE_SIZE) != VK_SUCCESS) return std::nullopt;
    return PointShadowTexels{point_read_tag_, std::span(point_read_data_, point_read_bytes_)};
}

} // namespace hailstone::render
