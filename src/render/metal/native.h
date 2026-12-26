#pragma once

// Private to the Metal module. The shared passes already describe their resources
// and commands in Vulkan types. In this module those opaque handles own Metal
// objects and the module-local dispatch table calls the Metal encoders directly.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <volk.h>
#include <vk_mem_alloc.h>

#include "render/metal/pipeline_store.h"

namespace hailstone::render::metal {
struct ShaderInfo;
}

struct VkDevice_T {
    id<MTLDevice> gpu = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLLibrary> library = nil;
    id<MTLFunction> zone_icb_function = nil;
    id<MTLComputePipelineState> zone_icb = nil;
    id<MTLCounterSet> timestamps = nil; // set where the GPU samples its clock at the ends of an encoder's stages
    bool validation = false;            // every encoder named, and those a GPU error stopped told
    std::shared_ptr<std::atomic_bool> lost = std::make_shared<std::atomic_bool>(false);
    std::unique_ptr<hailstone::render::metal::PipelineStore> pipelines;
};
struct VkPhysicalDevice_T : VkDevice_T {};
struct VkQueue_T : VkPhysicalDevice_T {};

struct VkBuffer_T { id<MTLBuffer> buffer = nil; };
struct VkImage_T {
    id<MTLTexture> texture = nil;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageView drawable_view = nullptr;
    VkImageUsageFlags usage = 0;
};
struct VkImageView_T { id<MTLTexture> texture = nil; NSUInteger slice = 0, level = 0; };
struct VkSampler_T { id<MTLSamplerState> sampler = nil; };
struct VkPipelineLayout_T { std::uint32_t push_bytes = 0; };

struct VkPipeline_T {
    // Drawn with by the samples of the pass and the sense of its viewport's height (state_index): those the frame has
    // had, and those asked for that it has not.
    std::array<id<MTLRenderPipelineState>, 4> states{};
    std::array<std::shared_ptr<hailstone::render::metal::LateState>, 4> late{};
    id<MTLComputePipelineState> compute = nil;
    MTLPrimitiveType primitive = MTLPrimitiveTypeTriangle;
    MTLSize group{};
    MTLCullMode cull = MTLCullModeNone;
    MTLWinding winding = MTLWindingCounterClockwise;
    bool dynamic_cull = false, dynamic_winding = false, dynamic_compare = false, bias = false;
    VkCompareOp compare = VK_COMPARE_OP_ALWAYS;
    id<MTLDepthStencilState> depths[8]{};
    const hailstone::render::metal::ShaderInfo* vertex = nullptr;
    const hailstone::render::metal::ShaderInfo* fragment = nullptr;
    const hailstone::render::metal::ShaderInfo* kernel = nullptr;
    bool zone_selection = false;
    // A multisampled pipeline also draws over the scene's resolved targets, at one sample: the descriptor of those
    // states, and the two vertex functions.
    NSUInteger samples = 1;
    MTLRenderPipelineDescriptor* single_desc = nil;
    id<MTLFunction> functions[2]{};
};

namespace hailstone::render::metal {

// The GPU the renderer uses (HAILSTONE_GPU_NAME, else the system's own choice).
id<MTLDevice> select_gpu();
// Ends the open encoder and gives the frame's command buffer, for work that opens its own; nil once recording failed.
id<MTLCommandBuffer> outside_passes(VkCommandBuffer cmd);

inline constexpr NSUInteger kVertexBase = 20;
inline constexpr NSUInteger kVertexBuffers = 3; // the most vertex buffers a pipeline reads (the zone's)
MTLPixelFormat pixel_format(VkFormat format);
NSUInteger row_bytes(VkFormat format, std::uint32_t width);
NSUInteger rows(VkFormat format, std::uint32_t height);
void install_resources();
void install_commands();
void install_pipelines();
void install_descriptors();
id<MTLBuffer> visibility_commands(VkDescriptorSet set, std::uint32_t chunks);
constexpr std::size_t state_index(bool single, bool flip) { return (single ? 2u : 0u) + (flip ? 1u : 0u); }
// The state to draw with, `single` for a multisampled pipeline over one-sample targets. Waits when it is still being
// compiled (the log says so), and makes it where graphics() did not; nil when it cannot be made. The frame's thread.
id<MTLRenderPipelineState> pipeline_state(VkDevice device, VkPipeline pipeline, bool single, bool flip);

struct Bindings {
    void bind(VkPipelineBindPoint point, VkPipelineLayout, std::uint32_t first, std::uint32_t count,
              const VkDescriptorSet* sets, std::uint32_t offset_count, const std::uint32_t* offsets);
    void push(VkPipelineLayout, VkShaderStageFlags stages, std::uint32_t offset, std::uint32_t size, const void* data);
    void invalidate();
    void apply(id<MTLRenderCommandEncoder> encoder, VkPipeline pipeline);
    void apply(id<MTLComputeCommandEncoder> encoder, VkPipeline pipeline);

    struct State {
        std::uint64_t encoder_id = 0;
        __unsafe_unretained id<MTLCommandBuffer> commands = nil; // held by VkCommandBuffer_T
        unsigned residency_sets = 0;
        std::array<VkDescriptorSet, 8> sets{};
        std::array<std::uint64_t, 8> revisions{};
        std::array<std::uint32_t, 8> offsets{};
        std::uint32_t dirty = ~0u;
        VkPipeline pipeline = nullptr;
    };
    State graphics, compute;
    struct Push {
        std::array<std::byte, 256> bytes{};
        std::uint32_t length = 0;
        bool dirty = true;
    };
    Push vertex, fragment, kernel;
};

} // namespace hailstone::render::metal
