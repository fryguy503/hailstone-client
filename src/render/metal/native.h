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

namespace hailstone::render::metal {
struct ShaderInfo;
}

struct VkDevice_T {
    id<MTLDevice> gpu = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLLibrary> library = nil;
    id<MTLCounterSet> timestamps = nil; // set where the GPU samples its clock at the ends of an encoder's stages
    bool validation = false;            // every encoder named, and those a GPU error stopped told
    std::shared_ptr<std::atomic_bool> lost = std::make_shared<std::atomic_bool>(false);
};
struct VkPhysicalDevice_T : VkDevice_T {};
struct VkQueue_T : VkPhysicalDevice_T {};

struct VkBuffer_T { id<MTLBuffer> buffer = nil; };
struct VkImage_T {
    id<MTLTexture> texture = nil;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageView drawable_view = nullptr;
};
struct VkImageView_T { id<MTLTexture> texture = nil; NSUInteger slice = 0, level = 0; };
struct VkSampler_T { id<MTLSamplerState> sampler = nil; };
struct VkPipelineLayout_T { std::uint32_t push_bytes = 0; };

struct VkPipeline_T {
    id<MTLRenderPipelineState> render = nil, render_flipped = nil;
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
    // A multisampled pipeline also draws over the scene's resolved targets, at one sample (single_sample): the
    // descriptor of that state, the two vertex functions, and each state once it is made.
    NSUInteger samples = 1;
    MTLRenderPipelineDescriptor* single_desc = nil;
    id<MTLFunction> functions[2]{};
    id<MTLRenderPipelineState> single = nil, single_flipped = nil;
};

namespace hailstone::render::metal {

inline constexpr NSUInteger kVertexBase = 20;
MTLPixelFormat pixel_format(VkFormat format);
NSUInteger row_bytes(VkFormat format, std::uint32_t width);
NSUInteger rows(VkFormat format, std::uint32_t height);
void install_resources();
void install_commands();
void install_pipelines();
void install_descriptors();
// A multisampled pipeline's state for one-sample targets, made at its first use where graphics() did not; nil when it
// cannot be made.
id<MTLRenderPipelineState> single_sample(VkDevice device, VkPipeline pipeline, bool flip);

struct Bindings {
    void bind(VkPipelineBindPoint point, VkPipelineLayout, std::uint32_t first, std::uint32_t count,
              const VkDescriptorSet* sets, std::uint32_t offset_count, const std::uint32_t* offsets);
    void push(VkPipelineLayout, VkShaderStageFlags stages, std::uint32_t offset, std::uint32_t size, const void* data);
    void invalidate();
    void apply(id<MTLRenderCommandEncoder> encoder, VkPipeline pipeline);
    void apply(id<MTLComputeCommandEncoder> encoder, VkPipeline pipeline);

    struct State {
        std::uint64_t encoder_id = 0;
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
